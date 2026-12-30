// Desktop (VM) front end for protocol testing: writes the H.264 stream to a file.
//   xcloud-native login                   device-code sign-in
//   xcloud-native titles                  list cloud titles
//   xcloud-native stream [-s secs] [-o out.h264] [-t titleId] [-v]
// Tokens: $XS_TOKENS or ~/.config/xcloud-native/tokens.json.
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <thread>

#include "audio_decoder.hpp"
#include "auth.hpp"
#include "catalog.hpp"
#include "http.hpp"
#include "xbox_protocol.hpp"
#include "file_storage.hpp"
#include "posix/log.hpp"
#include "stream.hpp"
#include "application/catalog_use_case.hpp"

using namespace xs;

namespace {

volatile std::sig_atomic_t g_quit = 0;

class FileSink : public MediaSink {
public:
    // Video as raw Annex B H.264; audio decoded to 48 kHz stereo 16-bit WAV.
    FileSink(const std::string &video_path, const std::string &wav_path)
        : out_(video_path, std::ios::binary), wav_(wav_path, std::ios::binary) {
        write_wav_header(0);
    }
    ~FileSink() override { write_wav_header(pcm_bytes_); }

    bool video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t,
                     uint64_t) override {
        if (!started_ && !keyframe) return true;  // start the file on a keyframe so it decodes cleanly
        started_ = true;
        out_.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(size));
        return true;
    }
    bool audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts,
                      uint64_t) override {
        audio_.decode(data, size, rtp_ts, [this](const int16_t *pcm, int samples) {
            size_t bytes = static_cast<size_t>(samples) * AudioDecoder::kChannels * 2;
            wav_.write(reinterpret_cast<const char *>(pcm), static_cast<std::streamsize>(bytes));
            pcm_bytes_ += bytes;
        });
        return true;
    }
    const AudioDecoder &audio() const { return audio_; }

private:
    void write_wav_header(uint32_t data_bytes) {
        auto put32 = [this](uint32_t v) { wav_.write(reinterpret_cast<const char *>(&v), 4); };
        auto put16 = [this](uint16_t v) { wav_.write(reinterpret_cast<const char *>(&v), 2); };
        wav_.seekp(0);
        wav_.write("RIFF", 4); put32(36 + data_bytes); wav_.write("WAVEfmt ", 8);
        put32(16); put16(1); put16(AudioDecoder::kChannels); put32(AudioDecoder::kSampleRate);
        put32(AudioDecoder::kSampleRate * AudioDecoder::kChannels * 2); put16(AudioDecoder::kChannels * 2); put16(16);
        wav_.write("data", 4); put32(data_bytes);
        wav_.seekp(0, std::ios::end);
    }

    std::ofstream out_, wav_;
    bool started_ = false;
    AudioDecoder audio_;
    uint32_t pcm_bytes_ = 0;
};

std::pair<std::string, std::string> token_location() {
    std::string path = getenv("XS_TOKENS") ? getenv("XS_TOKENS")
                                           : std::string(getenv("HOME") ? getenv("HOME") : ".") +
                                                 "/.config/xcloud-native/tokens.json";
    size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return {".", path};
    return {path.substr(0, slash), path.substr(slash + 1)};
}

}  // namespace

int main(int argc, char *argv[]) {
    std::string cmd = argc > 1 ? argv[1] : "titles";
    int seconds = 20;
    std::string out = "stream.h264", title_id;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-s") && i + 1 < argc) seconds = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else if ((!strcmp(argv[i], "-t") || !strcmp(argv[i], "-c")) && i + 1 < argc) title_id = argv[++i];
        else if (!strcmp(argv[i], "-v")) ports::set_log_debug(true);
    }
    signal(SIGINT, [](int) { g_quit = 1; });
    install_posix_log();
    if (ports::log_debug_enabled()) rtc::InitLogger(rtc::LogLevel::Info);

    try {
        auto [token_dir, token_key] = token_location();
        http::global_init();
        {
            const http::ClientCertLookup cert = http::load_client_cert_from_dir(token_dir);
            if (cert.status == http::ClientCertStatus::Valid) {
                http::set_client_cert(cert.config);
                set_samsung_tv_identity(true, "");
                LOGI("main", "Samsung BYO mTLS client certificate configured");
            } else if (cert.status != http::ClientCertStatus::Absent) {
                LOGW("main",
                     "Samsung BYO mTLS client certificate incomplete or invalid; BYO mTLS disabled");
            }
        }
        storage::FileStorage storage(token_dir);
        Auth auth(storage, token_key);
        XboxAuthClient auth_client(auth);
        CurlHttpClient http_client;
        XboxCatalogClient catalog_client(http_client, auth_client);
        application::CatalogUseCase catalog(catalog_client);
        if (cmd == "login" || !auth.has_refresh_token()) {
            auth.login([](const std::string &uri, const std::string &code, int) {
                LOGI("auth", ">>> Go to %s and enter code: %s", uri.c_str(), code.c_str());
            });
            if (cmd == "login") return 0;
        }

        if (cmd == "transfer") {  // checks the long play token (LPT) can be obtained (prints no token)
            std::string t = auth.transfer_token();
            printf("lpt: %s (%zu chars)\n", t.empty() ? "EMPTY" : "ok", t.size());
            return t.empty() ? 1 : 0;
        }
        if (cmd == "profile") {
            // Masked: shows which fields came back without printing personal details.
            auto mask = [](const std::string &v) {
                return v.empty() ? std::string("(empty)") : v.substr(0, 2) + "*** (" + std::to_string(v.size()) + " chars)";
            };
            PlayerProfile p = auth.profile();
            printf("gamertag:     %s\ndisplay name: %s\nreal name:    %s\npicture:      %s\n",
                   mask(p.gamertag).c_str(), mask(p.display_name).c_str(), mask(p.real_name).c_str(),
                   p.picture_url.substr(0, p.picture_url.find('?')).c_str());
            auto img = http::get(p.picture_url + "&w=208&h=208&format=png");
            printf("picture fetch: HTTP %ld, %zu bytes, starts %02x %02x %02x %02x\n", img.status, img.body.size(),
                   img.body.size() > 3 ? (unsigned char) img.body[0] : 0, img.body.size() > 3 ? (unsigned char) img.body[1] : 0,
                   img.body.size() > 3 ? (unsigned char) img.body[2] : 0, img.body.size() > 3 ? (unsigned char) img.body[3] : 0);
            return 0;
        }

        std::unique_ptr<FileSink> file;  // only created for `stream`, so other commands leave no file
        struct NullSink : MediaSink {
            bool video_frame(const std::byte *, size_t, bool, uint32_t, uint64_t) override {
                return true;
            }
            bool audio_packet(const std::byte *, size_t, uint32_t, uint64_t) override { return true; }
        } null_sink;
        if (cmd == "stream") file = std::make_unique<FileSink>(out, out.substr(0, out.rfind('.')) + ".wav");
        MediaSink &sink = file ? static_cast<MediaSink &>(*file) : null_sink;
        StreamOptions opts;  // test switches: XS_OSNAME, XS_RES, XS_MAX_KBPS, XS_MAX_FPS
        if (const char *v = getenv("XS_OSNAME")) opts.os_name = v;
        if (const char *v = getenv("XS_RES")) sscanf(v, "%dx%d", &opts.width, &opts.height);
        if (const char *v = getenv("XS_MAX_KBPS")) opts.max_kbps = static_cast<unsigned>(atoi(v));
        if (const char *v = getenv("XS_MAX_FPS")) opts.max_fps = atoi(v);
        opts.on_status = [](const std::string &s) { LOGI("stream", "Status: %s", s.c_str()); };
        auto loaded = catalog.load(CatalogOffering::GamePass);
        if (!loaded) throw std::runtime_error(loaded.error().message_key);
        auto titles = *loaded;
        for (const auto &t : titles) LOGI("main", "Title: %s (%s)", t.name.c_str(), t.id.c_str());
        if (cmd == "titles") return 0;
        if (cmd != "stream") {
            fprintf(stderr, "Unknown command: %s\n", cmd.c_str());
            return 2;
        }
        if (title_id.empty()) {
            if (titles.empty()) throw std::runtime_error("No cloud titles found");
            title_id = titles[0].id;
        }

        Stream stream(auth_client, sink, opts);
        stream.start(title_id);
        auto t0 = std::chrono::steady_clock::now();
        while (!g_quit && stream.running() &&
               std::chrono::steady_clock::now() - t0 < std::chrono::seconds(seconds)) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        auto s = stream.stats();
        LOGI("main", "RESULT: %llu video frames (%llu keyframes, %.1f MB) in %.1fs = %.1f fps, %.1f Mbit/s; "
                     "%llu audio packets",
             (unsigned long long) s.video_frames, (unsigned long long) s.keyframes, s.video_bytes / 1e6, dt,
             s.video_frames / dt, s.video_bytes * 8 / dt / 1e6, (unsigned long long) s.audio_packets);
        if (file)
            LOGI("main", "audio: %llu samples decoded, %llu concealed, %llu errors",
                 (unsigned long long) file->audio().decoded(), (unsigned long long) file->audio().concealed(),
                 (unsigned long long) file->audio().errors());
        if (auto r = stream.recovery_stats())
            LOGI("main", "rtp: %llu packets, %llu missing, %llu recovered (%llu rtx), %llu lost, %llu nacks, %llu plis",
                 (unsigned long long) r->packets, (unsigned long long) r->missing, (unsigned long long) r->recovered,
                 (unsigned long long) r->rtx, (unsigned long long) r->lost, (unsigned long long) r->nacks,
                 (unsigned long long) r->plis);
        const char *rtt_prefix = s.rtt_valid ? "" : "n/a ";
        LOGI("main", "network: rtt %s%u ms, cap %u kbit/s (reason %d), gap max %u / p95 %u ms, jitter %u ms, "
                     "loss %u permille, queue %u/%u/%u",
             rtt_prefix, s.rtt_ms, s.effective_cap_kbps, static_cast<int>(s.cap_reason),
             s.window.max_gap_ms, s.window.p95_gap_ms, s.window.jitter_ms, s.window.loss_permille,
             s.reorder_buffer, s.pending_missing, s.frame_queue);
        stream.stop();
    } catch (const std::exception &e) {
        LOGE("main", "%s", e.what());
        return 1;
    }
    return 0;
}
