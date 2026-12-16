// webOS (TV) app: fullscreen SDL window, Xbox Cloud stream decoded by the TV's hardware via SS4S/NDL.
// Launched by webOS as bin/xcloud-native (appinfo "main") with launch-parameter JSON in argv[1].
// Tokens: $HOME/conf/tokens.json ($HOME is the app's directory, as Moonlight uses).
// Log: /tmp/xcloud-native.log. Screens: sign-in -> cloud titles -> session/queue -> stream.
#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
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

#include "adapters/diagnostics/local/diagnostics_local.hpp"
#include "adapters/diagnostics/local/diagnostics_protocol.hpp"
#include "adapters/input/virtual/virtual_input.hpp"
#include "adapters/ui/sdl/artwork.hpp"
#include "adapters/ui/sdl/i18n.hpp"
#include "adapters/ui/sdl/screens.hpp"
#include "adapters/ui/sdl/ui.hpp"
#include "adapters/transport/webrtc/audio_decoder.hpp"
#include "adapters/transport/webrtc/stream.hpp"
#include "adapters/transport/webrtc/stream_session_adapter.hpp"
#include "adapters/protocol/xbox/artwork_client.hpp"
#include "adapters/protocol/xbox/auth.hpp"
#include "adapters/protocol/xbox/catalog.hpp"
#include "adapters/protocol/xbox/http.hpp"
#include "adapters/protocol/xbox/xbox_protocol.hpp"
#include "adapters/input/evdev/gamepad_discovery.hpp"
#include "adapters/input/evdev/input_evdev.hpp"
#include "adapters/input/remote/remote_input.hpp"
#include "adapters/storage/file/file_storage.hpp"
#include "adapters/storage/file/settings_store.hpp"
#include "adapters/platform/posix/clock.hpp"
#include "adapters/platform/posix/log.hpp"
#include "adapters/platform/webos/sdl_window.hpp"
#include "adapters/platform/webos/ss4s_media_sink.hpp"
#include "adapters/platform/webos/webos_luna.hpp"
#include "adapters/platform/webos/webos_network.hpp"
#include "adapters/platform/webos/webos_platform.hpp"
#include "adapters/platform/webos/webos_screenshot.hpp"
#include "core/application/catalog_use_case.hpp"
#include "core/application/home_navigation.hpp"
#include "core/application/hud_format.hpp"
#include "core/application/navigation.hpp"
#include "core/application/session_use_case.hpp"
#include "core/application/settings.hpp"
#include "core/application/sign_in_use_case.hpp"
#include "core/application/ui_automation.hpp"
#include "core/domain/input.hpp"
#include "core/ports/artwork_port.hpp"
#include "core/ports/auth_port.hpp"
#include "core/ports/clock_port.hpp"
#include "core/ports/console_control_port.hpp"
#include "core/ports/diagnostics_port.hpp"
#include "core/ports/http_port.hpp"
#include "core/ports/media_ports.hpp"
#include "core/ports/storage_port.hpp"
#include "core/ports/window_port.hpp"
#include "ss4s.h"
#include "ss4s/module.h"

using namespace xs;
using namespace xs::webos;


namespace {

// Debug-only log sink: keeps stderr + on-screen ring behavior and mirrors sanitized records
// into the local diagnostics bridge when it is enabled.
class DebugLogSink : public ports::LogPort {
public:
    explicit DebugLogSink(diagnostics::LocalDiagnostics *diag) : diag_(diag) {}
    void log(ports::LogLevel level, const char *tag, const std::string &message) override {
        posix_log().log(level, tag, message);
        if (diag_) diag_->record_log(level, tag, message);
    }

private:
    diagnostics::LocalDiagnostics *diag_;
};

// Stable semantic slug for a Settings row (used by automation IDs).
std::string setting_slug(const std::string &label) {
    if (label == "Video quality") return "video_quality";
    if (label == "Frame rate") return "frame_rate";
    if (label == "Maximum bitrate") return "maximum_bitrate";
    if (label == "Video codec") return "video_codec";
    if (label == "Audio buffer") return "audio_buffer";
    if (label == "Stream language") return "stream_language";
    if (label == "Cloud region") return "cloud_region";
    if (label == "Prefer IPv6") return "prefer_ipv6";
    if (label == "Performance HUD") return "performance_hud";
    if (label == "Controllers") return "controllers";
    if (label == "Controller layout") return "controller_layout";
    if (label == "Controller deadzone") return "controller_deadzone";
    if (label == "Restore defaults") return "restore_defaults";
    if (label == "Sign out") return "sign_out";
    std::string out;
    for (unsigned char c : label) {
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
        else if (!out.empty() && out.back() != '_') out.push_back('_');
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? "row" : out;
}

}  // namespace

namespace {

void log_stats(ports::TransportPort &transport, ports::MediaSinkPort &sink) {
    auto s = transport.stats_snapshot();
    LOGD("stats", "received %llu frames (%llu key), decoded-fed %llu, feed errors %llu, audio %llu",
         (unsigned long long) s.video_frames, (unsigned long long) s.keyframes, (unsigned long long) sink.fed(),
         (unsigned long long) sink.errors(), (unsigned long long) s.audio_packets);
    const char *rtt_prefix = s.rtt_valid ? "" : "n/a ";
    LOGD("stats", "network: rtt %s%u ms, cap %u kbit/s (reason %d), gap max %u / p95 %u ms, jitter %u ms, "
                  "loss %u permille, rxbuf %u KiB",
         rtt_prefix, s.rtt_ms, s.effective_cap_kbps, static_cast<int>(s.cap_reason),
         s.window.max_gap_ms, s.window.p95_gap_ms, s.window.jitter_ms, s.window.loss_permille,
         s.receive_buffer_kib);
    LOGD("stats", "audio: %llu samples decoded, %llu concealed, %llu decode errors, %llu feed errors",
         (unsigned long long) sink.audio_decoded(), (unsigned long long) sink.audio_concealed(),
         (unsigned long long) sink.audio_decode_errors(), (unsigned long long) sink.audio_feed_errors());
    unsigned int ndl_remain = 0;
    int ndl_rc = ndl_audio_buffered(&ndl_remain);
    auto range = sink.take_buffer_range();
    LOGD("stats", "audio buffer now %.0f ms (rc=%d), range %.0f-%.0f ms over last 5 s; "
                  "feed rate %.1f samples/s; dropped %.0f ms in total",
         ndl_remain / 192.0, ndl_rc, range.first == ~0u ? 0 : range.first / 192.0, range.second / 192.0,
         sink.audio_feed_rate(), sink.audio_dropped() / 48.0);
    LOGD("stats", "rtp: %llu packets, %llu missing, %llu recovered (%llu rtx), %llu lost, %llu nacks, "
                  "%llu keyframe requests; queue %u/%u/%u",
         (unsigned long long) s.recovery.packets, (unsigned long long) s.recovery.missing,
         (unsigned long long) s.recovery.recovered, (unsigned long long) s.recovery.rtx,
         (unsigned long long) s.recovery.lost, (unsigned long long) s.recovery.nacks,
         (unsigned long long) s.recovery.plis, s.reorder_buffer, s.pending_missing, s.frame_queue);
}

// User settings, saved as conf/settings.json.
struct Settings : SettingsState {
    void load(ports::StoragePort &store) {
        auto loaded = store.load("settings.json");
        if (loaded && loaded->has_value()) storage::load_settings_text(**loaded, *this);
    }
    void save(ports::StoragePort &store) const {
        auto saved = store.save("settings.json", storage::save_settings_text(*this));
        if (!saved) LOGW("main", "Settings save failed: %s", saved.error().message_key.c_str());
    }
    std::string fps_label(bool modern) const {
        if (fps_mode == 1) return "60 fps";
        if (fps_mode == 2) return "30 fps";
        return std::string(i18n::tr("Auto")) + (modern ? " (60 fps)" : " (30 fps)");
    }
    std::string resolution_label(bool modern) const {
        if (resolution == 0) return std::string(i18n::tr("Auto")) + (modern ? " (1080p)" : " (720p)");
        if (resolution == 3) return i18n::tr("1080p HQ");
        return kResolutions[std::clamp(resolution, 1, 2)];
    }
    std::vector<screens::SettingRow> rows(bool modern, const std::string &current_region = "",
                                          const std::vector<std::string> &regions = {}) const {
        std::string b = kBitrates[bitrate] ? std::to_string(kBitrates[bitrate] / 1000) + " Mbit/s"
                                           : std::string(i18n::tr("Auto"));
        std::string region_value = i18n::tr("Auto");
        if (!region.empty()) region_value = region;
        else if (!current_region.empty()) region_value += " (" + current_region + ")";
        std::vector<screens::SettingRow> out = {
            {"Video quality", resolution_label(modern),
             "Auto picks 1080p on newer TVs and 720p on webOS 4. 1080p HQ requests the Tizen profile; some Xbox 360 titles may not support it.", false, ui::Icon::Display},
            {"Frame rate", fps_label(modern),
             "Auto uses this TV's maximum decoder rate: 60 fps on webOS 5+, 30 fps on webOS 4.", false, ui::Icon::Gauge},
            {"Maximum bitrate", b,
             "Auto uses up to 20 Mbit/s for capable 1080p60 (Wi-Fi starts at 15 and ramps when clean; Ethernet starts at 20), keeps 15 Mbit/s Ethernet / 12 Mbit/s Wi-Fi on legacy 720p30, and adapts to loss or stalls. Explicit caps win; Ethernet is recommended if Wi-Fi stutters.", false, ui::Icon::Signal},
            {"Video codec", kCodecLabels[std::clamp(codec_profile, 0, 2)],
             "Auto offers H.264 Main for 60 fps with Baseline fallback. Compatibility forces Baseline.", false, ui::Icon::Display},
            {"Audio buffer", std::to_string(kAudio[audio]) + " ms",
             "Raise it if you hear crackles; lower means less audio delay.", false, ui::Icon::Audio},
            {"Stream language", kLocales[std::clamp(locale, 0, kLocaleCount - 1)], "Language hint sent to the game stream.", false, ui::Icon::Globe},
            {"Cloud region", region_value,
             regions.empty() ? "Auto uses the closest Xbox region. Available regions load after sign-in."
                             : "Choose a cloud server region; Auto uses the closest region. Applies after refresh or next launch.",
             false, ui::Icon::Globe},
            {"Prefer IPv6", prefer_ipv6 ? "On" : "Off",
             "Try IPv6 server candidates first; IPv4 candidates stay available as fallback.", false, ui::Icon::Globe},
            {"Performance HUD", hud ? "On" : "Off",
             "Shows live fps, bitrate, cap, ping, codec, backend, region, delivery gap, jitter, loss and module-reported video lag while streaming.", false, ui::Icon::PictureInPicture},
            {"Controllers", "Manage",
             modern ? "View connected controllers; pair new ones in the TV's Bluetooth settings."
                    : "Scan and pair Bluetooth controllers directly from this app.",
             true, ui::Icon::Controller},
            {"Controller layout", kLayouts[layout],
             "Remap A/B or X/Y for streaming; PS4/PS5 controllers show PlayStation prompts automatically.", false, ui::Icon::Layout},
            {"Controller deadzone", kDeadzones[deadzone], "Ignore small stick movement near the center.", false, ui::Icon::Target}};
        out.push_back({"Restore defaults", "Reset", "Reset all settings to their recommended values.", true, ui::Icon::Reset});
        out.push_back({"Sign out", "Sign out", "Remove your Microsoft account from this TV.", true, ui::Icon::SignOut});
        return out;
    }
};

std::vector<screens::PairDevice> to_pair_devices(const std::vector<webos::BluetoothDevice> &in) {
    std::vector<screens::PairDevice> out;
    out.reserve(in.size());
    for (const auto &d : in) out.push_back({d.name, d.address, d.paired, d.connected});
    return out;
}

// Screens, and a worker thread for the slow parts (sign-in, profile, starting a session).
// The main thread owns SDL: it draws the current screen and handles the remote.
class App {
public:
    App(ports::AuthPort &auth, ports::ConsoleControlPort &console_control,
        application::SignInUseCase &sign_in, application::CatalogUseCase &catalog,
        application::SessionUseCase &session_use_case, StreamSessionAdapter &stream_adapter,
        ports::StoragePort &storage, ports::ClockPort &clock, ports::WindowPort &window, ports::HttpPort &http,
        ports::ArtworkPort &artwork, ports::MediaSinkPort &sink, ui::Ui &ui,
        diagnostics::LocalDiagnostics *diagnostics, VirtualInputSource *virtual_input,
        std::string platform_release)
        : auth_(auth), console_control_(console_control), sign_in_(sign_in), catalog_(catalog),
          session_use_case_(session_use_case),
          stream_adapter_(stream_adapter), storage_(storage), clock_(clock), window_(window), http_(http),
          sink_(sink), ui_(ui), diagnostics_(diagnostics), virtual_input_(virtual_input),
          platform_release_(std::move(platform_release)),
          art_(artwork, storage_.cache_path("titles.json"),
               g_modern_tv ? 48u * 1024u * 1024u : 20u * 1024u * 1024u) {
        settings_.load(storage_);
        auth_.set_preferred_region(settings_.region);
        last_refresh_ms_ = clock_.monotonic_ms();
        sync_controller_settings();
        apply_language();
        refresh_settings_rows();
        stream_adapter_.set_stream_observer([this](Stream *stream) { on_stream_created(stream); });
        art_.start();
        art_decode_stop_ = false;
        art_decode_thread_ = std::thread([this] { art_decode_loop(); });
    }
    ~App() {
        shutdown();
        if (avatar_) SDL_DestroyTexture(avatar_);
        for (auto &[k, t] : art_tex_) SDL_DestroyTexture(t);
        art_tex_.clear();
        art_.stop();
    }

    enum class Screen { SignIn, Busy, Home, Settings, Search, Pair, Streaming, Error };

    static const char *screen_id(Screen s) {
        switch (s) {
            case Screen::SignIn: return "signin";
            case Screen::Busy: return "busy";
            case Screen::Home: return "home";
            case Screen::Settings: return "settings";
            case Screen::Search: return "search";
            case Screen::Pair: return "pair";
            case Screen::Streaming: return "streaming";
            case Screen::Error: return "error";
        }
        return "unknown";
    }

    // Sign in if needed, then load the profile and consoles and show the start screen.
    void load_home() {
        run([this] { job_home(); }, sign_in_.has_session() ? "Loading your profile" : "");
        on_error_ok_ = [this] { load_home(); };
        on_error_back_ = [this] { quit_ = true; };
    }

    // Dev-bridge panic/stop: drop virtual input, cancel a busy job, or end a live session safely.
    void panic() {
        release_pad();
        if (current() == Screen::Busy) {
            std::lock_guard<std::mutex> lock(m_);
            cancel_ = true;
            if (stream_) stream_->cancel();
            busy_title_ = "Cancelling\xE2\x80\xA6";
            busy_detail_.clear();
            after_cancel_ = true;
        } else if (stream_) {
            stop_stream();
            set_screen(Screen::Home);
            request_refresh();
            last_stats_ = std::chrono::steady_clock::now();
        }
        if (diagnostics_) diagnostics_->record_event({"marker", "panic", "released input and stopped active session"});
        LOGW("main", "Diagnostics panic: automation stopped");
    }

    // Queued by the local bridge poll; completed in draw() while the frame is rendered.
    void request_ui_screenshot(std::function<void(diagnostics::DiagnosticImage, std::string)> done) {
        if (pending_ui_screenshot_) {
            done({}, "another UI screenshot is already pending");
            return;
        }
        pending_ui_screenshot_ = std::move(done);
    }

    // Full TV/NDL composite capture via webOS executeOneShot when available. Refuses screens
    // that can expose credentials, account chips, device addresses or raw log panels.
    diagnostics::DiagnosticImage capture_full_screenshot(std::string &error) {
        Screen cur = Screen::Busy;
        bool log_visible = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            cur = screen_;
            log_visible = (cur == Screen::Busy && busy_show_log_) || (cur == Screen::Error && err_show_log_);
        }
        if (cur == Screen::SignIn) {
            error = "sign-in screen contains a device code/QR and is not capturable; use sanitized state/logs";
            return {};
        }
        if (cur == Screen::Home) {
            error = "Home shows the account chip; use UI readback (account chip masked) or capture Settings/Search/Streaming";
            return {};
        }
        if (cur == Screen::Pair) {
            error = "pairing screen shows controller device addresses; use sanitized state/logs instead";
            return {};
        }
        if (log_visible || (cur == Screen::Streaming && settings_.logs != 0)) {
            error = "log overlay is visible and raw debug logs may contain private endpoints; disable the log overlay";
            return {};
        }
        diagnostics::DiagnosticImage img;
        img.mode = "full";
        img.mime = "image/png";
        if (!webos::capture_screen_composite(img.bytes, error)) return img;
        diagnostics::png_dimensions(img.bytes, img.width, img.height);
        img.note = "webOS capture service composite (SCREEN_WITH_SOURCE_VIDEO); verify NDL plane on the dev TV and "
                   "redact before publishing";
        return img;
    }

    // Sanitized state snapshot for the dev bridge (contains no tokens, codes, emails, gamertag or IPs).
    ports::DiagnosticState build_diagnostics_state() {
        ports::DiagnosticState st;
        std::lock_guard<std::mutex> lock(m_);
        auto screen_name = [](Screen s) -> std::string {
            switch (s) {
                case Screen::SignIn: return "signin";
                case Screen::Busy: return "busy";
                case Screen::Home: return "home";
                case Screen::Settings: return "settings";
                case Screen::Search: return "search";
                case Screen::Pair: return "pair";
                case Screen::Streaming: return "streaming";
                case Screen::Error: return "error";
            }
            return "unknown";
        };
        st.screen = screen_name(screen_);
        st.busy = screen_ == Screen::Busy;
        st.loading = st.busy;
        if (st.busy) {
            st.busy_title = busy_title_;
            st.busy_detail = busy_detail_;
        }
        st.has_error = screen_ == Screen::Error;
        if (st.has_error) {
            st.error_title = err_title_;
            st.error_message = err_msg_;
            st.error_ok_label = err_ok_label_;
        }
        st.idle = job_finished_.load() && screen_ != Screen::Busy && !after_cancel_;

        auto add_action = [&](const std::string &id, const std::string &label, const std::string &kind,
                              bool selected, bool focused) {
            ports::DiagnosticActionView a;
            a.id = id;
            a.label = label;
            a.kind = kind;
            a.selected = selected;
            a.focused = focused;
            st.actions.push_back(std::move(a));
        };
        auto tab_label = [](int i) -> std::string {
            static const char *const names[] = {"Cloud", "Consoles", "Settings"};
            return i18n::tr(names[std::clamp(i, 0, 2)]);
        };
        auto tab_slug = [](int i) -> std::string {
            static const char *const slugs[] = {"cloud", "consoles", "settings"};
            return slugs[std::clamp(i, 0, 2)];
        };
        auto filter_label = [](int i) -> std::string {
            static const char *const names[] = {"Recently played", "All games", "Game Pass", "Free to play", "Owned"};
            return i18n::tr(names[std::clamp(i, 0, 4)]);
        };
        auto filter_slug = [](int i) -> std::string {
            static const char *const slugs[] = {"recent", "all", "game_pass", "free_to_play", "owned"};
            return slugs[std::clamp(i, 0, 4)];
        };
        auto add_tabs = [&]() {
            for (int i = 0; i < 3; i++) {
                std::string id = std::string("tab:") + tab_slug(i);
                bool focused = home_.focus == -2 && home_.tab_cursor == i;
                add_action(id, tab_label(i), "tab", home_.tab == i, focused);
            }
        };
        auto add_dialog = [&](const std::string &confirm_label, int dialog_focus) {
            std::string confirm = i18n::tr(confirm_label.c_str());
            std::string cancel = i18n::tr("Cancel");
            add_action("dialog:confirm", confirm, "dialog", dialog_focus == 0, dialog_focus == 0);
            add_action("dialog:cancel", cancel, "dialog", dialog_focus == 1, dialog_focus == 1);
            st.focus.kind = "dialog";
            st.focus.id = dialog_focus == 0 ? "dialog:confirm" : "dialog:cancel";
            st.focus.label = dialog_focus == 0 ? confirm : cancel;
            st.focus.path = st.screen + "/dialog/" + st.focus.id;
        };

        if (screen_ == Screen::Home) {
            if (home_confirm_ != 0) {
                st.modal = "home_quit";
                add_dialog("Quit", home_dialog_focus_);
            } else {
                add_tabs();
                if (home_.tab == 0) {
                    std::string search_label = home_.search_query.empty()
                                                   ? std::string(i18n::tr("Search games"))
                                                   : std::string(i18n::tr("Search")) + ": " + home_.search_query;
                    add_action("search:open", search_label, "search", false, home_.focus == -5);
                    for (int i = 0; i < 5; i++)
                        add_action(std::string("filter:") + filter_slug(i), filter_label(i), "filter",
                                   home_.filter == i, home_.focus == -3 && home_.filter == i);
                    int n = static_cast<int>(titles_.size());
                    int grid_focus = home_.focus >= 1 ? home_.focus : std::max(1, home_.saved_grid_focus);
                    int focus_idx = (grid_focus >= 1 && grid_focus <= n) ? grid_focus - 1 : -1;
                    int page = focus_idx >= 0 ? focus_idx / screens::kTitlesPerPage : 0;
                    int start = page * screens::kTitlesPerPage;
                    int count = std::max(0, std::min(n - start, screens::kTitlesPerPage));
                    for (int local = 0; local < count; local++) {
                        int i = start + local;
                        const Game &t = titles_[static_cast<size_t>(i)];
                        std::string label = t.name.empty() ? t.id : t.name;
                        add_action("title:" + t.id, label, "title", home_.focus == i + 1,
                                   home_.focus == i + 1);
                    }
                    int show_consoles = std::min(static_cast<int>(consoles_.size()), 3);
                    for (int i = 0; i < show_consoles; i++) {
                        const Console &c = consoles_[static_cast<size_t>(i)];
                        bool focused = home_.focus == -4 && home_.console_card_focus == i;
                        add_action("console:" + std::to_string(i), c.name.empty() ? "Xbox" : c.name,
                                   "console_quick", focused, focused);
                    }
                    st.focus.path = "home/cloud";
                    if (home_.focus == -2) {
                        int cursor = std::clamp(home_.tab_cursor, 0, 2);
                        st.focus.kind = "tab";
                        st.focus.id = std::string("tab:") + tab_slug(cursor);
                        st.focus.label = tab_label(cursor);
                        st.focus.path = "home/tabs/" + st.focus.id;
                    } else if (home_.focus == -5) {
                        st.focus.kind = "search";
                        st.focus.id = "search:open";
                        st.focus.label = search_label;
                        st.focus.path = "home/cloud/search";
                    } else if (home_.focus == -3) {
                        st.focus.kind = "filter";
                        st.focus.id = std::string("filter:") + filter_slug(home_.filter);
                        st.focus.label = filter_label(home_.filter);
                        st.focus.path = "home/cloud/filters/" + st.focus.id;
                    } else if (home_.focus == -4) {
                        int i = std::clamp(home_.console_card_focus, 0, std::max(0, static_cast<int>(consoles_.size()) - 1));
                        st.focus.kind = "console";
                        st.focus.id = "console:" + std::to_string(i);
                        st.focus.label = i < static_cast<int>(consoles_.size()) && !consoles_[static_cast<size_t>(i)].name.empty()
                                             ? consoles_[static_cast<size_t>(i)].name
                                             : "Xbox";
                        st.focus.path = "home/cloud/consoles/" + st.focus.id;
                    } else if (home_.focus >= 1 && home_.focus <= n) {
                        const Game &t = titles_[static_cast<size_t>(home_.focus - 1)];
                        st.focus.kind = "title";
                        st.focus.id = "title:" + t.id;
                        st.focus.label = t.name.empty() ? t.id : t.name;
                        st.focus.path = "home/cloud/grid/" + st.focus.id;
                    } else {
                        st.focus.kind = "none";
                        st.focus.path = "home/cloud";
                    }
                } else {
                    int n = static_cast<int>(consoles_.size());
                    int focus_idx = home_.focus >= 1 ? home_.focus - 1 : -1;
                    int show = std::min(n, 5);
                    int start = 0;
                    if (focus_idx >= show && show > 0)
                        start = std::clamp(focus_idx - (show - 1) / 2, 0, std::max(0, n - show));
                    for (int s = 0; s < show; s++) {
                        int i = start + s;
                        const Console &c = consoles_[static_cast<size_t>(i)];
                        add_action("console:" + std::to_string(i), c.name.empty() ? "Xbox" : c.name,
                                   "console", home_.focus == i + 1, focus_idx == i);
                    }
                    st.focus.path = "home/consoles";
                    if (home_.focus == -2) {
                        int cursor = std::clamp(home_.tab_cursor, 0, 2);
                        st.focus.kind = "tab";
                        st.focus.id = std::string("tab:") + tab_slug(cursor);
                        st.focus.label = tab_label(cursor);
                        st.focus.path = "home/tabs/" + st.focus.id;
                    } else if (home_.focus >= 1 && home_.focus <= n) {
                        const Console &c = consoles_[static_cast<size_t>(home_.focus - 1)];
                        st.focus.kind = "console";
                        st.focus.id = "console:" + std::to_string(home_.focus - 1);
                        st.focus.label = c.name.empty() ? "Xbox" : c.name;
                        st.focus.path = "home/consoles/grid/" + st.focus.id;
                    } else {
                        st.focus.kind = "none";
                    }
                }
            }
        } else if (screen_ == Screen::Settings) {
            if (settings_confirm_action_ != 0) {
                st.modal = settings_confirm_action_ == 1 ? "settings_sign_out" : "settings_restore_defaults";
                add_dialog(settings_confirm_action_ == 1 ? "Sign out" : "Reset", settings_dialog_focus_);
            } else if (!settings_rows_.empty()) {
                int focus = std::clamp(settings_focus_, 0, static_cast<int>(settings_rows_.size()) - 1);
                for (int i = 0; i < static_cast<int>(settings_rows_.size()); i++) {
                    const auto &row = settings_rows_[static_cast<size_t>(i)];
                    add_action("setting:" + setting_slug(row.label), i18n::tr(row.label.c_str()),
                               row.action ? "action" : "setting", i == focus, i == focus);
                }
                const auto &row = settings_rows_[static_cast<size_t>(focus)];
                st.focus.kind = "setting";
                st.focus.id = "setting:" + setting_slug(row.label);
                st.focus.label = i18n::tr(row.label.c_str());
                st.focus.path = "settings/rows/" + st.focus.id;
            } else {
                st.focus.kind = "none";
                st.focus.path = "settings";
            }
        } else if (screen_ == Screen::Search) {
            auto rows = screens::keyboard_rows();
            int flat = 0;
            std::string focused_key_label;
            for (const auto &row : rows) {
                for (const auto &key : row) {
                    bool focused = search_.result_focus < 0 && flat == search_.key_focus;
                    std::string shown = key;
                    if (key == "SPACE") shown = i18n::tr("Space");
                    else if (key == "CLEAR") shown = i18n::tr("Clear");
                    else if (key == "SEARCH") shown = i18n::tr("Search");
                    else if (key == "DEL") shown = i18n::tr("Del");
                    add_action("key:" + key, shown, "key", focused, focused);
                    if (focused) focused_key_label = shown;
                    flat++;
                }
            }
            int n = static_cast<int>(search_.results.size());
            int pages = std::max(1, (n + screens::kSearchVisible - 1) / screens::kSearchVisible);
            int page = search_.result_focus >= 0
                           ? search_.result_focus / screens::kSearchVisible
                           : std::clamp(search_.result_page, 0, pages - 1);
            int start = page * screens::kSearchVisible;
            int count = std::max(0, std::min(n - start, screens::kSearchVisible));
            for (int local = 0; local < count; local++) {
                int i = start + local;
                const auto &r = search_.results[static_cast<size_t>(i)];
                add_action("result:" + r.game_id, r.name.empty() ? r.game_id : r.name, "result",
                           search_.result_focus == i, search_.result_focus == i);
            }
            st.search_query = search_.query;
            st.search_results = n;
            st.search_result_page = page;
            if (search_.result_focus >= 0 && search_.result_focus < n) {
                const auto &r = search_.results[static_cast<size_t>(search_.result_focus)];
                st.focus.kind = "result";
                st.focus.id = "result:" + r.game_id;
                st.focus.label = r.name.empty() ? r.game_id : r.name;
                st.focus.path = "search/results/" + st.focus.id;
            } else if (!focused_key_label.empty()) {
                std::string key_id;
                flat = 0;
                for (const auto &row : rows)
                    for (const auto &key : row) {
                        if (flat == search_.key_focus) key_id = key;
                        flat++;
                    }
                st.focus.kind = "key";
                st.focus.id = "key:" + key_id;
                st.focus.label = focused_key_label;
                st.focus.path = "search/keyboard/" + st.focus.id;
            } else {
                st.focus.kind = "none";
                st.focus.path = "search";
            }
        } else if (screen_ == Screen::Pair) {
            st.pair_can_pair = pair_state_.can_pair;
            st.pair_scanning = pair_state_.scanning;
            st.pair_busy = pair_state_.busy;
            st.pair_paired = pair_state_.paired.size();
            st.pair_devices = pair_state_.devices.size();
            st.pair_status = pair_state_.status;
            if (pair_state_.confirm_unpair) {
                st.modal = "pair_unpair";
                add_dialog("Unpair", pair_state_.confirm_focus);
            } else if (pair_state_.can_pair) {
                int paired_n = static_cast<int>(pair_state_.paired.size());
                int disc_n = static_cast<int>(pair_state_.devices.size());
                int total = 1 + paired_n + disc_n;
                int focus = std::clamp(pair_state_.focus, 0, std::max(0, total - 1));
                add_action("pair:scan", i18n::tr(pair_state_.scanning ? "Scanning" : "Scan for controllers"),
                           "action", focus == 0, focus == 0);
                for (int i = 0; i < paired_n; i++) {
                    const auto &d = pair_state_.paired[static_cast<size_t>(i)];
                    add_action("pair:paired:" + std::to_string(i), d.name, "pair_row", focus == 1 + i,
                               focus == 1 + i);
                }
                for (int i = 0; i < disc_n; i++) {
                    const auto &d = pair_state_.devices[static_cast<size_t>(i)];
                    add_action("pair:device:" + std::to_string(i), d.name, "pair_row", focus == 1 + paired_n + i,
                               focus == 1 + paired_n + i);
                }
                st.focus.kind = "pair_row";
                st.focus.id = focus == 0 ? "pair:scan"
                                         : (focus <= paired_n ? "pair:paired:" + std::to_string(focus - 1)
                                                              : "pair:device:" + std::to_string(focus - 1 - paired_n));
                st.focus.label = focus == 0 ? i18n::tr("Scan for controllers") : "";
                for (const auto &a : st.actions)
                    if (a.id == st.focus.id) st.focus.label = a.label;
                st.focus.path = "pair/" + st.focus.id;
            } else {
                st.focus.kind = "none";
                st.focus.path = "pair";
            }
        } else if (screen_ == Screen::Busy) {
            st.focus.kind = "none";
            st.focus.path = "busy";
            add_action("action:cancel", i18n::tr("Cancel"), "action", false, false);
        } else if (screen_ == Screen::Error) {
            std::string ok = err_ok_label_.empty() ? "Try again" : err_ok_label_;
            add_action("action:ok", i18n::tr(ok.c_str()), "action", true, true);
            add_action("action:back", i18n::tr("Back"), "action", false, false);
            st.focus.kind = "action";
            st.focus.id = "action:ok";
            st.focus.label = i18n::tr(ok.c_str());
            st.focus.path = "error/action:ok";
        } else if (screen_ == Screen::SignIn) {
            st.signin_waiting = true;
            st.signin_code_ready = !signin_.code.empty();
            st.signin_seconds_left = std::max(
                0, static_cast<int>(std::chrono::duration<double>(code_deadline_ - std::chrono::steady_clock::now()).count()));
            st.signin_error = signin_.error;
            add_action("action:back", i18n::tr("Exit"), "action", false, false);
            st.focus.kind = "none";
            st.focus.path = "signin";
        } else if (screen_ == Screen::Streaming) {
            if (menu_open_) {
                st.stream.menu_open = true;
                static const char *const ids[] = {"menu:resume", "menu:pip", "menu:hud", "menu:logs",
                                                  "menu:end_session", "menu:restart_console", "menu:quit_app"};
                static const char *const labels[] = {"Resume", "Browse while playing", "Performance HUD",
                                                     "Session logs", "End session", "Restart Xbox", "Quit app"};
                auto item_at = [&](int i) { return stream_kind_cloud_ && i >= 5 ? i + 1 : i; };
                const int menu_count = stream_kind_cloud_ ? 6 : 7;
                if (stream_confirm_ != 0) {
                    st.modal = stream_confirm_ == 1 ? "stream_end_session"
                             : stream_confirm_ == 2 ? "stream_quit_app" : "stream_restart_console";
                    add_dialog(stream_confirm_ == 1 ? "End" : stream_confirm_ == 2 ? "Quit" : "Restart",
                               stream_dialog_focus_);
                } else {
                    for (int i = 0; i < menu_count; i++) {
                        const int k = item_at(i);
                        add_action(ids[k], i18n::tr(labels[k]), "menu", i == menu_focus_, i == menu_focus_);
                    }
                    int focus = std::clamp(menu_focus_, 0, menu_count - 1);
                    const int k = item_at(focus);
                    st.focus.kind = "menu";
                    st.focus.id = ids[k];
                    st.focus.label = i18n::tr(labels[k]);
                    st.focus.path = "streaming/menu/" + st.focus.id;
                }
            } else {
                st.focus.kind = "none";
                st.focus.path = "streaming";
            }
        }

        auto &sv = st.settings;
        sv.resolution = settings_.resolution;
        sv.fps_mode = settings_.fps_mode;
        sv.bitrate = settings_.bitrate;
        sv.audio = settings_.audio;
        sv.locale = settings_.locale;
        sv.hud = settings_.hud;
        sv.layout = settings_.layout;
        sv.deadzone = settings_.deadzone;
        sv.logs = settings_.logs;
        sv.codec_profile = settings_.codec_profile;
        sv.prefer_ipv6 = settings_.prefer_ipv6;
        sv.resolution_label = settings_.resolution_label(g_modern_tv);
        sv.fps_label = settings_.fps_label(g_modern_tv);
        int bi = std::clamp(settings_.bitrate, 0, Settings::kBitrateCount - 1);
        sv.bitrate_label = Settings::kBitrates[bi] ? std::to_string(Settings::kBitrates[bi] / 1000) + " Mbit/s"
                                                   : std::string(i18n::tr("Auto"));
        sv.audio_label = std::to_string(Settings::kAudio[std::clamp(settings_.audio, 0, Settings::kAudioCount - 1)]) + " ms";
        sv.locale_label = Settings::kLocales[std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1)];
        sv.codec_label = Settings::kCodecLabels[std::clamp(settings_.codec_profile, 0, 2)];
        sv.layout_label = Settings::kLayouts[std::clamp(settings_.layout, 0, 3)];
        sv.deadzone_label = Settings::kDeadzones[std::clamp(settings_.deadzone, 0, 3)];
        sv.region = settings_.region;

        auto &stv = st.stream;
        stv.active = stream_ != nullptr;
        stv.streaming_screen = screen_ == Screen::Streaming;
        stv.menu_open = menu_open_;
        stv.pip = session_overlay_ && stream_ != nullptr;
        stv.pip_live = pip_live_;
        stv.pip_paused = pip_paused_;
        stv.background = session_use_case_.background();
        stv.cloud = stream_kind_cloud_;
        stv.item = stream_desc_;
        stv.width = stream_width_.load();
        stv.height = stream_height_.load();
        stv.max_fps = settings_.effective_fps(g_modern_tv);
        if (stream_) {
            StreamStats stats = stream_adapter_.stats_snapshot();
            stv.region = stats.region;
            stv.video_frames = stats.video_frames;
            stv.video_bytes = stats.video_bytes;
            stv.keyframes = stats.keyframes;
            stv.audio_packets = stats.audio_packets;
            stv.decoded_frames = sink_.fed();
            stv.decode_errors = sink_.errors();
            stv.audio_dropped_samples = sink_.audio_dropped();
            stv.audio_feed_errors = sink_.audio_feed_errors();
            stv.bitrate_cap_kbps = stats.effective_cap_kbps;
            stv.codec = stats.video_codec;
            stv.rtp_packets = stats.recovery.packets;
            stv.rtp_lost = stats.recovery.lost;
            stv.rtp_recovered = stats.recovery.recovered;
            stv.rtp_nacks = stats.recovery.nacks;
            stv.rtp_plis = stats.recovery.plis;
        }

        auto &iv = st.input;
        iv.capabilities = {"up", "down", "left", "right", "confirm", "back", "exit", "menu", "page_up",
                           "page_down", "tab", "filter", "pointer_move", "pointer_click"};
        iv.physical_gamepad = pad_present_;
        iv.pad_name = pad_name_;
        iv.pointer_active = pointer_active_;
        iv.pointer_visible = cursor_shown_;
        iv.pointer_x = pointer_x_;
        iv.pointer_y = pointer_y_;
        iv.virtual_input = virtual_input_ != nullptr;
        iv.pending_virtual = virtual_input_ ? virtual_input_->pending() : 0;

        st.webos_release = platform_release_;
        st.modern_tv = g_modern_tv;
        st.cloudgame_capable = g_cloudgame_capable;
        return st;
    }

    // One pass of the main loop: input, stream housekeeping, drawing. False when the app should exit.
    bool tick(double t) {
        if (diagnostics_) diagnostics_->poll();
        bool streaming_screen = current() == Screen::Streaming;
        if (streaming_screen != cloudgame_on_) {
            window_.set_gamepad_exclusive(streaming_screen);
            cloudgame_on_ = streaming_screen;
        }
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) return false;
            if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_LEAVE) {
                clear_pointer_hover();
                if (cursor_shown_) {
                    SDL_ShowCursor(SDL_DISABLE);
                    cursor_shown_ = false;
                }
                continue;
            }
            if (e.type == SDL_MOUSEMOTION) {
                set_pointer_from_window(e.motion.x, e.motion.y, e.motion.windowID);
                continue;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
                set_pointer_from_window(e.button.x, e.button.y, e.button.windowID);
                int hit = ui_.hit_at(pointer_x_, pointer_y_);
                if (hit) dispatch_pointer(hit);
                continue;
            }
            if (e.type != SDL_KEYDOWN && e.type != SDL_KEYUP) continue;
            if (current() == Screen::Streaming && !menu_open_) {
                stream_key(e.key, e.type == SDL_KEYDOWN);
                continue;
            }
            if (e.type != SDL_KEYDOWN) continue;
            clear_pointer_hover();
            last_input_pad_ = false;
            last_input_ps_ = false;
            LOGI("input", "Key scancode %d", e.key.keysym.scancode);
            on_key(remote::classify(e.key));
        }
        if (cursor_shown_ && std::chrono::steady_clock::now() - last_pointer_move_ > std::chrono::seconds(3)) {
            clear_pointer_hover();
            SDL_ShowCursor(SDL_DISABLE);
            cursor_shown_ = false;
        }
        if (quit_) return false;
        if (virtual_input_) {
            std::vector<ports::InputEvent> events = virtual_input_->poll();
            for (const auto &ev : events) dispatch_virtual_input(ev);
            if (quit_) return false;
        }
        drain_pad_ui();
        if (session_overlay_ && stream_ && !pip_paused_ && sink_.take_pip_failure()) {
            pip_paused_ = true;
            pip_live_ = false;
            sink_.set_background(true);
            session_use_case_.set_background(true);
            LOGW("main", "NDL video plane cannot resize; pausing stream while browsing");
        }
        bool in_stream = current() == Screen::Streaming;
        bool over_session = !in_stream && session_overlay_ && stream_;
        if (in_stream || over_session) {
            if (in_stream) flush_releases();
            watch_stream();
            if (in_stream && current() == Screen::Streaming) maybe_controller_menu();
        }
        if (current() == Screen::Home) maybe_refresh();
        if (current() != Screen::Streaming) update_art();
        draw(current(), t);
        if (diagnostics_) {
            Screen cur = current();
            std::string sid = screen_id(cur);
            if (sid != last_diag_screen_) {
                last_diag_screen_ = sid;
                diagnostics_->record_event({"screen", sid, ""});
            }
        }
        return true;
    }

    bool streaming() {
        std::lock_guard<std::mutex> lock(m_);
        return screen_ == Screen::Streaming;
    }

    void set_pointer_logical(int lx, int ly) {
        int lw = ui_.width(), lh = ui_.height();
        pointer_x_ = std::clamp(lx, 0, lw - 1);
        pointer_y_ = std::clamp(ly, 0, lh - 1);
        pointer_active_ = true;
        last_pointer_move_ = std::chrono::steady_clock::now();
        ui_.set_pointer(pointer_x_, pointer_y_, true);
        if (!cursor_shown_) {
            SDL_ShowCursor(SDL_ENABLE);
            cursor_shown_ = true;
        }
    }

    void set_pointer_from_window(int wx, int wy, Uint32 window_id) {
        int ww = 0, wh = 0;
        if (SDL_Window *win = SDL_GetWindowFromID(window_id)) SDL_GetWindowSize(win, &ww, &wh);
        int lw = ui_.width(), lh = ui_.height();
        int lx = ww > 0 ? std::clamp(wx * lw / ww, 0, lw - 1) : wx;
        int ly = wh > 0 ? std::clamp(wy * lh / wh, 0, lh - 1) : wy;
        set_pointer_logical(lx, ly);
    }

    // Magic Remote / mouse click path shared by real pointer events and virtual pointer automation.
    void click_pointer_logical(int lx, int ly) {
        set_pointer_logical(lx, ly);
        int hit = ui_.hit_at(pointer_x_, pointer_y_);
        if (hit) dispatch_pointer(hit);
    }

    void click_hit_target(int hit_id) {
        int cx = 0, cy = 0;
        if (!ui_.hit_center(hit_id, cx, cy)) return;
        set_pointer_logical(cx, cy);
        int hit = ui_.hit_at(pointer_x_, pointer_y_);
        if (hit == hit_id) dispatch_pointer(hit);
    }

    // Streaming remote buttons go through the same production gamepad path as stream_key().
    void virtual_stream_action(UiAction action) {
        if (action == UiAction::Exit || action == UiAction::Menu) {
            LOGI("input", "Virtual stream menu");
            release_pad();
            std::lock_guard<std::mutex> lock(m_);
            menu_open_ = true;
            menu_focus_ = 0;
            stream_confirm_ = 0;
            stream_dialog_focus_ = 1;
            sync_stream_gamepads_locked(false);
            return;
        }
        uint16_t bit = 0;
        switch (action) {
            case UiAction::Up: bit = GamepadButton::kUp; break;
            case UiAction::Down: bit = GamepadButton::kDown; break;
            case UiAction::Left: bit = GamepadButton::kLeft; break;
            case UiAction::Right: bit = GamepadButton::kRight; break;
            case UiAction::Confirm: bit = GamepadButton::kA; break;
            case UiAction::Back: bit = GamepadButton::kB; break;
            case UiAction::PageUp: bit = GamepadButton::kMenu; break;
            case UiAction::PageDown: bit = GamepadButton::kView; break;
            default: return;
        }
        auto now = std::chrono::steady_clock::now();
        pending_release_ &= static_cast<uint16_t>(~bit);
        pressed_at_[__builtin_ctz(bit)] = now;
        set_pad(static_cast<uint16_t>(pad_buttons_ | bit));
        pending_release_ |= bit;
    }

    void dispatch_virtual_input(const ports::InputEvent &ev) {
        using Kind = ports::InputEvent::Kind;
        if (ev.kind == Kind::PointerMove) {
            set_pointer_logical(ev.x, ev.y);
            return;
        }
        if (ev.kind == Kind::PointerClick) {
            click_pointer_logical(ev.x, ev.y);
            return;
        }
        if (ev.kind == Kind::SemanticClick) {
            click_hit_target(ev.hit_id);
            return;
        }
        if (ev.kind != Kind::RemoteAction) return;
        UiAction action = ev.action;
        if (action == UiAction::None) return;
        if (current() == Screen::Streaming && !menu_open_) {
            virtual_stream_action(action);
            return;
        }
        clear_pointer_hover();
        last_input_pad_ = false;
        last_input_ps_ = false;
        on_key(action);
    }

    // D-pad/gamepad navigation must own the highlight: drop any hovering pointer visual.
    void clear_pointer_hover() {
        if (!pointer_active_) return;
        pointer_active_ = false;
        ui_.set_pointer(pointer_x_, pointer_y_, false);
    }

    void refresh_settings_rows() {
        settings_rows_ = settings_.rows(g_modern_tv, auth_.selected_cloud_region(), auth_.cloud_regions());
    }

    // Caller holds m_: keep the physical pad mask stable for the session; only active gameplay
    // forwards live states, while UI focus or focus transitions report neutral states.
    void sync_stream_gamepads_locked(bool live = true) {
        if (!stream_) return;
        GamepadState arr[4];
        bool forward_live = live && screen_ == Screen::Streaming && !menu_open_;
        uint8_t mask = application::gamepad_stream_report(pads_, pads_mask_, forward_live, arr);
        stream_->set_gamepads(arr, mask);
    }

    void on_stream_created(Stream *stream) {
        std::lock_guard<std::mutex> lock(m_);
        stream_ = stream;
        if (pads_mask_) sync_stream_gamepads_locked();
    }

    void request_refresh() { last_refresh_ms_ = clock_.monotonic_ms() - 60000; }

    struct DecodedArt {
        std::string key;
        int w = 0, h = 0;
        std::vector<uint8_t> rgba;
    };

    void art_decode_loop() {
        for (;;) {
            ImageResult job;
            {
                std::unique_lock<std::mutex> lock(art_decode_mutex_);
                art_decode_cv_.wait(lock, [this] { return art_decode_stop_ || !art_decode_in_.empty(); });
                if (art_decode_stop_ && art_decode_in_.empty()) break;
                job = std::move(art_decode_in_.front());
                art_decode_in_.pop_front();
            }
            if (!job.ok || job.bytes.empty()) continue;
            ui::DecodedImage im = ui::decode_image(job.bytes);
            if (im.rgba.empty()) continue;
            std::lock_guard<std::mutex> lock(art_decode_mutex_);
            // Main thread uploads one texture per frame; bound the decoded backlog on legacy TVs.
            if (art_decode_out_.size() >= 12) {
                art_.release_image(art_decode_out_.front().key);
                art_decode_out_.pop_front();
                art_req_dirty_ = true;
            }
            art_decode_out_.push_back({job.key, im.width, im.height, std::move(im.rgba)});
        }
    }

    void stop_art_decoder() {
        {
            std::lock_guard<std::mutex> lock(art_decode_mutex_);
            art_decode_stop_ = true;
        }
        art_decode_cv_.notify_all();
        if (art_decode_thread_.joinable()) art_decode_thread_.join();
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        art_decode_in_.clear();
        art_decode_out_.clear();
    }

    // Starts the raw-evdev multi-gamepad adapter (up to 4 pads for local co-op; webOS event-only pads).
    void start_gamepads() {
        evdev_.start([this](int index, const GamepadState &raw, bool present, const std::string &name) {
            if (index < 0 || index >= 4) return;
            std::vector<UiAction> ui_keys;
            {
                std::lock_guard<std::mutex> lock(m_);
                bool was_present = (pads_mask_ & (1u << index)) != 0;
                bool changed = was_present != present;
                GamepadState p = raw;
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
                    pads_[index] = GamepadState{};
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
                sync_stream_gamepads_locked();
                if (changed) LOGI("input", "Gamepad %d %s (%s)", index, present ? "connected" : "disconnected",
                                  name.c_str());
                uint16_t ui_buttons =
                    (p.buttons & ~(GamepadButton::kUp | GamepadButton::kDown | GamepadButton::kLeft | GamepadButton::kRight)) | ui_direction_bits(p);
                uint16_t pressed = present ? (ui_buttons & ~prev_pad_buttons_[index]) : 0;
                prev_pad_buttons_[index] = present ? ui_buttons : 0;
                if (present && pressed && !(screen_ == Screen::Streaming && !menu_open_)) {
                    if (pressed & GamepadButton::kUp) ui_keys.push_back(UiAction::Up);
                    if (pressed & GamepadButton::kDown) ui_keys.push_back(UiAction::Down);
                    if (pressed & GamepadButton::kLeft) ui_keys.push_back(UiAction::Left);
                    if (pressed & GamepadButton::kRight) ui_keys.push_back(UiAction::Right);
                    if (pressed & GamepadButton::kA) ui_keys.push_back(UiAction::Confirm);
                    if (pressed & GamepadButton::kB) ui_keys.push_back(UiAction::Back);
                    if (pressed & GamepadButton::kLB) ui_keys.push_back(UiAction::PageUp);
                    if (pressed & GamepadButton::kRB) ui_keys.push_back(UiAction::PageDown);
                }
            }
            if (ui_keys.empty()) return;
            std::lock_guard<std::mutex> lock(m_);
            for (UiAction k : ui_keys) pad_keys_.push_back(k);
        });
    }

    void drain_pad_ui() {
        std::deque<UiAction> keys;
        {
            std::lock_guard<std::mutex> lock(m_);
            keys.swap(pad_keys_);
        }
        if (!keys.empty()) clear_pointer_hover();
        for (UiAction k : keys) {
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
        stop_art_decoder();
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
            } catch (const Stream::Cancelled &) {
                LOGI("main", "Connection cancelled");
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

    void on_key(UiAction k) {
        switch (current()) {
            case Screen::SignIn:
                if (k == UiAction::Back || k == UiAction::Exit) quit_ = true;
                break;
            case Screen::Busy:
                if (k == UiAction::Back || k == UiAction::Exit) {
                    std::lock_guard<std::mutex> lock(m_);
                    cancel_ = true;
                    if (stream_) stream_->cancel();
                    busy_title_ = "Cancelling\xE2\x80\xA6";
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
            case Screen::Streaming: {  // only reached with the in-stream menu open
                if (stream_confirm_ != 0) {
                    if (k == UiAction::Left || k == UiAction::Right) stream_dialog_focus_ ^= 1;
                    else if (k == UiAction::Back || k == UiAction::Exit) {
                        stream_confirm_ = 0;
                        stream_dialog_focus_ = 1;
                    } else if (k == UiAction::Confirm) {
                        int action = stream_confirm_;
                        bool do_it = stream_dialog_focus_ == 0;
                        stream_confirm_ = 0;
                        stream_dialog_focus_ = 1;
                        if (do_it && action == 1) {
                            menu_open_ = false;
                            stop_stream();
                            set_screen(Screen::Home);
                            request_refresh();
                            last_stats_ = std::chrono::steady_clock::now();
                        } else if (do_it && action == 2) {
                            menu_open_ = false;
                            quit_ = true;
                        } else if (do_it && action == 3) {
                            restart_console(stream_console_id_);
                        }
                    }
                    break;
                }
                const int menu_count = stream_kind_cloud_ ? 6 : 7;
                const int quit_index = stream_kind_cloud_ ? 5 : 6;
                const int restart_index = stream_kind_cloud_ ? -1 : 5;
                if (k == UiAction::Up) menu_focus_ = std::max(0, menu_focus_ - 1);
                else if (k == UiAction::Down) menu_focus_ = std::min(menu_count - 1, menu_focus_ + 1);
                else if (k == UiAction::Back || k == UiAction::Exit) {
                    std::lock_guard<std::mutex> lock(m_);
                    menu_open_ = false;
                    sync_stream_gamepads_locked(false);
                } else if (k == UiAction::Confirm) {
                    if (menu_focus_ == 0) {
                        std::lock_guard<std::mutex> lock(m_);
                        menu_open_ = false;
                        sync_stream_gamepads_locked(false);
                    } else if (menu_focus_ == 1) {
                        enter_pip_browse();
                    } else if (menu_focus_ == 2) {
                        settings_.hud ^= 1;
                        settings_.save(storage_);
                        hud_lines_.clear();
                        drawn_hud_lines_.clear();
                        last_hud_ = {};
                    } else if (menu_focus_ == 3) {
                        settings_.logs ^= 1;
                        settings_.save(storage_);
                        drawn_log_lines_.clear();
                        drew_log_ = false;
                    } else if (menu_focus_ == 4) {
                        stream_confirm_ = 1;
                        stream_dialog_focus_ = 1;
                    } else if (menu_focus_ == restart_index) {
                        stream_confirm_ = 3;
                        stream_dialog_focus_ = 1;
                    } else if (menu_focus_ == quit_index) {
                        stream_confirm_ = 2;
                        stream_dialog_focus_ = 1;
                    }
                }
                break;
            }
            case Screen::Error:
                if (k == UiAction::Confirm && on_error_ok_) on_error_ok_();
                else if ((k == UiAction::Back || k == UiAction::Exit) && on_error_back_) on_error_back_();
                break;
        }
    }

    // While streaming: Exit opens the menu, other remote buttons drive the virtual gamepad.
    void stream_key(const SDL_KeyboardEvent &k, bool down) {
        if (down && k.keysym.scancode == SDL_SCANCODE_WEBOS_EXIT) {
            LOGI("input", "Exit: stream menu");
            release_pad();
            std::lock_guard<std::mutex> lock(m_);
            menu_open_ = true;
            menu_focus_ = 0;
            stream_confirm_ = 0;
            stream_dialog_focus_ = 1;
            sync_stream_gamepads_locked(false);
            return;
        }
        uint16_t bit = remote::pad_button(k.keysym.scancode);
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
        int64_t now = clock_.monotonic_ms();
        if (!job_finished_ || now - last_refresh_ms_ < 60000) return;
        last_refresh_ms_ = now;
        finish_worker();
        job_finished_ = false;
        worker_ = std::thread([this] {
            std::vector<Console> consoles;
            std::thread con([this, &consoles] {
                try {
                    auto result = catalog_.consoles();
                    if (result) consoles = *result;
                    else LOGW("main", "Console list refresh failed: %s", result.error().message_key.c_str());
                } catch (const std::exception &e) {
                    LOGW("main", "Console list refresh failed: %s", e.what());
                }
            });
            std::vector<Game> titles;
            std::string catalog_error;
            try {
                auto loaded = catalog_.load_with_recent(CatalogOffering::GamePass, 25);
                if (loaded) titles = *loaded;
                else catalog_error = loaded.error().message_key;
            } catch (const std::exception &e) {
                catalog_error = e.what();
            }
            con.join();
            if (catalog_error.empty()) {
                std::lock_guard<std::mutex> lock(m_);
                if (screen_ == Screen::Home) {
                    set_titles(titles);
                    set_consoles(consoles);
                }
            } else {
                LOGW("main", "Cloud catalog refresh failed: %s", catalog_error.c_str());
            }
            job_finished_ = true;
        });
    }

    SDL_Texture *art_texture(const std::string &product_id, bool hero) const {
        if (product_id.empty()) return nullptr;
        auto it = art_tex_.find(product_id + (hero ? "|h" : "|t"));
        return it == art_tex_.end() ? nullptr : it->second;
    }

    screens::TitleTile make_tile(const Game &t) const {
        screens::TitleTile tile;
        tile.game_id = t.id;
        tile.product_id = t.product_id;
        tile.name = t.name.empty() ? t.id : t.name;
        tile.badges = {t.entitlement.game_pass, t.entitlement.free_to_play, t.entitlement.owned, t.entitlement.early_access, t.cloud_playable};
        tile.art = art_texture(t.product_id, false);
        tile.hero_art = nullptr;
        tile.meta_loaded = t.meta_loaded;
        return tile;
    }

    // With m_ held: rebuild the filtered cloud list, counts and Home tiles.
    void apply_filter_locked() {
        std::string focused_id = (home_.focus >= 1 && home_.focus <= static_cast<int>(titles_.size()))
                                     ? titles_[home_.focus - 1].id
                                     : "";
        int counts[5] = {0, 0, 0, 0, 0};
        for (const auto &t : all_titles_) {
            counts[1]++;
            if (t.recent) counts[0]++;
            if (t.entitlement.game_pass) counts[2]++;
            if (t.entitlement.free_to_play) counts[3]++;
            if (t.entitlement.owned) counts[4]++;
        }
        for (int i = 0; i < 5; i++) home_.filter_counts[i] = counts[i];
        titles_.clear();
        home_.titles.clear();
        auto filter = static_cast<CatalogFilter>(std::clamp(home_.filter, 0, 4));
        std::vector<const Game *> selected;
        selected.reserve(all_titles_.size());
        for (const auto &t : all_titles_)
            if (application::matches_filter(t, filter)) selected.push_back(&t);
        if (filter == CatalogFilter::Recent) {
            std::sort(selected.begin(), selected.end(), [](const Game *a, const Game *b) {
                return a->recent_rank < b->recent_rank;
            });
        }
        for (const Game *t : selected) {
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
                    if (titles_[i].id == focused_id) home_.focus = i + 1;
            }
        }
    }

    // With m_ held. Stores the full catalog and rebuilds the active filter.
    void set_titles(const std::vector<Game> &titles) {
        all_titles_ = titles;
        apply_filter_locked();
        search_dirty_ = true;
        if (screen_ == Screen::Search && !search_.query.empty()) rebuild_search_locked();
    }

    // With m_ held.
    void set_consoles(const std::vector<Console> &consoles) {
        consoles_ = consoles;
        home_.consoles.clear();
        for (const auto &c : consoles) home_.consoles.push_back({c.name, c.type, c.status});
        if (home_.tab == 1 && home_.focus >= 1 && consoles_.empty()) home_.focus = -2;
        if (home_.tab == 1 && home_.focus > static_cast<int>(consoles_.size()) && !consoles_.empty())
            home_.focus = static_cast<int>(consoles_.size());
    }

    void switch_tab_locked(int tab) {
        static const char *names[] = {"Cloud", "Consoles", "Settings"};
        tab = std::clamp(tab, 0, 1);
        LOGI("main", "Tab %d (%s)", tab, names[tab]);
        home_.tab = tab;
        home_.tab_cursor = tab;
        if (home_.focus >= 1) home_.focus = 1;
        else if (home_.focus == -5 || home_.focus == -4) home_.focus = -2;
    }

    void cycle_filter_locked(int dir) {
        home_.filter = (home_.filter + dir + 5) % 5;
        apply_filter_locked();
        LOGI("main", "Filter %d: %zu titles", home_.filter, titles_.size());
    }

    void open_search() {
        std::unique_lock<std::mutex> lock(m_);
        search_return_tab_ = 0;
        if (!search_.query.empty() && (search_dirty_ || search_.results.empty())) rebuild_search_locked();
        search_.result_focus = -1;  // editing the field starts on the keyboard
        screen_ = Screen::Search;
    }

    // Home: shared for remote D-pad and pointer clicks. Entering Settings switches screens
    // directly (no promo gate); Back on Cloud/Consoles asks before closing the app.
    void home_key(UiAction k) {
        std::unique_lock<std::mutex> lock(m_);
        auto &h = home_;
        if (home_confirm_ != 0) {
            if (k == UiAction::Left || k == UiAction::Right) home_dialog_focus_ ^= 1;
            else if (k == UiAction::Back || k == UiAction::Exit) {
                home_confirm_ = 0;
                home_dialog_focus_ = 1;
            } else if (k == UiAction::Confirm) {
                bool do_quit = home_dialog_focus_ == 0;
                home_confirm_ = 0;
                home_dialog_focus_ = 1;
                if (do_quit) {
                    lock.unlock();
                    quit_ = true;
                }
            }
            return;
        }
        int n = static_cast<int>(h.tab == 0 ? h.titles.size() : h.consoles.size());
        constexpr int cols = screens::kTitleColumns, per_page = screens::kTitlesPerPage;
        auto row_of = [&](int f) { return (f - 1) / cols; };
        switch (k) {
            case UiAction::Left:
                if (h.focus == -2) {
                    application::HomeTabs tabs{h.tab, h.tab_cursor};
                    auto action = application::home_tab_move(tabs, -1);
                    if (action == application::HomeTabAction::SwitchContent) switch_tab_locked(tabs.content_tab);
                    else if (action == application::HomeTabAction::None) h.tab_cursor = tabs.cursor;
                } else if (h.focus == -5) {
                    h.focus = -3;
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
            case UiAction::Right:
                if (h.focus == -2) {
                    application::HomeTabs tabs{h.tab, h.tab_cursor};
                    auto action = application::home_tab_move(tabs, 1);
                    if (action == application::HomeTabAction::SwitchContent) switch_tab_locked(tabs.content_tab);
                    else if (action == application::HomeTabAction::None) h.tab_cursor = tabs.cursor;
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
            case UiAction::Up:
                if (h.focus == -5) {
                    h.focus = -2;
                    h.tab_cursor = h.tab;
                } else if (h.focus == -3) {
                    if (h.tab == 0) {
                        h.focus = -5;
                    } else {
                        h.focus = -2;
                        h.tab_cursor = h.tab;
                    }
                } else if (h.focus == -4) {
                    h.focus = h.titles.empty() ? -3 : std::clamp(h.saved_grid_focus, 1, static_cast<int>(h.titles.size()));
                } else if (h.focus >= 1) {
                    if (row_of(h.focus) == 0) h.focus = h.tab == 0 ? -3 : -2;
                    else h.focus -= cols;
                }
                break;
            case UiAction::Down:
                if (h.focus == -2) {
                    if (h.tab_cursor == 0) h.focus = -5;
                    else if (h.tab_cursor == 1) h.focus = n > 0 ? 1 : -2;
                } else if (h.focus == -5) {
                    h.focus = -3;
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
            case UiAction::PageDown:
                if (h.tab == 0 && h.focus >= 1 && h.focus + per_page <= n) h.focus += per_page;
                break;
            case UiAction::PageUp:
                if (h.tab == 0 && h.focus >= 1 && h.focus - per_page >= 1) h.focus -= per_page;
                break;
            case UiAction::Confirm:
                if (h.focus == -2) {
                    application::HomeTabs tabs{h.tab, h.tab_cursor};
                    if (application::home_tab_confirm(tabs) == application::HomeTabAction::OpenSettings) {
                        lock.unlock();
                        open_settings();
                        return;
                    }
                    switch_tab_locked(tabs.content_tab);
                    if (h.tab == 0) h.focus = h.titles.empty() ? -3 : 1;
                    else h.focus = h.consoles.empty() ? -2 : 1;
                } else if (h.focus == -5) {
                    lock.unlock();
                    open_search();
                    return;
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
                        Game t = titles_[h.focus - 1];
                        lock.unlock();
                        connect_cloud(t);
                    } else if (h.tab == 1) {
                        Console c = consoles_[h.focus - 1];
                        lock.unlock();
                        connect_console(c);
                    }
                }
                break;
            case UiAction::Back:
                if (session_overlay_ && stream_) {
                    lock.unlock();
                    resume_session();
                } else {
                    home_confirm_ = 1;
                    home_confirm_session_ = false;
                    home_dialog_focus_ = 1;
                }
                break;
            case UiAction::Exit:
                home_confirm_ = 1;
                home_confirm_session_ = session_overlay_ && stream_ != nullptr;
                home_dialog_focus_ = 1;
                break;
            default:
                break;
        }
    }

    // Pointer (Magic Remote / mouse) clicks map the hit region under the cursor to the same
    // actions as D-pad focus + OK; hover itself never changes keyboard focus.
    void dispatch_pointer(int hit_id) {
        using namespace screens::hit;
        if (hit_id == kPip && session_overlay_ && stream_) {
            resume_session();
            return;
        }
        Screen cur = current();
        switch (cur) {
            case Screen::Home: {
                std::unique_lock<std::mutex> lock(m_);
                if (home_confirm_ != 0) {
                    if (hit_id == kDialogConfirm) {
                        home_confirm_ = 0;
                        home_dialog_focus_ = 1;
                        lock.unlock();
                        quit_ = true;
                    } else if (hit_id == kDialogCancel) {
                        home_confirm_ = 0;
                        home_dialog_focus_ = 1;
                    }
                    return;
                }
                if (hit_id >= kTabBase && hit_id <= kTabBase + 2) {
                    int t = hit_id - kTabBase;
                    if (t == 2) {
                        lock.unlock();
                        open_settings();
                        return;
                    }
                    home_.focus = -2;
                    switch_tab_locked(t);
                    return;
                }
                if (hit_id >= kFilterBase && hit_id < kFilterBase + 5) {
                    home_.filter = hit_id - kFilterBase;
                    home_.focus = -3;
                    apply_filter_locked();
                    return;
                }
                if (hit_id == kSearchBox) {
                    lock.unlock();
                    open_search();
                    return;
                }
                if (hit_id >= kConsoleQuickBase && hit_id < kConsoleCardBase) {
                    int i = hit_id - kConsoleQuickBase;
                    if (i >= 0 && i < static_cast<int>(consoles_.size())) {
                        home_.focus = -4;
                        home_.console_card_focus = i;
                        Console c = consoles_[static_cast<size_t>(i)];
                        lock.unlock();
                        connect_console(c);
                    }
                    return;
                }
                if (hit_id >= kConsoleCardBase && hit_id < kDialogConfirm) {
                    int i = hit_id - kConsoleCardBase;
                    if (i >= 0 && i < static_cast<int>(consoles_.size())) {
                        home_.focus = i + 1;
                        Console c = consoles_[static_cast<size_t>(i)];
                        lock.unlock();
                        connect_console(c);
                    }
                    return;
                }
                if (hit_id >= kTitleBase && hit_id < kSearchResultBase) {
                    int i = hit_id - kTitleBase;
                    if (i >= 0 && i < static_cast<int>(titles_.size())) {
                        home_.focus = i + 1;
                        home_.saved_grid_focus = i + 1;
                        Game t = titles_[static_cast<size_t>(i)];
                        lock.unlock();
                        connect_cloud(t);
                    }
                    return;
                }
                return;
            }
            case Screen::Settings: {
                if (settings_confirm_action_ != 0) {
                    if (hit_id == kDialogConfirm) {
                        settings_dialog_focus_ = 0;
                        on_key(UiAction::Confirm);
                    } else if (hit_id == kDialogCancel) {
                        settings_confirm_action_ = 0;
                        settings_dialog_focus_ = 1;
                    }
                    return;
                }
                if (hit_id >= kSettingRowBase && hit_id < kPairRowBase) {
                    int i = hit_id - kSettingRowBase;
                    if (i >= 0 && i < static_cast<int>(settings_rows_.size())) {
                        settings_focus_ = i;
                        on_key(UiAction::Confirm);
                    }
                }
                return;
            }
            case Screen::Search: {
                if (hit_id >= kKeyboardBase && hit_id < kStreamItemBase) {
                    std::lock_guard<std::mutex> lock(m_);
                    search_.result_focus = -1;
                    search_.key_focus = hit_id - kKeyboardBase;
                } else if (hit_id >= kSearchResultBase) {
                    std::lock_guard<std::mutex> lock(m_);
                    search_.result_focus = hit_id - kSearchResultBase;
                } else {
                    return;
                }
                on_key(UiAction::Confirm);
                return;
            }
            case Screen::Pair: {
                std::unique_lock<std::mutex> lock(m_);
                if (pair_state_.confirm_unpair) {
                    if (hit_id == kDialogConfirm) {
                        pair_state_.confirm_focus = 0;
                        lock.unlock();
                        on_key(UiAction::Confirm);
                    } else if (hit_id == kDialogCancel) {
                        pair_state_.confirm_unpair = false;
                        pair_state_.confirm_focus = 1;
                    }
                    return;
                }
                if (hit_id >= kPairRowBase && hit_id < kPairScan) {
                    int i = hit_id - kPairRowBase;
                    if (i > 0) {
                        pair_state_.focus = i;
                        lock.unlock();
                        on_key(UiAction::Confirm);
                    }
                } else if (hit_id == kPairScan) {
                    pair_state_.focus = 0;
                    lock.unlock();
                    on_key(UiAction::Confirm);
                }
                return;
            }
            case Screen::Streaming: {
                if (!menu_open_) return;
                std::unique_lock<std::mutex> lock(m_);
                if (stream_confirm_ != 0) {
                    if (hit_id == kDialogConfirm) {
                        stream_dialog_focus_ = 0;
                        lock.unlock();
                        on_key(UiAction::Confirm);
                    } else if (hit_id == kDialogCancel) {
                        stream_confirm_ = 0;
                        stream_dialog_focus_ = 1;
                    }
                    return;
                }
                const int menu_count = stream_kind_cloud_ ? 6 : 7;
                if (hit_id >= kStreamItemBase && hit_id < kStreamItemBase + menu_count) {
                    menu_focus_ = hit_id - kStreamItemBase;
                    lock.unlock();
                    on_key(UiAction::Confirm);
                }
                return;
            }
            default:
                return;
        }
    }

    void set_ndl_display_rect(const screens::PipRect &r) {
        int sx = ui_.width() > 0 ? r.x * 1920 / ui_.width() : r.x;
        int sy = ui_.height() > 0 ? r.y * 1080 / ui_.height() : r.y;
        int sw = ui_.width() > 0 ? r.w * 1920 / ui_.width() : r.w;
        int sh = ui_.height() > 0 ? r.h * 1080 / ui_.height() : r.h;
        sink_.set_display_area(sx, sy, sw, sh);
    }

    void set_ndl_fullscreen() { sink_.set_display_area(0, 0, 1920, 1080); }

    void enter_pip_browse() {
        std::unique_lock<std::mutex> lock(m_);
        if (!stream_ || !stream_->running()) return;
        release_pad();
        menu_open_ = false;
        stream_confirm_ = 0;
        session_overlay_ = true;
        pip_live_ = true;
        pip_paused_ = false;
        home_.tab = 0;
        home_.tab_cursor = 0;
        home_.focus = -2;
        screen_ = Screen::Home;
        sync_stream_gamepads_locked(false);
        session_use_case_.set_picture_in_picture(true);
        session_use_case_.set_background(false);
        screens::PipRect r = screens::pip_rect(ui_);
        lock.unlock();
        set_ndl_display_rect(r);
        LOGI("main", "Session moved to PiP %dx%d at %d,%d; browsing UI", r.w, r.h, r.x, r.y);
    }

    void resume_session() {
        bool ok = false;
        bool paused = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (stream_ && stream_->running()) {
                paused = pip_paused_;
                set_ndl_fullscreen();
                screen_ = Screen::Streaming;
                menu_open_ = false;
                sync_stream_gamepads_locked(false);
                stream_confirm_ = 0;
                session_overlay_ = false;
                pip_live_ = false;
                pip_paused_ = false;
                drew_transparent_ = false;
                drew_hud_ = false;
                drew_stream_hint_ = false;
                drew_stall_hint_ = false;
                stream_started_ = {};
                drawn_hud_lines_.clear();
                hud_lines_.clear();
                last_hud_ = {};
                last_stats_ = std::chrono::steady_clock::now();
                session_use_case_.set_picture_in_picture(false);
                session_use_case_.set_background(false);
                ok = true;
            }
        }
        if (ok && paused) {
            sink_.set_background(false);  // queues the single resume keyframe request consumed by watch_stream()
        }
        if (!ok) {
            stop_stream();
            show_error("The stream ended", "The session ended while you were in the menu.", "Back");
            on_error_ok_ = [this] { set_screen(Screen::Home); };
            on_error_back_ = [this] { set_screen(Screen::Home); };
        } else {
            LOGI("main", "Resumed background session");
        }
    }

    void connect_cloud(const Game &t) {
        if (t.id.empty()) return;
        set_failure_title("Couldn\xE2\x80\x99t start cloud session");
        run([this, t] { job_connect_cloud(t); }, std::string(i18n::tr("Starting")) + " " + t.name);
        on_error_ok_ = [this, t] { connect_cloud(t); };
        on_error_back_ = [this] { set_screen(Screen::Home); };
    }

    void connect_console(const Console &c) {
        if (c.id.empty()) return;
        set_failure_title("Couldn\xE2\x80\x99t start Remote Play");
        run([this, c] { job_connect_console(c); }, std::string(i18n::tr("Connecting to")) + " " + c.name, true, true);
        on_error_ok_ = [this, c] { connect_console(c); };
        on_error_back_ = [this] { set_screen(Screen::Home); };
    }

    void restart_console(ConsoleId console_id) {
        menu_open_ = false;
        stream_confirm_ = 0;
        stream_dialog_focus_ = 1;
        stop_stream();
        set_failure_title("Couldn\xE2\x80\x99t restart Xbox");
        on_error_ok_ = [this] {
            set_screen(Screen::Home);
            request_refresh();
        };
        on_error_back_ = [this] {
            set_screen(Screen::Home);
            request_refresh();
        };
        run([this, console_id = std::move(console_id)] { job_restart_console(console_id); }, "Restarting Xbox",
            false);
        last_stats_ = std::chrono::steady_clock::now();
    }

    void sync_controller_settings() {
        layout_atomic_ = settings_.layout;
        deadzone_atomic_ = Settings::kDeadzonePct[std::clamp(settings_.deadzone, 0, 3)];
    }

    void apply_language() {
        if (settings_.locale == 0) i18n::set_language(system_locale());
        else i18n::set_language(
            Settings::kLocaleCodes[std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1)]);
    }

    void cycle_setting(int dir) {
        if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size())) return;
        const std::string &label = settings_rows_[settings_focus_].label;
        if (label == "Video quality") settings_.resolution = (settings_.resolution + dir + 4) % 4;
        else if (label == "Frame rate") settings_.fps_mode = (settings_.fps_mode + dir + 3) % 3;
        else if (label == "Maximum bitrate") settings_.bitrate = (settings_.bitrate + dir + 6) % 6;
        else if (label == "Video codec") settings_.codec_profile = (settings_.codec_profile + dir + 3) % 3;
        else if (label == "Audio buffer") settings_.audio = (settings_.audio + dir + 5) % 5;
        else if (label == "Stream language")
            settings_.locale = (settings_.locale + dir + Settings::kLocaleCount) % Settings::kLocaleCount;
        else if (label == "Cloud region") {
            std::vector<std::string> opts = {""};
            auto regions = auth_.cloud_regions();
            opts.insert(opts.end(), regions.begin(), regions.end());
            if (opts.size() <= 1) return;
            int cur = 0;
            for (size_t i = 0; i < opts.size(); i++)
                if (opts[i] == settings_.region) cur = static_cast<int>(i);
            cur = (cur + dir + static_cast<int>(opts.size())) % static_cast<int>(opts.size());
            settings_.region = opts[static_cast<size_t>(cur)];
            auth_.set_preferred_region(settings_.region);
            request_refresh();  // let Home's background refresh re-fetch tokens/catalog for the region
            LOGI("main", "Cloud region preference: %s", settings_.region.empty() ? "Auto" : settings_.region.c_str());
        } else if (label == "Prefer IPv6") settings_.prefer_ipv6 = (settings_.prefer_ipv6 + dir + 2) % 2;
        else if (label == "Performance HUD") settings_.hud = (settings_.hud + dir + 2) % 2;
    }

    void cycle_controller_setting(int dir) {
        if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size())) return;
        const std::string &label = settings_rows_[settings_focus_].label;
        if (label == "Controller layout") settings_.layout = (settings_.layout + dir + 4) % 4;
        else if (label == "Controller deadzone") settings_.deadzone = (settings_.deadzone + dir + 4) % 4;
        sync_controller_settings();
    }

    void return_to_settings() {
        std::lock_guard<std::mutex> lock(m_);
        screen_ = Screen::Settings;
        settings_confirm_action_ = 0;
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
            on_error_back_ = [this] { return_to_settings(); };
            return;
        }
        std::lock_guard<std::mutex> lock(m_);
        pair_state_ = {};
        pair_state_.can_pair = false;
        pair_state_.status.clear();
        screen_ = Screen::Pair;
    }

    void open_settings() {
        std::lock_guard<std::mutex> lock(m_);
        settings_return_tab_ = home_.tab == 1 ? 1 : 0;
        refresh_settings_rows();
        screen_ = Screen::Settings;
        settings_focus_ = 0;  // always start on the first row; never resume on a dangerous action
        settings_confirm_action_ = 0;
        settings_dialog_focus_ = 1;
    }

    void restore_defaults() {
        settings_.defaults();
        auth_.set_preferred_region("");
        request_refresh();
        settings_.save(storage_);
        sync_controller_settings();
        apply_language();
        refresh_settings_rows();
        settings_focus_ = 0;
        LOGI("main", "Settings restored to defaults");
    }

    void settings_key(UiAction k) {
        if (settings_confirm_action_ != 0) {
            if (k == UiAction::Left || k == UiAction::Right) settings_dialog_focus_ ^= 1;
            else if (k == UiAction::Back || k == UiAction::Exit) settings_confirm_action_ = 0;
            else if (k == UiAction::Confirm) {
                int action = settings_confirm_action_;
                settings_confirm_action_ = 0;
                if (settings_dialog_focus_ == 0) {
                    if (action == 1) sign_out();
                    else if (action == 2) restore_defaults();
                }
            }
            return;
        }
        if ((k == UiAction::Back || k == UiAction::Exit) && session_overlay_ && stream_) {
            settings_.save(storage_);
            resume_session();
            return;
        }
        auto &rows = settings_rows_;
        int last = static_cast<int>(rows.size()) - 1;
        settings_focus_ = std::clamp(settings_focus_, 0, last);
        bool is_action = rows[settings_focus_].action;
        if (k == UiAction::Up || k == UiAction::Down) {
            settings_focus_ = application::navigate_focus(settings_focus_, last + 1, k, 1);
        } else if (k == UiAction::Left || k == UiAction::Right) {
            if (!is_action) {
                cycle_setting(k == UiAction::Right ? 1 : -1);
                cycle_controller_setting(k == UiAction::Right ? 1 : -1);
                apply_language();
                settings_.save(storage_);
                refresh_settings_rows();
            }
        } else if (k == UiAction::Confirm) {
            if (is_action) {
                const std::string label = rows[settings_focus_].label;
                if (label == "Controllers") {
                    open_controllers();
                    return;
                }
                if (label == "Sign out") {
                    settings_confirm_action_ = 1;
                    settings_dialog_focus_ = 1;
                    return;
                }
                settings_confirm_action_ = 2;
                settings_dialog_focus_ = 1;
            } else {
                cycle_setting(1);
                cycle_controller_setting(1);
                apply_language();
                settings_.save(storage_);
                refresh_settings_rows();
            }
        } else if (k == UiAction::Back || k == UiAction::Exit) {
            settings_.save(storage_);
            LOGI("main", "Settings saved: max %u kbit/s, audio %d ms, %s, fps %s, locale %s, hud %d, codec %s, ipv6 %d, region %s",
                 Settings::kBitrates[std::clamp(settings_.bitrate, 0, Settings::kBitrateCount - 1)],
                 Settings::kAudio[std::clamp(settings_.audio, 0, Settings::kAudioCount - 1)],
                 Settings::kResolutions[std::clamp(settings_.resolution, 0, 3)],
                 settings_.fps_label(g_modern_tv).c_str(),
                 Settings::kLocales[std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1)], settings_.hud,
                 Settings::kCodecCodes[std::clamp(settings_.codec_profile, 0, 2)], settings_.prefer_ipv6,
                 settings_.region.empty() ? "auto" : settings_.region.c_str());
            {
                std::lock_guard<std::mutex> lock(m_);
                screen_ = Screen::Home;
                home_.tab = std::clamp(settings_return_tab_, 0, 1);
                home_.tab_cursor = home_.tab;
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
        auto paired = to_pair_devices(parse_bt_devices(raw, true, names));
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
            pair_state_.status = std::string(i18n::tr("Bluetooth discovery failed")) + ": " + err;
            screen_ = Screen::Pair;
            return;
        }
        std::vector<screens::PairDevice> found, paired;
        for (int i = 0; i < 10; i++) {
            if (cancel_) break;
            std::this_thread::sleep_for(std::chrono::seconds(1));
            std::string out = luna_send("luna://com.webos.service.bluetooth2/device/getStatus", "{}", 5000);
            auto now_paired = to_pair_devices(parse_bt_devices(out, true, names));
            auto now_found = to_pair_devices(parse_bt_devices(out, false, {}));
            if (!now_paired.empty() || !paired.empty()) paired = now_paired;
            if (!now_found.empty()) found = now_found;
            if (!now_paired.empty() || !now_found.empty()) {
                std::lock_guard<std::mutex> lock(m_);
                pair_state_.paired = paired;
                pair_state_.devices = found;
                pair_state_.status =
                    found.empty() ? std::string(i18n::tr("Searching for controllers\xE2\x80\xA6"))
                                  : std::string(i18n::tr("New controllers found")) + ": " +
                                        std::to_string(found.size());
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

    void pair_key(UiAction k) {
        std::unique_lock<std::mutex> lock(m_);
        if (pair_state_.confirm_unpair) {
            if (k == UiAction::Left || k == UiAction::Right) pair_state_.confirm_focus ^= 1;
            else if (k == UiAction::Back || k == UiAction::Exit) pair_state_.confirm_unpair = false;
            else if (k == UiAction::Confirm) {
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
        if (k == UiAction::Up) pair_state_.focus = std::max(0, pair_state_.focus - 1);
        else if (k == UiAction::Down) pair_state_.focus = std::min(std::max(0, total - 1), pair_state_.focus + 1);
        else if (k == UiAction::PageDown || k == UiAction::PageUp) {
            if (!pair_state_.scanning) {
                lock.unlock();
                start_bt_scan();
            }
        } else if (k == UiAction::Left || k == UiAction::Right) {
            if (pair_state_.focus >= 1 && pair_state_.focus <= paired_n) {
                auto &d = pair_state_.paired[static_cast<size_t>(pair_state_.focus - 1)];
                d.action ^= 1;
                pair_state_.status = std::string(i18n::tr("Action")) + ": " +
                                     i18n::tr(d.action == 1 ? "Unpair" : (d.connected ? "Disconnect" : "Connect"));
            }
        } else if (k == UiAction::Confirm) {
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
        } else if (k == UiAction::Back || k == UiAction::Exit) {
            if (pair_state_.scanning) cancel_ = true;
            lock.unlock();
            return_to_settings();
        }
    }

    void connect_pair(const screens::PairDevice &d) {
        set_failure_title("Couldn\xE2\x80\x99t pair controller");
        run([this, d] { job_pair_bt(d); }, std::string(i18n::tr("Pairing")) + " " + d.name, false);
        on_error_ok_ = [this, d] { connect_pair(d); };
        on_error_back_ = [this] { open_controllers(); };
    }

    void job_pair_bt(const screens::PairDevice &d) {
        LOGI("pair", "Pairing %s", d.name.c_str());
        {
            std::lock_guard<std::mutex> lock(m_);
            busy_detail_ = std::string(i18n::tr("Waiting for")) + " " + d.name + " " +
                           i18n::tr("to confirm\xE2\x80\xA6");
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
        LOGD("pair", "hid/connect response: %s", conn.substr(0, 160).c_str());
        std::string conn_err;
        bool connected = parse_luna_ok(conn, &conn_err);
        job_refresh_bt();
        std::lock_guard<std::mutex> lock(m_);
        pair_state_.focus = 0;
        pair_state_.devices.clear();
        pair_state_.status = std::string(i18n::tr(connected ? "Connected" : "Paired")) + ": " + d.name;
        pair_state_.scanning = false;
        screen_ = Screen::Pair;
        LOGI("pair", "%s", pair_state_.status.c_str());
    }

    void connect_bt(const screens::PairDevice &d) {
        set_failure_title("Couldn\xE2\x80\x99t connect controller");
        run([this, d] { job_connect_bt(d); }, std::string(i18n::tr("Connecting to")) + " " + d.name, false);
        on_error_ok_ = [this, d] { connect_bt(d); };
        on_error_back_ = [this] { open_controllers(); };
    }

    void job_connect_bt(const screens::PairDevice &d) {
        std::string err;
        std::string out = luna_send("luna://com.webos.service.bluetooth2/hid/connect",
                                    "{\"address\":\"" + d.address + "\"}", 12000);
        LOGD("pair", "hid/connect response: %s", out.substr(0, 160).c_str());
        if (!parse_luna_ok(out, &err)) throw std::runtime_error(err);
        job_refresh_bt();
        std::lock_guard<std::mutex> lock(m_);
        pair_state_.status = std::string(i18n::tr("Connected")) + ": " + d.name;
        screen_ = Screen::Pair;
    }

    void disconnect_bt(const screens::PairDevice &d) {
        set_failure_title("Couldn\xE2\x80\x99t disconnect controller");
        run([this, d] { job_disconnect_bt(d); }, std::string(i18n::tr("Disconnecting")) + " " + d.name, false);
        on_error_ok_ = [this, d] { disconnect_bt(d); };
        on_error_back_ = [this] { open_controllers(); };
    }

    void job_disconnect_bt(const screens::PairDevice &d) {
        std::string err;
        std::string out = luna_send("luna://com.webos.service.bluetooth2/hid/disconnect",
                                    "{\"address\":\"" + d.address + "\"}", 10000);
        LOGD("pair", "hid/disconnect response: %s", out.substr(0, 160).c_str());
        if (!parse_luna_ok(out, &err)) throw std::runtime_error(err);
        job_refresh_bt();
        std::lock_guard<std::mutex> lock(m_);
        pair_state_.status = std::string(i18n::tr("Disconnected")) + ": " + d.name;
        screen_ = Screen::Pair;
    }

    void unpair_bt(const std::string &name, const std::string &address) {
        set_failure_title("Couldn\xE2\x80\x99t unpair controller");
        run([this, name, address] { job_unpair_bt(name, address); }, std::string(i18n::tr("Unpairing")) + " " + name, false);
        on_error_ok_ = [this, name, address] { unpair_bt(name, address); };
        on_error_back_ = [this] { open_controllers(); };
    }

    void job_unpair_bt(const std::string &name, const std::string &address) {
        std::string err;
        std::string out = luna_send("luna://com.webos.service.bluetooth2/adapter/unpair",
                                    "{\"address\":\"" + address + "\"}", 10000);
        LOGD("pair", "adapter/unpair response: %s", out.substr(0, 160).c_str());
        if (!parse_luna_ok(out, &err)) throw std::runtime_error(err);
        job_refresh_bt();
        std::lock_guard<std::mutex> lock(m_);
        pair_state_.status = std::string(i18n::tr("Unpaired")) + ": " + name;
        screen_ = Screen::Pair;
    }

    // With m_ held: recompute search results for the current query and keep selection stable.
    void rebuild_search_locked() {
        int prev = search_.result_focus;
        std::string prev_id = (prev >= 0 && prev < static_cast<int>(search_.results.size()))
                                  ? search_.results[prev].game_id
                                  : "";
        search_.results.clear();
        if (!search_.query.empty()) {
            for (const auto &t : all_titles_) {
                if (!application::matches_query(t, t.name, search_.query)) continue;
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
                if (search_.results[i].game_id == prev_id) {
                    search_.result_focus = i;
                    break;
                }
            search_.result_page = search_.result_focus / screens::kSearchVisible;
        }
        search_dirty_ = false;
    }

    void open_home_from_search() {
        std::lock_guard<std::mutex> lock(m_);
        screen_ = Screen::Home;
        home_.tab = search_return_tab_ == 1 ? 1 : 0;
        home_.tab_cursor = home_.tab;
        home_.focus = home_.tab == 0 ? -5 : -2;
    }

    void search_key(UiAction k) {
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
            if (k == UiAction::Confirm && n > 0) {
                std::string want = s.results[std::clamp(s.result_focus, 0, n - 1)].game_id;
                Game found;
                bool ok = false;
                for (const auto &t : all_titles_)
                    if (t.id == want) {
                        found = t;
                        ok = true;
                        break;
                    }
                lock.unlock();
                if (ok) connect_cloud(found);
                return;
            }
            if (k == UiAction::Back || k == UiAction::Exit) {
                s.result_focus = -1;
                return;
            }
            if (k == UiAction::Up) {
                if (s.result_focus % screens::kSearchVisible == 0) s.result_focus = -1;
                else s.result_focus--;
            } else if (k == UiAction::Down) {
                if (s.result_focus + 1 < n) s.result_focus++;
            } else if (k == UiAction::PageDown) {
                s.result_focus = std::min(n - 1, s.result_focus + screens::kSearchVisible);
            } else if (k == UiAction::PageUp) {
                s.result_focus = std::max(0, s.result_focus - screens::kSearchVisible);
            }
            s.result_page = std::max(0, s.result_focus) / screens::kSearchVisible;
            return;
        }
        switch (k) {
            case UiAction::Left:
                if (col > 0) s.key_focus--;
                break;
            case UiAction::Right:
                if (col + 1 < static_cast<int>(rows[row].size())) s.key_focus++;
                break;
            case UiAction::Up:
                if (row > 0) {
                    int nr = row - 1;
                    int nc = std::min(col, static_cast<int>(rows[nr].size()) - 1);
                    s.key_focus = row_start(nr) + nc;
                }
                break;
            case UiAction::Down:
                if (row + 1 < static_cast<int>(rows.size())) {
                    int nr = row + 1;
                    int nc = std::min(col, static_cast<int>(rows[nr].size()) - 1);
                    s.key_focus = row_start(nr) + nc;
                } else if (!s.results.empty()) {
                    s.result_focus = 0;
                    s.result_page = 0;
                }
                break;
            case UiAction::PageDown:
                if (!s.results.empty()) {
                    s.result_focus = 0;
                    s.result_page = 0;
                }
                break;
            case UiAction::Confirm: {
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
            case UiAction::Back:
            case UiAction::Exit:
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
        const size_t max_textures = g_modern_tv ? 36 : 22;
        if (art_tex_.size() <= max_textures) return;
        auto keep = visible_art_keys_locked();
        while (art_tex_.size() > max_textures) {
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

    void request_visible_art_locked(bool force = false) {
        uint64_t sig = 1469598103934665603ULL;
        auto mix = [&](uint64_t v) {
            sig ^= v;
            sig *= 1099511628211ULL;
        };
        auto mixs = [&](const std::string &str) {
            for (unsigned char c : str) {
                sig ^= c;
                sig *= 1099511628211ULL;
            }
            sig ^= 0xff;
            sig *= 1099511628211ULL;
        };
        mix(static_cast<int>(screen_));
        if (screen_ == Screen::Home) {
            mix(home_.tab);
            mix(home_.focus);
            mix(home_.filter);
        } else if (screen_ == Screen::Search) {
            mixs(search_.query);
            mix(search_.result_focus);
            mix(search_.result_page);
        }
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
            int focus_idx = search_.result_focus >= 0 ? search_.result_focus
                                                       : search_.result_page * screens::kSearchVisible;
            focus_idx = std::clamp(focus_idx, 0, n - 1);
            int page = focus_idx / screens::kSearchVisible;
            for (int i = page * screens::kSearchVisible; i < n && i < (page + 1) * screens::kSearchVisible; i++) {
                product_ids.push_back(search_.results[i].product_id);
                wants.push_back({search_.results[i].product_id, false});
            }
        }
        for (const auto &pid : product_ids) mixs(pid);
        if (art_req_dirty_.exchange(false)) force = true;
        if (!force && art_hash_valid_ && sig == art_visible_hash_) return;
        art_visible_hash_ = sig;
        art_hash_valid_ = true;
        if (product_ids.empty()) return;
        art_.request_meta(product_ids);
        for (const auto &w : wants) {
            if (w.product_id.empty()) continue;
            std::string key = w.product_id + (w.hero ? "|h" : "|t");
            if (art_tex_.count(key)) {
                // Move recently visible textures to the front of the LRU.
                art_order_.remove(key);
                art_order_.push_front(key);
                continue;
            }
            TitleMeta m = art_.meta(w.product_id);
            const std::string &url = w.hero ? m.hero_url : m.tile_url;
            if (!url.empty()) art_.request_image(key, url);
        }
    }

    void update_art() {
        auto metas = art_.take_meta_updates();
        auto images = art_.take_image_results();
        if (!images.empty()) {
            std::lock_guard<std::mutex> lock(art_decode_mutex_);
            for (auto &im : images) {
                if (art_decode_in_.size() >= 64) {
                    art_.release_image(art_decode_in_.front().key);
                    art_decode_in_.pop_front();
                    art_req_dirty_ = true;
                }
                art_decode_in_.push_back(std::move(im));
            }
            art_decode_cv_.notify_one();
        }
        DecodedArt dec;
        bool have_decode = false;
        {
            std::lock_guard<std::mutex> lock(art_decode_mutex_);
            if (!art_decode_out_.empty()) {
                dec = std::move(art_decode_out_.front());
                art_decode_out_.pop_front();
                have_decode = true;
            }
        }
        SDL_Texture *new_tex = nullptr;
        if (have_decode) new_tex = ui_.load_image_rgba(dec.rgba.data(), dec.w, dec.h);
        std::unique_lock<std::mutex> lock(m_);
        bool decoded = false;
        if (new_tex) {
            if (!art_tex_.count(dec.key)) {
                art_tex_[dec.key] = new_tex;
                art_order_.push_front(dec.key);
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
            else {
                search_dirty_ = !search_.query.empty();
                refresh_art_pointers_locked();
            }
        }
        if (decoded) {
            evict_art_locked();
            refresh_art_pointers_locked();
        }
        request_visible_art_locked(meta_changed);
    }

    void sign_out() {
        LOGI("main", "Signing out");
        finish_worker();
        sign_in_.sign_out();
        {
            std::lock_guard<std::mutex> lock(m_);
            home_ = {};
            titles_.clear();
            all_titles_.clear();
            consoles_.clear();
            search_ = {};
            search_.result_focus = -1;
            search_dirty_ = true;
            for (auto &[k, t] : art_tex_) SDL_DestroyTexture(t);
            art_tex_.clear();
            art_order_.clear();
            art_visible_hash_ = 0;
            art_hash_valid_ = false;
            avatar_bytes_.clear();
            avatar_dirty_ = true;
        }
        art_.clear_images();
        {
            std::lock_guard<std::mutex> lock(art_decode_mutex_);
            art_decode_in_.clear();
            art_decode_out_.clear();
        }
        load_home();
    }

    std::string effective_locale() const {
        int index = std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1);
        std::string l = Settings::kLocales[index];
        if (index == 0 || l == "System") return system_locale();
        return l;
    }

    StreamOptions make_stream_options(bool console) {
        bool hd = settings_.effective_hd(console, g_modern_tv);
        bool hq = settings_.effective_hq(console, g_modern_tv);
        if (console && !g_modern_tv && hd) {
            // webOS 4 NDL v1 does not reliably show 1080p Remote Play streams; cap xHome at 720p.
            LOGI("main", "Legacy webOS 4: Remote Play capped at 720p (settings 1080p)");
            hd = false;
            hq = false;
        }
        StreamOptions opts;
        // 1080p HQ uses the Tizen device profile, as Better xCloud does; Auto/720p/1080p keep the
        // browser profiles verified on both TV generations.
        opts.os_name = hq ? "tizen" : (hd ? "windows" : "android");
        opts.width = hd ? 1920 : 1280;
        opts.height = hd ? 1080 : 720;
        opts.max_fps = settings_.effective_fps(g_modern_tv);
        opts.max_kbps = Settings::kBitrates[settings_.bitrate];
        opts.locale = effective_locale();
        opts.tz_offset_minutes = tz_offset_minutes();
        opts.h264_profile = std::clamp(settings_.codec_profile, 0, 2);
        opts.prefer_ipv6 = settings_.prefer_ipv6 != 0;
        opts.link_hint = detect_link_hint();
        opts.region = console ? auth_.selected_console_region() : auth_.selected_cloud_region();
        opts.backend = sink_.video_backend();
        opts.receive_buffer_kib = static_cast<uint32_t>(std::max(0, receive_buffer_kib()));
        opts.on_status = [this](const std::string &text) {
            std::lock_guard<std::mutex> lock(m_);
            busy_detail_ = text;
        };
        return opts;
    }

    // Worker: sign in (if needed), then profile + consoles -> Home.
    void job_home() {
        set_failure_title("Couldn\xE2\x80\x99t sign in");
        PlayerProfile p;
        bool have_profile = false;
        if (!sign_in_.has_session()) {
            {
                std::lock_guard<std::mutex> lock(m_);
                signin_ = {};
                screen_ = Screen::SignIn;
            }
            while (!sign_in_.has_session()) {
                auto signed_in = sign_in_.sign_in(
                    [this](const SignInRequest &request) {
                        LOGI("auth", "Sign-in code shown (expires in %d s)", request.expires_in_seconds);
                        if (diagnostics_ && !request.code.empty())
                            diagnostics_->add_private_terms({request.code});
                        std::lock_guard<std::mutex> lock(m_);
                        signin_.uri = request.uri;
                        signin_.code = request.code;
                        code_deadline_ =
                            std::chrono::steady_clock::now() + std::chrono::seconds(request.expires_in_seconds);
                    },
                    [this] { return cancel_.load(); });
                if (signed_in) {
                    p = *signed_in;
                    have_profile = true;
                    break;
                }
                if (signed_in.error().code == "expired") {
                    LOGI("auth", "Code expired; getting a new one");
                    std::lock_guard<std::mutex> lock(m_);
                    signin_.code.clear();
                    continue;
                }
                if (signed_in.error().code == "cancelled") throw Stream::Cancelled();
                if (signed_in.error().code == "rejected") {
                    rejected_ = true;
                    return;
                }
                throw std::runtime_error("Sign-in failed. Check the code and your connection, then try again.");
            }
            set_busy("Loading your profile", "");
        }
        if (!have_profile) {
            set_failure_title("Couldn\xE2\x80\x99t load your profile");
            auto restored = sign_in_.restore();
            if (!restored) {
                if (restored.error().code == "rejected") {
                    rejected_ = true;
                    return;
                }
                throw std::runtime_error("Couldn\xE2\x80\x99t load your profile. Check your connection and try again.");
            }
            p = *restored;
        }
        std::string pic;
        if (!p.picture_url.empty()) {
            ports::HttpRequest request;
            request.method = "GET";
            request.url = p.picture_url + (p.picture_url.find('?') == std::string::npos ? "?" : "&") +
                          "w=208&h=208&format=png";
            request.headers["Accept"] = "image/*";
            auto r = http_.send(request);
            if (r && r->ok()) pic = r->body;
            else LOGW("main", "Gamerpic download failed (%ld)", r ? r->status : 0);
        }
        set_failure_title("Couldn\xE2\x80\x99t load cloud games");
        set_busy("Loading your profile", "Fetching consoles and cloud games");
        std::vector<Console> consoles;
        std::vector<Game> titles;
        std::string catalog_error;
        std::thread con_thread([this, &consoles] {
            try {
                auto result = catalog_.consoles();
                if (result) consoles = *result;
                else LOGW("main", "Remote Play consoles unavailable: %s", result.error().message_key.c_str());
            } catch (const std::exception &e) {
                LOGW("main", "Remote Play consoles unavailable: %s", e.what());
            }
        });
        try {
            auto loaded = catalog_.load_with_recent(CatalogOffering::GamePass, 25);
            if (loaded) titles = *loaded;
            else catalog_error = loaded.error().message_key;
        } catch (const std::exception &e) {
            catalog_error = e.what();
        }
        con_thread.join();
        size_t recent_count = 0;
        for (const auto &t : titles) if (t.recent) recent_count++;
        if (catalog_error.empty() && !titles.empty()) {
            // Prefetch Store display metadata for the first visible page so the first paint already
            // shows real game titles (not titleIds).
            int initial_filter = recent_count == 0 ? 1 : 0;
            auto filter = static_cast<CatalogFilter>(initial_filter);
            std::vector<const Game *> sel;
            for (const auto &t : titles)
                if (application::matches_filter(t, filter)) sel.push_back(&t);
            if (filter == CatalogFilter::Recent)
                std::sort(sel.begin(), sel.end(), [](const Game *a, const Game *b) {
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
            LOGD("main", "Console: %s (%s) status %d", c.name.c_str(), c.type.c_str(), static_cast<int>(c.status));
        if (!catalog_error.empty()) throw std::runtime_error(catalog_error);
        for (size_t i = 0; i < titles.size() && i < 8; i++)
            LOGD("main", "Title: %s (%s)", titles[i].name.c_str(), titles[i].id.c_str());
        LOGI("main", "Cloud catalog: %zu titles, %zu recent, %zu consoles", titles.size(), recent_count,
             consoles.size());
        if (diagnostics_)
            diagnostics_->add_private_terms({p.gamertag, p.display_name, p.real_name});
        std::lock_guard<std::mutex> lock(m_);
        if (cancel_) throw Stream::Cancelled();
        home_.gamertag = p.gamertag;
        home_.display_name = p.display_name;
        home_.real_name = p.real_name;
        home_.tab = 0;
        home_.tab_cursor = 0;
        home_.filter = recent_count == 0 ? 1 : 0;
        home_.focus = titles.empty() ? -3 : 1;
        home_.console_card_focus = 0;
        home_.saved_grid_focus = 1;
        set_titles(titles);
        set_consoles(consoles);
        home_.confirm_exit = false;
        home_confirm_ = 0;
        home_dialog_focus_ = 1;
        search_dirty_ = true;
        refresh_settings_rows();
        last_refresh_ms_ = clock_.monotonic_ms();
        avatar_bytes_ = pic;
        avatar_dirty_ = true;
        screen_ = Screen::Home;
    }

    // Worker: start a cloud session for title `t` -> Streaming.
    void job_connect_cloud(const Game &t) {
        StreamOptions opts = make_stream_options(false);
        LOGI("main", "Cloud session locale %s, UTC offset %d min, %dx%d (%s), max %d fps, res %s", opts.locale.c_str(),
             opts.tz_offset_minutes, opts.width, opts.height, opts.os_name.c_str(), opts.max_fps,
             settings_.resolution_label(g_modern_tv).c_str());
        stream_width_.store(opts.width);
        stream_height_.store(opts.height);
        sink_.set_audio_target_ms(Settings::kAudio[settings_.audio]);
        sink_.set_video_info(opts.width, opts.height, opts.max_fps);
        {
            std::lock_guard<std::mutex> lock(m_);
            busy_detail_ = "Starting cloud session";
            if (cancel_) throw Stream::Cancelled();
        }
        auto wait = catalog_.wait_text(t.id);
        if (wait && !wait->empty()) {
            std::lock_guard<std::mutex> lock(m_);
            busy_detail_ = *wait;
        }
        stream_adapter_.set_options(opts);
        ports::TransportConfig config;
        config.prefer_ipv6 = opts.prefer_ipv6;
        config.max_kbps = opts.max_kbps;
        auto started = session_use_case_.start_cloud(t.id, config);
        if (!started) {
            if (started.error().code == "cancelled") throw Stream::Cancelled();
            throw std::runtime_error(started.error().message_key);
        }
        if (!stream_adapter_.stream()) throw std::runtime_error("The stream ended before it started.");
        last_stats_ = std::chrono::steady_clock::now();
        stream_started_ = std::chrono::steady_clock::now();
        drew_stream_hint_ = false;
        drew_stall_hint_ = false;
        stall_hint_pending_ = false;
        stall_hint_shown_ = false;
        stall_hint_until_ = {};
        hud_lines_.clear();
        drawn_hud_lines_.clear();
        last_hud_ = {};
        std::lock_guard<std::mutex> lock(m_);
        if (cancel_) throw Stream::Cancelled();
        stream_kind_cloud_ = true;
        stream_console_id_.clear();
        stream_desc_ = t.name;
        session_overlay_ = false;
        pip_live_ = false;
        pip_paused_ = false;
        screen_ = Screen::Streaming;
    }

    // Worker: ask Xbox SmartGlass to restart the linked console after the stream stopped.
    void job_restart_console(const ConsoleId &console_id) {
        auto result = console_control_.restart_console(console_id);
        if (result) {
            show_error("Restarting Xbox",
                       "Your console is restarting. It will be back online in about a minute.", "OK");
            return;
        }
        show_error("Couldn\xE2\x80\x99t restart Xbox", result.error().message_key, "OK");
    }

    // Worker: start a Remote Play session on console `c` -> Streaming.
    void job_connect_console(const Console &c) {
        StreamOptions opts = make_stream_options(true);
        LOGI("main", "Remote Play locale %s, UTC offset %d min, %dx%d (%s), max %d fps, res %s", opts.locale.c_str(),
             opts.tz_offset_minutes, opts.width, opts.height, opts.os_name.c_str(), opts.max_fps,
             settings_.resolution_label(g_modern_tv).c_str());
        stream_width_.store(opts.width);
        stream_height_.store(opts.height);
        sink_.set_audio_target_ms(Settings::kAudio[settings_.audio]);
        sink_.set_video_info(opts.width, opts.height, opts.max_fps);
        {
            std::lock_guard<std::mutex> lock(m_);
            busy_detail_ = "Starting Remote Play";
            if (cancel_) throw Stream::Cancelled();
        }
        stream_adapter_.set_options(opts);
        ports::TransportConfig config;
        config.prefer_ipv6 = opts.prefer_ipv6;
        config.max_kbps = opts.max_kbps;
        auto started = session_use_case_.start_console(c.id, config);
        if (!started) {
            if (started.error().code == "cancelled") throw Stream::Cancelled();
            throw std::runtime_error(started.error().message_key);
        }
        if (!stream_adapter_.stream()) throw std::runtime_error("The stream ended before it started.");
        last_stats_ = std::chrono::steady_clock::now();
        stream_started_ = std::chrono::steady_clock::now();
        drew_stream_hint_ = false;
        drew_stall_hint_ = false;
        stall_hint_pending_ = false;
        stall_hint_shown_ = false;
        stall_hint_until_ = {};
        hud_lines_.clear();
        drawn_hud_lines_.clear();
        last_hud_ = {};
        std::lock_guard<std::mutex> lock(m_);
        if (cancel_) throw Stream::Cancelled();
        stream_kind_cloud_ = false;
        stream_console_id_ = c.id;
        stream_desc_ = c.name;
        session_overlay_ = false;
        pip_live_ = false;
        pip_paused_ = false;
        screen_ = Screen::Streaming;
    }

    void watch_stream() {
        if (!stream_->running()) {
            auto why = stream_->end_reason();
            std::string detail = describe_console_disconnect(stream_->end_detail());  // before stop_stream() frees it
            LOGI("main", "Stream ended (%d)", static_cast<int>(why));
            bool cloud = stream_kind_cloud_;
            stop_stream();
            std::string text = why == Stream::EndReason::ConsoleDisconnected
                                   ? (cloud ? "Your cloud session ended." : "Your Xbox ended the stream.")
                                   : (cloud ? "The connection to your cloud session was lost."
                                            : "The connection to your Xbox was lost.");
            if (!detail.empty()) text += "\n\n" + std::string(i18n::tr("Reason given")) + ": " + detail;
            show_error("The stream ended", text, "Reconnect");
            return;
        }
        if (!pip_paused_ && sink_.take_keyframe_request()) stream_->request_keyframe();
        if (sink_.failed()) {
            stop_stream();
            show_error("Couldn\xE2\x80\x99t start the video", "The TV\xE2\x80\x99s video decoder failed to open.");
            return;
        }
        if (!stall_hint_pending_ && !stall_hint_shown_ && stream_adapter_.network_trouble())
            stall_hint_pending_ = true;
        if (ports::log_debug_enabled() && std::chrono::steady_clock::now() - last_stats_ > std::chrono::seconds(5)) {
            log_stats(stream_adapter_, sink_);
            last_stats_ = std::chrono::steady_clock::now();
        }
    }

    void maybe_controller_menu() {
        auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(m_);
        bool trigger = false;
        for (int i = 0; i < 4; i++) {
            bool held = (pads_mask_ & (1u << i)) && (pads_[i].buttons & GamepadButton::kGuide);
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
            menu_open_ = true;
            menu_focus_ = 0;
            stream_confirm_ = 0;
            stream_dialog_focus_ = 1;
            sync_stream_gamepads_locked(false);
            LOGI("input", "Controller Guide long-press: opening native stream menu");
        }
    }

    void update_hud() {
        if (!stream_) return;
        auto now = std::chrono::steady_clock::now();
        if (last_hud_.time_since_epoch().count() == 0) {
            auto initial = stream_adapter_.stats_snapshot();
            last_hud_ = now;
            hud_prev_frames_ = initial.video_frames;
            hud_prev_bytes_ = initial.video_bytes;
            return;
        }
        double dt = std::chrono::duration<double>(now - last_hud_).count();
        auto s = stream_adapter_.stats_snapshot();
        uint64_t frames = s.video_frames, bytes = s.video_bytes;
        double fps = dt > 0.05 ? (frames - hud_prev_frames_) / dt : 0;
        double mbps = dt > 0.05 ? (bytes - hud_prev_bytes_) * 8.0 / dt / 1e6 : 0;
        last_hud_ = now;
        hud_prev_frames_ = frames;
        hud_prev_bytes_ = bytes;
        application::HudInputs in;
        in.stats = std::move(s);
        in.cloud = stream_kind_cloud_;
        in.width = stream_width_.load();
        in.height = stream_height_.load();
        in.fps_tenths = static_cast<uint32_t>(std::max(0.0, fps) * 10.0 + 0.5);
        in.mbps_tenths = static_cast<uint32_t>(std::max(0.0, mbps) * 10.0 + 0.5);
        in.decoded_frames = sink_.fed();
        in.decoder_errors = sink_.errors();
        const uint64_t dropped = sink_.audio_dropped();
        in.audio_dropped_ms_tenths = static_cast<uint32_t>((dropped * 10 + 24) / 48);
        in.audio_feed_errors = sink_.audio_feed_errors();
        in.video_latency_us = sink_.video_latency_us();
        hud_lines_ = application::format_hud_lines(in, &i18n::tr);
    }

    void mask_pixel_rect(std::vector<uint8_t> &pixels, int w, int h, int lx, int ly, int lw, int lh) {
        int logic_w = std::max(1, ui_.width());
        int logic_h = std::max(1, ui_.height());
        int x0 = std::clamp(lx * w / logic_w, 0, w);
        int y0 = std::clamp(ly * h / logic_h, 0, h);
        int x1 = std::clamp((lx + lw) * w / logic_w, 0, w);
        int y1 = std::clamp((ly + lh) * h / logic_h, 0, h);
        for (int y = y0; y < y1; y++) {
            uint8_t *row = pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
            for (int x = x0; x < x1; x++) {
                row[x * 4 + 0] = 10;
                row[x * 4 + 1] = 12;
                row[x * 4 + 2] = 16;
                row[x * 4 + 3] = 255;
            }
        }
    }

    // Reads back the rendered frame before SDL_RenderPresent for dev-only UI screenshots.
    // Redacts/refuses screens that can expose credentials, account chips or device addresses.
    void capture_pending_ui_screenshot(Screen screen) {
        if (!pending_ui_screenshot_) return;
        auto done = std::move(pending_ui_screenshot_);
        pending_ui_screenshot_ = nullptr;
        auto fail = [&](const std::string &err) { done({}, err); };
        if (screen == Screen::SignIn) {
            fail("sign-in screen contains a device code/QR and is not capturable; use sanitized state/logs");
            return;
        }
        if (screen == Screen::Pair) {
            fail("pairing screen shows controller device addresses; use sanitized state/logs instead");
            return;
        }
        if ((screen == Screen::Busy && busy_show_log_) || (screen == Screen::Error && err_show_log_) ||
            (screen == Screen::Streaming && settings_.logs != 0)) {
            fail("log overlay is visible and raw debug logs may contain private endpoints; use the sanitized logs "
                 "command or disable the log overlay");
            return;
        }
        SDL_Renderer *ren = ui_.renderer();
        int w = 0, h = 0;
        SDL_GetRendererOutputSize(ren, &w, &h);
        if (w <= 0 || h <= 0 || w > 4096 || h > 4096) {
            fail("unsupported renderer output size");
            return;
        }
        std::vector<uint8_t> pixels(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        if (SDL_RenderReadPixels(ren, nullptr, SDL_PIXELFORMAT_RGBA32, pixels.data(), w * 4) != 0) {
            fail(std::string("SDL_RenderReadPixels: ") + SDL_GetError());
            return;
        }
        std::string note = "SDL UI readback (NDL video plane not included; transparent PiP hole is intentional)";
        if (screen == Screen::Home) {
            int margin = std::max(48, ui_.width() * 64 / 1920);
            int right = ui_.width() - margin;
            mask_pixel_rect(pixels, w, h, right - 300, 16, 316, 68);
            note += "; account chip masked";
        }
        std::vector<uint8_t> bmp = diagnostics::encode_bmp_rgba(pixels.data(), w, h);
        if (bmp.empty()) {
            fail("BMP encoding failed");
            return;
        }
        diagnostics::DiagnosticImage img;
        img.mode = "ui";
        img.mime = "image/bmp";
        img.width = w;
        img.height = h;
        img.bytes = std::move(bmp);
        img.note = std::move(note);
        done(std::move(img), "");
    }

    void draw(Screen screen, double t) {
        ui_.begin_frame();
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
            screens::stream_menu(ui_, menu_focus_, settings_.hud != 0, settings_.logs != 0, stream_desc_,
                                 stream_kind_cloud_, stream_confirm_, stream_dialog_focus_);
            capture_pending_ui_screenshot(screen);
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
                if (idle != drew_idle_ || pending_ui_screenshot_) {
                    screens::idle_warning(ui_, idle);
                    capture_pending_ui_screenshot(screen);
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
                if (!active_hint && stall_hint_pending_ && !stall_hint_shown_) {
                    stall_hint_pending_ = false;
                    stall_hint_shown_ = true;
                    stall_hint_until_ = now + std::chrono::seconds(6);
                }
                bool stall_hint = !active_hint && stall_hint_shown_ && now < stall_hint_until_;
                if (active_hint || stall_hint) {
                    if (!drew_stream_hint_ || drew_stall_hint_ != stall_hint || pending_ui_screenshot_) {
                        ui_.clear({0, 0, 0, 0});
                        screens::stream_hint(ui_, stall_hint
                                                      ? i18n::tr("Wi-Fi stalls detected. Try Ethernet or a lower bitrate.")
                                                      : "EXIT / hold Guide: menu");
                        capture_pending_ui_screenshot(screen);
                        SDL_RenderPresent(ui_.renderer());
                        drew_transparent_ = true;
                        drew_stream_hint_ = true;
                        drew_stall_hint_ = stall_hint;
                    }
                    return;
                }
                if (drew_stream_hint_) {
                    ui_.clear({0, 0, 0, 0});
                    capture_pending_ui_screenshot(screen);
                    SDL_RenderPresent(ui_.renderer());
                    drew_transparent_ = true;
                    drew_stream_hint_ = false;
                    drew_stall_hint_ = false;
                    return;
                }
                if (drew_hud_ || drew_log_) {
                    ui_.clear({0, 0, 0, 0});
                    capture_pending_ui_screenshot(screen);
                    SDL_RenderPresent(ui_.renderer());
                    drew_transparent_ = true;
                    drew_hud_ = drew_log_ = false;
                    drawn_hud_lines_.clear();
                    drawn_log_lines_.clear();
                    return;
                }
                if (pending_ui_screenshot_) {
                    ui_.clear({0, 0, 0, 0});
                    capture_pending_ui_screenshot(screen);
                    SDL_RenderPresent(ui_.renderer());
                    drew_transparent_ = true;
                    drew_stream_hint_ = false;
                    drew_hud_ = drew_log_ = false;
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
            if (hud_changed || logs_changed || clearing || (!drew_hud_ && !drew_log_) || pending_ui_screenshot_) {
                ui_.clear({0, 0, 0, 0});
                if (want_hud && !hud_lines_.empty()) screens::hud(ui_, hud_lines_);
                if (want_logs && !logs.empty()) screens::log_overlay(ui_, logs);
                capture_pending_ui_screenshot(screen);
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
        bool pip_active = session_overlay_ && stream_ != nullptr;
        bool pip_live = pip_live_;
        bool pip_paused = pip_paused_;
        bool pip_modal = pip_active &&
                         ((screen == Screen::Settings && settings_confirm_action_ != 0) ||
                          (screen == Screen::Pair && pair_state_.confirm_unpair) ||
                          (screen == Screen::Home && home_confirm_ != 0));
        std::string pip_title = stream_desc_;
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
                home_.search_query = search_.query;
                home_.confirm_exit = home_confirm_ != 0;
                home_.confirm_exit_session = home_confirm_session_;
                home_.dialog_focus = home_dialog_focus_;
                screens::home(ui_, home_, pip_active);
                break;
            }
            case Screen::Settings: {
                auto &rows = settings_rows_;
                int confirm_action = settings_confirm_action_;
                int dialog = settings_dialog_focus_;
                lock.unlock();
                screens::settings(ui_, rows, settings_focus_, confirm_action, dialog, pip_active);
                break;
            }
            case Screen::Search: {
                // Draw directly under the lock; copying thousands of results every frame is costly.
                search_.pad_present = pad_present_;
                search_.pad_name = pad_name_;
                search_.hint_pad = last_input_pad_.load() && pad_present_;
                screens::search(ui_, search_, pip_active);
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
                screens::pairing(ui_, p, pip_active);
                break;
            }
            case Screen::Error: {
                std::string title = err_title_, msg = err_msg_, ok_label = err_ok_label_;
                bool show_log = err_show_log_;
                lock.unlock();
                screens::error(ui_, title, msg, show_log ? log_tail(8) : std::vector<std::string>{},
                               ok_label.c_str());
                break;
            }
            case Screen::Streaming:
                break;
        }
        if (pip_active && !pip_modal &&
            (screen == Screen::Home || screen == Screen::Settings || screen == Screen::Search || screen == Screen::Pair))
            screens::pip_overlay(ui_, pip_title, pip_live, pip_paused);
        capture_pending_ui_screenshot(screen);
        SDL_RenderPresent(ui_.renderer());
    }

    void show_error(const std::string &title, const std::string &msg, const char *ok_label = "Try again") {
        {
            std::lock_guard<std::mutex> lock(m_);
            err_title_ = title;
            err_msg_ = msg;
            err_ok_label_ = ok_label ? ok_label : "Try again";
            err_show_log_ = busy_show_log_;
            screen_ = Screen::Error;
        }
        if (diagnostics_) diagnostics_->record_event({"error", title, msg});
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
        Stream *s = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_);
            s = stream_;
            stream_ = nullptr;
        }
        if (!s) return;
        pad_buttons_ = pending_release_ = 0;
        menu_open_ = false;
        stream_confirm_ = 0;
        stream_dialog_focus_ = 1;
        stream_console_id_.clear();
        hud_lines_.clear();
        drawn_hud_lines_.clear();
        drew_hud_ = false;
        drew_transparent_ = false;
        drew_stream_hint_ = false;
        drew_stall_hint_ = false;
        stall_hint_pending_ = false;
        stall_hint_shown_ = false;
        stall_hint_until_ = {};
        last_hud_ = {};
        session_overlay_ = false;
        pip_live_ = false;
        pip_paused_ = false;
        session_use_case_.stop();
        sink_.close();
    }

    ports::AuthPort &auth_;
    ports::ConsoleControlPort &console_control_;
    application::SignInUseCase &sign_in_;
    application::CatalogUseCase &catalog_;
    application::SessionUseCase &session_use_case_;
    StreamSessionAdapter &stream_adapter_;
    ports::StoragePort &storage_;
    ports::ClockPort &clock_;
    ports::WindowPort &window_;
    ports::HttpPort &http_;
    ports::MediaSinkPort &sink_;
    ui::Ui &ui_;
    diagnostics::LocalDiagnostics *diagnostics_ = nullptr;
    VirtualInputSource *virtual_input_ = nullptr;
    std::string platform_release_;
    std::thread worker_;
    std::atomic<bool> job_finished_{true};
    std::mutex m_;
    Screen screen_ = Screen::Busy;
    screens::SignIn signin_;
    screens::Home home_;
    std::vector<Game> titles_;
    std::vector<Game> all_titles_;
    std::vector<Console> consoles_;
    screens::SearchState search_;
    screens::PairState pair_state_;
    int search_return_tab_ = 0;
    int settings_return_tab_ = 0;
    int settings_confirm_action_ = 0;  // 0 none, 1 sign out, 2 restore defaults
    int settings_dialog_focus_ = 1;
    std::vector<screens::SettingRow> settings_rows_;
    bool search_dirty_ = true;
    int home_confirm_ = 0;           // 0 none, 1 quit confirmation (Home Back/Exit)
    bool home_confirm_session_ = false;
    int home_dialog_focus_ = 1;
    int stream_confirm_ = 0;         // 0 none, 1 end session, 2 quit app, 3 restart console
    int stream_dialog_focus_ = 1;
    int pointer_x_ = 0, pointer_y_ = 0;
    bool pointer_active_ = false;
    bool cursor_shown_ = true;
    std::chrono::steady_clock::time_point last_pointer_move_{};
    std::chrono::steady_clock::time_point stream_started_{};
    bool drew_stream_hint_ = false, drew_stall_hint_ = false;
    bool stall_hint_pending_ = false, stall_hint_shown_ = false;
    std::chrono::steady_clock::time_point stall_hint_until_{};
    std::chrono::steady_clock::time_point nexus_since_[4]{};
    bool nexus_triggered_[4]{};
    std::atomic<bool> last_input_pad_{false};
    std::atomic<bool> last_input_ps_{false};
    std::vector<std::string> hud_lines_, drawn_hud_lines_, drawn_log_lines_;
    bool drew_hud_ = false, drew_log_ = false;
    std::chrono::steady_clock::time_point last_hud_{}, last_logs_{};
    uint64_t hud_prev_frames_ = 0, hud_prev_bytes_ = 0;
    bool stream_kind_cloud_ = true;
    ConsoleId stream_console_id_;
    std::atomic<int> stream_width_{1280}, stream_height_{720};
    bool session_overlay_ = false;
    std::string stream_desc_;
    std::string avatar_bytes_;
    bool avatar_dirty_ = false;
    SDL_Texture *avatar_ = nullptr;
    std::chrono::steady_clock::time_point code_deadline_{};
    std::string busy_title_, busy_detail_, err_title_, err_msg_, err_ok_label_;
    bool busy_show_log_ = false, err_show_log_ = false;
    std::string failure_title_ = "Something went wrong";
    std::function<void()> on_error_ok_, on_error_back_;
    Stream *stream_ = nullptr;
    std::atomic<bool> cancel_{false}, quit_{false}, after_cancel_{false}, rejected_{false};
    bool drew_transparent_ = false;
    int drew_idle_ = 0;  // seconds shown on the idle banner, 0 = none
    std::chrono::steady_clock::time_point last_stats_{};
    int64_t last_refresh_ms_ = 0;
    Settings settings_;
    ArtService art_;
    std::unordered_map<std::string, SDL_Texture *> art_tex_;
    std::list<std::string> art_order_;
    std::thread art_decode_thread_;
    std::mutex art_decode_mutex_;
    std::condition_variable art_decode_cv_;
    std::deque<ImageResult> art_decode_in_;
    std::deque<DecodedArt> art_decode_out_;
    bool art_decode_stop_ = true;
    std::atomic<bool> art_req_dirty_{false};
    uint64_t art_visible_hash_ = 0;
    bool art_hash_valid_ = false;
    bool pip_live_ = false;
    bool pip_paused_ = false;
    int settings_focus_ = 0;
    static constexpr auto kMinHold = std::chrono::milliseconds(150);
    uint16_t pad_buttons_ = 0, pending_release_ = 0;
    std::chrono::steady_clock::time_point pressed_at_[16]{};
    bool menu_open_ = false;
    int menu_focus_ = 0;
    EvdevGamepad evdev_;
    GamepadState pads_[4];
    uint8_t pads_mask_ = 0;
    std::string pad_names_[4];
    std::string pad_name_;
    uint16_t prev_pad_buttons_[4]{};
    std::deque<UiAction> pad_keys_;
    bool pad_present_ = false;
    std::atomic<int> layout_atomic_{0};
    std::atomic<int> deadzone_atomic_{4};
    bool cloudgame_on_ = false;
    std::string last_diag_screen_;
    std::function<void(diagnostics::DiagnosticImage, std::string)> pending_ui_screenshot_;
};

}  // namespace

int main(int argc, char *argv[]) {
    app_setup();
    // Verbose logging and the local-only diagnostics bridge are opt-in: XS_DEBUG=1 or conf/debug.
    bool debug = getenv("XS_DEBUG") || access("conf/debug", F_OK) == 0;
    if (debug && getenv("APPID")) {
        if (!freopen("/tmp/xcloud-native.log", "w", stderr)) perror("freopen");
        setvbuf(stderr, nullptr, _IOLBF, 0);
    }
    std::string home = getenv("HOME") ? getenv("HOME") : ".";
    std::unique_ptr<VirtualInputSource> virtual_input;
    std::unique_ptr<diagnostics::LocalDiagnostics> diagnostics;
    App *app_ptr = nullptr;
    if (debug) {
        virtual_input = std::make_unique<VirtualInputSource>();
        VirtualInputSource *vi = virtual_input.get();
        diagnostics::LocalDiagnosticsOptions opts;
        opts.socket_path = home + "/conf/diagnostics.sock";
        diagnostics::DiagnosticHooks hooks;
        hooks.get_state = [&app_ptr]() -> ports::DiagnosticState {
            return app_ptr ? app_ptr->build_diagnostics_state() : ports::DiagnosticState{};
        };
        hooks.request_ui_screenshot =
            [&app_ptr](std::function<void(diagnostics::DiagnosticImage, std::string)> done) {
                if (!app_ptr) {
                    done({}, "app is not ready");
                    return;
                }
                app_ptr->request_ui_screenshot(std::move(done));
            };
        hooks.capture_full_screenshot = [&app_ptr](std::string &error) -> diagnostics::DiagnosticImage {
            if (!app_ptr) {
                error = "app is not ready";
                return {};
            }
            return app_ptr->capture_full_screenshot(error);
        };
        hooks.panic = [&app_ptr]() {
            if (app_ptr) app_ptr->panic();
        };
        hooks.inject = [vi](const application::UiAct &act) -> bool {
            switch (act.kind) {
                case application::UiActKind::Tab:
                    return vi->enqueue_semantic_click(screens::hit::kTabBase + act.index);
                case application::UiActKind::Filter:
                    return vi->enqueue_semantic_click(screens::hit::kFilterBase + act.index);
                case application::UiActKind::PointerMove:
                    return vi->enqueue_pointer_move(act.x, act.y);
                case application::UiActKind::PointerClick:
                    return vi->enqueue_pointer_click(act.x, act.y);
                default:
                    return vi->enqueue_remote(application::to_ui_action(act.kind));
            }
        };
        hooks.clear_input = [vi]() { vi->clear(); };
        diagnostics = std::make_unique<diagnostics::LocalDiagnostics>(std::move(opts), std::move(hooks));
    }
    std::unique_ptr<DebugLogSink> debug_log;
    if (diagnostics) {
        debug_log = std::make_unique<DebugLogSink>(diagnostics.get());
        ports::set_log_port(debug_log.get());
    } else {
        install_posix_log();
    }
    ports::set_log_debug(debug);
    LOGI("main", "OpenXCloud starting (debug=%s)", debug ? "on" : "off");
    if (argc > 1) LOGD("main", "Launch parameters present");

    http::global_init();
    if (access("/etc/ssl/certs/ca-certificates.crt", R_OK) == 0) http::set_ca_bundle("/etc/ssl/certs/ca-certificates.crt");

    // Capability probe: cloudgame_active window hint only on webOS 8.3+ (not on webOS 4.x).
    std::string release = webos_release();
    std::vector<int> ver = version_parts(release);
    g_modern_tv = !ver.empty() && ver[0] >= 5;
    g_cloudgame_capable = !ver.empty() && (ver[0] > 8 || (ver[0] == 8 && ver.size() > 1 && ver[1] >= 3));
    if (g_cloudgame_capable) LOGI("main", "webOS >= 8.3: cloudgame_active available while streaming");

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
    SdlWindow window;
    if (!window.open({1920, 1080, true})) {
        LOGE("main", "Unable to create the fullscreen SDL window");
        SS4S_Quit();
        SDL_Quit();
        return 1;
    }
    SS4S_PostInit(argc, argv);
    LOGI("main", "webOS output modules: video %s, audio %s", SS4S_GetVideoModuleName() ? SS4S_GetVideoModuleName() : "none",
         SS4S_GetAudioModuleName() ? SS4S_GetAudioModuleName() : "none");
    webos::probe_receive_buffer();

    SS4S_Player *player = SS4S_PlayerOpen();
    // webOS 5+ NDL v2 loads audio+video as one media unit; the sink has a bounded audio-open
    // fallback so video still loads if audio never opens (webOS 4 is a no-op).
    SS4S_PlayerSetWaitAudioVideoReady(player, true);
    int ret = 0;
    {
        storage::FileStorage storage(home + "/conf");
        Auth auth(storage, "tokens.json");
        XboxAuthClient auth_client(auth);
        CurlHttpClient http_client;
        XboxCatalogClient catalog_client(http_client, auth_client);
        application::CatalogUseCase catalog_use_case(catalog_client);
        application::SignInUseCase sign_in_use_case(auth_client);

        AudioDecoder decoder;
        Ss4sSink sink(player, decoder);
        XboxArtworkClient artwork_client(http_client);
        StreamSessionAdapter stream_adapter(auth_client, sink);
        application::SessionUseCase session_use_case(stream_adapter, stream_adapter, stream_adapter);
        PosixClock clock;

        ui::Ui ui(window.renderer(), {"/usr/share/fonts", home + "/fonts"});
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
        App app(auth_client, auth_client, sign_in_use_case, catalog_use_case, session_use_case, stream_adapter,
                storage, clock, window, http_client, artwork_client, sink, ui, diagnostics.get(),
                virtual_input.get(), release);
        app_ptr = &app;
        if (diagnostics) {
            std::string diag_error;
            if (diagnostics->start(&diag_error)) {
                LOGI("diag", "Local diagnostics bridge ready at %s (0600 Unix socket)", diagnostics->socket_path().c_str());
            } else {
                LOGW("diag", "Local diagnostics bridge unavailable: %s", diag_error.c_str());
            }
        }
        app.start_gamepads();
        app.load_home();
        auto t0 = std::chrono::steady_clock::now();
        while (app.tick(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count()))
            SDL_Delay(app.streaming() ? 4 : 16);
        app.shutdown();
        app_ptr = nullptr;
        if (diagnostics) diagnostics->stop();
        install_posix_log();
        screens::set_logo(nullptr);
        if (logo) SDL_DestroyTexture(logo);
    }
    SS4S_PlayerClose(player);
    window.close();
    SS4S_Quit();
    SDL_Quit();
    LOGI("main", "Exit %d", ret);
    return ret;
}
