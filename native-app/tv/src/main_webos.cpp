// webOS (TV) app: fullscreen SDL window, Xbox Cloud stream decoded by the TV's hardware via SS4S/NDL.
// Launched by webOS as bin/xcloud-native (appinfo "main") with launch-parameter JSON in argv[1].
// Tokens: $HOME/conf/tokens.json ($HOME is the app's directory, as Moonlight uses).
// Log: /tmp/xcloud-native.log. Screens: sign-in -> cloud titles -> session/queue -> stream.
#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <unordered_map>
#include <utility>
#include <sstream>
#include <string>
#include <thread>

#include <SDL2/SDL.h>

#include "artwork.hpp"
#include "audio_decoder.hpp"
#include "auth.hpp"
#include "catalog.hpp"
#include "cloud_model.hpp"
#include "input_evdev.hpp"
#include "input_state.hpp"
#include "screens.hpp"
#include "ui.hpp"
#include "http.hpp"
#include "i18n.hpp"
#include "log.hpp"
#include "ss4s.h"
#include "ss4s/module.h"
#include "stream.hpp"

using namespace xs;

// LG's NDL_DirectAudioCheckBufferSize (bytes still queued for playback), looked up at runtime
// so the app still starts where it doesn't exist. Returns -1 when unavailable.
int ndl_audio_buffered(unsigned int *remain) {
    using Fn = int (*)(unsigned int *);
    static Fn fn = [] {
        void *lib = dlopen("libNDL_directmedia.so.1", RTLD_NOW | RTLD_GLOBAL);
        Fn f = lib ? reinterpret_cast<Fn>(dlsym(lib, "NDL_DirectAudioCheckBufferSize")) : nullptr;
        LOGI("audio", "NDL audio buffer level %s", f ? "available" : "unavailable: no audio trimming");
        return f;
    }();
    return fn ? fn(remain) : -1;
}

namespace {

void app_setup() {
    char exe[512];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        for (int i = 0; i < 2; i++)  // strip /bin/xcloud-native
            if (char *slash = strrchr(exe, '/')) *slash = '\0';
        if (chdir(exe) != 0) perror("chdir");
    }
    if (getenv("APPID")) {
        if (!freopen("/tmp/xcloud-native.log", "w", stderr)) perror("freopen");
        setvbuf(stderr, nullptr, _IOLBF, 0);
    }
    if (!getenv("EGL_PLATFORM")) setenv("EGL_PLATFORM", "wayland", 0);
    if (!getenv("XDG_RUNTIME_DIR")) setenv("XDG_RUNTIME_DIR", "/tmp/xdg", 0);
}

// Feeds H.264 access units to the hardware decoder. Opens the decoder on the first keyframe.
class Ss4sSink : public MediaSink {
public:
    explicit Ss4sSink(SS4S_Player *player) : player_(player) { set_audio_target_ms(40); }

    // Video decoder open hints (webOS 4 policy: 720p30 or 1080p30); set before a stream starts.
    void set_video_info(int width, int height, int fps) {
        video_width_ = width;
        video_height_ = height;
        video_fps_ = fps;
        LOGI("video", "Decoder hint %dx%d@%d", width, height, fps);
    }

    // Target NDL audio buffer; set before a stream starts.
    void set_audio_target_ms(int ms) {
        audio_target_bytes_ = static_cast<unsigned>(ms) * AudioDecoder::kSampleRate / 1000 *
                              AudioDecoder::kChannels * sizeof(int16_t);
        LOGI("audio", "Target NDL audio buffer: %d ms", ms);
    }

    // Suspend/resume hardware A/V while a session stays alive in the background (in-app menu/Home).
    void set_background(bool bg) {
        background_ = bg;
        await_keyframe_ = true;
        need_keyframe_ = true;
    }

    void video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t) override {
        if (background_.load()) {
            await_keyframe_ = true;
            need_keyframe_ = true;
            return;
        }
        if (!opened_) {
            if (!keyframe) {
                need_keyframe_ = true;
                return;
            }
            SS4S_VideoInfo info = {};
            info.codec = SS4S_VIDEO_H264;
            info.width = video_width_.load();
            info.height = video_height_.load();
            info.frameRateNumerator = video_fps_.load();
            info.frameRateDenominator = 1;
            int rc = SS4S_PlayerVideoOpen(player_, &info);
            LOGI("video", "Decoder open %dx%d@%d -> %d", info.width, info.height, info.frameRateNumerator, rc);
            if (rc != SS4S_VIDEO_OPEN_OK) {
                failed_ = true;
                return;
            }
            opened_ = true;
        }
        if (await_keyframe_.load()) {
            if (!keyframe) return;
            await_keyframe_ = false;
        }
        int flags = SS4S_VIDEO_FEED_DATA_FRAME_START | SS4S_VIDEO_FEED_DATA_FRAME_END;
        if (keyframe) flags |= SS4S_VIDEO_FEED_DATA_KEYFRAME;
        auto rc = SS4S_PlayerVideoFeed(player_, reinterpret_cast<const unsigned char *>(data), size,
                                       static_cast<SS4S_VideoFeedFlags>(flags));
        if (rc == SS4S_VIDEO_FEED_OK) {
            fed_++;
        } else {
            errors_++;
            if (rc == SS4S_VIDEO_FEED_REQUEST_KEYFRAME || rc == SS4S_VIDEO_FEED_ERROR) need_keyframe_ = true;
            if (errors_ <= 10) LOGW("video", "Feed result %d (frame %llu)", rc, (unsigned long long) fed_);
        }
    }

    // Opus -> PCM here (NDL on webOS 4 takes PCM/AAC/AC3, not Opus), then to the TV's audio.
    void audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts) override {
        if (audio_failed_) return;
        if (background_.load() && !audio_opened_) return;
        if (!audio_opened_) {
            SS4S_AudioInfo info = {};
            info.codec = SS4S_AUDIO_PCM_S16LE;
            info.sampleRate = AudioDecoder::kSampleRate;
            info.numOfChannels = AudioDecoder::kChannels;
            info.samplesPerFrame = 960;
            info.appName = "XCloudNative";
            info.streamName = "Xbox Cloud";
            int rc = SS4S_PlayerAudioOpen(player_, &info);
            LOGI("audio", "Audio open PCM 48k stereo -> %d", rc);
            if (rc != SS4S_AUDIO_OPEN_OK) {
                audio_failed_ = true;
                return;
            }
            audio_opened_ = true;
            audio_start_ = std::chrono::steady_clock::now();
        }
        audio_.decode(data, size, rtp_ts, [this](const int16_t *pcm, int samples) {
            if (background_.load()) return;
            size_t bytes = static_cast<size_t>(samples) * AudioDecoder::kChannels * sizeof(int16_t);
            // Keep NDL's buffer short. The console sends a burst of queued audio when the stream
            // connects, and NDL's "no delay" mode doesn't drain it (measured: a steady ~210 ms
            // backlog). Skip blocks while more than the target is buffered.
            unsigned int buffered = 0;
            if (ndl_audio_buffered(&buffered) == 0) {
                std::lock_guard<std::mutex> lock(level_mutex_);
                level_min_ = std::min(level_min_, buffered);
                level_max_ = std::max(level_max_, buffered);
            }
            if (buffered > audio_target_bytes_) {
                audio_dropped_ += samples;
                return;
            }
            auto rc = SS4S_PlayerAudioFeed(player_, reinterpret_cast<const unsigned char *>(pcm), bytes);
            if (rc != SS4S_AUDIO_FEED_OK && audio_feed_errors_++ < 10) LOGW("audio", "Feed result %d", rc);
            audio_fed_ += samples;
        });
    }

    // After the stream has stopped (no more callbacks): close the decoders and reset for a reconnect.
    void close() {
        if (opened_) SS4S_PlayerVideoClose(player_);
        if (audio_opened_) SS4S_PlayerAudioClose(player_);
        opened_ = audio_opened_ = audio_failed_ = false;
        failed_ = need_keyframe_ = false;
        background_ = false;
        await_keyframe_ = false;
        fed_ = errors_ = 0;
        audio_.reset();
        audio_feed_errors_ = audio_fed_ = audio_dropped_ = 0;
        take_buffer_range();
    }
    const AudioDecoder &audio() const { return audio_; }
    uint64_t audio_feed_errors() const { return audio_feed_errors_; }
    uint64_t audio_dropped() const { return audio_dropped_; }
    // Min/max NDL buffer level (bytes) seen before each feed since the last call; resets.
    std::pair<unsigned, unsigned> take_buffer_range() {
        std::lock_guard<std::mutex> lock(level_mutex_);
        auto r = std::make_pair(level_min_, level_max_);
        level_min_ = ~0u;
        level_max_ = 0;
        return r;
    }
    // PCM samples fed per second of wall time since audio opened (48000 = real time).
    double audio_feed_rate() const {
        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - audio_start_).count();
        return dt > 0 ? audio_fed_ / dt : 0;
    }

    bool take_keyframe_request() { return need_keyframe_.exchange(false); }
    bool failed() const { return failed_; }
    uint64_t fed() const { return fed_; }
    uint64_t errors() const { return errors_; }

private:
    SS4S_Player *player_;
    std::atomic<int> video_width_{1280}, video_height_{720}, video_fps_{30};
    bool opened_ = false;
    std::atomic<bool> failed_{false}, need_keyframe_{false};
    std::atomic<bool> background_{false}, await_keyframe_{false};
    std::atomic<uint64_t> fed_{0}, errors_{0};
    AudioDecoder audio_;
    bool audio_opened_ = false, audio_failed_ = false;
    std::atomic<uint64_t> audio_feed_errors_{0}, audio_fed_{0}, audio_dropped_{0};
    unsigned audio_target_bytes_ = 0;
    std::mutex level_mutex_;
    unsigned level_min_ = ~0u, level_max_ = 0;
    std::chrono::steady_clock::time_point audio_start_{};
};

}  // namespace

namespace {

// webOS release from /var/run/nyx/os_info.json ("webos_release": "4.10.2"); empty if unknown.
std::string webos_release() {
    FILE *f = fopen("/var/run/nyx/os_info.json", "r");
    if (!f) return "";
    std::string text;
    char buf[2048];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    fclose(f);
    json j = json::parse(text, nullptr, false);
    std::string rel = j.is_object() ? j.value("webos_release", "") : "";
    LOGI("main", "webOS release %s (%s)", rel.c_str(), j.is_object() ? j.value("webos_name", "").c_str() : "?");
    return rel;
}

std::vector<int> version_parts(const std::string &v) {
    std::vector<int> out;
    size_t i = 0;
    while (i < v.size()) {
        out.push_back(atoi(v.c_str() + i));
        size_t dot = v.find('.', i);
        if (dot == std::string::npos) break;
        i = dot + 1;
    }
    return out;
}

// Does `version` satisfy a constraint list such as ">=3.5.0,<5" or "=4" (ss4s_modules.ini)?
// "=" compares only the parts given ("=4" is any 4.x); the others pad the shorter side with zeros.
bool version_matches(const std::vector<int> &version, const std::string &constraints) {
    size_t start = 0;
    while (start <= constraints.size()) {
        size_t end = constraints.find(',', start);
        std::string c = constraints.substr(start, end == std::string::npos ? std::string::npos : end - start);
        start = end == std::string::npos ? constraints.size() + 1 : end + 1;
        c.erase(std::remove(c.begin(), c.end(), ' '), c.end());
        if (c.empty()) continue;
        std::string op;
        while (!c.empty() && strchr("<>=", c[0])) op += c[0], c.erase(0, 1);
        std::vector<int> want = version_parts(c);
        int cmp = 0;
        size_t len = op == "=" ? want.size() : std::max(want.size(), version.size());
        for (size_t i = 0; i < len && cmp == 0; i++) {
            int a = i < version.size() ? version[i] : 0, b = i < want.size() ? want[i] : 0;
            cmp = (a > b) - (a < b);
        }
        bool ok = op == ">=" ? cmp >= 0 : op == "<=" ? cmp <= 0 : op == ">" ? cmp > 0 : op == "<" ? cmp < 0 : cmp == 0;
        if (!ok) return false;
    }
    return true;
}

struct OutputModule {
    std::string id, group, os_version;
    std::vector<std::string> conflicts;
    bool audio = false, video = false;
    int weight = 0;
};

// The module list we ship next to the modules (lib/ss4s_modules.ini), as generated by SS4S.
std::vector<OutputModule> read_module_list() {
    std::vector<OutputModule> out;
    char exe[4096];
    ssize_t len = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (len <= 0) return out;
    exe[len] = 0;
    std::string dir = exe;
    dir = dir.substr(0, dir.rfind('/'));  // .../bin
    std::ifstream f(dir + "/../lib/ss4s_modules.ini");
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[') {
            out.push_back({});
            out.back().id = line.substr(1, line.find(']') - 1);
            continue;
        }
        size_t eq = line.find('=');
        if (out.empty() || eq == std::string::npos) continue;
        auto trim = [](std::string v) {
            v.erase(0, v.find_first_not_of(" \t"));
            v.erase(v.find_last_not_of(" \t\r") + 1);
            return v;
        };
        std::string key = trim(line.substr(0, eq)), val = trim(line.substr(eq + 1));
        OutputModule &m = out.back();
        if (key == "audio") m.audio = val == "true";
        else if (key == "video") m.video = val == "true";
        else if (key == "weight") m.weight = atoi(val.c_str());
        else if (key == "group") m.group = val;
        else if (key == "os_version") m.os_version = val;
        else if (key == "conflicts") {
            std::stringstream ss(val);
            for (std::string c; std::getline(ss, c, ',');) m.conflicts.push_back(trim(c));
        }
    }
    return out;
}

// SS4S output modules for this TV, as Moonlight picks them: among modules whose os_version fits
// this webOS release, the heaviest video module that loads, then for audio the same module if it
// does audio, else the heaviest audio module that loads and doesn't conflict with it.
// $XS_SS4S_MODULE overrides both.
std::pair<std::string, std::string> pick_output_modules() {
    if (const char *m = getenv("XS_SS4S_MODULE")) return {m, m};
    std::vector<int> version = version_parts(webos_release());
    std::vector<OutputModule> mods = read_module_list();
    std::stable_sort(mods.begin(), mods.end(), [](auto &a, auto &b) { return a.weight > b.weight; });
    auto fits = [&](const OutputModule &m) {
        return m.id != "dummy" && (version.empty() || m.os_version.empty() || version_matches(version, m.os_version));
    };
    auto conflicts = [](const OutputModule &a, const OutputModule &b) {
        auto hits = [](const OutputModule &x, const OutputModule &y) {
            for (const auto &c : x.conflicts)
                if (c == y.id || (!y.group.empty() && c == y.group)) return true;
            return false;
        };
        return hits(a, b) || hits(b, a);
    };
    const OutputModule *video = nullptr;
    for (const auto &m : mods) {
        if (!m.video || !fits(m)) continue;
        bool ok = SS4S_ModuleCheck(m.id.c_str(), SS4S_MODULE_CHECK_VIDEO) & SS4S_MODULE_CHECK_VIDEO;
        LOGI("main", "Video module %s: %s", m.id.c_str(), ok ? "ok" : "unavailable");
        if (ok) {
            video = &m;
            break;
        }
    }
    if (!video) {
        LOGW("main", "No video module passed its check; trying ndl-webos4");
        return {"ndl-webos4", "ndl-webos4"};
    }
    if (video->audio && (SS4S_ModuleCheck(video->id.c_str(), SS4S_MODULE_CHECK_AUDIO) & SS4S_MODULE_CHECK_AUDIO))
        return {video->id, video->id};
    for (const auto &m : mods) {
        if (!m.audio || !fits(m) || &m == video || conflicts(m, *video)) continue;
        bool ok = SS4S_ModuleCheck(m.id.c_str(), SS4S_MODULE_CHECK_AUDIO) & SS4S_MODULE_CHECK_AUDIO;
        LOGI("main", "Audio module %s: %s", m.id.c_str(), ok ? "ok" : "unavailable");
        if (ok) return {video->id, m.id};
    }
    LOGW("main", "No audio module passed its check; using %s for audio too", video->id.c_str());
    return {video->id, video->id};
}

// Local offset from UTC, from the TV's zone (/etc/localtime).
int tz_offset_minutes() {
    time_t now = time(nullptr);
    tm t{};
    localtime_r(&now, &t);
    return static_cast<int>(t.tm_gmtoff / 60);
}

// The TV's UI language as a BCP-47 tag, read from the system settings file; en-US if unknown.
std::string system_locale() {
    for (const char *path : {"/var/luna/preferences/localeInfo", "/var/run/localeInfo"}) {
        std::ifstream f(path);
        if (!f) continue;
        try {
            json j = json::parse(f);
            const json *li = j.contains("localeInfo") ? &j["localeInfo"] : &j;
            std::string ui = li->at("locales").value("UI", "");
            if (!ui.empty()) return ui;
        } catch (...) {}
    }
    if (const char *lang = getenv("LANG")) {
        std::string l = lang;
        l = l.substr(0, l.find('.'));
        std::replace(l.begin(), l.end(), '_', '-');
        if (l.size() >= 2 && l != "C" && l != "POSIX") return l;
    }
    return "en-US";
}

// Short readable form of the console's disconnect message content (JSON fields flattened).
std::string disconnect_detail(const std::string &raw) {
    if (raw.empty() || raw == "\"\"" || raw == "{}") return "";
    json j = json::parse(raw, nullptr, false);
    if (j.is_object() && j.contains("reason") && j["reason"].is_string()) {
        // Reasons seen so far; anything else is shown as the console sent it.
        static const std::pair<const char *, const char *> known[] = {
            {"KickByNewSession", "another device started streaming from this Xbox."},
            {"KickForNoClientConnection", "the Xbox stopped hearing from this TV."},
            {"KickForStopCommand", "the stream was stopped."},
            {"KickForBeingIdle", "no controller input for a while."},
            {"KickForServerShutdown", "the Xbox was turned off."},
        };
        std::string code = j["reason"];
        for (const auto &[k, text] : known)
            if (code == k) return std::string(text) + " (" + code + ")";
    }
    std::string out;
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (!out.empty()) out += ", ";
            out += it.key() + " " + (it->is_string() ? it->get<std::string>() : it->dump());
        }
    } else {
        out = raw;
    }
    if (out.size() > 160) out = out.substr(0, 157) + "...";
    return out;
}

void log_stats(Stream &stream, Ss4sSink &sink) {
    const auto &s = stream.stats();
    LOGD("stats", "received %llu frames (%llu key), decoded-fed %llu, feed errors %llu, audio %llu",
         (unsigned long long) s.video_frames, (unsigned long long) s.keyframes, (unsigned long long) sink.fed(),
         (unsigned long long) sink.errors(), (unsigned long long) s.audio_packets);
    LOGD("stats", "audio: %llu samples decoded, %llu concealed, %llu decode errors, %llu feed errors",
         (unsigned long long) sink.audio().decoded(), (unsigned long long) sink.audio().concealed(),
         (unsigned long long) sink.audio().errors(), (unsigned long long) sink.audio_feed_errors());
    unsigned int ndl_remain = 0;
    int ndl_rc = ndl_audio_buffered(&ndl_remain);
    auto range = sink.take_buffer_range();
    LOGD("stats", "audio buffer now %.0f ms (rc=%d), range %.0f-%.0f ms over last 5 s; "
                  "feed rate %.1f samples/s; dropped %.0f ms in total",
         ndl_remain / 192.0, ndl_rc, range.first == ~0u ? 0 : range.first / 192.0, range.second / 192.0,
         sink.audio_feed_rate(), sink.audio_dropped() / 48.0);
    if (auto r = stream.recovery_stats())
        LOGD("stats", "rtp: %llu packets, %llu missing, %llu recovered (%llu rtx), %llu lost, %llu nacks, "
                      "%llu keyframe requests",
             (unsigned long long) r->packets, (unsigned long long) r->missing, (unsigned long long) r->recovered,
             (unsigned long long) r->rtx, (unsigned long long) r->lost, (unsigned long long) r->nacks,
             (unsigned long long) r->plis);
}

enum class Key { None, Ok, Back, Exit, Up, Down, Left, Right, PageUp, PageDown, Other };

Key classify(const SDL_KeyboardEvent &k) {
    switch (k.keysym.scancode) {
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_SELECT:
            return Key::Ok;
        case SDL_SCANCODE_WEBOS_BACK:  // the remote's Back (SDL-webOS custom scancode)
        case SDL_SCANCODE_AC_BACK:
        case SDL_SCANCODE_ESCAPE:
            return Key::Back;
        case SDL_SCANCODE_WEBOS_EXIT:
            return Key::Exit;
        case SDL_SCANCODE_UP:
            return Key::Up;
        case SDL_SCANCODE_DOWN:
            return Key::Down;
        case SDL_SCANCODE_LEFT:
            return Key::Left;
        case SDL_SCANCODE_RIGHT:
            return Key::Right;
        case SDL_SCANCODE_WEBOS_CH_UP:
            return Key::PageUp;
        case SDL_SCANCODE_WEBOS_CH_DOWN:
            return Key::PageDown;
        default:
            return Key::Other;
    }
}

// Remote button -> gamepad button while streaming (0 = not a gamepad button).
uint16_t pad_button(SDL_Scancode sc) {
    switch (static_cast<int>(sc)) {
        case SDL_SCANCODE_UP: return pad::kUp;
        case SDL_SCANCODE_DOWN: return pad::kDown;
        case SDL_SCANCODE_LEFT: return pad::kLeft;
        case SDL_SCANCODE_RIGHT: return pad::kRight;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_WEBOS_GREEN: return pad::kA;
        case SDL_SCANCODE_WEBOS_BACK:
        case SDL_SCANCODE_ESCAPE:
        case SDL_SCANCODE_WEBOS_RED: return pad::kB;
        case SDL_SCANCODE_WEBOS_BLUE: return pad::kX;
        case SDL_SCANCODE_WEBOS_YELLOW: return pad::kY;
        case SDL_SCANCODE_0:  // the Guide button never reaches apps on webOS 4
        case SDL_SCANCODE_WEBOS_GUIDE: return pad::kNexus;
        case SDL_SCANCODE_WEBOS_CH_UP: return pad::kMenu;
        case SDL_SCANCODE_WEBOS_CH_DOWN: return pad::kView;
        default: return 0;
    }
}

// User settings, saved as conf/settings.json.
struct Settings {
    static constexpr unsigned kBitrates[] = {0, 20000, 15000, 10000, 8000, 5000};  // kbit/s; 0 = Auto
    static constexpr int kAudio[] = {20, 40, 60, 80, 100};                         // ms
    static constexpr const char *kResolutions[] = {"720p", "1080p"};
    static constexpr const char *kFps[] = {"Auto", "60 fps", "30 fps"};
    static constexpr const char *kLocales[] = {"System", "en-US", "nl-NL", "de-DE", "fr-FR", "es-ES", "it-IT"};
    static constexpr const char *kLocaleCodes[] = {"system", "en-US", "nl-NL", "de-DE", "fr-FR", "es-ES", "it-IT"};
    static constexpr const char *kLayouts[] = {"Xbox standard", "Swap A/B", "Swap X/Y", "Swap A/B + X/Y"};
    static constexpr const char *kDeadzones[] = {"Off", "4%", "8%", "15%"};
    static constexpr int kDeadzonePct[] = {0, 4, 8, 15};
    int bitrate = 0;     // index into kBitrates
    int audio = 1;       // index into kAudio
    int resolution = 0;  // 0 = 720p, 1 = 1080p
    int fps_mode = 0;    // 0 Auto, 1 60 fps, 2 30 fps
    int locale = 0;      // index into kLocales
    int hud = 0;         // 0 off, 1 on (in-stream performance overlay)
    int layout = 0;      // index into kLayouts
    int deadzone = 1;    // index into kDeadzones
    int logs = 0;        // on-stream session log overlay

    void defaults() { *this = Settings{}; }

    void load(const std::string &path) {
        FILE *f = fopen(path.c_str(), "r");
        if (!f) return;
        std::string text;
        char buf[1024];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        fclose(f);
        json j = json::parse(text, nullptr, false);
        if (!j.is_object()) return;
        unsigned kbps = j.value("max_kbps", 0u);
        int ms = j.value("audio_buffer_ms", 40);
        std::string res = j.value("resolution", "720p");
        for (int i = 0; i < 6; i++)
            if (kBitrates[i] == kbps) bitrate = i;
        for (int i = 0; i < 5; i++)
            if (kAudio[i] == ms) audio = i;
        resolution = res == "1080p" ? 1 : 0;
        std::string fps = j.value("fps", "auto");
        fps_mode = fps == "60" ? 1 : fps == "30" ? 2 : 0;
        std::string loc = j.value("locale", "system");
        locale = 0;
        for (int i = 0; i < 7; i++)
            if (loc == kLocaleCodes[i]) locale = i;
        hud = j.value("hud", false) ? 1 : 0;
        layout = std::clamp(j.value("controller_layout", 0), 0, 3);
        deadzone = std::clamp(j.value("controller_deadzone", 1), 0, 3);
        logs = j.value("logs", false) ? 1 : 0;
    }
    void save(const std::string &path) const {
        std::string text = json{{"max_kbps", kBitrates[bitrate]},
                                {"audio_buffer_ms", kAudio[audio]},
                                {"resolution", kResolutions[resolution]},
                                {"fps", fps_mode == 1 ? "60" : fps_mode == 2 ? "30" : "auto"},
                                {"locale", kLocaleCodes[locale]},
                                {"hud", hud != 0},
                                {"controller_layout", layout},
                                {"controller_deadzone", deadzone},
                                {"logs", logs != 0}}
                               .dump(2);
        if (FILE *f = fopen(path.c_str(), "w")) {
            fwrite(text.data(), 1, text.size(), f);
            fclose(f);
        }
    }
    int effective_fps(bool modern) const {
        if (!modern) return 30;
        return fps_mode == 2 ? 30 : 60;
    }
    std::string fps_label(bool modern) const {
        if (!modern) return "30 fps (TV limit)";
        if (fps_mode == 1) return "60 fps";
        if (fps_mode == 2) return "30 fps";
        return "Auto (60 fps)";
    }
    std::vector<screens::SettingRow> rows(bool modern) const {
        std::string b = kBitrates[bitrate] ? std::to_string(kBitrates[bitrate] / 1000) + " Mbit/s" : "Auto";
        std::vector<screens::SettingRow> out = {
            {"Video quality", kResolutions[resolution],
             "720p is lighter on Wi-Fi and GPU; 1080p requests the higher-quality tier."},
            {"Frame rate", fps_label(modern),
             modern ? "Auto targets 60 fps on this TV." : "This legacy TV's NDL decoder is capped at 30 fps."},
            {"Maximum bitrate", b,
             "Lower it if the picture stutters or breaks up on Wi-Fi. Auto is about 13 Mbit/s."},
            {"Audio buffer", std::to_string(kAudio[audio]) + " ms",
             "Raise it if you hear crackles; lower means less audio delay."},
            {"Stream language", kLocales[locale], "Language hint sent to the game stream."},
            {"Performance HUD", hud ? "On" : "Off",
             "Shows live fps, bitrate, decoder errors and packet loss while streaming."},
            {"Controllers", "Manage",
             modern ? "View connected controllers; pair new ones in the TV's Bluetooth settings."
                    : "Scan and pair Bluetooth controllers directly from this app.",
             true},
            {"Controller layout", kLayouts[layout],
             "Remap A/B or X/Y for streaming; PS4/PS5 controllers show PlayStation prompts automatically."},
            {"Controller deadzone", kDeadzones[deadzone], "Ignore small stick movement near the center."}};
        out.push_back({"Restore defaults", "Reset", "Reset all settings to their recommended values.", true});
        out.push_back({"Sign out", "Sign out", "Remove your Microsoft account from this TV.", true});
        return out;
    }
};

// webOS 8.3+: cloudgame_active tells the system a cloud game owns controller input (no doubled keys).
bool g_cloudgame_capable = false;
// webOS 5+ / modern TVs support 60 fps decoding; webOS 4 NDL API1 is capped at 30 fps.
bool g_modern_tv = false;
void set_cloudgame_active(bool on) {
#ifdef SDL_HINT_WEBOS_CLOUDGAME_ACTIVE
    SDL_SetHint(SDL_HINT_WEBOS_CLOUDGAME_ACTIVE, on ? "1" : "0");
#else
    (void)on;
#endif
}

const char *kRetryHint = "OK  Try again          BACK  Back";

std::string art_cache_path(const std::string &settings_path) {
    std::string p = settings_path;
    size_t pos = p.rfind("/conf/");
    if (pos != std::string::npos) return p.substr(0, pos) + "/cache/titles.json";
    return settings_path + ".titles.json";
}

std::string command_capture(const std::string &cmd) {
    FILE *p = popen(cmd.c_str(), "r");
    if (!p) return "";
    std::string out;
    char buf[4096];
    while (fgets(buf, sizeof buf, p)) out += buf;
    pclose(p);
    return out;
}

std::string luna_send(const std::string &uri, const std::string &json_body, int timeout_ms = 5000) {
    std::string cmd = "/usr/bin/luna-send -n 1 -f -w " + std::to_string(timeout_ms) + " " + uri + " '" + json_body +
                      "' 2>/dev/null";
    return command_capture(cmd);
}

json parse_first_json(const std::string &text) {
    size_t a = text.find('{'), b = text.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b <= a) return nullptr;
    return json::parse(text.substr(a, b - a + 1), nullptr, false);
}

bool contains_true(const std::string &text) {
    return text.find("\"returnValue\": true") != std::string::npos || text.find("\"returnValue\":true") != std::string::npos;
}

std::string lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool bt_looks_like_gamepad(const std::string &name, int class_of_device) {
    if ((class_of_device & 0x1f00) == 0x0500) return true;  // Peripheral / joystick / gamepad
    std::string n = lower_ascii(name);
    static const char *const keys[] = {"xbox",   "dualsense", "dualshock", "controller", "gamepad",
                                       "8bitdo", "stadia",    "switch pro", "joy-con",   "pro controller"};
    for (const char *k : keys)
        if (n.find(k) != std::string::npos) return true;
    return false;
}

// Parses com.webos.service.bluetooth2/device/getStatus. `want_paired` selects paired or unpaired
// gamepads; `evdev_names` lets a paired controller count as connected even when the BT daemon's
// HID status lags behind the kernel input node.
std::vector<screens::PairDevice> parse_bt_devices(const std::string &raw, bool want_paired,
                                                  const std::vector<std::string> &evdev_names) {
    std::vector<screens::PairDevice> out;
    json j = parse_first_json(raw);
    if (!j.is_object() || !j.contains("devices") || !j["devices"].is_array()) return out;
    std::vector<std::string> ev_lower;
    for (const auto &n : evdev_names) ev_lower.push_back(lower_ascii(n));
    for (const auto &d : j["devices"]) {
        if (!d.is_object()) continue;
        bool paired = d.value("paired", false);
        if (paired != want_paired) continue;
        std::string name = d.value("name", ""), addr = d.value("address", "");
        if (name.empty() || addr.empty()) continue;
        int cls = d.value("classOfDevice", 0);
        if (!bt_looks_like_gamepad(name, cls)) continue;
        bool connected = d.value("connected", false);
        if (!connected && d.contains("connectedProfiles") && d["connectedProfiles"].is_array() &&
            !d["connectedProfiles"].empty())
            connected = true;
        if (!connected && paired) {
            std::string nl = lower_ascii(name);
            for (const auto &e : ev_lower) {
                if (!e.empty() && (e.find(nl) != std::string::npos || nl.find(e) != std::string::npos)) {
                    connected = true;
                    break;
                }
            }
        }
        screens::PairDevice dev;
        dev.name = name;
        dev.address = addr;
        dev.paired = paired;
        dev.connected = connected;
        out.push_back(std::move(dev));
    }
    return out;
}

bool parse_luna_ok(const std::string &raw, std::string *error = nullptr) {
    json j = parse_first_json(raw);
    if (j.is_object() && j.value("returnValue", false)) return true;
    if (error) {
        if (j.is_object()) *error = j.value("errorText", "The TV's Bluetooth service rejected the request.");
        else *error = "The TV's Bluetooth service did not answer.";
    }
    return false;
}

// Screens, and a worker thread for the slow parts (sign-in, profile, starting a session).
// The main thread owns SDL: it draws the current screen and handles the remote.
class App {
public:
    App(Auth &auth, Ss4sSink &sink, ui::Ui &ui, std::string settings_path)
        : auth_(auth), sink_(sink), ui_(ui), settings_path_(settings_path),
          art_(art_cache_path(settings_path)) {
        settings_.load(settings_path_);
        sync_controller_settings();
        apply_language();
        art_.start();
    }
    ~App() {
        shutdown();
        if (avatar_) SDL_DestroyTexture(avatar_);
        for (auto &[k, t] : art_tex_) SDL_DestroyTexture(t);
        art_.stop();
    }

    enum class Screen { SignIn, Busy, Home, Settings, Search, Pair, Streaming, Error };

    // Sign in if needed, then load the profile and consoles and show the start screen.
    void load_home() {
        run([this] { job_home(); }, auth_.has_refresh_token() ? "Loading your profile" : "");
        on_error_ok_ = [this] { load_home(); };
        on_error_back_ = [this] { quit_ = true; };
    }

    // One pass of the main loop: input, stream housekeeping, drawing. False when the app should exit.
    bool tick(double t) {
        if (g_cloudgame_capable) {
            bool streaming = current() == Screen::Streaming;
            if (streaming != cloudgame_on_) {
                set_cloudgame_active(streaming);
                cloudgame_on_ = streaming;
            }
        }
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) return false;
            if (e.type != SDL_KEYDOWN && e.type != SDL_KEYUP) continue;
            if (current() == Screen::Streaming && !menu_open_) {
                stream_key(e.key, e.type == SDL_KEYDOWN);
                continue;
            }
            if (e.type != SDL_KEYDOWN) continue;
            last_input_pad_ = false;
            last_input_ps_ = false;
            LOGI("input", "Key scancode %d", e.key.keysym.scancode);
            on_key(classify(e.key));
        }
        if (quit_) return false;
        drain_pad_ui();
        if (current() == Screen::Streaming) {
            flush_releases();
            watch_stream();
            maybe_controller_menu();
        }
        if (current() == Screen::Home) maybe_refresh();
        if (current() != Screen::Streaming) update_art();
        draw(current(), t);
        return true;
    }

    bool streaming() {
        std::lock_guard<std::mutex> lock(m_);
        return screen_ == Screen::Streaming;
    }

    // Starts the raw-evdev multi-gamepad adapter (up to 4 pads for local co-op; webOS event-only pads).
    void start_gamepads() {
        evdev_.start([this](int index, const PadState &raw, bool present, const std::string &name) {
            if (index < 0 || index >= 4) return;
            std::vector<Key> ui_keys;
            {
                std::lock_guard<std::mutex> lock(m_);
                bool was_present = (pads_mask_ & (1u << index)) != 0;
                bool changed = was_present != present;
                PadState p = raw;
                if (present) {
                    p = apply_controller_layout(p, layout_atomic_.load());
                    p = apply_deadzone(p, deadzone_atomic_.load());
                    pads_[index] = p;
                    pads_mask_ |= static_cast<uint8_t>(1u << index);
                    pad_names_[index] = name;
                    if (p.buttons || p.lx || p.ly || p.rx || p.ry || p.lt || p.rt) {
                        last_input_pad_ = true;
                        last_input_ps_ = is_playstation_gamepad(name);
                    }
                } else {
                    pads_[index] = PadState{};
                    pads_mask_ &= static_cast<uint8_t>(~(1u << index));
                    pad_names_[index].clear();
                }
                int count = 0;
                std::string first;
                for (int i = 0; i < 4; i++)
                    if (pads_mask_ & (1u << i)) {
                        count++;
                        if (first.empty()) first = pad_names_[i];
                    }
                pad_present_ = count > 0;
                pad_name_ = count == 1 ? first : (count > 1 ? std::to_string(count) + " controllers" : "");
                if (stream_) {
                    PadState arr[4];
                    for (int i = 0; i < 4; i++) arr[i] = pads_[i];
                    uint8_t mask = (screen_ == Screen::Streaming && !menu_open_ && present) ? pads_mask_ : 0;
                    stream_->set_gamepads(arr, mask);
                }
                if (changed) LOGI("input", "Gamepad %d %s (%s)", index, present ? "connected" : "disconnected",
                                  name.c_str());
                uint16_t ui_buttons =
                    (p.buttons & ~(pad::kUp | pad::kDown | pad::kLeft | pad::kRight)) | ui_direction_bits(p);
                uint16_t pressed = present ? (ui_buttons & ~prev_pad_buttons_[index]) : 0;
                prev_pad_buttons_[index] = present ? ui_buttons : 0;
                if (present && pressed && !(screen_ == Screen::Streaming && !menu_open_)) {
                    if (pressed & pad::kUp) ui_keys.push_back(Key::Up);
                    if (pressed & pad::kDown) ui_keys.push_back(Key::Down);
                    if (pressed & pad::kLeft) ui_keys.push_back(Key::Left);
                    if (pressed & pad::kRight) ui_keys.push_back(Key::Right);
                    if (pressed & pad::kA) ui_keys.push_back(Key::Ok);
                    if (pressed & pad::kB) ui_keys.push_back(Key::Back);
                    if (pressed & pad::kLB) ui_keys.push_back(Key::PageUp);
                    if (pressed & pad::kRB) ui_keys.push_back(Key::PageDown);
                }
            }
            if (ui_keys.empty()) return;
            std::lock_guard<std::mutex> lock(m_);
            for (Key k : ui_keys) pad_keys_.push_back(k);
        });
    }

    void drain_pad_ui() {
        std::deque<Key> keys;
        {
            std::lock_guard<std::mutex> lock(m_);
            keys.swap(pad_keys_);
        }
        for (Key k : keys) {
            if (current() == Screen::Streaming && !menu_open_) continue;
            on_key(k);
        }
    }

    void shutdown() {
        evdev_.stop();
        {
            std::lock_guard<std::mutex> lock(m_);
            cancel_ = true;
            if (stream_) stream_->cancel();
        }
        finish_worker();
        stop_stream();
    }

private:
    Screen current() {
        std::lock_guard<std::mutex> lock(m_);
        return screen_;
    }

    void set_screen(Screen s) {
        std::lock_guard<std::mutex> lock(m_);
        screen_ = s;
    }

    // Starts `job` on the worker thread (after the previous one), showing a busy screen titled
    // `busy_title` unless it is empty.
    void run(std::function<void()> job, const std::string &busy_title, bool stop_session = true,
             bool show_log = false) {
        finish_worker();
        if (stop_session) stop_stream();  // a failed attempt may have left a session open
        {
            std::lock_guard<std::mutex> lock(m_);
            cancel_ = false;
            busy_show_log_ = show_log;
            if (!busy_title.empty()) {
                busy_title_ = busy_title;
                busy_detail_.clear();
                screen_ = Screen::Busy;
            }
        }
        job_finished_ = false;
        worker_ = std::thread([this, job = std::move(job)] {
            try {
                job();
            } catch (const Auth::Cancelled &) {
                LOGI("main", "Sign-in cancelled");
            } catch (const Stream::Cancelled &) {
                LOGI("main", "Connection cancelled");
            } catch (const Auth::SignInRejected &e) {
                LOGW("main", "%s", e.what());
                rejected_ = true;  // main thread restarts at sign-in
            } catch (const std::exception &e) {
                LOGE("main", "%s", e.what());
                std::string title;
                {
                    std::lock_guard<std::mutex> lock(m_);
                    title = failure_title_;
                }
                show_error(title, e.what());
            }
            job_finished_ = true;
        });
    }

    void on_key(Key k) {
        switch (current()) {
            case Screen::SignIn:
                if (k == Key::Back || k == Key::Exit) quit_ = true;
                break;
            case Screen::Busy:
                if (k == Key::Back || k == Key::Exit) {
                    std::lock_guard<std::mutex> lock(m_);
                    cancel_ = true;
                    if (stream_) stream_->cancel();
                    busy_title_ = "Cancelling...";
                    busy_detail_.clear();
                    after_cancel_ = true;
                }
                break;
            case Screen::Home:
                home_key(k);
                break;
            case Screen::Settings:
                settings_key(k);
                break;
            case Screen::Search:
                search_key(k);
                break;
            case Screen::Pair:
                pair_key(k);
                break;
            case Screen::Streaming:  // only reached with the in-stream menu open
                if (k == Key::Up) menu_focus_ = std::max(0, menu_focus_ - 1);
                else if (k == Key::Down) menu_focus_ = std::min(5, menu_focus_ + 1);
                else if (k == Key::Back || k == Key::Exit) menu_open_ = false;
                else if (k == Key::Ok) {
                    if (menu_focus_ == 0) {
                        menu_open_ = false;
                    } else if (menu_focus_ == 1) {
                        suspend_session_to_home();
                    } else if (menu_focus_ == 2) {
                        settings_.hud ^= 1;
                        settings_.save(settings_path_);
                        hud_lines_.clear();
                        drawn_hud_lines_.clear();
                        last_hud_ = {};
                    } else if (menu_focus_ == 3) {
                        settings_.logs ^= 1;
                        settings_.save(settings_path_);
                        drawn_log_lines_.clear();
                        drew_log_ = false;
                    } else if (menu_focus_ == 4) {
                        menu_open_ = false;
                        stop_stream();
                        set_screen(Screen::Home);
                        last_refresh_ = {};
                    } else if (menu_focus_ == 5) {
                        menu_open_ = false;
                        quit_ = true;
                    }
                }
                break;
            case Screen::Error:
                if (k == Key::Ok && on_error_ok_) on_error_ok_();
                else if ((k == Key::Back || k == Key::Exit) && on_error_back_) on_error_back_();
                break;
        }
    }

    // While streaming: Exit opens the menu, other remote buttons drive the virtual gamepad.
    void stream_key(const SDL_KeyboardEvent &k, bool down) {
        if (down && k.keysym.scancode == SDL_SCANCODE_WEBOS_EXIT) {
            LOGI("input", "Exit: stream menu");
            release_pad();
            menu_open_ = true;
            menu_focus_ = 0;
            return;
        }
        uint16_t bit = pad_button(k.keysym.scancode);
        if (!bit) {
            if (down && !k.repeat) LOGI("input", "Unmapped key scancode %d", k.keysym.scancode);
            return;
        }
        if (down && k.repeat) return;  // still held
        auto now = std::chrono::steady_clock::now();
        if (down) {
            pending_release_ &= ~bit;
            pressed_at_[__builtin_ctz(bit)] = now;
            set_pad(pad_buttons_ | bit);
        } else if (now - pressed_at_[__builtin_ctz(bit)] < kMinHold) {
            pending_release_ |= bit;  // released too quickly for the console to notice: hold a bit longer
        } else {
            set_pad(pad_buttons_ & ~bit);
        }
    }

    // Releases buttons whose minimum hold time has passed (called every tick while streaming).
    void flush_releases() {
        if (!pending_release_) return;
        auto now = std::chrono::steady_clock::now();
        uint16_t buttons = pad_buttons_;
        for (int b = 0; b < 16; b++)
            if ((pending_release_ & (1u << b)) && now - pressed_at_[b] >= kMinHold) {
                buttons &= ~(1u << b);
                pending_release_ &= ~(1u << b);
            }
        set_pad(buttons);
    }

    void set_pad(uint16_t buttons) {
        if (buttons == pad_buttons_) return;
        pad_buttons_ = buttons;
        LOGD("input", "gamepad buttons 0x%04x", buttons);
        if (stream_) stream_->send_gamepad(buttons);
    }

    void release_pad() {
        pending_release_ = 0;
        set_pad(0);
    }

    // Home: reload the cloud title list and consoles quietly every 60 s.
    void maybe_refresh() {
        auto now = std::chrono::steady_clock::now();
        if (!job_finished_ || now - last_refresh_ < std::chrono::seconds(60)) return;
        last_refresh_ = now;
        finish_worker();
        job_finished_ = false;
        worker_ = std::thread([this] {
            try {
                std::vector<Console> consoles;
                std::thread con([this, &consoles] {
                    try {
                        Stream lister(auth_, sink_);
                        consoles = lister.list_consoles();
                    } catch (const std::exception &e) {
                        LOGW("main", "Console list refresh failed: %s", e.what());
                    }
                });
                std::vector<CloudTitle> titles;
                try {
                    titles = list_cloud_titles(auth_);
                    auto recent = list_recent_title_ids(auth_);
                    mark_recent_titles(titles, recent);
                } catch (...) {
                    con.join();
                    throw;
                }
                con.join();
                std::lock_guard<std::mutex> lock(m_);
                if (screen_ == Screen::Home) {
                    set_titles(titles);
                    set_consoles(consoles);
                }
            } catch (const std::exception &e) {
                LOGW("main", "Cloud catalog refresh failed: %s", e.what());
            }
            job_finished_ = true;
        });
    }

    SDL_Texture *art_texture(const std::string &product_id, bool hero) const {
        if (product_id.empty()) return nullptr;
        auto it = art_tex_.find(product_id + (hero ? "|h" : "|t"));
        return it == art_tex_.end() ? nullptr : it->second;
    }

    screens::TitleTile make_tile(const CloudTitle &t) const {
        screens::TitleTile tile;
        tile.title_id = t.title_id;
        tile.product_id = t.product_id;
        tile.name = t.name.empty() ? t.title_id : t.name;
        tile.badges = {t.game_pass, t.free_to_play, t.has_entitlement, t.early_access, t.cloud_playable};
        tile.art = art_texture(t.product_id, false);
        tile.hero_art = nullptr;
        tile.meta_loaded = t.meta_loaded;
        return tile;
    }

    // With m_ held: rebuild the filtered cloud list, counts and Home tiles.
    void apply_filter_locked() {
        std::string focused_id = (home_.focus >= 1 && home_.focus <= static_cast<int>(titles_.size()))
                                     ? titles_[home_.focus - 1].title_id
                                     : "";
        int counts[5] = {0, 0, 0, 0, 0};
        for (const auto &t : all_titles_) {
            counts[1]++;
            if (t.recent) counts[0]++;
            if (t.game_pass) counts[2]++;
            if (t.free_to_play) counts[3]++;
            if (t.has_entitlement) counts[4]++;
        }
        for (int i = 0; i < 5; i++) home_.filter_counts[i] = counts[i];
        titles_.clear();
        home_.titles.clear();
        auto filter = static_cast<TitleFilter>(std::clamp(home_.filter, 0, 4));
        std::vector<const CloudTitle *> selected;
        selected.reserve(all_titles_.size());
        for (const auto &t : all_titles_)
            if (title_matches_filter(t, filter)) selected.push_back(&t);
        if (filter == TitleFilter::Recent) {
            std::sort(selected.begin(), selected.end(), [](const CloudTitle *a, const CloudTitle *b) {
                return a->recent_rank < b->recent_rank;
            });
        }
        for (const CloudTitle *t : selected) {
            titles_.push_back(*t);
            home_.titles.push_back(make_tile(*t));
        }
        home_.total_titles = static_cast<int>(titles_.size());
        int n = static_cast<int>(titles_.size());
        if (home_.focus >= 1) {
            if (n == 0) {
                home_.focus = home_.tab == 0 ? -3 : (consoles_.empty() ? -2 : 1);
            } else {
                if (home_.focus > n) home_.focus = n;
                for (int i = 0; i < n; i++)
                    if (titles_[i].title_id == focused_id) home_.focus = i + 1;
            }
        }
    }

    // With m_ held. Stores the full catalog and rebuilds the active filter.
    void set_titles(const std::vector<CloudTitle> &titles) {
        all_titles_ = titles;
        apply_filter_locked();
    }

    // With m_ held.
    void set_consoles(const std::vector<Console> &consoles) {
        consoles_ = consoles;
        home_.consoles.clear();
        for (const auto &c : consoles) home_.consoles.push_back({c.name, c.type, c.power_state});
        if (home_.tab == 1 && home_.focus >= 1 && consoles_.empty()) home_.focus = 0;
        if (home_.tab == 1 && home_.focus > static_cast<int>(consoles_.size()) && !consoles_.empty())
            home_.focus = static_cast<int>(consoles_.size());
    }

    void switch_tab_locked(int tab) {
        static const char *names[] = {"Cloud", "Consoles", "Search", "Settings"};
        LOGI("main", "Tab %d (%s)", tab, names[std::clamp(tab, 0, 3)]);
        home_.tab = tab;
        home_.tab_cursor = tab;
        if (home_.focus >= 1) home_.focus = 1;
        if (tab == 0 && home_.titles.empty()) home_.focus = -3;
        if (tab == 1 && home_.consoles.empty()) home_.focus = -2;
    }

    void cycle_filter_locked(int dir) {
        home_.filter = (home_.filter + dir + 5) % 5;
        apply_filter_locked();
        LOGI("main", "Filter %d: %zu titles", home_.filter, titles_.size());
    }

    void open_search() {
        std::unique_lock<std::mutex> lock(m_);
        search_return_tab_ = home_.tab == 2 ? 0 : home_.tab;
        search_ = {};
        search_.result_focus = -1;
        search_.key_focus = 0;
        screen_ = Screen::Search;
    }

    void home_key(Key k) {
        std::unique_lock<std::mutex> lock(m_);
        auto &h = home_;
        int n = static_cast<int>(h.tab == 0 ? h.titles.size() : h.tab == 1 ? h.consoles.size() : 0);
        constexpr int cols = screens::kTitleColumns, per_page = screens::kTitlesPerPage;
        auto row_of = [&](int f) { return (f - 1) / cols; };
        switch (k) {
            case Key::Left:
                if (h.focus == -2) {
                    h.tab_cursor = std::max(0, h.tab_cursor - 1);
                    switch_tab_locked(h.tab_cursor);
                } else if (h.focus == -3) {
                    cycle_filter_locked(-1);
                } else if (h.focus == -4) {
                    h.console_card_focus = std::max(0, h.console_card_focus - 1);
                } else if (h.focus >= 1) {
                    int idx = h.focus - 1;
                    if (idx % cols > 0) h.focus--;
                    else if (h.tab == 0) h.focus = -3;
                }
                break;
            case Key::Right:
                if (h.focus == -2) {
                    h.tab_cursor = std::min(3, h.tab_cursor + 1);
                    switch_tab_locked(h.tab_cursor);
                } else if (h.focus == -3) {
                    cycle_filter_locked(1);
                } else if (h.focus == -4) {
                    int show = std::min(n, 3);
                    h.console_card_focus = std::min(std::max(0, show - 1), h.console_card_focus + 1);
                } else if (h.focus >= 1 && h.focus <= n) {
                    int idx = h.focus - 1;
                    if (idx % cols < cols - 1 && h.focus < n) h.focus++;
                }
                break;
            case Key::Up:
                if (h.focus == -4) {
                    h.focus = h.titles.empty() ? -3 : std::clamp(h.saved_grid_focus, 1, static_cast<int>(h.titles.size()));
                } else if (h.focus == -3) {
                    h.focus = -2;
                } else if (h.focus >= 1) {
                    if (row_of(h.focus) == 0) h.focus = h.tab == 0 ? -3 : -2;
                    else h.focus -= cols;
                }
                break;
            case Key::Down:
                if (h.focus == -2) {
                    if (h.tab_cursor == 2) {
                        lock.unlock();
                        open_search();
                    } else if (h.tab_cursor == 3) {
                        lock.unlock();
                        open_settings();
                    } else if (h.tab_cursor == 0) {
                        h.focus = -3;
                    } else {
                        h.focus = n > 0 ? 1 : -2;
                    }
                } else if (h.focus == -3) {
                    h.focus = n > 0 ? 1 : -2;
                } else if (h.focus >= 1) {
                    if (h.focus + cols <= n) {
                        h.focus += cols;
                    } else if (h.tab == 0 && !h.consoles.empty()) {
                        h.saved_grid_focus = h.focus;
                        h.focus = -4;
                        h.console_card_focus = 0;
                    }
                }
                break;
            case Key::PageDown:
                if (h.tab == 0 && h.focus >= 1 && h.focus + per_page <= n) h.focus += per_page;
                break;
            case Key::PageUp:
                if (h.tab == 0 && h.focus >= 1 && h.focus - per_page >= 1) h.focus -= per_page;
                break;
            case Key::Ok:
                if (h.focus == -2) {
                    if (h.tab_cursor == 2) {
                        lock.unlock();
                        open_search();
                    } else if (h.tab_cursor == 3) {
                        lock.unlock();
                        open_settings();
                    } else {
                        h.tab = h.tab_cursor;
                        h.focus = h.tab == 0 ? (h.titles.empty() ? -3 : 1) : (h.consoles.empty() ? -2 : 1);
                    }
                } else if (h.focus == -3) {
                    cycle_filter_locked(1);
                } else if (h.focus == -4) {
                    if (h.console_card_focus >= 0 && h.console_card_focus < static_cast<int>(consoles_.size())) {
                        Console c = consoles_[h.console_card_focus];
                        lock.unlock();
                        connect_console(c);
                    }
                } else if (h.focus >= 1 && h.focus <= n) {
                    if (h.tab == 0) {
                        CloudTitle t = titles_[h.focus - 1];
                        lock.unlock();
                        connect_cloud(t);
                    } else if (h.tab == 1) {
                        Console c = consoles_[h.focus - 1];
                        lock.unlock();
                        connect_console(c);
                    }
                }
                break;
            case Key::Back:
                if (session_overlay_ && stream_) {
                    lock.unlock();
                    resume_session();
                } else {
                    quit_ = true;
                }
                break;
            case Key::Exit:
                quit_ = true;
                break;
            default:
                break;
        }
    }

    void suspend_session_to_home() {
        std::unique_lock<std::mutex> lock(m_);
        if (!stream_) return;
        sink_.set_background(true);
        release_pad();
        menu_open_ = false;
        session_overlay_ = true;
        home_.tab = 0;
        home_.tab_cursor = 0;
        home_.focus = -2;
        screen_ = Screen::Home;
        lock.unlock();
        LOGI("main", "Session kept running in background; browsing UI");
    }

    void resume_session() {
        bool ok = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (stream_ && stream_->running()) {
                sink_.set_background(false);
                stream_->request_keyframe();
                screen_ = Screen::Streaming;
                menu_open_ = false;
                session_overlay_ = false;
                drew_transparent_ = false;
                drew_hud_ = false;
                drew_stream_hint_ = false;
                stream_started_ = {};
                drawn_hud_lines_.clear();
                hud_lines_.clear();
                last_hud_ = {};
                last_stats_ = std::chrono::steady_clock::now();
                ok = true;
            }
        }
        if (!ok) {
            stop_stream();
            show_error("The stream ended", "The session ended while you were in the menu.");
            set_error_hint("OK  Back");
            on_error_ok_ = [this] { set_screen(Screen::Home); };
            on_error_back_ = [this] { set_screen(Screen::Home); };
        } else {
            LOGI("main", "Resumed background session");
        }
    }

    void connect_cloud(const CloudTitle &t) {
        if (t.title_id.empty()) return;
        set_failure_title("Couldn\xE2\x80\x99t start cloud session");
        run([this, t] { job_connect_cloud(t); }, "Starting " + t.name);
        on_error_ok_ = [this, t] { connect_cloud(t); };
        on_error_back_ = [this] { set_screen(Screen::Home); };
    }

    void connect_console(const Console &c) {
        if (c.server_id.empty()) return;
        set_failure_title("Couldn\xE2\x80\x99t start Remote Play");
        run([this, c] { job_connect_console(c); }, "Connecting to " + c.name, true, true);
        on_error_ok_ = [this, c] { connect_console(c); };
        on_error_back_ = [this] { set_screen(Screen::Home); };
    }

    void sync_controller_settings() {
        layout_atomic_ = settings_.layout;
        deadzone_atomic_ = Settings::kDeadzonePct[std::clamp(settings_.deadzone, 0, 3)];
    }

    void apply_language() {
        if (settings_.locale == 0) i18n::set_language(system_locale());
        else i18n::set_language(Settings::kLocaleCodes[std::clamp(settings_.locale, 0, 6)]);
    }

    void cycle_setting(int dir) {
        switch (settings_focus_) {
            case 0: settings_.resolution = (settings_.resolution + dir + 2) % 2; break;
            case 1: settings_.fps_mode = (settings_.fps_mode + dir + 3) % 3; break;
            case 2: settings_.bitrate = (settings_.bitrate + dir + 6) % 6; break;
            case 3: settings_.audio = (settings_.audio + dir + 5) % 5; break;
            case 4: settings_.locale = (settings_.locale + dir + 7) % 7; break;
            case 5: settings_.hud = (settings_.hud + dir + 2) % 2; break;
            default: break;
        }
    }

    void cycle_controller_setting(int dir) {
        auto rows = settings_.rows(g_modern_tv);
        if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(rows.size())) return;
        const std::string &label = rows[settings_focus_].label;
        if (label == "Controller layout") settings_.layout = (settings_.layout + dir + 4) % 4;
        else if (label == "Controller deadzone") settings_.deadzone = (settings_.deadzone + dir + 4) % 4;
        sync_controller_settings();
    }

    void open_controllers() {
        if (!g_modern_tv) {
            {
                std::lock_guard<std::mutex> lock(m_);
                pair_state_ = {};
                pair_state_.can_pair = true;
                pair_state_.focus = 0;
                pair_state_.status = "Loading paired controllers\xE2\x80\xA6";
                screen_ = Screen::Pair;
            }
            set_failure_title("Couldn\xE2\x80\x99t read paired controllers");
            run([this] { job_refresh_bt(); }, "", false);
            on_error_ok_ = [this] { open_controllers(); };
            on_error_back_ = [this] { set_screen(Screen::Home); };
            return;
        }
        std::lock_guard<std::mutex> lock(m_);
        pair_state_ = {};
        pair_state_.can_pair = false;
        pair_state_.status =
            "Pair new controllers in TV Settings \xE2\x86\x92 Bluetooth Connection. Connected pads appear here.";
        screen_ = Screen::Pair;
    }

    void open_settings() {
        std::lock_guard<std::mutex> lock(m_);
        settings_return_tab_ = home_.tab < 2 ? home_.tab : 0;
        screen_ = Screen::Settings;
        settings_focus_ = 0;
        settings_confirm_signout_ = false;
        settings_dialog_focus_ = 1;
    }

    void settings_key(Key k) {
        if (settings_confirm_signout_) {
            if (k == Key::Left || k == Key::Right) settings_dialog_focus_ ^= 1;
            else if (k == Key::Back || k == Key::Exit) settings_confirm_signout_ = false;
            else if (k == Key::Ok) {
                bool do_signout = settings_dialog_focus_ == 0;
                settings_confirm_signout_ = false;
                if (do_signout) sign_out();
            }
            return;
        }
        auto rows = settings_.rows(g_modern_tv);
        int last = static_cast<int>(rows.size()) - 1;
        settings_focus_ = std::clamp(settings_focus_, 0, last);
        bool is_action = rows[settings_focus_].action;
        if (k == Key::Up) settings_focus_ = std::max(0, settings_focus_ - 1);
        else if (k == Key::Down) settings_focus_ = std::min(last, settings_focus_ + 1);
        else if (k == Key::Left || k == Key::Right) {
            if (!is_action) {
                cycle_setting(k == Key::Right ? 1 : -1);
                cycle_controller_setting(k == Key::Right ? 1 : -1);
                apply_language();
                settings_.save(settings_path_);
            }
        } else if (k == Key::Ok) {
            if (is_action) {
                const std::string &label = rows[settings_focus_].label;
                if (label == "Controllers") {
                    open_controllers();
                    return;
                }
                if (label == "Sign out") {
                    settings_confirm_signout_ = true;
                    settings_dialog_focus_ = 1;
                    return;
                }
                settings_.defaults();
                settings_.save(settings_path_);
                sync_controller_settings();
                apply_language();
                LOGI("main", "Settings restored to defaults");
            } else {
                cycle_setting(1);
                cycle_controller_setting(1);
                settings_.save(settings_path_);
            }
        } else if (k == Key::Back || k == Key::Exit) {
            settings_.save(settings_path_);
            LOGI("main", "Settings saved: max %u kbit/s, audio %d ms, %s, fps %s, locale %s, hud %d",
                 Settings::kBitrates[settings_.bitrate], Settings::kAudio[settings_.audio],
                 Settings::kResolutions[settings_.resolution], settings_.fps_label(g_modern_tv).c_str(),
                 Settings::kLocales[settings_.locale], settings_.hud);
            {
                std::lock_guard<std::mutex> lock(m_);
                screen_ = Screen::Home;
                home_.tab = settings_return_tab_;
                home_.tab_cursor = settings_return_tab_;
                home_.focus = -2;
            }
        }
    }

    std::vector<std::string> evdev_names() {
        std::lock_guard<std::mutex> lock(m_);
        std::vector<std::string> names;
        for (int i = 0; i < 4; i++)
            if ((pads_mask_ & (1u << i)) && !pad_names_[i].empty()) names.push_back(pad_names_[i]);
        return names;
    }

    void job_refresh_bt() {
        auto names = evdev_names();
        std::string raw = luna_send("luna://com.webos.service.bluetooth2/device/getStatus", "{}", 5000);
        auto paired = parse_bt_devices(raw, true, names);
        std::lock_guard<std::mutex> lock(m_);
        pair_state_.paired = paired;
        int total = 1 + static_cast<int>(paired.size()) + static_cast<int>(pair_state_.devices.size());
        pair_state_.focus = std::clamp(pair_state_.focus, 0, std::max(0, total - 1));
        pair_state_.status = paired.empty() ? "No paired controllers found. Scan to add one."
                                            : "LEFT / RIGHT chooses Connect, Disconnect or Unpair.";
        pair_state_.scanning = false;
        screen_ = Screen::Pair;
        LOGI("pair", "Loaded %zu paired controllers", paired.size());
    }

    void start_bt_scan() {
        {
            std::lock_guard<std::mutex> lock(m_);
            if (pair_state_.scanning) return;
            pair_state_.scanning = true;
            pair_state_.devices.clear();
            pair_state_.focus = 0;
            pair_state_.status = "Searching for controllers\xE2\x80\xA6";
            screen_ = Screen::Pair;
        }
        set_failure_title("Couldn\xE2\x80\x99t search for controllers");
        run([this] { job_scan_bt(); }, "", false);
        on_error_ok_ = [this] { start_bt_scan(); };
        on_error_back_ = [this] { open_controllers(); };
    }

    void job_scan_bt() {
        auto names = evdev_names();
        std::string start = luna_send("luna://com.webos.service.bluetooth2/adapter/startDiscovery", "{}", 6000);
        std::string err;
        if (!parse_luna_ok(start, &err)) {
            std::lock_guard<std::mutex> lock(m_);
            pair_state_.scanning = false;
            pair_state_.status = "Bluetooth discovery failed: " + err;
            screen_ = Screen::Pair;
            return;
        }
        std::vector<screens::PairDevice> found, paired;
        for (int i = 0; i < 10; i++) {
            if (cancel_) break;
            std::this_thread::sleep_for(std::chrono::seconds(1));
            std::string out = luna_send("luna://com.webos.service.bluetooth2/device/getStatus", "{}", 5000);
            auto now_paired = parse_bt_devices(out, true, names);
            auto now_found = parse_bt_devices(out, false, {});
            if (!now_paired.empty() || !paired.empty()) paired = now_paired;
            if (!now_found.empty()) found = now_found;
            if (!now_paired.empty() || !now_found.empty()) {
                std::lock_guard<std::mutex> lock(m_);
                pair_state_.paired = paired;
                pair_state_.devices = found;
                pair_state_.status = found.empty()
                                         ? "Searching for controllers\xE2\x80\xA6"
                                         : "Found " + std::to_string(found.size()) + " new controller(s).";
            }
        }
        luna_send("luna://com.webos.service.bluetooth2/adapter/cancelDiscovery", "{}", 4000);
        if (cancel_) throw Stream::Cancelled();
        std::lock_guard<std::mutex> lock(m_);
        if (!paired.empty() || pair_state_.paired.empty()) pair_state_.paired = paired;
        pair_state_.devices = found;
        pair_state_.scanning = false;
        pair_state_.focus = found.empty() ? 0 : 1 + static_cast<int>(pair_state_.paired.size());
        pair_state_.status = found.empty()
                                 ? "No new controllers found. Put yours in pairing mode and scan again."
                                 : "Select your controller and press OK / A to pair.";
        screen_ = Screen::Pair;
        LOGI("pair", "Scan found %zu new, %zu paired controllers", found.size(), pair_state_.paired.size());
    }

    void pair_key(Key k) {
        std::unique_lock<std::mutex> lock(m_);
        if (pair_state_.confirm_unpair) {
            if (k == Key::Left || k == Key::Right) pair_state_.confirm_focus ^= 1;
            else if (k == Key::Back || k == Key::Exit) pair_state_.confirm_unpair = false;
            else if (k == Key::Ok) {
                if (pair_state_.confirm_focus == 0) {
                    std::string addr, name = pair_state_.confirm_name;
                    for (const auto &d : pair_state_.paired)
                        if (d.name == name) addr = d.address;
                    pair_state_.confirm_unpair = false;
                    if (!addr.empty()) {
                        lock.unlock();
                        unpair_bt(name, addr);
                    }
                } else {
                    pair_state_.confirm_unpair = false;
                }
            }
            return;
        }
        int paired_n = static_cast<int>(pair_state_.paired.size());
        int disc_n = static_cast<int>(pair_state_.devices.size());
        int total = 1 + paired_n + disc_n;
        pair_state_.focus = std::clamp(pair_state_.focus, 0, std::max(0, total - 1));
        if (k == Key::Up) pair_state_.focus = std::max(0, pair_state_.focus - 1);
        else if (k == Key::Down) pair_state_.focus = std::min(std::max(0, total - 1), pair_state_.focus + 1);
        else if (k == Key::PageDown || k == Key::PageUp) {
            if (!pair_state_.scanning) {
                lock.unlock();
                start_bt_scan();
            }
        } else if (k == Key::Left || k == Key::Right) {
            if (pair_state_.focus >= 1 && pair_state_.focus <= paired_n) {
                auto &d = pair_state_.paired[static_cast<size_t>(pair_state_.focus - 1)];
                d.action ^= 1;
                pair_state_.status = std::string("Action for ") + d.name + ": " + (d.action == 1 ? "Unpair" : "Toggle connection");
            }
        } else if (k == Key::Ok) {
            if (pair_state_.focus == 0) {
                if (!pair_state_.scanning) {
                    lock.unlock();
                    start_bt_scan();
                }
            } else if (pair_state_.focus <= paired_n) {
                screens::PairDevice d = pair_state_.paired[static_cast<size_t>(pair_state_.focus - 1)];
                if (d.action == 1) {
                    pair_state_.confirm_unpair = true;
                    pair_state_.confirm_focus = 1;
                    pair_state_.confirm_name = d.name;
                } else {
                    lock.unlock();
                    if (d.connected) disconnect_bt(d);
                    else connect_bt(d);
                }
            } else {
                screens::PairDevice d = pair_state_.devices[static_cast<size_t>(pair_state_.focus - 1 - paired_n)];
                lock.unlock();
                connect_pair(d);
            }
        } else if (k == Key::Back || k == Key::Exit) {
            if (pair_state_.scanning) cancel_ = true;
            lock.unlock();
            set_screen(Screen::Home);
        }
    }

    void connect_pair(const screens::PairDevice &d) {
        set_failure_title("Couldn\xE2\x80\x99t pair controller");
        run([this, d] { job_pair_bt(d); }, "Pairing " + d.name, false);
        on_error_ok_ = [this, d] { connect_pair(d); };
        on_error_back_ = [this] { open_controllers(); };
    }

    void job_pair_bt(const screens::PairDevice &d) {
        LOGI("pair", "Pairing %s (%s)", d.name.c_str(), d.address.c_str());
        {
            std::lock_guard<std::mutex> lock(m_);
            busy_detail_ = "Waiting for " + d.name + " to confirm\xE2\x80\xA6";
        }
        std::string cmd = "/usr/bin/luna-send -n 8 -f -w 20000 luna://com.webos.service.bluetooth2/adapter/pair "
                          "'{\"address\":\"" +
                          d.address + "\",\"subscribe\":true}' 2>/dev/null";
        std::string out = command_capture(cmd);
        LOGD("pair", "pair response: %s", out.substr(0, 300).c_str());
        bool ok = out.find("endPairing") != std::string::npos && contains_true(out);
        if (!ok) throw std::runtime_error("The controller did not finish pairing. Make sure it is in pairing mode and try again.");
        std::string conn = luna_send("luna://com.webos.service.bluetooth2/hid/connect",
                                     "{\"address\":\"" + d.address + "\"}", 10000);
        LOGI("pair", "hid/connect %s -> %s", d.address.c_str(), conn.substr(0, 160).c_str());
        std::string conn_err;
        bool connected = parse_luna_ok(conn, &conn_err);
        job_refresh_bt();
        std::lock_guard<std::mutex> lock(m_);
        pair_state_.focus = 0;
        pair_state_.devices.clear();
        pair_state_.status = connected ? ("Paired and connected: " + d.name)
                                       : ("Paired " + d.name + " \xE2\x80\x94 connect it from this list if needed.");
        pair_state_.scanning = false;
        screen_ = Screen::Pair;
        LOGI("pair", "%s", pair_state_.status.c_str());
    }

    void connect_bt(const screens::PairDevice &d) {
        set_failure_title("Couldn\xE2\x80\x99t connect controller");
        run([this, d] { job_connect_bt(d); }, "Connecting " + d.name, false);
        on_error_ok_ = [this, d] { connect_bt(d); };
        on_error_back_ = [this] { open_controllers(); };
    }

    void job_connect_bt(const screens::PairDevice &d) {
        std::string err;
        std::string out = luna_send("luna://com.webos.service.bluetooth2/hid/connect",
                                    "{\"address\":\"" + d.address + "\"}", 12000);
        LOGI("pair", "hid/connect %s -> %s", d.address.c_str(), out.substr(0, 160).c_str());
        if (!parse_luna_ok(out, &err)) throw std::runtime_error(err);
        job_refresh_bt();
        std::lock_guard<std::mutex> lock(m_);
        pair_state_.status = "Connected: " + d.name;
        screen_ = Screen::Pair;
    }

    void disconnect_bt(const screens::PairDevice &d) {
        set_failure_title("Couldn\xE2\x80\x99t disconnect controller");
        run([this, d] { job_disconnect_bt(d); }, "Disconnecting " + d.name, false);
        on_error_ok_ = [this, d] { disconnect_bt(d); };
        on_error_back_ = [this] { open_controllers(); };
    }

    void job_disconnect_bt(const screens::PairDevice &d) {
        std::string err;
        std::string out = luna_send("luna://com.webos.service.bluetooth2/hid/disconnect",
                                    "{\"address\":\"" + d.address + "\"}", 10000);
        LOGI("pair", "hid/disconnect %s -> %s", d.address.c_str(), out.substr(0, 160).c_str());
        if (!parse_luna_ok(out, &err)) throw std::runtime_error(err);
        job_refresh_bt();
        std::lock_guard<std::mutex> lock(m_);
        pair_state_.status = "Disconnected: " + d.name;
        screen_ = Screen::Pair;
    }

    void unpair_bt(const std::string &name, const std::string &address) {
        set_failure_title("Couldn\xE2\x80\x99t unpair controller");
        run([this, name, address] { job_unpair_bt(name, address); }, "Unpairing " + name, false);
        on_error_ok_ = [this, name, address] { unpair_bt(name, address); };
        on_error_back_ = [this] { open_controllers(); };
    }

    void job_unpair_bt(const std::string &name, const std::string &address) {
        std::string err;
        std::string out = luna_send("luna://com.webos.service.bluetooth2/adapter/unpair",
                                    "{\"address\":\"" + address + "\"}", 10000);
        LOGI("pair", "adapter/unpair %s -> %s", address.c_str(), out.substr(0, 160).c_str());
        if (!parse_luna_ok(out, &err)) throw std::runtime_error(err);
        job_refresh_bt();
        std::lock_guard<std::mutex> lock(m_);
        pair_state_.status = "Unpaired: " + name;
        screen_ = Screen::Pair;
    }

    // With m_ held: recompute search results for the current query and keep selection stable.
    void rebuild_search_locked() {
        int prev = search_.result_focus;
        std::string prev_id = (prev >= 0 && prev < static_cast<int>(search_.results.size()))
                                  ? search_.results[prev].title_id
                                  : "";
        search_.results.clear();
        if (!search_.query.empty()) {
            for (const auto &t : all_titles_) {
                if (!title_matches_query(t, t.name, search_.query)) continue;
                search_.results.push_back(make_tile(t));
            }
        }
        int n = static_cast<int>(search_.results.size());
        if (n == 0) {
            search_.result_focus = -1;
            search_.result_page = 0;
        } else if (prev >= 0) {
            search_.result_focus = std::min(prev, n - 1);
            for (int i = 0; i < n; i++)
                if (search_.results[i].title_id == prev_id) {
                    search_.result_focus = i;
                    break;
                }
            search_.result_page = search_.result_focus / screens::kSearchVisible;
        }
    }

    void open_home_from_search() {
        std::lock_guard<std::mutex> lock(m_);
        screen_ = Screen::Home;
        home_.tab = search_return_tab_;
        home_.tab_cursor = search_return_tab_;
        home_.focus = -2;
    }

    void search_key(Key k) {
        std::unique_lock<std::mutex> lock(m_);
        auto &s = search_;
        auto rows = screens::keyboard_rows();
        int total = 0;
        for (const auto &r : rows) total += static_cast<int>(r.size());
        s.key_focus = std::clamp(s.key_focus, 0, std::max(0, total - 1));
        auto locate = [&](int flat, int &row, int &col) {
            row = 0;
            col = 0;
            int base = 0;
            for (size_t r = 0; r < rows.size(); r++) {
                int sz = static_cast<int>(rows[r].size());
                if (flat < base + sz) {
                    row = static_cast<int>(r);
                    col = flat - base;
                    return;
                }
                base += sz;
            }
            row = static_cast<int>(rows.size()) - 1;
            col = static_cast<int>(rows[row].size()) - 1;
        };
        int row = 0, col = 0;
        locate(s.key_focus, row, col);
        auto row_start = [&](int r) {
            int base = 0;
            for (int i = 0; i < r; i++) base += static_cast<int>(rows[i].size());
            return base;
        };
        if (s.result_focus >= 0) {
            int n = static_cast<int>(s.results.size());
            if (k == Key::Ok && n > 0) {
                std::string want = s.results[std::clamp(s.result_focus, 0, n - 1)].title_id;
                CloudTitle found;
                bool ok = false;
                for (const auto &t : all_titles_)
                    if (t.title_id == want) {
                        found = t;
                        ok = true;
                        break;
                    }
                lock.unlock();
                if (ok) connect_cloud(found);
                return;
            }
            if (k == Key::Back || k == Key::Exit) {
                s.result_focus = -1;
                return;
            }
            if (k == Key::Up) {
                if (s.result_focus % screens::kSearchVisible == 0) s.result_focus = -1;
                else s.result_focus--;
            } else if (k == Key::Down) {
                if (s.result_focus + 1 < n) s.result_focus++;
            } else if (k == Key::PageDown) {
                s.result_focus = std::min(n - 1, s.result_focus + screens::kSearchVisible);
            } else if (k == Key::PageUp) {
                s.result_focus = std::max(0, s.result_focus - screens::kSearchVisible);
            }
            s.result_page = std::max(0, s.result_focus) / screens::kSearchVisible;
            return;
        }
        switch (k) {
            case Key::Left:
                if (col > 0) s.key_focus--;
                break;
            case Key::Right:
                if (col + 1 < static_cast<int>(rows[row].size())) s.key_focus++;
                break;
            case Key::Up:
                if (row > 0) {
                    int nr = row - 1;
                    int nc = std::min(col, static_cast<int>(rows[nr].size()) - 1);
                    s.key_focus = row_start(nr) + nc;
                }
                break;
            case Key::Down:
                if (row + 1 < static_cast<int>(rows.size())) {
                    int nr = row + 1;
                    int nc = std::min(col, static_cast<int>(rows[nr].size()) - 1);
                    s.key_focus = row_start(nr) + nc;
                } else if (!s.results.empty()) {
                    s.result_focus = 0;
                    s.result_page = 0;
                }
                break;
            case Key::PageDown:
                if (!s.results.empty()) {
                    s.result_focus = 0;
                    s.result_page = 0;
                }
                break;
            case Key::Ok: {
                const std::string &key = rows[row][col];
                if (key == "DEL") {
                    if (!s.query.empty()) s.query.pop_back();
                } else if (key == "CLEAR") {
                    s.query.clear();
                } else if (key == "SPACE") {
                    s.query.push_back(' ');
                } else if (key == "SEARCH") {
                    if (!s.query.empty()) {
                        rebuild_search_locked();
                        if (!s.results.empty()) {
                            s.result_focus = 0;
                            s.result_page = 0;
                        }
                    }
                    break;
                } else if (key.size() == 1) {
                    s.query.push_back(key[0]);
                }
                rebuild_search_locked();
                LOGI("search", "query '%s' -> %zu results", s.query.c_str(), s.results.size());
                break;
            }
            case Key::Back:
            case Key::Exit:
                lock.unlock();
                open_home_from_search();
                break;
            default:
                break;
        }
    }

    std::set<std::string> visible_art_keys_locked() const {
        std::set<std::string> keep;
        if (screen_ == Screen::Home && home_.tab == 0 && !home_.titles.empty()) {
            int n = static_cast<int>(home_.titles.size());
            int grid_focus = home_.focus >= 1 ? home_.focus : std::max(1, home_.saved_grid_focus);
            int focus_idx = std::clamp(grid_focus - 1, 0, n - 1);
            int page = focus_idx / screens::kTitlesPerPage;
            for (int i = page * screens::kTitlesPerPage; i < n && i < (page + 1) * screens::kTitlesPerPage; i++)
                if (!home_.titles[i].product_id.empty()) keep.insert(home_.titles[i].product_id + "|t");
        } else if (screen_ == Screen::Search && !search_.results.empty()) {
            int n = static_cast<int>(search_.results.size());
            int focus_idx = search_.result_focus >= 0 ? search_.result_focus
                                                       : search_.result_page * screens::kSearchVisible;
            focus_idx = std::clamp(focus_idx, 0, n - 1);
            int page = focus_idx / screens::kSearchVisible;
            for (int i = page * screens::kSearchVisible; i < n && i < (page + 1) * screens::kSearchVisible; i++)
                if (!search_.results[i].product_id.empty()) keep.insert(search_.results[i].product_id + "|t");
        }
        return keep;
    }

    void refresh_art_pointers_locked() {
        for (auto &t : home_.titles) {
            t.art = art_texture(t.product_id, false);
            t.hero_art = nullptr;
        }
        for (auto &t : search_.results) {
            t.art = art_texture(t.product_id, false);
            t.hero_art = nullptr;
        }
    }

    void evict_art_locked() {
        constexpr size_t kMaxArtTextures = 40;
        if (art_tex_.size() <= kMaxArtTextures) return;
        auto keep = visible_art_keys_locked();
        while (art_tex_.size() > kMaxArtTextures) {
            bool removed = false;
            for (auto it = art_order_.rbegin(); it != art_order_.rend(); ++it) {
                if (keep.count(*it)) continue;
                std::string key = *it;
                art_order_.remove(key);
                auto tx = art_tex_.find(key);
                if (tx != art_tex_.end()) {
                    SDL_DestroyTexture(tx->second);
                    art_tex_.erase(tx);
                }
                art_.release_image(key);
                removed = true;
                break;
            }
            if (!removed) break;
        }
        refresh_art_pointers_locked();
    }

    void request_visible_art_locked() {
        std::vector<std::string> product_ids;
        struct Want {
            std::string product_id;
            bool hero;
        };
        std::vector<Want> wants;
        if (screen_ == Screen::Home && home_.tab == 0 && !home_.titles.empty()) {
            int n = static_cast<int>(home_.titles.size());
            int grid_focus = home_.focus >= 1 ? home_.focus : std::max(1, home_.saved_grid_focus);
            int focus_idx = (grid_focus >= 1 && grid_focus <= n) ? grid_focus - 1 : 0;
            int page = focus_idx / screens::kTitlesPerPage;
            for (int i = page * screens::kTitlesPerPage; i < n && i < (page + 1) * screens::kTitlesPerPage; i++) {
                product_ids.push_back(home_.titles[i].product_id);
                wants.push_back({home_.titles[i].product_id, false});
            }
        } else if (screen_ == Screen::Search && !search_.results.empty()) {
            int n = static_cast<int>(search_.results.size());
            int focus_idx = search_.result_focus >= 0 ? search_.result_focus : 0;
            int page = focus_idx / screens::kSearchVisible;
            for (int i = page * screens::kSearchVisible; i < n && i < (page + 1) * screens::kSearchVisible; i++) {
                product_ids.push_back(search_.results[i].product_id);
                wants.push_back({search_.results[i].product_id, false});
            }
        }
        if (product_ids.empty()) return;
        art_.request_meta(product_ids);
        for (const auto &w : wants) {
            if (w.product_id.empty()) continue;
            std::string key = w.product_id + (w.hero ? "|h" : "|t");
            if (art_tex_.count(key)) continue;
            TitleMeta m = art_.meta(w.product_id);
            const std::string &url = w.hero ? m.hero_url : m.tile_url;
            if (!url.empty()) art_.request_image(key, url);
        }
    }

    void update_art() {
        auto metas = art_.take_meta_updates();
        auto images = art_.take_image_results();
        for (auto &im : images) image_decodes_.push_back(std::move(im));
        ImageResult decode_im;
        bool have_decode = false;
        while (!image_decodes_.empty() && !have_decode) {
            ImageResult im = std::move(image_decodes_.front());
            image_decodes_.pop_front();
            if (!im.ok) continue;
            decode_im = std::move(im);
            have_decode = true;
        }
        SDL_Texture *new_tex = nullptr;
        if (have_decode) new_tex = ui_.load_image(decode_im.bytes, false, 32);
        std::unique_lock<std::mutex> lock(m_);
        bool decoded = false;
        if (new_tex) {
            if (!art_tex_.count(decode_im.key)) {
                art_tex_[decode_im.key] = new_tex;
                art_order_.push_front(decode_im.key);
                decoded = true;
            } else {
                SDL_DestroyTexture(new_tex);
            }
        }
        std::unordered_map<std::string, std::string> names;
        std::set<std::string> loaded_ids;
        for (const auto &mu : metas) {
            loaded_ids.insert(mu.product_id);
            if (!mu.meta.name.empty()) names[mu.product_id] = mu.meta.name;
        }
        bool meta_changed = false;
        for (auto &t : all_titles_) {
            if (!loaded_ids.count(t.product_id)) continue;
            if (!t.meta_loaded) {
                t.meta_loaded = true;
                meta_changed = true;
            }
            auto it = names.find(t.product_id);
            if (it != names.end() && t.name != it->second) {
                t.name = it->second;
                meta_changed = true;
            }
        }
        if (meta_changed) {
            for (auto &t : titles_) {
                auto it = names.find(t.product_id);
                if (it != names.end()) t.name = it->second;
                if (loaded_ids.count(t.product_id)) t.meta_loaded = true;
            }
            for (auto &t : home_.titles) {
                auto it = names.find(t.product_id);
                if (it != names.end()) t.name = it->second;
                if (loaded_ids.count(t.product_id)) t.meta_loaded = true;
            }
            if (screen_ == Screen::Search && !search_.query.empty())
                rebuild_search_locked();
            else
                refresh_art_pointers_locked();
        }
        if (decoded) {
            evict_art_locked();
            refresh_art_pointers_locked();
        }
        request_visible_art_locked();
    }

    void sign_out() {
        LOGI("main", "Signing out");
        finish_worker();
        auth_.sign_out();
        {
            std::lock_guard<std::mutex> lock(m_);
            home_ = {};
            titles_.clear();
            all_titles_.clear();
            consoles_.clear();
            search_ = {};
            search_.result_focus = -1;
            for (auto &[k, t] : art_tex_) SDL_DestroyTexture(t);
            art_tex_.clear();
            art_order_.clear();
            image_decodes_.clear();
            avatar_bytes_.clear();
            avatar_dirty_ = true;
        }
        load_home();
    }

    std::string effective_locale() const {
        std::string l = Settings::kLocales[settings_.locale];
        if (settings_.locale == 0 || l == "System") return system_locale();
        return l;
    }

    StreamOptions make_stream_options(bool console) {
        bool hd = settings_.resolution == 1;
        if (console && !g_modern_tv && hd) {
            // webOS 4 NDL v1 does not reliably show 1080p Remote Play streams; cap xHome at 720p.
            LOGI("main", "Legacy webOS 4: Remote Play capped at 720p (settings 1080p)");
            hd = false;
        }
        StreamOptions opts;
        opts.os_name = hd ? "windows" : "android";
        opts.width = hd ? 1920 : 1280;
        opts.height = hd ? 1080 : 720;
        opts.max_fps = settings_.effective_fps(g_modern_tv);
        opts.max_kbps = Settings::kBitrates[settings_.bitrate];
        opts.locale = effective_locale();
        opts.tz_offset_minutes = tz_offset_minutes();
        opts.on_status = [this](const std::string &text) {
            std::lock_guard<std::mutex> lock(m_);
            busy_detail_ = text;
        };
        return opts;
    }

    // Worker: sign in (if needed), then profile + consoles -> Home.
    void job_home() {
        set_failure_title("Couldn\xE2\x80\x99t sign in");
        if (!auth_.has_refresh_token()) {
            {
                std::lock_guard<std::mutex> lock(m_);
                signin_ = {};
                screen_ = Screen::SignIn;
            }
            while (!auth_.has_refresh_token()) {
                try {
                    auth_.login(
                        [this](const std::string &uri, const std::string &code, int expires_in) {
                            LOGI("auth", "Sign-in code shown (expires in %d s)", expires_in);
                            std::lock_guard<std::mutex> lock(m_);
                            signin_.uri = uri;
                            signin_.code = code;
                            code_deadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(expires_in);
                        },
                        [this] { return cancel_.load(); });
                } catch (const Auth::Expired &) {
                    LOGI("auth", "Code expired; getting a new one");
                    std::lock_guard<std::mutex> lock(m_);
                    signin_.code.clear();
                }
            }
            set_busy("Loading your profile", "");
        }
        set_failure_title("Couldn\xE2\x80\x99t load your profile");
        Profile p = auth_.profile();
        std::string pic;
        if (!p.picture_url.empty()) {
            auto r = http::get(p.picture_url + (p.picture_url.find('?') == std::string::npos ? "?" : "&") +
                               "w=208&h=208&format=png");
            if (r.ok()) pic = r.body;
            else LOGW("main", "Gamerpic download failed (%ld)", r.status);
        }
        set_failure_title("Couldn\xE2\x80\x99t load cloud games");
        set_busy("Loading your profile", "Fetching consoles and cloud games");
        std::vector<Console> consoles;
        std::vector<CloudTitle> titles;
        std::vector<std::string> recent;
        std::string catalog_error;
        std::thread con_thread([this, &consoles] {
            try {
                Stream lister(auth_, sink_);
                consoles = lister.list_consoles();
            } catch (const std::exception &e) {
                LOGW("main", "Remote Play consoles unavailable: %s", e.what());
            }
        });
        try {
            titles = list_cloud_titles(auth_);
            recent = list_recent_title_ids(auth_);
            mark_recent_titles(titles, recent);
        } catch (const std::exception &e) {
            catalog_error = e.what();
        }
        con_thread.join();
        if (catalog_error.empty() && !titles.empty()) {
            // Prefetch Store display metadata for the first visible page so the first paint already
            // shows real game titles (not titleIds).
            int initial_filter = recent.empty() ? 1 : 0;
            auto filter = static_cast<TitleFilter>(initial_filter);
            std::vector<const CloudTitle *> sel;
            for (const auto &t : titles)
                if (title_matches_filter(t, filter)) sel.push_back(&t);
            if (filter == TitleFilter::Recent)
                std::sort(sel.begin(), sel.end(), [](const CloudTitle *a, const CloudTitle *b) {
                    return a->recent_rank < b->recent_rank;
                });
            std::vector<std::string> ids;
            for (size_t i = 0; i < sel.size() && i < screens::kTitlesPerPage; i++)
                if (!sel[i]->product_id.empty()) ids.push_back(sel[i]->product_id);
            auto pre = art_.prefetch_meta(ids);
            if (!pre.empty()) {
                std::unordered_map<std::string, std::string> names;
                for (const auto &u : pre)
                    if (!u.meta.name.empty()) names[u.product_id] = u.meta.name;
                for (auto &t : titles) {
                    auto it = names.find(t.product_id);
                    if (it != names.end()) {
                        t.name = it->second;
                        t.meta_loaded = true;
                    }
                }
            }
        }
        for (const auto &c : consoles)
            LOGI("main", "Console: %s (%s) %s", c.name.c_str(), c.type.c_str(), c.power_state.c_str());
        if (!catalog_error.empty()) throw std::runtime_error(catalog_error);
        for (size_t i = 0; i < titles.size() && i < 8; i++)
            LOGI("main", "Title: %s (%s)", titles[i].name.c_str(), titles[i].title_id.c_str());
        LOGI("main", "Cloud catalog: %zu titles, %zu recent, %zu consoles", titles.size(), recent.size(),
             consoles.size());
        std::lock_guard<std::mutex> lock(m_);
        if (cancel_) throw Stream::Cancelled();
        home_.gamertag = p.gamertag;
        home_.real_name = p.real_name;
        home_.email = p.email;
        home_.tab = 0;
        home_.tab_cursor = 0;
        home_.filter = recent.empty() ? 1 : 0;
        home_.focus = titles.empty() ? -3 : 1;
        home_.console_card_focus = 0;
        home_.saved_grid_focus = 1;
        set_titles(titles);
        set_consoles(consoles);
        home_.confirm_sign_out = false;
        last_refresh_ = std::chrono::steady_clock::now();
        avatar_bytes_ = pic;
        avatar_dirty_ = true;
        screen_ = Screen::Home;
    }

    // Worker: start a cloud session for title `t` -> Streaming.
    void job_connect_cloud(const CloudTitle &t) {
        StreamOptions opts = make_stream_options(false);
        LOGI("main", "Cloud session locale %s, UTC offset %d min, %dx%d (%s), max %d fps, res %s", opts.locale.c_str(),
             opts.tz_offset_minutes, opts.width, opts.height, opts.os_name.c_str(), opts.max_fps,
             Settings::kResolutions[settings_.resolution]);
        sink_.set_audio_target_ms(Settings::kAudio[settings_.audio]);
        sink_.set_video_info(opts.width, opts.height, opts.max_fps);
        {
            std::lock_guard<std::mutex> lock(m_);
            busy_detail_ = "Starting cloud session";
        }
        std::string wait = fetch_wait_time(auth_, t.title_id);
        if (!wait.empty()) {
            std::lock_guard<std::mutex> lock(m_);
            busy_detail_ = wait;
        }
        auto stream = std::make_unique<Stream>(auth_, sink_, opts);
        Stream *sp = stream.get();
        {
            std::lock_guard<std::mutex> lock(m_);
            if (cancel_) throw Stream::Cancelled();
            stream_ = std::move(stream);
            stream_kind_cloud_ = true;
            stream_desc_ = t.name;
            session_overlay_ = false;
            if (pads_mask_) {
                PadState arr[4];
                for (int i = 0; i < 4; i++) arr[i] = pads_[i];
                sp->set_gamepads(arr, pads_mask_);
            }
        }
        sp->start(t.title_id);
        last_stats_ = std::chrono::steady_clock::now();
        stream_started_ = std::chrono::steady_clock::now();
        drew_stream_hint_ = false;
        hud_lines_.clear();
        drawn_hud_lines_.clear();
        last_hud_ = {};
        std::lock_guard<std::mutex> lock(m_);
        if (cancel_) throw Stream::Cancelled();
        screen_ = Screen::Streaming;
    }

    // Worker: start a Remote Play session on console `c` -> Streaming.
    void job_connect_console(const Console &c) {
        StreamOptions opts = make_stream_options(true);
        LOGI("main", "Remote Play locale %s, UTC offset %d min, %dx%d (%s), max %d fps", opts.locale.c_str(),
             opts.tz_offset_minutes, opts.width, opts.height, opts.os_name.c_str(), opts.max_fps);
        sink_.set_audio_target_ms(Settings::kAudio[settings_.audio]);
        sink_.set_video_info(opts.width, opts.height, opts.max_fps);
        {
            std::lock_guard<std::mutex> lock(m_);
            busy_detail_ = "Starting Remote Play";
        }
        auto stream = std::make_unique<Stream>(auth_, sink_, opts);
        Stream *sp = stream.get();
        {
            std::lock_guard<std::mutex> lock(m_);
            if (cancel_) throw Stream::Cancelled();
            stream_ = std::move(stream);
            stream_kind_cloud_ = false;
            stream_desc_ = c.name;
            session_overlay_ = false;
            if (pads_mask_) {
                PadState arr[4];
                for (int i = 0; i < 4; i++) arr[i] = pads_[i];
                sp->set_gamepads(arr, pads_mask_);
            }
        }
        sp->start_console(c.server_id);
        last_stats_ = std::chrono::steady_clock::now();
        stream_started_ = std::chrono::steady_clock::now();
        drew_stream_hint_ = false;
        hud_lines_.clear();
        drawn_hud_lines_.clear();
        last_hud_ = {};
        std::lock_guard<std::mutex> lock(m_);
        if (cancel_) throw Stream::Cancelled();
        screen_ = Screen::Streaming;
    }

    void watch_stream() {
        if (!stream_->running()) {
            auto why = stream_->end_reason();
            std::string detail = disconnect_detail(stream_->end_detail());  // before stop_stream() frees it
            LOGI("main", "Stream ended (%d)", static_cast<int>(why));
            bool cloud = stream_kind_cloud_;
            stop_stream();
            std::string text = why == Stream::EndReason::ConsoleDisconnected
                                   ? (cloud ? "Your cloud session ended." : "Your Xbox ended the stream.")
                                   : (cloud ? "The connection to your cloud session was lost."
                                            : "The connection to your Xbox was lost.");
            if (!detail.empty()) text += "\n\nReason given: " + detail;
            show_error("The stream ended", text);
            set_error_hint("OK  Reconnect          BACK  Back");
            return;
        }
        if (sink_.take_keyframe_request()) stream_->request_keyframe();
        if (sink_.failed()) {
            stop_stream();
            show_error("Couldn\xE2\x80\x99t start the video", "The TV\xE2\x80\x99s video decoder failed to open.");
            return;
        }
        if (log_debug_enabled() && std::chrono::steady_clock::now() - last_stats_ > std::chrono::seconds(5)) {
            log_stats(*stream_, sink_);
            last_stats_ = std::chrono::steady_clock::now();
        }
    }

    void maybe_controller_menu() {
        auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(m_);
        bool trigger = false;
        for (int i = 0; i < 4; i++) {
            bool held = (pads_mask_ & (1u << i)) && (pads_[i].buttons & pad::kNexus);
            if (!held) {
                nexus_since_[i] = {};
                nexus_triggered_[i] = false;
                continue;
            }
            if (nexus_since_[i].time_since_epoch().count() == 0) {
                nexus_since_[i] = now;
                continue;
            }
            if (!nexus_triggered_[i] && now - nexus_since_[i] > std::chrono::milliseconds(650)) {
                nexus_triggered_[i] = true;
                trigger = true;
            }
        }
        if (trigger) {
            release_pad();
            if (stream_) {
                PadState arr[4];
                for (int i = 0; i < 4; i++) arr[i] = pads_[i];
                stream_->set_gamepads(arr, 0);
            }
            menu_open_ = true;
            menu_focus_ = 0;
            LOGI("input", "Controller Guide long-press: opening native stream menu");
        }
    }

    void update_hud() {
        if (!stream_) return;
        auto now = std::chrono::steady_clock::now();
        if (last_hud_.time_since_epoch().count() == 0) {
            last_hud_ = now;
            hud_prev_frames_ = stream_->stats().video_frames.load();
            hud_prev_bytes_ = stream_->stats().video_bytes.load();
            return;
        }
        double dt = std::chrono::duration<double>(now - last_hud_).count();
        const auto &s = stream_->stats();
        uint64_t frames = s.video_frames.load(), bytes = s.video_bytes.load();
        double fps = dt > 0.05 ? (frames - hud_prev_frames_) / dt : 0;
        double mbps = dt > 0.05 ? (bytes - hud_prev_bytes_) * 8.0 / dt / 1e6 : 0;
        last_hud_ = now;
        hud_prev_frames_ = frames;
        hud_prev_bytes_ = bytes;
        std::vector<std::string> lines;
        char buf[160];
        snprintf(buf, sizeof buf, "PERFORMANCE  \xC2\xB7  %s  \xC2\xB7  %s", stream_kind_cloud_ ? "Cloud Gaming" : "Remote Play",
                 stream_desc_.c_str());
        lines.push_back(buf);
        unsigned cap = stream_->bitrate_cap_kbps();
        snprintf(buf, sizeof buf, "Video   %dx%d  %4.1f fps  %5.1f Mbit/s  (cap %s)",
                 settings_.resolution == 1 ? 1920 : 1280, settings_.resolution == 1 ? 1080 : 720, fps, mbps,
                 cap ? (std::to_string(cap / 1000) + " Mbit/s").c_str() : "Auto");
        lines.push_back(buf);
        snprintf(buf, sizeof buf, "Frames  %llu received \xC2\xB7 %llu decoded \xC2\xB7 %llu decoder errors",
                 (unsigned long long) frames, (unsigned long long) sink_.fed(),
                 (unsigned long long) sink_.errors());
        lines.push_back(buf);
        snprintf(buf, sizeof buf, "Audio   48 kHz stereo \xC2\xB7 %.0f ms dropped \xC2\xB7 %llu errors",
                 sink_.audio_dropped() / 48.0, (unsigned long long) sink_.audio_feed_errors());
        lines.push_back(buf);
        if (auto r = stream_->recovery_stats()) {
            snprintf(buf, sizeof buf,
                     "RTP     %llu packets \xC2\xB7 %llu lost \xC2\xB7 %llu recovered \xC2\xB7 %llu nacks \xC2\xB7 %llu PLI",
                     (unsigned long long) r->packets, (unsigned long long) r->lost,
                     (unsigned long long) r->recovered, (unsigned long long) r->nacks,
                     (unsigned long long) r->plis);
            lines.push_back(buf);
        }
        lines.push_back("Menu    EXIT remote / hold Xbox Guide 0.6 s");
        hud_lines_ = std::move(lines);
    }

    void draw(Screen screen, double t) {
        screens::set_controller_hints(last_input_pad_.load() && last_input_ps_.load(), layout_atomic_.load());
        // Worker finished a cancelled job, or the saved sign-in was rejected: decide where to go.
        if (rejected_.exchange(false)) {
            load_home();  // no token any more -> sign-in screen
            return;
        }
        if (after_cancel_ && job_finished_) {
            after_cancel_ = false;
            finish_worker();
            stop_stream();
            std::lock_guard<std::mutex> lock(m_);
            if (home_.gamertag.empty()) {
                quit_ = true;  // cancelled before the start screen ever loaded
                return;
            }
            screen_ = screen = Screen::Home;
        }

        if (screen == Screen::Streaming && menu_open_) {
            screens::stream_menu(ui_, menu_focus_, settings_.hud != 0, settings_.logs != 0);
            SDL_RenderPresent(ui_.renderer());
            drew_transparent_ = false;
            drew_hud_ = false;
            drew_log_ = false;
            drew_idle_ = 0;
            return;
        }
        if (screen == Screen::Streaming) {
            // Transparent: the hardware video plane is underneath. Only needs drawing once.
            int idle = stream_ ? stream_->idle_kick_seconds() : 0;
            if (idle) {
                if (idle != drew_idle_) {
                    screens::idle_warning(ui_, idle);
                    SDL_RenderPresent(ui_.renderer());
                    drew_idle_ = idle;
                    drew_transparent_ = false;
                    drew_hud_ = false;
                    drew_log_ = false;
                }
                return;
            }
            drew_idle_ = 0;
            bool want_hud = settings_.hud != 0;
            bool want_logs = settings_.logs != 0;
            if (!want_hud && !want_logs) {
                auto now = std::chrono::steady_clock::now();
                bool active_hint = stream_started_.time_since_epoch().count() != 0 &&
                                   now - stream_started_ < std::chrono::seconds(6);
                if (active_hint) {
                    if (!drew_stream_hint_) {
                        ui_.clear({0, 0, 0, 0});
                        screens::stream_hint(ui_, "EXIT remote / hold Xbox Guide: Menu");
                        SDL_RenderPresent(ui_.renderer());
                        drew_transparent_ = true;
                        drew_stream_hint_ = true;
                    }
                    return;
                }
                if (drew_stream_hint_) {
                    ui_.clear({0, 0, 0, 0});
                    SDL_RenderPresent(ui_.renderer());
                    drew_transparent_ = true;
                    drew_stream_hint_ = false;
                    return;
                }
                if (drew_hud_ || drew_log_) {
                    ui_.clear({0, 0, 0, 0});
                    SDL_RenderPresent(ui_.renderer());
                    drew_transparent_ = true;
                    drew_hud_ = drew_log_ = false;
                    drawn_hud_lines_.clear();
                    drawn_log_lines_.clear();
                    return;
                }
                if (!drew_transparent_) {
                    ui_.clear({0, 0, 0, 0});
                    SDL_RenderPresent(ui_.renderer());
                    drew_transparent_ = true;
                }
                return;
            }
            auto now = std::chrono::steady_clock::now();
            if (want_hud && now - last_hud_ > std::chrono::milliseconds(400)) {
                update_hud();
                last_hud_ = now;
            }
            std::vector<std::string> logs;
            if (want_logs) {
                if (!drew_log_ || now - last_logs_ > std::chrono::milliseconds(200)) {
                    logs = log_tail(9);
                    last_logs_ = now;
                } else {
                    logs = drawn_log_lines_;
                }
            }
            bool hud_changed = want_hud && hud_lines_ != drawn_hud_lines_;
            bool logs_changed = want_logs && logs != drawn_log_lines_;
            bool clearing = drew_stream_hint_ || (drew_hud_ && !want_hud) || (drew_log_ && !want_logs);
            if (hud_changed || logs_changed || clearing || (!drew_hud_ && !drew_log_)) {
                ui_.clear({0, 0, 0, 0});
                if (want_hud && !hud_lines_.empty()) screens::hud(ui_, hud_lines_);
                if (want_logs && !logs.empty()) screens::log_overlay(ui_, logs);
                SDL_RenderPresent(ui_.renderer());
                drew_transparent_ = true;
                drew_stream_hint_ = false;
                drew_hud_ = want_hud;
                drew_log_ = want_logs;
                drawn_hud_lines_ = want_hud ? hud_lines_ : std::vector<std::string>{};
                drawn_log_lines_ = want_logs ? logs : std::vector<std::string>{};
            }
            return;
        }
        drew_transparent_ = false;
        std::unique_lock<std::mutex> lock(m_);
        if (avatar_dirty_) {
            if (avatar_) SDL_DestroyTexture(avatar_);
            avatar_ = avatar_bytes_.empty() ? nullptr : ui_.load_image(avatar_bytes_, true);
            avatar_dirty_ = false;
        }
        switch (screen) {
            case Screen::SignIn: {
                screens::SignIn s = signin_;
                s.seconds_left = std::max(
                    0.0, std::chrono::duration<double>(code_deadline_ - std::chrono::steady_clock::now()).count());
                lock.unlock();
                screens::sign_in(ui_, s, t);
                break;
            }
            case Screen::Busy: {
                std::string title = busy_title_, detail = busy_detail_;
                bool show_log = busy_show_log_;
                lock.unlock();
                screens::busy(ui_, title, detail, t, show_log ? log_tail(10) : std::vector<std::string>{});
                break;
            }
            case Screen::Home: {
                // Draw directly from home_ under the lock: copying thousands of titles each frame is costly.
                home_.avatar = avatar_;
                home_.pad_present = pad_present_;
                home_.pad_name = pad_name_;
                home_.hint_pad = last_input_pad_.load() && pad_present_;
                home_.session_active = session_overlay_;
                screens::home(ui_, home_);
                break;
            }
            case Screen::Settings: {
                auto rows = settings_.rows(g_modern_tv);
                bool confirm = settings_confirm_signout_;
                int dialog = settings_dialog_focus_;
                lock.unlock();
                screens::settings(ui_, rows, settings_focus_, confirm, dialog);
                break;
            }
            case Screen::Search: {
                // Draw directly under the lock; copying thousands of results every frame is costly.
                search_.pad_present = pad_present_;
                search_.pad_name = pad_name_;
                search_.hint_pad = last_input_pad_.load() && pad_present_;
                screens::search(ui_, search_);
                break;
            }
            case Screen::Pair: {
                screens::PairState p = pair_state_;
                p.pad_present = pad_present_;
                p.pad_name = pad_name_;
                p.hint_pad = last_input_pad_.load() && pad_present_;
                p.connected.clear();
                for (int i = 0; i < 4; i++)
                    if ((pads_mask_ & (1u << i)) && !pad_names_[i].empty()) p.connected.push_back(pad_names_[i]);
                lock.unlock();
                screens::pairing(ui_, p);
                break;
            }
            case Screen::Error: {
                std::string title = err_title_, msg = err_msg_, hint = err_hint_;
                bool show_log = err_show_log_;
                lock.unlock();
                screens::error(ui_, title, msg, hint, show_log ? log_tail(8) : std::vector<std::string>{});
                break;
            }
            case Screen::Streaming:
                break;
        }
        SDL_RenderPresent(ui_.renderer());
    }

    void show_error(const std::string &title, const std::string &msg) {
        std::lock_guard<std::mutex> lock(m_);
        err_title_ = title;
        err_msg_ = msg;
        err_hint_ = kRetryHint;
        err_show_log_ = busy_show_log_;
        screen_ = Screen::Error;
    }

    void set_error_hint(const std::string &hint) {
        std::lock_guard<std::mutex> lock(m_);
        err_hint_ = hint;
    }

    void set_failure_title(const std::string &title) {
        std::lock_guard<std::mutex> lock(m_);
        failure_title_ = title;
    }

    void set_busy(const std::string &title, const std::string &detail) {
        std::lock_guard<std::mutex> lock(m_);
        busy_title_ = title;
        busy_detail_ = detail;
        screen_ = Screen::Busy;
    }

    void finish_worker() {
        if (worker_.joinable()) worker_.join();
    }

    // Main thread only, with the worker finished or not touching the stream.
    void stop_stream() {
        std::unique_ptr<Stream> s;
        {
            std::lock_guard<std::mutex> lock(m_);
            s = std::move(stream_);
        }
        if (!s) return;
        pad_buttons_ = pending_release_ = 0;
        menu_open_ = false;
        hud_lines_.clear();
        drawn_hud_lines_.clear();
        drew_hud_ = false;
        drew_transparent_ = false;
        drew_stream_hint_ = false;
        last_hud_ = {};
        session_overlay_ = false;
        s->stop();
        sink_.close();
    }

    Auth &auth_;
    Ss4sSink &sink_;
    ui::Ui &ui_;
    std::thread worker_;
    std::atomic<bool> job_finished_{true};
    std::mutex m_;
    Screen screen_ = Screen::Busy;
    screens::SignIn signin_;
    screens::Home home_;
    std::vector<CloudTitle> titles_;
    std::vector<CloudTitle> all_titles_;
    std::vector<Console> consoles_;
    screens::SearchState search_;
    screens::PairState pair_state_;
    int search_return_tab_ = 0;
    int settings_return_tab_ = 0;
    bool settings_confirm_signout_ = false;
    int settings_dialog_focus_ = 1;
    std::chrono::steady_clock::time_point stream_started_{};
    bool drew_stream_hint_ = false;
    std::chrono::steady_clock::time_point nexus_since_[4]{};
    bool nexus_triggered_[4]{};
    std::atomic<bool> last_input_pad_{false};
    std::atomic<bool> last_input_ps_{false};
    std::vector<std::string> hud_lines_, drawn_hud_lines_, drawn_log_lines_;
    bool drew_hud_ = false, drew_log_ = false;
    std::chrono::steady_clock::time_point last_hud_{}, last_logs_{};
    uint64_t hud_prev_frames_ = 0, hud_prev_bytes_ = 0;
    bool stream_kind_cloud_ = true;
    bool session_overlay_ = false;
    std::string stream_desc_;
    std::string avatar_bytes_;
    bool avatar_dirty_ = false;
    SDL_Texture *avatar_ = nullptr;
    std::chrono::steady_clock::time_point code_deadline_{};
    std::string busy_title_, busy_detail_, err_title_, err_msg_, err_hint_;
    bool busy_show_log_ = false, err_show_log_ = false;
    std::string failure_title_ = "Something went wrong";
    std::function<void()> on_error_ok_, on_error_back_;
    std::unique_ptr<Stream> stream_;
    std::atomic<bool> cancel_{false}, quit_{false}, after_cancel_{false}, rejected_{false};
    bool drew_transparent_ = false;
    int drew_idle_ = 0;  // seconds shown on the idle banner, 0 = none
    std::chrono::steady_clock::time_point last_stats_{}, last_refresh_{};
    std::string settings_path_;
    Settings settings_;
    ArtService art_;
    std::unordered_map<std::string, SDL_Texture *> art_tex_;
    std::list<std::string> art_order_;
    std::deque<ImageResult> image_decodes_;
    int settings_focus_ = 0;
    static constexpr auto kMinHold = std::chrono::milliseconds(150);
    uint16_t pad_buttons_ = 0, pending_release_ = 0;
    std::chrono::steady_clock::time_point pressed_at_[16]{};
    bool menu_open_ = false;
    int menu_focus_ = 0;
    EvdevGamepad evdev_;
    PadState pads_[4];
    uint8_t pads_mask_ = 0;
    std::string pad_names_[4];
    std::string pad_name_;
    uint16_t prev_pad_buttons_[4]{};
    std::deque<Key> pad_keys_;
    bool pad_present_ = false;
    std::atomic<int> layout_atomic_{0};
    std::atomic<int> deadzone_atomic_{4};
    bool cloudgame_on_ = false;
};

}  // namespace

int main(int argc, char *argv[]) {
    app_setup();
    // Verbose logging: XS_DEBUG=1, or create conf/debug in the app folder.
    if (getenv("XS_DEBUG") || access("conf/debug", F_OK) == 0) log_debug_enabled() = true;
    LOGI("main", "Xbox Cloud Native starting; APPID=%s HOME=%s", getenv("APPID") ? getenv("APPID") : "-",
         getenv("HOME") ? getenv("HOME") : "-");
    if (argc > 1) LOGI("main", "Launch params: %s", argv[1]);

    http::global_init();
    if (access("/etc/ssl/certs/ca-certificates.crt", R_OK) == 0) http::set_ca_bundle("/etc/ssl/certs/ca-certificates.crt");

    // Capability probe: cloudgame_active window hint only on webOS 8.3+ (not on webOS 4.x).
    std::string release = webos_release();
    std::vector<int> ver = version_parts(release);
    g_modern_tv = !ver.empty() && ver[0] >= 5;
    g_cloudgame_capable = !ver.empty() && (ver[0] > 8 || (ver[0] == 8 && ver.size() > 1 && ver[1] >= 3));
    if (g_cloudgame_capable) {
        set_cloudgame_active(true);
        LOGI("main", "webOS >= 8.3: cloudgame_active enabled");
    }

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        LOGE("main", "SDL_Init: %s", SDL_GetError());
        return 1;
    }
    SDL_SetHint(SDL_HINT_WEBOS_ACCESS_POLICY_KEYS_BACK, "true");
    SDL_SetHint(SDL_HINT_WEBOS_ACCESS_POLICY_KEYS_EXIT, "true");

    SS4S_Config config = {};
    auto [video_module, audio_module] = pick_output_modules();
    config.videoDriver = video_module.c_str();
    config.audioDriver = audio_module.c_str();
    if (SS4S_Init(argc, argv, &config) != 0) {
        LOGE("main", "SS4S_Init failed");
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow("Xbox Cloud", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, 1920,
                                       1080, SDL_WINDOW_FULLSCREEN);
    SDL_Renderer *ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_RenderSetLogicalSize(ren, 1920, 1080);
    {
        SDL_RendererInfo ri{};
        SDL_GetRendererInfo(ren, &ri);
        int ow = 0, oh = 0, ww = 0, wh = 0;
        SDL_GetRendererOutputSize(ren, &ow, &oh);
        SDL_GetWindowSize(win, &ww, &wh);
        LOGI("main", "Renderer %s, output %dx%d, window %dx%d", ri.name, ow, oh, ww, wh);
    }
    SS4S_PostInit(argc, argv);
    LOGI("main", "webOS output modules: video %s, audio %s", SS4S_GetVideoModuleName() ? SS4S_GetVideoModuleName() : "none",
         SS4S_GetAudioModuleName() ? SS4S_GetAudioModuleName() : "none");

    SS4S_Player *player = SS4S_PlayerOpen();
    int ret = 0;
    {
        Ss4sSink sink(player);
        std::string home = getenv("HOME") ? getenv("HOME") : ".";
        Auth auth(home + "/conf/tokens.json");
        ui::Ui ui(ren, {"/usr/share/fonts", home + "/fonts"});
        SDL_Texture *logo = nullptr;
        if (FILE *f = fopen("logo.png", "rb")) {
            std::string bytes;
            char buf[16384];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) bytes.append(buf, n);
            fclose(f);
            logo = ui.load_image(bytes, false);
        }
        screens::set_logo(logo);
        App app(auth, sink, ui, home + "/conf/settings.json");
        app.start_gamepads();
        app.load_home();
        auto t0 = std::chrono::steady_clock::now();
        while (app.tick(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()))
            SDL_Delay(app.streaming() ? 4 : 16);
        app.shutdown();
    }
    SS4S_PlayerClose(player);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SS4S_Quit();
    SDL_Quit();
    LOGI("main", "Exit %d", ret);
    return ret;
}
