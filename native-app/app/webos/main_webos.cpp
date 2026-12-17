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
#include <optional>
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
#include "adapters/protocol/update/update_client.hpp"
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
#include "core/application/art_lookahead.hpp"
#include "core/application/catalog_use_case.hpp"
#include "core/application/hud_format.hpp"
#include "core/application/navigation.hpp"
#include "core/application/preview_identity.hpp"
#include "core/application/session_use_case.hpp"
#include "core/application/shell_focus.hpp"
#include "core/application/settings.hpp"
#include "core/application/sign_in_use_case.hpp"
#include "core/application/toast.hpp"
#include "core/application/ui_automation.hpp"
#include "core/application/update_check.hpp"
#include "core/domain/input.hpp"
#include "core/ports/artwork_port.hpp"
#include "core/ports/auth_port.hpp"
#include "core/ports/clock_port.hpp"
#include "core/ports/console_control_port.hpp"
#include "core/ports/diagnostics_port.hpp"
#include "core/ports/http_port.hpp"
#include "core/ports/media_ports.hpp"
#include "core/ports/storage_port.hpp"
#include "core/ports/update_port.hpp"
#include "core/ports/window_port.hpp"
#include "ss4s.h"
#include "ss4s/module.h"

#ifndef XC_APP_VERSION
#define XC_APP_VERSION "dev"
#endif

using namespace xs;
using namespace xs::webos;


namespace {

constexpr bool kPreviewBuild =
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
    true;
#else
    false;
#endif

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

unsigned library_facet_bit(int facet) {
    switch (facet) {
        case 0: return catalog_filter::kRecent;
        case 2: return catalog_filter::kGamePass;
        case 3: return catalog_filter::kCloudPlayable;
        case 4: return catalog_filter::kFreeToPlay;
        case 5: return catalog_filter::kOwned;
        default: return catalog_filter::kAll;
    }
}

const char *library_facet_slug(int facet) {
    static const char *const slugs[] = {"recent", "all", "game_pass", "cloud", "free_to_play", "owned"};
    return slugs[std::clamp(facet, 0, 5)];
}

const char *library_facet_name(int facet) {
    static const char *const names[] = {"Recently played", "All games", "Game Pass", "Cloud gaming",
                                        "Free to play", "Owned"};
    return names[std::clamp(facet, 0, 5)];
}

bool library_facet_selected(CatalogFilterMask filters, int facet) {
    if (facet == 1) return filters == catalog_filter::kAll;
    return (filters & library_facet_bit(facet)) != 0;
}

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
    if (label == "Check for updates") return "check_for_updates";
    if (label == "Automatic update check") return "automatic_update_check";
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
                                          const std::vector<std::string> &regions = {},
                                          const std::string &current_version = {}) const {
        std::string b = kBitrates[bitrate] ? std::to_string(kBitrates[bitrate] / 1000) + " Mbit/s"
                                           : std::string(i18n::tr("Auto"));
        std::string region_value = i18n::tr("Auto");
        if (!region.empty()) region_value = region;
        else if (!current_region.empty()) region_value += " (" + current_region + ")";
        std::vector<screens::SettingRow> out = {
            {"Video quality", resolution_label(modern),
             "Auto picks 1080p on newer TVs and 720p on webOS 4. 1080p HQ requests the Tizen profile; some Xbox 360 titles may not support it.", false, ui::Icon::Display, screens::kGroupAudioVideo, resolution, kResolutionCount},
            {"Frame rate", fps_label(modern),
             "Auto uses this TV's maximum decoder rate: 60 fps on webOS 5+, 30 fps on webOS 4.", false, ui::Icon::Gauge, screens::kGroupAudioVideo, fps_mode, 3},
            {"Maximum bitrate", b,
             "Auto uses up to 20 Mbit/s for capable 1080p60 (Wi-Fi starts at 15 and ramps when clean; Ethernet starts at 20), keeps 15 Mbit/s Ethernet / 12 Mbit/s Wi-Fi on legacy 720p30, and adapts to loss or stalls. Explicit caps win; Ethernet is recommended if Wi-Fi stutters.", false, ui::Icon::Signal, screens::kGroupAudioVideo, bitrate, kBitrateCount},
            {"Video codec", kCodecLabels[std::clamp(codec_profile, 0, 2)],
             "Auto offers H.264 Main for 60 fps with Baseline fallback. Compatibility forces Baseline.", false, ui::Icon::Display, screens::kGroupAudioVideo, codec_profile, 3},
            {"Audio buffer", std::to_string(kAudio[audio]) + " ms",
             "Raise it if you hear crackles; lower means less audio delay.", false, ui::Icon::Audio, screens::kGroupAudioVideo, audio, kAudioCount},
            {"Stream language", kLocales[std::clamp(locale, 0, kLocaleCount - 1)], "Language hint sent to the game stream.", false, ui::Icon::Globe, screens::kGroupStreaming, locale, kLocaleCount},
            {"Cloud region", region_value,
             regions.empty() ? "Auto uses the closest Xbox region. Available regions load after sign-in."
                             : "Choose a cloud server region; Auto uses the closest region. Applies after refresh or next launch.",
             false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0},
            {"Prefer IPv6", prefer_ipv6 ? "On" : "Off",
             "Try IPv6 server candidates first; IPv4 candidates stay available as fallback.", false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0, true},
            {"Performance HUD", hud ? "On" : "Off",
             "Shows live fps, bitrate, cap, ping, codec, backend, region, delivery gap, jitter, loss and module-reported video lag while streaming.", false, ui::Icon::PictureInPicture, screens::kGroupStreaming, -1, 0, true},
            {"Controllers", "Manage",
             modern ? "View connected controllers; pair new ones in the TV's Bluetooth settings."
                    : "Scan and pair Bluetooth controllers directly from this app.",
             true, ui::Icon::Controller, screens::kGroupInput, -1, 0},
            {"Controller layout", kLayouts[layout],
             "Remap A/B or X/Y for streaming; PS4/PS5 controllers show PlayStation prompts automatically.", false, ui::Icon::Layout, screens::kGroupInput, layout, 4},
            {"Controller deadzone", kDeadzones[deadzone], "Ignore small stick movement near the center.", false, ui::Icon::Target, screens::kGroupInput, deadzone, 4}};
        out.push_back({"Check for updates", current_version.empty() ? std::string("dev") : current_version,
                       "Checks the latest Homebrew release. OpenXCloud only notifies you and never downloads or installs updates.",
                       true, ui::Icon::Info, screens::kGroupAccount, -1, 0});
        out.push_back({"Automatic update check", auto_update_check ? "On" : "Off",
                       "Checks once per app session after Home is idle and shows a notification when an update is available. Off by default.",
                       false, ui::Icon::Info, screens::kGroupAccount, -1, 0, true});
        out.push_back({"Restore defaults", "Reset", "Reset all settings to their recommended values.", true, ui::Icon::Reset, screens::kGroupAccount, -1, 0});
        out.push_back({"Sign out", "Sign out", "Remove your Microsoft account from this TV.", true, ui::Icon::SignOut, screens::kGroupAccount, -1, 0});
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
        ports::ArtworkPort &artwork, ports::MediaSinkPort &sink, ports::UpdatePort &update_port, ui::Ui &ui,
        diagnostics::LocalDiagnostics *diagnostics, VirtualInputSource *virtual_input,
        std::string platform_release, std::string current_version)
        : auth_(auth), console_control_(console_control), sign_in_(sign_in), catalog_(catalog),
          session_use_case_(session_use_case),
          stream_adapter_(stream_adapter), storage_(storage), clock_(clock), window_(window), http_(http),
          sink_(sink), update_port_(update_port), ui_(ui), diagnostics_(diagnostics),
          virtual_input_(virtual_input), platform_release_(std::move(platform_release)),
          current_version_(std::move(current_version)),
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

    enum class Screen { SignIn, Busy, Home, Library, Consoles, Settings, Pair, Streaming, Error };

    static const char *screen_id(Screen s) {
        switch (s) {
            case Screen::SignIn: return "signin";
            case Screen::Busy: return "busy";
            case Screen::Home: return "home";
            case Screen::Library: return "library";
            case Screen::Consoles: return "consoles";
            case Screen::Settings: return "settings";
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
        if (cur == Screen::Home || cur == Screen::Library || cur == Screen::Consoles) {
            error = "This screen shows the account avatar; use UI readback (account chip masked) or capture Streaming";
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
                case Screen::Library: return "library";
                case Screen::Consoles: return "consoles";
                case Screen::Settings: return "settings";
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
        {
            const int n = static_cast<int>(library_titles_.size());
            const int visible_rows = screens::library_visible_rows(ui_.height(), library_.keyboard_open);
            st.search_query = library_.query;
            st.search_results = n;
            st.search_visible_rows = visible_rows;
            if (n > 0) {
                const int focus_idx = library_.focus >= 1 ? library_.focus - 1 : -1;
                const int saved = std::clamp(std::max(1, library_.saved_focus) - 1, 0, n - 1);
                st.search_scroll_row =
                    library_.keyboard_open
                        ? 0
                        : application::grid_scroll_row_for_focus(
                              library_.scroll_row, focus_idx >= 0 ? focus_idx : saved, n,
                              screens::kLibraryColumns, visible_rows);
            }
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
        auto header_id = [](int cursor) -> std::string {
            switch (cursor) {
                case screens::shell_focus::kGuide: return "nav:guide";
                case screens::shell_focus::kHome: return "nav:home";
                case screens::shell_focus::kConsoles: return "nav:consoles";
                case screens::shell_focus::kLibrary: return "nav:library";
                case screens::shell_focus::kControllers: return "nav:controllers";
                default: return "nav:profile";
            }
        };
        auto header_label = [&](int cursor) -> std::string {
            switch (cursor) {
                case screens::shell_focus::kGuide: return i18n::tr("Guide");
                case screens::shell_focus::kHome: return i18n::tr("Home");
                case screens::shell_focus::kConsoles: return i18n::tr("Consoles");
                case screens::shell_focus::kLibrary: return i18n::tr("Library");
                case screens::shell_focus::kControllers: return i18n::tr("Controllers");
                default: return i18n::tr("Profile");
            }
        };
        auto add_header_actions = [&]() {
            add_action("nav:guide", i18n::tr("Guide"), "nav", shell_.overlay == screens::Overlay::Guide,
                       shell_.header_focused && shell_.header_cursor == screens::shell_focus::kGuide);
            add_action("nav:home", i18n::tr("Home"), "nav", screen_ == Screen::Home,
                       shell_.header_focused && shell_.header_cursor == screens::shell_focus::kHome);
            add_action("nav:consoles", i18n::tr("Consoles"), "nav", screen_ == Screen::Consoles,
                       shell_.header_focused && shell_.header_cursor == screens::shell_focus::kConsoles);
            add_action("nav:library", i18n::tr("Library"), "nav", screen_ == Screen::Library,
                       shell_.header_focused && shell_.header_cursor == screens::shell_focus::kLibrary);
            add_action("nav:controllers", i18n::tr("Controllers"), "nav", false,
                       shell_.header_focused && shell_.header_cursor == screens::shell_focus::kControllers);
            add_action("nav:profile", i18n::tr("Profile"), "nav", shell_.overlay == screens::Overlay::Profile,
                       shell_.header_focused && shell_.header_cursor == screens::shell_focus::kProfile);
        };
        auto set_header_focus = [&](const std::string &prefix) {
            st.focus.kind = "nav";
            st.focus.id = header_id(shell_.header_cursor);
            st.focus.label = header_label(shell_.header_cursor);
            st.focus.path = prefix + "/header/" + st.focus.id;
        };
        auto add_shell_modal = [&](const std::string &prefix) -> bool {
            if (shell_.confirm != screens::kConfirmNone) {
                st.modal = shell_.confirm == screens::kConfirmQuit ? "home_quit" : "profile_sign_out";
                add_dialog(shell_.confirm == screens::kConfirmQuit ? "Quit" : "Sign out", shell_.dialog_focus);
                return true;
            }
            if (shell_.overlay == screens::Overlay::Guide) {
                st.modal = "guide";
                add_action("guide:profile", shell_.gamertag.empty() ? i18n::tr("Profile") : shell_.gamertag,
                           "profile", shell_.overlay_focus == screens::guide_focus::kProfile,
                           shell_.overlay_focus == screens::guide_focus::kProfile);
                if (shell_.has_last_played)
                    add_action("guide:play", tile_label(shell_.last_played), "title",
                               shell_.overlay_focus == screens::guide_focus::kLastPlayed,
                               shell_.overlay_focus == screens::guide_focus::kLastPlayed);
                add_action("guide:home", i18n::tr("Home"), "nav", false,
                           shell_.overlay_focus == screens::guide_focus::kHome);
                add_action("guide:library", i18n::tr("Library"), "nav", false,
                           shell_.overlay_focus == screens::guide_focus::kLibrary);
                add_action("guide:consoles", i18n::tr("My consoles"), "nav", false,
                           shell_.overlay_focus == screens::guide_focus::kConsoles);
                add_action("guide:recent", i18n::tr("Recently played"), "nav", false,
                           shell_.overlay_focus == screens::guide_focus::kRecent);
                add_action("guide:search", i18n::tr("Search"), "search", false,
                           shell_.overlay_focus == screens::guide_focus::kSearch);
                add_action("guide:bottom_consoles", i18n::tr("Consoles"), "nav", false,
                           shell_.overlay_focus == screens::guide_focus::kBottomConsoles);
                add_action("guide:controllers", i18n::tr("Controllers"), "nav", false,
                           shell_.overlay_focus == screens::guide_focus::kControllers);
                add_action("guide:settings", i18n::tr("Settings"), "nav", false,
                           shell_.overlay_focus == screens::guide_focus::kSettings);
                add_action("guide:close", i18n::tr("Close"), "action", false, false);
                static const char *const ids[screens::guide_focus::kCount] = {
                    "guide:profile", "guide:play", "guide:home", "guide:library", "guide:consoles",
                    "guide:recent", "guide:search", "guide:bottom_consoles", "guide:controllers", "guide:settings"};
                static const char *const labels[screens::guide_focus::kCount] = {
                    "Profile", "Play", "Home", "Library", "My consoles", "Recently played", "Search",
                    "Consoles", "Controllers", "Settings"};
                const int f = std::clamp(shell_.overlay_focus, 0, screens::guide_focus::kCount - 1);
                st.focus.kind = "guide";
                st.focus.id = ids[f];
                st.focus.label = i18n::tr(labels[f]);
                st.focus.path = prefix + "/guide/" + st.focus.id;
                return true;
            }
            if (shell_.overlay == screens::Overlay::Profile) {
                st.modal = "profile";
                static const char *const ids[screens::profile_focus::kCount] = {
                    "profile:consoles", "profile:controllers", "profile:settings", "profile:search",
                    "profile:sign_out"};
                static const char *const labels[screens::profile_focus::kCount] = {"My consoles", "Controllers", "Settings",
                                                                           "Search", "Sign out"};
                for (int i = 0; i < screens::profile_focus::kCount; i++) {
                    const bool f = shell_.overlay_focus == i;
                    add_action(ids[i], i18n::tr(labels[i]), i == screens::profile_focus::kSignOut ? "action" : "nav", false, f);
                }
                add_action("profile:close", i18n::tr("Close"), "action", false, false);
                const int f = std::clamp(shell_.overlay_focus, 0, screens::profile_focus::kCount - 1);
                st.focus.kind = "profile";
                st.focus.id = ids[f];
                st.focus.label = i18n::tr(labels[f]);
                st.focus.path = prefix + "/profile/" + st.focus.id;
                return true;
            }
            return false;
        };

        if (screen_ == Screen::Home) {
            if (!add_shell_modal("home")) {
                add_header_actions();
                const int n = static_cast<int>(recent_titles_.size());
                const int jump_focus = home_.focus >= 1 ? home_.focus - 1 : -1;
                const int saved = std::clamp(std::max(1, home_.saved_jump_focus) - 1, 0, std::max(0, n - 1));
                const int page = (jump_focus >= 0 ? jump_focus : saved) / screens::kJumpPerPage;
                const int start = page * screens::kJumpPerPage;
                const int end = std::min(n, start + screens::kJumpPerPage);
                for (int i = start; i < end; i++) {
                    const Game &t = recent_titles_[static_cast<size_t>(i)];
                    add_action("title:" + t.id, game_label(t), "title", home_.focus == i + 1,
                               home_.focus == i + 1);
                }
                const bool has_consoles = !consoles_.empty();
                const int lower_n = has_consoles ? static_cast<int>(consoles_.size())
                                                 : static_cast<int>(home_.featured.size());
                const int lower_page = std::max(0, home_.lower_focus) / screens::kLowerPerPage;
                const int lower_start = lower_page * screens::kLowerPerPage;
                const int lower_end = std::min(lower_n, lower_start + screens::kLowerPerPage);
                for (int i = lower_start; i < lower_end; i++) {
                    if (has_consoles) {
                        const Console &c = consoles_[static_cast<size_t>(i)];
                        const bool f = home_.focus == -4 && home_.lower_focus == i;
                        add_action("console:" + std::to_string(i), console_label(c), "console", f, f);
                    } else {
                        const auto &t = home_.featured[static_cast<size_t>(i)];
                        const bool f = home_.focus == -4 && home_.lower_focus == i;
                        add_action("featured:" + t.game_id, tile_label(t), "title", f, f);
                    }
                }
                if (shell_.header_focused) {
                    set_header_focus("home");
                } else if (home_.focus == -4 && lower_n > 0) {
                    const int i = std::clamp(home_.lower_focus, 0, lower_n - 1);
                    st.focus.kind = has_consoles ? "console" : "title";
                    if (has_consoles) {
                        st.focus.id = "console:" + std::to_string(i);
                        st.focus.label = console_label(consoles_[static_cast<size_t>(i)]);
                    } else {
                        const auto &t = home_.featured[static_cast<size_t>(i)];
                        st.focus.id = "featured:" + t.game_id;
                        st.focus.label = tile_label(t);
                    }
                    st.focus.path = "home/lower/" + st.focus.id;
                } else if (home_.focus >= 1 && home_.focus <= n) {
                    const Game &t = recent_titles_[static_cast<size_t>(home_.focus - 1)];
                    st.focus.kind = "title";
                    st.focus.id = "title:" + t.id;
                    st.focus.label = game_label(t);
                    st.focus.path = "home/jump/" + st.focus.id;
                } else {
                    st.focus.kind = "none";
                    st.focus.path = "home";
                }
            }
        } else if (screen_ == Screen::Library) {
            if (!add_shell_modal("library")) {
                add_header_actions();
                const bool search_focus = !shell_.header_focused && !library_.keyboard_open &&
                                          library_.focus == screens::kLibraryFocusSearch;
                add_action("search:field",
                           library_.query.empty() ? std::string(i18n::tr("Search games")) : library_.query,
                           "search", library_.keyboard_open || search_focus, search_focus);
                if (!library_.query.empty())
                    add_action("search:clear", i18n::tr("Clear"), "action", false, false);
                for (int i = 0; i < 6; i++) {
                    const bool sel = library_facet_selected(library_.filters, i);
                    const bool foc = !shell_.header_focused && library_.focus == screens::kLibraryFocusFilters &&
                                     library_.filter_cursor == i;
                    add_action(std::string("filter:") + library_facet_slug(i), i18n::tr(library_facet_name(i)),
                               "filter", sel, foc);
                }
                std::string focused_key_label;
                if (library_.keyboard_open) {
                    auto rows = screens::keyboard_rows();
                    int flat = 0;
                    for (const auto &row : rows) {
                        for (const auto &key : row) {
                            std::string shown = key;
                            if (key == "SPACE") shown = i18n::tr("Space");
                            else if (key == "CLEAR") shown = i18n::tr("Clear");
                            else if (key == "SEARCH") shown = i18n::tr("Search");
                            else if (key == "DEL") shown = i18n::tr("Del");
                            const bool focused = library_.key_focus == flat;
                            add_action("key:" + key, shown, "key", focused, focused);
                            if (focused) focused_key_label = shown;
                            flat++;
                        }
                    }
                }
                const int n = static_cast<int>(library_titles_.size());
                const int focus_idx = library_.focus >= 1 ? library_.focus - 1 : -1;
                const int saved = std::clamp(std::max(1, library_.saved_focus) - 1, 0, std::max(0, n - 1));
                const int visible_rows = screens::library_visible_rows(ui_.height(), library_.keyboard_open);
                const int scroll_row =
                    n > 0 && !library_.keyboard_open
                        ? application::grid_scroll_row_for_focus(
                              library_.scroll_row, focus_idx >= 0 ? focus_idx : saved, n,
                              screens::kLibraryColumns, visible_rows)
                        : 0;
                const int start = scroll_row * screens::kLibraryColumns;
                const int end = std::min(n, start + visible_rows * screens::kLibraryColumns);
                for (int i = start; i < end; i++) {
                    const Game &t = library_titles_[static_cast<size_t>(i)];
                    add_action("title:" + t.id, game_label(t), "title", library_.focus == i + 1,
                               library_.focus == i + 1);
                }
                if (shell_.header_focused) {
                    set_header_focus("library");
                } else if (library_.keyboard_open && !focused_key_label.empty()) {
                    const int kf = std::clamp(library_.key_focus, 0, 30);
                    auto rows = screens::keyboard_rows();
                    std::string key_id;
                    int flat = 0;
                    for (const auto &row : rows)
                        for (const auto &key : row) {
                            if (flat == kf) key_id = key;
                            flat++;
                        }
                    st.focus.kind = "key";
                    st.focus.id = "key:" + key_id;
                    st.focus.label = focused_key_label;
                    st.focus.path = "library/search/keyboard/" + st.focus.id;
                } else if (library_.focus == screens::kLibraryFocusSearch) {
                    st.focus.kind = "search";
                    st.focus.id = "search:field";
                    st.focus.label =
                        library_.query.empty() ? std::string(i18n::tr("Search games")) : library_.query;
                    st.focus.path = "library/search/search:field";
                } else if (library_.focus == screens::kLibraryFocusFilters) {
                    const int f = std::clamp(library_.filter_cursor, 0, 5);
                    st.focus.kind = "filter";
                    st.focus.id = std::string("filter:") + library_facet_slug(f);
                    st.focus.label = i18n::tr(library_facet_name(f));
                    st.focus.path = "library/filters/" + st.focus.id;
                } else if (library_.focus >= 1 && library_.focus <= n) {
                    const Game &t = library_titles_[static_cast<size_t>(library_.focus - 1)];
                    st.focus.kind = "title";
                    st.focus.id = "title:" + t.id;
                    st.focus.label = game_label(t);
                    st.focus.path = "library/grid/" + st.focus.id;
                } else {
                    st.focus.kind = "none";
                    st.focus.path = "library";
                }
            }
        } else if (screen_ == Screen::Consoles) {
            if (!add_shell_modal("consoles")) {
                add_header_actions();
                const int console_n = static_cast<int>(consoles_.size());
                const int focus_idx = consoles_view_.focus >= 0 ? consoles_view_.focus : -1;
                const int saved = std::clamp(std::max(0, consoles_view_.saved_focus), 0, std::max(0, console_n - 1));
                const int page = (focus_idx >= 0 ? focus_idx : saved) / screens::kConsolesPerPage;
                const int start = page * screens::kConsolesPerPage;
                const int end = std::min(console_n, start + screens::kConsolesPerPage);
                for (int i = start; i < end; i++) {
                    const Console &c = consoles_[static_cast<size_t>(i)];
                    add_action("console:" + std::to_string(i), console_label(c), "console",
                               consoles_view_.focus == i, consoles_view_.focus == i);
                }
                if (shell_.header_focused) {
                    set_header_focus("consoles");
                } else if (consoles_view_.focus >= 0 &&
                           consoles_view_.focus < static_cast<int>(consoles_.size())) {
                    const Console &c = consoles_[static_cast<size_t>(consoles_view_.focus)];
                    st.focus.kind = "console";
                    st.focus.id = "console:" + std::to_string(consoles_view_.focus);
                    st.focus.label = console_label(c);
                    st.focus.path = "consoles/grid/" + st.focus.id;
                } else {
                    st.focus.kind = "none";
                    st.focus.path = "consoles";
                }
            }
        } else if (screen_ == Screen::Settings) {
            if (update_dialog_ != screens::update_dialog::kNone) {
                st.modal = update_dialog_modal_name(update_dialog_);
                const bool two = screens::update_dialog::two_buttons(update_dialog_);
                const int focus = two ? (update_dialog_focus_ == 1 ? 1 : 0) : 0;
                const std::string primary_label =
                    i18n::tr(screens::update_dialog::primary_action_label(update_dialog_));
                add_action("dialog:confirm", primary_label, "dialog", focus == 0, focus == 0);
                if (two) add_action("dialog:cancel", i18n::tr("Close"), "dialog", focus == 1, focus == 1);
                st.focus.kind = "dialog";
                st.focus.id = focus == 0 ? "dialog:confirm" : "dialog:cancel";
                st.focus.label = focus == 0 ? primary_label : std::string(i18n::tr("Close"));
                st.focus.path = st.screen + "/dialog/" + st.focus.id;
            } else if (settings_confirm_action_ != 0) {
                st.modal = settings_confirm_action_ == 1 ? "settings_sign_out" : "settings_restore_defaults";
                add_dialog(settings_confirm_action_ == 1 ? "Sign out" : "Reset", settings_dialog_focus_);
            } else if (!settings_rows_.empty()) {
                static const char *const cat_ids[] = {"audio_video", "streaming", "input", "account"};
                const int cat = std::clamp(settings_category_, 0, screens::kSettingCategories - 1);
                for (int g = 0; g < screens::kSettingCategories; g++) {
                    const bool sel = cat == g;
                    const bool foc = settings_category_focus_ && sel;
                    add_action(std::string("category:") + cat_ids[g], screens::setting_group_label(g), "category",
                               sel, foc);
                }
                const int focus = std::clamp(settings_focus_, 0, static_cast<int>(settings_rows_.size()) - 1);
                for (int i = 0; i < static_cast<int>(settings_rows_.size()); i++) {
                    const auto &row = settings_rows_[static_cast<size_t>(i)];
                    if (row.group != cat) continue;
                    const bool foc = !settings_category_focus_ && i == focus;
                    add_action("setting:" + setting_slug(row.label), i18n::tr(row.label.c_str()),
                               row.action ? "action" : "setting", i == focus, foc);
                }
                if (settings_category_focus_) {
                    st.focus.kind = "category";
                    st.focus.id = std::string("category:") + cat_ids[cat];
                    st.focus.label = screens::setting_group_label(cat);
                    st.focus.path = "settings/categories/" + st.focus.id;
                } else {
                    const auto &row = settings_rows_[static_cast<size_t>(focus)];
                    st.focus.kind = "setting";
                    st.focus.id = "setting:" + setting_slug(row.label);
                    st.focus.label = i18n::tr(row.label.c_str());
                    st.focus.path = "settings/rows/" + st.focus.id;
                }
            } else {
                st.focus.kind = "none";
                st.focus.path = "settings";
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
            } else if (pair_state_.can_pair && !g_modern_tv) {
                int paired_n = static_cast<int>(pair_state_.paired.size());
                int disc_n = static_cast<int>(pair_state_.devices.size());
                int total = 1 + paired_n + disc_n;
                int focus = std::clamp(pair_state_.focus, 0, std::max(0, total - 1));
                int connected_n = 0;
                for (int i = 0; i < 4; i++)
                    if ((pads_mask_ & (1u << i)) && !pad_names_[i].empty()) connected_n++;
                const int need_slots = std::max(total, 1 + std::min(4, connected_n) + 1);
                const int slots = std::clamp(need_slots, 3, 7);
                const int start = std::clamp(focus - std::max(1, slots - 1) / 2, 0, std::max(0, total - slots));
                const int end = std::min(total, start + slots);
                for (int i = start; i < end; i++) {
                    if (i == 0) {
                        add_action("pair:scan", i18n::tr(pair_state_.scanning ? "Scanning" : "Scan for controllers"),
                                   "action", focus == 0, focus == 0);
                    } else if (i <= paired_n) {
                        const auto &d = pair_state_.paired[static_cast<size_t>(i - 1)];
                        add_action("pair:paired:" + std::to_string(i - 1), d.name, "pair_row", focus == i, focus == i);
                    } else {
                        const auto &d = pair_state_.devices[static_cast<size_t>(i - 1 - paired_n)];
                        add_action("pair:device:" + std::to_string(i - 1 - paired_n), d.name, "pair_row", focus == i,
                                   focus == i);
                    }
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
        sv.auto_update_check = settings_.auto_update_check;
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

        auto &upv = st.update;
        upv.current_version = current_version_;
        upv.auto_check = settings_.auto_update_check != 0;
        upv.checking = update_check_running_.load() || update_dialog_ == screens::update_dialog::kChecking;
        upv.dialog = update_dialog_name(update_dialog_);
        upv.latest_version = update_latest_version_;
        upv.release_url = update_dialog_url_;
        upv.toast_count = toasts_.size();
        upv.toast_visible = toast_visible_locked() && !toasts_.empty();
        if (!toasts_.entries().empty()) upv.toast_text = toasts_.entries().back().text;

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
        poll_update_check();
        if (current() == Screen::Home) maybe_auto_update_check();
        update_toast_clock();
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
            // Legacy semantic tab/filter actions target logical destinations, not a visible widget.
            if ((ev.hit_id >= screens::hit::kTabBase && ev.hit_id <= screens::hit::kTabBase + 3) ||
                (ev.hit_id >= screens::hit::kFilterBase && ev.hit_id < screens::hit::kFilterBase + 6)) {
                dispatch_pointer(ev.hit_id);
                return;
            }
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
        settings_rows_ =
            settings_.rows(g_modern_tv, auth_.selected_cloud_region(), auth_.cloud_regions(), current_version_);
        sync_settings_selection_locked();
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
                    if (pressed & GamepadButton::kGuide) ui_keys.push_back(UiAction::Menu);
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
        update_port_.cancel();
        if (update_thread_.joinable()) update_thread_.join();
        stop_stream();
        stream_adapter_.set_stream_observer({});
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
        normalize_shell_focus_locked();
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
            case Screen::Library:
                library_key(k);
                break;
            case Screen::Consoles:
                consoles_key(k);
                break;
            case Screen::Settings:
                settings_key(k);
                break;
            case Screen::Pair:
                pair_key(k == UiAction::Menu ? UiAction::Back : k);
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
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
            application::apply_preview_identity(consoles);
#endif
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

    static bool has_display_name(const Game &t) {
        return !t.name.empty() && t.name != t.id && t.name != t.product_id;
    }

    static std::string game_label(const Game &t) {
        return has_display_name(t) ? t.name : std::string(i18n::tr("Cloud game"));
    }

    static std::string console_label(const Console &c) {
        return c.name.empty() || c.name == c.id ? std::string(i18n::tr("Xbox console")) : c.name;
    }

    static std::string tile_label(const screens::TitleTile &t) {
        return t.name.empty() || t.name == t.game_id || t.name == t.product_id
                   ? std::string(i18n::tr("Cloud game"))
                   : t.name;
    }

    screens::TitleTile make_tile(const Game &t) const {
        screens::TitleTile tile;
        tile.game_id = t.id;
        tile.product_id = t.product_id;
        tile.name = has_display_name(t) ? t.name : std::string();
        tile.badges = {t.entitlement.game_pass, t.entitlement.free_to_play, t.entitlement.owned,
                       t.entitlement.early_access, t.cloud_playable};
        // Thumbnails are cheap per-card art; hero art is bound only by refresh_art_pointers_locked()
        // for active hero/featured contexts so Library tiles never retain hero textures.
        tile.art = art_texture(t.product_id, false);
        tile.hero_art = nullptr;
        tile.meta_loaded = t.meta_loaded;
        return tile;
    }

    const Game *find_game_by_id_locked(const std::string &id) const {
        for (const auto &t : all_titles_)
            if (t.id == id) return &t;
        return nullptr;
    }

    int first_row_in_group_locked(int g) const {
        for (int i = 0; i < static_cast<int>(settings_rows_.size()); i++)
            if (settings_rows_[static_cast<size_t>(i)].group == g) return i;
        return -1;
    }

    int next_setting_group_locked(int from, int dir) const {
        for (int step = 1; step <= screens::kSettingCategories; step++) {
            const int g = ((from + dir * step) % screens::kSettingCategories + screens::kSettingCategories) %
                          screens::kSettingCategories;
            if (first_row_in_group_locked(g) >= 0) return g;
        }
        return std::clamp(from, 0, screens::kSettingCategories - 1);
    }

    void sync_settings_selection_locked() {
        if (settings_rows_.empty()) {
            settings_category_ = 0;
            settings_focus_ = 0;
            return;
        }
        settings_category_ = std::clamp(settings_category_, 0, screens::kSettingCategories - 1);
        int first = first_row_in_group_locked(settings_category_);
        if (first < 0) {
            settings_focus_ = std::clamp(settings_focus_, 0, static_cast<int>(settings_rows_.size()) - 1);
            settings_category_ = std::clamp(settings_rows_[static_cast<size_t>(settings_focus_)].group, 0,
                                            screens::kSettingCategories - 1);
            first = first_row_in_group_locked(settings_category_);
        }
        if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size()) ||
            settings_rows_[static_cast<size_t>(settings_focus_)].group != settings_category_) {
            settings_focus_ = std::max(0, first);
        }
    }

    void refresh_shell_locked() {
        shell_.cloud_count = static_cast<int>(all_titles_.size());
        shell_.console_count = static_cast<int>(consoles_.size());
        shell_.has_last_played = !home_.titles.empty();
        shell_.last_played = home_.titles.empty() ? screens::TitleTile{} : home_.titles[0];
    }

    // With m_ held: enforce the Home/Consoles D-pad focus invariant after state transitions.
    void normalize_shell_focus_locked() {
        application::ShellFocusState f;
        if (screen_ == Screen::Home) f.screen = application::ShellFocusScreen::Home;
        else if (screen_ == Screen::Library) f.screen = application::ShellFocusScreen::Library;
        else if (screen_ == Screen::Consoles) f.screen = application::ShellFocusScreen::Consoles;
        f.modal_open = shell_.overlay != screens::Overlay::None || shell_.confirm != screens::kConfirmNone;
        f.header_focused = shell_.header_focused;
        f.header_cursor = shell_.header_cursor;
        f.home_header_cursor = screens::shell_focus::kHome;
        f.consoles_header_cursor = screens::shell_focus::kConsoles;
        f.home_focus = home_.focus;
        f.home_saved_focus = home_.saved_jump_focus;
        f.home_jump_count = static_cast<int>(home_.titles.size());
        f.home_lower_count = static_cast<int>(home_.consoles.empty() ? home_.featured.size()
                                                                    : home_.consoles.size());
        f.home_lower_focus = home_.lower_focus;
        f.consoles_focus = consoles_view_.focus;
        f.consoles_saved_focus = consoles_view_.saved_focus;
        f.consoles_count = static_cast<int>(consoles_.size());
        application::normalize_shell_focus(f);
        shell_.header_focused = f.header_focused;
        shell_.header_cursor = f.header_cursor;
        home_.focus = f.home_focus;
        home_.saved_jump_focus = f.home_saved_focus;
        home_.lower_focus = f.home_lower_focus;
        consoles_view_.focus = f.consoles_focus;
        consoles_view_.saved_focus = f.consoles_saved_focus;
    }

    // With m_ held: rebuild Home recent/featured tiles from playable cloud titles.
    void rebuild_home_tiles_locked() {
        recent_titles_.clear();
        for (const auto &t : all_titles_)
            if (t.recent && t.cloud_playable) recent_titles_.push_back(t);
        std::sort(recent_titles_.begin(), recent_titles_.end(),
                  [](const Game &a, const Game &b) { return a.recent_rank < b.recent_rank; });
        home_.titles.clear();
        for (const auto &t : recent_titles_) home_.titles.push_back(make_tile(t));
        home_.featured.clear();
        for (const auto &t : all_titles_) {
            if (t.cloud_playable && !t.recent &&
                home_.featured.size() < static_cast<size_t>(screens::kLowerPerPage))
                home_.featured.push_back(make_tile(t));
        }
        if (home_.featured.empty()) {
            for (const auto &t : all_titles_)
                if (t.cloud_playable && home_.featured.size() < static_cast<size_t>(screens::kLowerPerPage))
                    home_.featured.push_back(make_tile(t));
        }
        const int lower_n = home_.consoles.empty() ? static_cast<int>(home_.featured.size())
                                                   : static_cast<int>(home_.consoles.size());
        if (home_.lower_focus < 0) home_.lower_focus = 0;
        if (lower_n > 0 && home_.lower_focus >= lower_n) home_.lower_focus = lower_n - 1;
        if (home_.focus >= 1) {
            if (home_.titles.empty()) {
                home_.focus = lower_n > 0 ? -4 : -2;
                home_.saved_jump_focus = 1;
            } else {
                home_.focus = std::clamp(home_.focus, 1, static_cast<int>(home_.titles.size()));
            }
        }
        if (home_.focus == -4 && lower_n == 0)
            home_.focus = home_.titles.empty() ? -2 : 1;
        if (!home_.titles.empty())
            home_.saved_jump_focus = std::clamp(home_.saved_jump_focus, 1, static_cast<int>(home_.titles.size()));
        refresh_shell_locked();
        normalize_shell_focus_locked();
    }

    // With m_ held: rebuild Library results from AND-combined filters and the inline query.
    void apply_filter_locked() {
        std::string focused_id;
        if (library_.focus >= 1 && library_.focus <= static_cast<int>(library_titles_.size()))
            focused_id = library_titles_[static_cast<size_t>(library_.focus - 1)].id;
        library_.filters &= (catalog_filter::kRecent | catalog_filter::kGamePass |
                             catalog_filter::kCloudPlayable | catalog_filter::kFreeToPlay |
                             catalog_filter::kOwned);
        const auto counts = application::filter_facet_counts(all_titles_, library_.query);
        library_.facet_counts[0] = counts.recent;
        library_.facet_counts[1] = counts.all;
        library_.facet_counts[2] = counts.game_pass;
        library_.facet_counts[3] = counts.cloud_playable;
        library_.facet_counts[4] = counts.free_to_play;
        library_.facet_counts[5] = counts.owned;
        library_titles_.clear();
        library_.titles.clear();
        CatalogQuery query;
        query.text = library_.query;
        query.filters = library_.filters;
        library_titles_ = application::filter_games(all_titles_, query);
        library_.titles.reserve(library_titles_.size());
        for (const auto &t : library_titles_) library_.titles.push_back(make_tile(t));
        const int n = static_cast<int>(library_titles_.size());
        if (library_.saved_focus <= 0) library_.saved_focus = 1;
        if (n > 0) library_.saved_focus = std::clamp(library_.saved_focus, 1, n);
        else library_.saved_focus = 1;
        if (library_.focus >= 1) {
            if (n == 0) {
                library_.focus = screens::kLibraryFocusFilters;
            } else {
                library_.focus = std::min(library_.focus, n);
                for (int i = 0; i < n; i++)
                    if (library_titles_[static_cast<size_t>(i)].id == focused_id) {
                        library_.focus = i + 1;
                        break;
                    }
                library_.saved_focus = library_.focus;
            }
        }
        if (n == 0 || library_.focus < 1 || library_.keyboard_open) {
            library_.scroll_row = 0;
        } else {
            const int visible_rows = screens::library_visible_rows(ui_.height(), false);
            library_.scroll_row = application::grid_scroll_row_for_focus(
                library_.scroll_row, library_.focus - 1, n, screens::kLibraryColumns, visible_rows);
        }
    }

    // With m_ held: stores the full catalog and rebuilds Home and Library views.
    void set_titles(const std::vector<Game> &titles) {
        all_titles_ = titles;
        // Warm metadata cache entries are never re-fetched, so apply their names before first paint.
        for (auto &t : all_titles_) {
            if (has_display_name(t) || t.product_id.empty()) continue;
            TitleMeta cached = art_.meta(t.product_id);
            if (!cached.name.empty()) {
                t.name = cached.name;
                t.meta_loaded = true;
            }
        }
        rebuild_home_tiles_locked();
        apply_filter_locked();
        refresh_art_pointers_locked();
    }

    // With m_ held.
    void set_consoles(const std::vector<Console> &consoles) {
        consoles_ = consoles;
        home_.consoles.clear();
        consoles_view_.consoles.clear();
        for (const auto &c : consoles) {
            screens::ConsoleTile tile{c.name, c.type, c.status};
            home_.consoles.push_back(tile);
            consoles_view_.consoles.push_back(tile);
        }
        const int n = static_cast<int>(consoles_.size());
        if (n == 0) {
            consoles_view_.focus = 0;
            consoles_view_.saved_focus = 0;
        } else {
            consoles_view_.focus = std::clamp(consoles_view_.focus, 0, n - 1);
            consoles_view_.saved_focus = std::clamp(consoles_view_.saved_focus, 0, n - 1);
        }
        const int lower_n = home_.consoles.empty() ? static_cast<int>(home_.featured.size()) : n;
        if (home_.lower_focus >= lower_n) home_.lower_focus = std::max(0, lower_n - 1);
        if (home_.focus == -4 && lower_n == 0) {
            home_.focus = home_.titles.empty() ? -2 : std::clamp(home_.saved_jump_focus, 1,
                                                                 static_cast<int>(home_.titles.size()));
        }
        shell_.console_count = n;
        refresh_art_pointers_locked();
        normalize_shell_focus_locked();
    }

    void open_guide_overlay_locked() {
        shell_.overlay = screens::Overlay::Guide;
        shell_.overlay_focus = shell_.has_last_played ? screens::guide_focus::kLastPlayed
                                                     : screens::guide_focus::kHome;
        shell_.header_focused = false;
    }

    void open_profile_overlay_locked() {
        shell_.overlay = screens::Overlay::Profile;
        shell_.overlay_focus = screens::profile_focus::kConsoles;
        shell_.header_focused = false;
    }

    void open_home_locked() {
        screen_ = Screen::Home;
        library_.keyboard_open = false;
        shell_.overlay = screens::Overlay::None;
        shell_.confirm = screens::kConfirmNone;
        shell_.header_focused = false;
        shell_.header_cursor = screens::shell_focus::kHome;
        normalize_shell_focus_locked();
    }

    void open_library_locked(bool search_ready = false) {
        screen_ = Screen::Library;
        shell_.overlay = screens::Overlay::None;
        shell_.confirm = screens::kConfirmNone;
        shell_.header_focused = false;
        shell_.header_cursor = screens::shell_focus::kLibrary;
        const int n = static_cast<int>(library_titles_.size());
        if (search_ready) {
            library_.focus = screens::kLibraryFocusSearch;
            library_.keyboard_open = true;
            library_.key_focus = std::clamp(library_.key_focus, 0, 30);
            library_.scroll_row = 0;
        } else {
            library_.keyboard_open = false;
            library_.focus = n > 0 ? std::clamp(std::max(1, library_.saved_focus), 1, n)
                                   : screens::kLibraryFocusFilters;
            if (n > 0) {
                const int visible_rows = screens::library_visible_rows(ui_.height(), false);
                library_.scroll_row = application::grid_scroll_row_for_focus(
                    library_.scroll_row, library_.focus - 1, n, screens::kLibraryColumns, visible_rows);
            } else {
                library_.scroll_row = 0;
            }
        }
    }

    void open_library_search_locked() { open_library_locked(true); }

    void open_consoles_locked() {
        screen_ = Screen::Consoles;
        library_.keyboard_open = false;
        shell_.overlay = screens::Overlay::None;
        shell_.confirm = screens::kConfirmNone;
        shell_.header_focused = false;
        shell_.header_cursor = screens::shell_focus::kConsoles;
        const int n = static_cast<int>(consoles_.size());
        consoles_view_.focus = n > 0 ? std::clamp(consoles_view_.saved_focus, 0, n - 1) : 0;
        normalize_shell_focus_locked();
    }

    void open_settings_locked() {
        if (screen_ != Screen::Settings) {
            settings_return_screen_ = (screen_ == Screen::Library || screen_ == Screen::Consoles) ? screen_
                                                                                               : Screen::Home;
        }
        close_update_dialog_locked();
        refresh_settings_rows();
        screen_ = Screen::Settings;
        library_.keyboard_open = false;
        settings_focus_ = 0;
        settings_category_ = settings_rows_.empty() ? 0 : settings_rows_[0].group;
        settings_category_focus_ = false;
        settings_confirm_action_ = 0;
        settings_dialog_focus_ = 1;
        shell_.header_focused = false;
        shell_.overlay = screens::Overlay::None;
        shell_.confirm = screens::kConfirmNone;
        sync_settings_selection_locked();
    }

    void close_settings_locked() {
        screen_ = (settings_return_screen_ == Screen::Library || settings_return_screen_ == Screen::Consoles)
                      ? settings_return_screen_
                      : Screen::Home;
        settings_confirm_action_ = 0;
        settings_dialog_focus_ = 1;
        close_update_dialog_locked();
        shell_.confirm = screens::kConfirmNone;
        shell_.overlay = screens::Overlay::None;
        shell_.header_focused = false;
        shell_.header_cursor = screen_ == Screen::Library   ? screens::shell_focus::kLibrary
                                 : screen_ == Screen::Consoles ? screens::shell_focus::kConsoles
                                                               : screens::shell_focus::kHome;
        normalize_shell_focus_locked();
    }

    void toggle_library_facet_locked(int facet) {
        facet = std::clamp(facet, 0, 5);
        if (facet == 1) {
            library_.filters = catalog_filter::kAll;
        } else {
            library_.filters ^= library_facet_bit(facet);
        }
        library_.filter_cursor = facet;
        apply_filter_locked();
        LOGI("main", "Library filters 0x%x: %zu titles", static_cast<unsigned>(library_.filters),
             library_titles_.size());
    }

    void clear_library_query_locked() {
        library_.query.clear();
        library_.saved_focus = 1;
        library_.focus = screens::kLibraryFocusSearch;
        library_.scroll_row = 0;
        apply_filter_locked();
    }

    bool guide_focus_ok_locked(int f) const {
        return !(f == screens::guide_focus::kLastPlayed && !shell_.has_last_played);
    }

    void activate_header_locked(int cursor, std::unique_lock<std::mutex> &lock) {
        switch (cursor) {
            case screens::shell_focus::kGuide:
                shell_.header_focused = false;
                open_guide_overlay_locked();
                break;
            case screens::shell_focus::kHome:
                open_home_locked();
                break;
            case screens::shell_focus::kConsoles:
                open_consoles_locked();
                break;
            case screens::shell_focus::kLibrary:
                open_library_locked();
                break;
            case screens::shell_focus::kControllers:
                shell_.header_focused = false;
                lock.unlock();
                open_controllers();
                break;
            case screens::shell_focus::kProfile:
                shell_.header_focused = false;
                open_profile_overlay_locked();
                break;
            default:
                break;
        }
    }

    void activate_guide_locked(int f, std::unique_lock<std::mutex> &lock) {
        switch (f) {
            case screens::guide_focus::kProfile:
                shell_.overlay = screens::Overlay::Profile;
                shell_.overlay_focus = screens::profile_focus::kConsoles;
                break;
            case screens::guide_focus::kLastPlayed:
                if (!recent_titles_.empty()) {
                    Game t = recent_titles_[0];
                    shell_.overlay = screens::Overlay::None;
                    lock.unlock();
                    connect_cloud(t);
                }
                break;
            case screens::guide_focus::kHome:
                shell_.overlay = screens::Overlay::None;
                open_home_locked();
                break;
            case screens::guide_focus::kLibrary:
                shell_.overlay = screens::Overlay::None;
                open_library_locked();
                break;
            case screens::guide_focus::kConsoles:
            case screens::guide_focus::kBottomConsoles:
                shell_.overlay = screens::Overlay::None;
                open_consoles_locked();
                break;
            case screens::guide_focus::kRecent:
                shell_.overlay = screens::Overlay::None;
                library_.filters = catalog_filter::kRecent;
                library_.saved_focus = 1;
                apply_filter_locked();
                open_library_locked();
                if (!library_titles_.empty()) {
                    library_.focus = 1;
                    library_.saved_focus = 1;
                }
                break;
            case screens::guide_focus::kSearch:
                shell_.overlay = screens::Overlay::None;
                open_library_search_locked();
                break;
            case screens::guide_focus::kControllers:
                shell_.overlay = screens::Overlay::None;
                lock.unlock();
                open_controllers();
                break;
            case screens::guide_focus::kSettings:
                shell_.overlay = screens::Overlay::None;
                open_settings_locked();
                break;
            default:
                break;
        }
    }

    void activate_profile_locked(int row, std::unique_lock<std::mutex> &lock) {
        switch (row) {
            case screens::profile_focus::kConsoles:
                shell_.overlay = screens::Overlay::None;
                open_consoles_locked();
                break;
            case screens::profile_focus::kControllers:
                shell_.overlay = screens::Overlay::None;
                lock.unlock();
                open_controllers();
                break;
            case screens::profile_focus::kSettings:
                shell_.overlay = screens::Overlay::None;
                open_settings_locked();
                break;
            case screens::profile_focus::kSearch:
                shell_.overlay = screens::Overlay::None;
                open_library_search_locked();
                break;
            case screens::profile_focus::kSignOut:
                shell_.confirm = screens::kConfirmSignOut;
                shell_.confirm_session = false;
                shell_.dialog_focus = 1;
                break;
            default:
                break;
        }
    }

    // Guide/Profile/quit/sign-out modals own input on all shell screens.
    bool shell_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
        if (shell_.confirm != screens::kConfirmNone) {
            if (k == UiAction::Left || k == UiAction::Right) {
                shell_.dialog_focus ^= 1;
            } else if (k == UiAction::Back || k == UiAction::Exit) {
                shell_.confirm = screens::kConfirmNone;
                shell_.dialog_focus = 1;
                normalize_shell_focus_locked();
            } else if (k == UiAction::Confirm) {
                const int c = shell_.confirm;
                const int f = shell_.dialog_focus;
                shell_.confirm = screens::kConfirmNone;
                shell_.dialog_focus = 1;
                if (f == 0) {
                    if (c == screens::kConfirmQuit) {
                        quit_ = true;
                    } else if (c == screens::kConfirmSignOut) {
                        lock.unlock();
                        sign_out();
                    }
                } else {
                    normalize_shell_focus_locked();
                }
            }
            return true;
        }
        if (k == UiAction::Menu) {
            if (shell_.overlay == screens::Overlay::Guide) {
                shell_.overlay = screens::Overlay::None;
                normalize_shell_focus_locked();
            } else {
                open_guide_overlay_locked();
            }
            return true;
        }
        if (shell_.overlay == screens::Overlay::Guide) {
            if (k == UiAction::Back || k == UiAction::Exit) {
                shell_.overlay = screens::Overlay::None;
                normalize_shell_focus_locked();
                return true;
            }
            if (k == UiAction::Up || k == UiAction::Down || k == UiAction::Left || k == UiAction::Right ||
                k == UiAction::PageUp || k == UiAction::PageDown) {
                const int dir = (k == UiAction::Up || k == UiAction::Left || k == UiAction::PageUp) ? -1 : 1;
                int f = shell_.overlay_focus;
                for (int step = 0; step < screens::guide_focus::kCount; step++) {
                    f = (f + dir + screens::guide_focus::kCount) % screens::guide_focus::kCount;
                    if (guide_focus_ok_locked(f)) break;
                }
                shell_.overlay_focus = f;
                return true;
            }
            if (k == UiAction::Confirm) {
                activate_guide_locked(shell_.overlay_focus, lock);
                return true;
            }
            return true;
        }
        if (shell_.overlay == screens::Overlay::Profile) {
            if (k == UiAction::Back || k == UiAction::Exit) {
                shell_.overlay = screens::Overlay::None;
                normalize_shell_focus_locked();
                return true;
            }
            if (k == UiAction::Up || k == UiAction::Down || k == UiAction::PageUp || k == UiAction::PageDown) {
                const int dir = (k == UiAction::Up || k == UiAction::PageUp) ? -1 : 1;
                shell_.overlay_focus = (shell_.overlay_focus + dir + screens::profile_focus::kCount) %
                                       screens::profile_focus::kCount;
                return true;
            }
            if (k == UiAction::Confirm) {
                activate_profile_locked(shell_.overlay_focus, lock);
                return true;
            }
            return true;
        }
        return false;
    }

    bool shell_header_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
        if (!shell_.header_focused) return false;
        if (k == UiAction::Left || k == UiAction::Right || k == UiAction::PageUp || k == UiAction::PageDown) {
            const int dir = (k == UiAction::Left || k == UiAction::PageUp) ? -1 : 1;
            shell_.header_cursor = (shell_.header_cursor + dir + screens::shell_focus::kCount) %
                                   screens::shell_focus::kCount;
            return true;
        }
        if (k == UiAction::Confirm) {
            activate_header_locked(shell_.header_cursor, lock);
            return true;
        }
        if (k == UiAction::Up) return true;
        return false;
    }

    void focus_header_from_content_locked(int dir, int from_cursor) {
        if (!shell_.header_focused) {
            shell_.header_focused = true;
            shell_.header_cursor = from_cursor;
        }
        shell_.header_cursor = (shell_.header_cursor + dir + screens::shell_focus::kCount) %
                               screens::shell_focus::kCount;
    }

    // Home: shared for remote D-pad and pointer clicks.
    void home_key(UiAction k) {
        std::unique_lock<std::mutex> lock(m_);
        if (shell_modal_key_locked(k, lock)) return;
        normalize_shell_focus_locked();
        if (shell_header_key_locked(k, lock)) return;
        auto &h = home_;
        const int jump_n = static_cast<int>(h.titles.size());
        const int lower_n = h.consoles.empty() ? static_cast<int>(h.featured.size())
                                               : static_cast<int>(h.consoles.size());
        const bool has_lower = lower_n > 0;
        if (shell_.header_focused && k == UiAction::Down) {
            shell_.header_focused = false;
            if (jump_n > 0) {
                h.focus = std::clamp(h.saved_jump_focus, 1, jump_n);
            } else if (has_lower) {
                h.focus = -4;
                h.lower_focus = std::clamp(h.lower_focus, 0, lower_n - 1);
            } else {
                shell_.header_focused = true;
            }
            return;
        }
        if (k == UiAction::PageUp || k == UiAction::PageDown) {
            focus_header_from_content_locked(k == UiAction::PageUp ? -1 : 1, screens::shell_focus::kHome);
            return;
        }
        switch (k) {
            case UiAction::Left:
                if (h.focus == -4) {
                    if (h.lower_focus > 0) h.lower_focus--;
                } else if (h.focus >= 1 && h.focus > 1) {
                    h.focus--;
                    h.saved_jump_focus = h.focus;
                }
                break;
            case UiAction::Right:
                if (h.focus == -4) {
                    if (h.lower_focus + 1 < lower_n) h.lower_focus++;
                } else if (h.focus >= 1 && h.focus < jump_n) {
                    h.focus++;
                    h.saved_jump_focus = h.focus;
                }
                break;
            case UiAction::Up:
                if (h.focus == -4) {
                    if (jump_n > 0) {
                        h.focus = std::clamp(h.saved_jump_focus, 1, jump_n);
                    } else {
                        shell_.header_focused = true;
                        shell_.header_cursor = screens::shell_focus::kHome;
                    }
                } else if (h.focus >= 1) {
                    shell_.header_focused = true;
                    shell_.header_cursor = screens::shell_focus::kHome;
                }
                break;
            case UiAction::Down:
                if (h.focus >= 1 && has_lower) h.focus = -4;
                break;
            case UiAction::Confirm:
                if (h.focus >= 1 && h.focus <= jump_n) {
                    Game t = recent_titles_[static_cast<size_t>(h.focus - 1)];
                    lock.unlock();
                    connect_cloud(t);
                } else if (h.focus == -4) {
                    if (!home_.consoles.empty()) {
                        if (h.lower_focus >= 0 && h.lower_focus < static_cast<int>(consoles_.size())) {
                            Console c = consoles_[static_cast<size_t>(h.lower_focus)];
                            lock.unlock();
                            connect_console(c);
                        }
                    } else if (h.lower_focus >= 0 &&
                               h.lower_focus < static_cast<int>(home_.featured.size())) {
                        const Game *g = find_game_by_id_locked(
                            home_.featured[static_cast<size_t>(h.lower_focus)].game_id);
                        if (g) {
                            Game t = *g;
                            lock.unlock();
                            connect_cloud(t);
                        }
                    }
                }
                break;
            case UiAction::Back:
                shell_.header_focused = false;
                if (session_overlay_ && stream_) {
                    lock.unlock();
                    resume_session();
                } else {
                    shell_.confirm = screens::kConfirmQuit;
                    shell_.confirm_session = false;
                    shell_.dialog_focus = 1;
                }
                break;
            case UiAction::Exit:
                shell_.header_focused = false;
                shell_.confirm = screens::kConfirmQuit;
                shell_.confirm_session = session_overlay_ && stream_ != nullptr;
                shell_.dialog_focus = 1;
                break;
            default:
                break;
        }
    }

    void library_key(UiAction k) {
        std::unique_lock<std::mutex> lock(m_);
        if (shell_modal_key_locked(k, lock)) return;
        if (shell_header_key_locked(k, lock)) return;
        auto &l = library_;
        const int n = static_cast<int>(library_titles_.size());
        if (shell_.header_focused && k == UiAction::Down) {
            shell_.header_focused = false;
            l.keyboard_open = false;
            l.focus = screens::kLibraryFocusSearch;
            return;
        }
        if (l.keyboard_open) {
            if (k == UiAction::Back || k == UiAction::Exit) {
                l.keyboard_open = false;
                l.focus = screens::kLibraryFocusSearch;
                return;
            }
            auto rows = screens::keyboard_rows();
            int total = 0;
            for (const auto &r : rows) total += static_cast<int>(r.size());
            l.key_focus = std::clamp(l.key_focus, 0, std::max(0, total - 1));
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
            auto row_start = [&](int r) {
                int base = 0;
                for (int i = 0; i < r; i++) base += static_cast<int>(rows[i].size());
                return base;
            };
            int row = 0, col = 0;
            locate(l.key_focus, row, col);
            switch (k) {
                case UiAction::Left:
                    if (col > 0) l.key_focus--;
                    break;
                case UiAction::Right:
                    if (col + 1 < static_cast<int>(rows[row].size())) l.key_focus++;
                    break;
                case UiAction::Up:
                    if (row > 0) {
                        const int nr = row - 1;
                        const int nc = std::min(col, static_cast<int>(rows[nr].size()) - 1);
                        l.key_focus = row_start(nr) + nc;
                    }
                    break;
                case UiAction::Down:
                    if (row + 1 < static_cast<int>(rows.size())) {
                        const int nr = row + 1;
                        const int nc = std::min(col, static_cast<int>(rows[nr].size()) - 1);
                        l.key_focus = row_start(nr) + nc;
                    }
                    break;
                case UiAction::Confirm: {
                    const std::string &key = rows[row][col];
                    if (key == "DEL") {
                        if (!l.query.empty()) l.query.pop_back();
                    } else if (key == "CLEAR") {
                        l.query.clear();
                    } else if (key == "SPACE") {
                        l.query.push_back(' ');
                    } else if (key == "SEARCH") {
                        l.keyboard_open = false;
                        l.scroll_row = 0;
                        if (n > 0) {
                            l.focus = 1;
                            l.saved_focus = 1;
                        } else {
                            l.focus = screens::kLibraryFocusFilters;
                        }
                        return;
                    } else if (key.size() == 1) {
                        l.query.push_back(key[0]);
                    }
                    l.focus = screens::kLibraryFocusSearch;
                    l.saved_focus = 1;
                    apply_filter_locked();
                    LOGI("library", "query '%s' -> %zu results", l.query.c_str(), library_titles_.size());
                    break;
                }
                default:
                    break;
            }
            return;
        }
        if (k == UiAction::Back || k == UiAction::Exit) {
            if (l.focus == screens::kLibraryFocusSearch && !l.query.empty() && k == UiAction::Back) {
                clear_library_query_locked();
                return;
            }
            shell_.header_focused = false;
            if (k == UiAction::Exit) {
                shell_.confirm = screens::kConfirmQuit;
                shell_.confirm_session = session_overlay_ && stream_ != nullptr;
                shell_.dialog_focus = 1;
            } else {
                open_home_locked();
            }
            return;
        }
        if (l.focus == screens::kLibraryFocusSearch) {
            if (k == UiAction::PageUp || k == UiAction::PageDown) {
                focus_header_from_content_locked(k == UiAction::PageUp ? -1 : 1,
                                                 screens::shell_focus::kLibrary);
            } else if (k == UiAction::Confirm) {
                l.keyboard_open = true;
                l.key_focus = std::clamp(l.key_focus, 0, 30);
            } else if (k == UiAction::Down) {
                l.focus = screens::kLibraryFocusFilters;
            } else if (k == UiAction::Up) {
                shell_.header_focused = true;
                shell_.header_cursor = screens::shell_focus::kLibrary;
            }
            return;
        }
        if (l.focus == screens::kLibraryFocusFilters) {
            if (k == UiAction::PageUp || k == UiAction::PageDown) {
                focus_header_from_content_locked(k == UiAction::PageUp ? -1 : 1,
                                                 screens::shell_focus::kLibrary);
            } else if (k == UiAction::Left) {
                if (l.filter_cursor > 0) l.filter_cursor--;
            } else if (k == UiAction::Right) {
                if (l.filter_cursor < 5) l.filter_cursor++;
            } else if (k == UiAction::Up) {
                l.focus = screens::kLibraryFocusSearch;
            } else if (k == UiAction::Confirm) {
                toggle_library_facet_locked(l.filter_cursor);
            } else if (k == UiAction::Down) {
                if (n > 0) {
                    l.focus = std::clamp(std::max(1, l.saved_focus), 1, n);
                    l.saved_focus = l.focus;
                    const int visible_rows = screens::library_visible_rows(ui_.height(), false);
                    l.scroll_row = application::grid_scroll_row_for_focus(
                        l.scroll_row, l.focus - 1, n, screens::kLibraryColumns, visible_rows);
                }
            }
            return;
        }
        if (l.focus >= 1 && l.focus <= n) {
            const int idx = l.focus - 1;
            const int cols = screens::kLibraryColumns;
            const int visible_rows = screens::library_visible_rows(ui_.height(), false);
            auto sync_scroll = [&] {
                l.scroll_row = application::grid_scroll_row_for_focus(
                    l.scroll_row, l.focus - 1, n, cols, visible_rows);
            };
            if (k == UiAction::PageUp || k == UiAction::PageDown) {
                const auto step = application::grid_page_step(
                    idx, n, cols, visible_rows, l.scroll_row, k == UiAction::PageDown ? 1 : -1);
                l.focus = step.focus_index + 1;
                l.saved_focus = l.focus;
                l.scroll_row = step.scroll_row;
                return;
            }
            switch (k) {
                case UiAction::Left:
                    if (l.focus > 1) {
                        l.focus--;
                        l.saved_focus = l.focus;
                        sync_scroll();
                    }
                    break;
                case UiAction::Right:
                    if (l.focus < n) {
                        l.focus++;
                        l.saved_focus = l.focus;
                        sync_scroll();
                    }
                    break;
                case UiAction::Up: {
                    const int target = application::grid_vertical_focus(idx, n, cols, -1);
                    if (target >= 0) {
                        l.focus = target + 1;
                        l.saved_focus = l.focus;
                        sync_scroll();
                    } else {
                        l.focus = screens::kLibraryFocusFilters;
                        l.scroll_row = 0;
                    }
                    break;
                }
                case UiAction::Down: {
                    const int target = application::grid_vertical_focus(idx, n, cols, 1);
                    if (target >= 0 && target != idx) {
                        l.focus = target + 1;
                        l.saved_focus = l.focus;
                        sync_scroll();
                    }
                    break;
                }
                case UiAction::Confirm:
                    if (l.focus >= 1 && l.focus <= static_cast<int>(library_titles_.size())) {
                        Game t = library_titles_[static_cast<size_t>(l.focus - 1)];
                        lock.unlock();
                        connect_cloud(t);
                    }
                    break;
                default:
                    break;
            }
        } else if (n == 0 && k == UiAction::Up) {
            l.focus = screens::kLibraryFocusFilters;
        }
    }

    void consoles_key(UiAction k) {
        std::unique_lock<std::mutex> lock(m_);
        if (shell_modal_key_locked(k, lock)) return;
        normalize_shell_focus_locked();
        if (shell_header_key_locked(k, lock)) return;
        auto &c = consoles_view_;
        const int n = static_cast<int>(consoles_.size());
        if (shell_.header_focused && k == UiAction::Down) {
            if (n > 0) {
                shell_.header_focused = false;
                c.focus = std::clamp(c.saved_focus, 0, n - 1);
            }
            return;
        }
        if (k == UiAction::PageUp || k == UiAction::PageDown) {
            focus_header_from_content_locked(k == UiAction::PageUp ? -1 : 1, screens::shell_focus::kConsoles);
            return;
        }
        if (k == UiAction::Back || k == UiAction::Exit) {
            shell_.header_focused = false;
            if (k == UiAction::Exit) {
                shell_.confirm = screens::kConfirmQuit;
                shell_.confirm_session = session_overlay_ && stream_ != nullptr;
                shell_.dialog_focus = 1;
            } else {
                open_home_locked();
            }
            return;
        }
        if (n == 0) {
            shell_.header_focused = true;
            shell_.header_cursor = screens::shell_focus::kConsoles;
            return;
        }
        c.focus = std::clamp(c.focus, 0, n - 1);
        switch (k) {
            case UiAction::Left:
                if (c.focus > 0) {
                    c.focus--;
                    c.saved_focus = c.focus;
                }
                break;
            case UiAction::Right:
                if (c.focus + 1 < n) {
                    c.focus++;
                    c.saved_focus = c.focus;
                }
                break;
            case UiAction::Up:
                shell_.header_focused = true;
                shell_.header_cursor = screens::shell_focus::kConsoles;
                break;
            case UiAction::Confirm:
                if (c.focus >= 0 && c.focus < static_cast<int>(consoles_.size())) {
                    Console con = consoles_[static_cast<size_t>(c.focus)];
                    lock.unlock();
                    connect_console(con);
                }
                break;
            default:
                break;
        }
    }

    // With m_ held: true when a modal overlay owns input on the current screen.
    bool modal_owns_input_locked() const {
        if (screen_ == Screen::Home || screen_ == Screen::Library || screen_ == Screen::Consoles)
            return shell_.overlay != screens::Overlay::None || shell_.confirm != screens::kConfirmNone;
        if (screen_ == Screen::Settings)
            return settings_confirm_action_ != 0 || update_dialog_ != screens::update_dialog::kNone;
        if (screen_ == Screen::Pair) return pair_state_.confirm_unpair;
        if (screen_ == Screen::Streaming) return stream_confirm_ != 0;
        return false;
    }

    // Pointer (Magic Remote / mouse) clicks map the hit region under the cursor to the same
    // actions as D-pad focus + OK; hover itself never changes keyboard focus.
    void dispatch_pointer(int hit_id) {
        using namespace screens::hit;
        if (hit_id == kPip && session_overlay_ && stream_) {
            resume_session();
            return;
        }
        // Legacy semantic tab targets stay wired to the matching destinations.
        if (hit_id >= kTabBase && hit_id <= kTabBase + 3) {
            std::unique_lock<std::mutex> lock(m_);
            if (modal_owns_input_locked()) return;
            const int t = hit_id - kTabBase;
            if (t == 0) {
                open_home_locked();
            } else if (t == 1) {
                open_consoles_locked();
            } else if (t == 2) {
                open_settings_locked();
            } else {
                open_library_locked();
            }
            return;
        }
        if (hit_id >= kFilterBase && hit_id < kFilterBase + 6) {
            std::unique_lock<std::mutex> lock(m_);
            if (modal_owns_input_locked()) return;
            open_library_locked();
            library_.focus = screens::kLibraryFocusFilters;
            library_.keyboard_open = false;
            toggle_library_facet_locked(hit_id - kFilterBase);
            return;
        }
        if (hit_id >= kHeaderGuide && hit_id <= kHeaderProfile) {
            if (hit_id == kHeaderGuide) {
                std::unique_lock<std::mutex> lock(m_);
                const Screen cur = screen_;
                if (cur == Screen::Home || cur == Screen::Library || cur == Screen::Consoles) {
                    if (shell_.overlay == screens::Overlay::Guide) {
                        shell_.overlay = screens::Overlay::None;
                        normalize_shell_focus_locked();
                    } else {
                        open_guide_overlay_locked();
                    }
                }
                return;
            }
            if (hit_id == kHeaderHome) {
                std::unique_lock<std::mutex> lock(m_);
                open_home_locked();
                return;
            }
            if (hit_id == kHeaderConsoles) {
                std::unique_lock<std::mutex> lock(m_);
                open_consoles_locked();
                return;
            }
            if (hit_id == kHeaderLibrary) {
                std::unique_lock<std::mutex> lock(m_);
                open_library_locked();
                return;
            }
            if (hit_id == kHeaderControllers) {
                open_controllers();
                return;
            }
            if (hit_id == kHeaderProfile) {
                std::unique_lock<std::mutex> lock(m_);
                const Screen cur = screen_;
                if (cur == Screen::Home || cur == Screen::Library || cur == Screen::Consoles) {
                    if (shell_.overlay == screens::Overlay::Profile) {
                        shell_.overlay = screens::Overlay::None;
                        normalize_shell_focus_locked();
                    } else {
                        open_profile_overlay_locked();
                    }
                }
                return;
            }
        }

        const Screen cur = current();
        if (cur == Screen::Home || cur == Screen::Library || cur == Screen::Consoles) {
            std::unique_lock<std::mutex> lock(m_);
            if (shell_.confirm != screens::kConfirmNone) {
                if (hit_id == kDialogConfirm) {
                    const int c = shell_.confirm;
                    shell_.confirm = screens::kConfirmNone;
                    shell_.dialog_focus = 1;
                    if (c == screens::kConfirmQuit) quit_ = true;
                    else if (c == screens::kConfirmSignOut) {
                        lock.unlock();
                        sign_out();
                    }
                } else if (hit_id == kDialogCancel) {
                    shell_.confirm = screens::kConfirmNone;
                    shell_.dialog_focus = 1;
                    normalize_shell_focus_locked();
                }
                return;
            }
            if (shell_.overlay == screens::Overlay::Guide) {
                if (hit_id == kGuideClose) {
                    shell_.overlay = screens::Overlay::None;
                    normalize_shell_focus_locked();
                } else if (hit_id == kGuideProfile) {
                    shell_.overlay = screens::Overlay::Profile;
                    shell_.overlay_focus = screens::profile_focus::kConsoles;
                } else if (hit_id == kGuidePlay) {
                    activate_guide_locked(screens::guide_focus::kLastPlayed, lock);
                } else if (hit_id >= kGuideRowBase && hit_id < kGuideRowBase + 5) {
                    static const int map[5] = {screens::guide_focus::kHome, screens::guide_focus::kLibrary,
                                               screens::guide_focus::kConsoles, screens::guide_focus::kRecent,
                                               screens::guide_focus::kSearch};
                    activate_guide_locked(map[hit_id - kGuideRowBase], lock);
                } else if (hit_id == kGuideConsolesBottom) {
                    activate_guide_locked(screens::guide_focus::kBottomConsoles, lock);
                } else if (hit_id == kGuideControllers) {
                    activate_guide_locked(screens::guide_focus::kControllers, lock);
                } else if (hit_id == kGuideSettings) {
                    activate_guide_locked(screens::guide_focus::kSettings, lock);
                }
                return;
            }
            if (shell_.overlay == screens::Overlay::Profile) {
                if (hit_id >= kProfileRowBase && hit_id < kProfileRowBase + screens::profile_focus::kCount) {
                    activate_profile_locked(hit_id - kProfileRowBase, lock);
                } else if (hit_id == kProfileDismiss || hit_id == kProfileClose) {
                    shell_.overlay = screens::Overlay::None;
                    normalize_shell_focus_locked();
                }
                return;
            }
            if (cur == Screen::Home) {
                if (hit_id >= kTitleBase && hit_id < kTitleBase + screens::hit::kTitleCapacity) {
                    const int i = hit_id - kTitleBase;
                    if (i >= 0 && i < static_cast<int>(recent_titles_.size())) {
                        home_.focus = i + 1;
                        home_.saved_jump_focus = i + 1;
                        Game t = recent_titles_[static_cast<size_t>(i)];
                        lock.unlock();
                        connect_cloud(t);
                    }
                } else if (hit_id >= kConsoleCardBase &&
                           hit_id < kConsoleCardBase + screens::hit::kConsoleCardCapacity) {
                    const int i = hit_id - kConsoleCardBase;
                    if (!home_.consoles.empty()) {
                        if (i >= 0 && i < static_cast<int>(consoles_.size())) {
                            home_.focus = -4;
                            home_.lower_focus = i;
                            Console c = consoles_[static_cast<size_t>(i)];
                            lock.unlock();
                            connect_console(c);
                        }
                    } else if (i >= 0 && i < static_cast<int>(home_.featured.size())) {
                        home_.focus = -4;
                        home_.lower_focus = i;
                        const Game *g = find_game_by_id_locked(
                            home_.featured[static_cast<size_t>(i)].game_id);
                        if (g) {
                            Game t = *g;
                            lock.unlock();
                            connect_cloud(t);
                        }
                    }
                }
                return;
            }
            if (cur == Screen::Library) {
                if (hit_id == kSearchField) {
                    shell_.header_focused = false;
                    library_.focus = screens::kLibraryFocusSearch;
                    library_.keyboard_open = true;
                    library_.key_focus = std::clamp(library_.key_focus, 0, 30);
                    return;
                }
                if (hit_id == kSearchClear) {
                    clear_library_query_locked();
                    return;
                }
                if (hit_id >= kKeyboardBase && hit_id < kKeyboardBase + 40) {
                    shell_.header_focused = false;
                    library_.focus = screens::kLibraryFocusSearch;
                    library_.keyboard_open = true;
                    library_.key_focus = hit_id - kKeyboardBase;
                    lock.unlock();
                    on_key(UiAction::Confirm);
                    return;
                }
                if (hit_id >= kTitleBase && hit_id < kTitleBase + screens::hit::kTitleCapacity) {
                    const int i = hit_id - kTitleBase;
                    if (i >= 0 && i < static_cast<int>(library_titles_.size())) {
                        library_.focus = i + 1;
                        library_.saved_focus = i + 1;
                        library_.keyboard_open = false;
                        const int visible_rows = screens::library_visible_rows(ui_.height(), false);
                        library_.scroll_row = application::grid_scroll_row_for_focus(
                            library_.scroll_row, i, static_cast<int>(library_titles_.size()),
                            screens::kLibraryColumns, visible_rows);
                        Game t = library_titles_[static_cast<size_t>(i)];
                        lock.unlock();
                        connect_cloud(t);
                    }
                }
                return;
            }
            if (cur == Screen::Consoles) {
                if (hit_id >= kConsoleCardBase &&
                    hit_id < kConsoleCardBase + screens::hit::kConsoleCardCapacity) {
                    const int i = hit_id - kConsoleCardBase;
                    if (i >= 0 && i < static_cast<int>(consoles_.size())) {
                        consoles_view_.focus = i;
                        consoles_view_.saved_focus = i;
                        Console c = consoles_[static_cast<size_t>(i)];
                        lock.unlock();
                        connect_console(c);
                    }
                }
                return;
            }
        }

        switch (cur) {
            case Screen::Settings: {
                std::unique_lock<std::mutex> lock(m_);
                if (update_dialog_ != screens::update_dialog::kNone) {
                    if (hit_id == kDialogConfirm) {
                        update_dialog_focus_ = 0;
                        settings_key_locked(UiAction::Confirm, lock);
                    } else if (hit_id == kDialogCancel &&
                               screens::update_dialog::two_buttons(update_dialog_)) {
                        update_dialog_focus_ = 1;
                        settings_key_locked(UiAction::Confirm, lock);
                    }
                    return;
                }
                if (settings_confirm_action_ != 0) {
                    if (hit_id == kDialogConfirm) {
                        settings_dialog_focus_ = 0;
                        lock.unlock();
                        on_key(UiAction::Confirm);
                    } else if (hit_id == kDialogCancel) {
                        settings_confirm_action_ = 0;
                        settings_dialog_focus_ = 1;
                    }
                    return;
                }
                if (hit_id == kSettingClose) {
                    settings_.save(storage_);
                    close_settings_locked();
                    return;
                }
                if (hit_id >= kSettingCategoryBase && hit_id < kSettingCategoryBase + screens::kSettingCategories) {
                    settings_category_ = hit_id - kSettingCategoryBase;
                    settings_category_focus_ = false;
                    const int first = first_row_in_group_locked(settings_category_);
                    if (first >= 0) settings_focus_ = first;
                    return;
                }
                if (hit_id >= kSettingRowBase && hit_id < kSettingRowBase + 32) {
                    const int i = hit_id - kSettingRowBase;
                    if (i >= 0 && i < static_cast<int>(settings_rows_.size())) {
                        settings_category_ = std::clamp(settings_rows_[static_cast<size_t>(i)].group, 0,
                                                        screens::kSettingCategories - 1);
                        settings_focus_ = i;
                        settings_category_focus_ = false;
                        settings_key_locked(UiAction::Confirm, lock);
                    }
                }
                return;
            }
            case Screen::Pair: {
                std::unique_lock<std::mutex> lock(m_);
                if (g_modern_tv || !pair_state_.can_pair) return;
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
        home_.focus = home_.titles.empty() ? (home_.consoles.empty() && home_.featured.empty() ? -2 : -4) : 1;
        shell_.overlay = screens::Overlay::None;
        shell_.confirm = screens::kConfirmNone;
        shell_.header_focused = true;
        shell_.header_cursor = screens::shell_focus::kHome;
        screen_ = Screen::Home;
        normalize_shell_focus_locked();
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

    // Same-target requests resume the live session without a Busy screen, worker or new backend
    // session. A dead handle is torn down so the caller can start a fresh session instead.
    bool try_resume_target(const application::SessionTarget &requested) {
        const std::optional<application::SessionTarget> active =
            session_use_case_.active() ? session_use_case_.target() : std::nullopt;
        if (application::resolve_session_intent(active, requested) !=
            application::SessionAction::ResumeExisting)
            return false;
        bool running = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            running = stream_ && stream_->running();
        }
        if (!running) {
            LOGI("main", "Active %s session handle ended; starting a fresh session",
                 requested.source == PlaySource::Console ? "Remote Play" : "cloud");
            stop_stream();
            return false;
        }
        if (current() == Screen::Streaming) {
            LOGI("main", "Already streaming the requested %s session; ignoring duplicate start",
                 requested.source == PlaySource::Console ? "Remote Play" : "cloud");
            return true;
        }
        LOGI("main", "Resuming existing %s session", requested.source == PlaySource::Console ? "Remote Play" : "cloud");
        resume_session();
        return true;
    }

    void connect_cloud(const Game &t) {
        if (t.id.empty()) return;
        if (try_resume_target({PlaySource::Cloud, t.id})) return;
        if (!t.cloud_playable) {
            const Screen back = current();
            show_error("Can't play on Cloud", "This title isn't available to stream on Xbox Cloud Gaming.", "Back");
            on_error_ok_ = [this, back] { set_screen(back); };
            on_error_back_ = [this, back] { set_screen(back); };
            return;
        }
        if (session_use_case_.active())
            LOGI("main", "Stopping active session before starting requested cloud session");
        set_failure_title("Couldn\xE2\x80\x99t start cloud session");
        run([this, t] { job_connect_cloud(t); }, std::string(i18n::tr("Starting")) + " " + game_label(t));
        on_error_ok_ = [this, t] { connect_cloud(t); };
        on_error_back_ = [this] { set_screen(Screen::Home); };
    }

    void connect_console(const Console &c) {
        if (c.id.empty()) return;
        if (try_resume_target({PlaySource::Console, c.id})) return;
        if (session_use_case_.active())
            LOGI("main", "Stopping active session before starting requested Remote Play session");
        set_failure_title("Couldn\xE2\x80\x99t start Remote Play");
        run([this, c] { job_connect_console(c); }, std::string(i18n::tr("Connecting to")) + " " + console_label(c),
            true, true);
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
        else if (label == "Automatic update check")
            settings_.auto_update_check = (settings_.auto_update_check + dir + 2) % 2;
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
        if (pair_return_screen_ == Screen::Settings) {
            screen_ = Screen::Settings;
            settings_confirm_action_ = 0;
            settings_dialog_focus_ = 1;
            close_update_dialog_locked();
            shell_.header_focused = false;
            return;
        }
        screen_ = (pair_return_screen_ == Screen::Library || pair_return_screen_ == Screen::Consoles)
                      ? pair_return_screen_
                      : Screen::Home;
        shell_.header_focused = false;
        shell_.header_cursor = screen_ == Screen::Library   ? screens::shell_focus::kLibrary
                                 : screen_ == Screen::Consoles ? screens::shell_focus::kConsoles
                                                               : screens::shell_focus::kHome;
        shell_.overlay = screens::Overlay::None;
        shell_.confirm = screens::kConfirmNone;
        normalize_shell_focus_locked();
    }

    void open_controllers() {
        if (!g_modern_tv) {
            {
                std::lock_guard<std::mutex> lock(m_);
                pair_return_screen_ = screen_ == Screen::Settings ? Screen::Settings
                                     : (screen_ == Screen::Library ? Screen::Library
                                     : (screen_ == Screen::Consoles ? Screen::Consoles : Screen::Home));
                pair_state_ = {};
                pair_state_.can_pair = true;
                pair_state_.focus = 0;
                pair_state_.status = "Loading paired controllers\xE2\x80\xA6";
                screen_ = Screen::Pair;
                shell_.header_focused = false;
            }
            set_failure_title("Couldn\xE2\x80\x99t read paired controllers");
            run([this] { job_refresh_bt(); }, "", false);
            on_error_ok_ = [this] { open_controllers(); };
            on_error_back_ = [this] { return_to_settings(); };
            return;
        }
        std::lock_guard<std::mutex> lock(m_);
        pair_return_screen_ = screen_ == Screen::Settings ? Screen::Settings
                             : (screen_ == Screen::Library ? Screen::Library
                             : (screen_ == Screen::Consoles ? Screen::Consoles : Screen::Home));
        pair_state_ = {};
        pair_state_.can_pair = false;
        pair_state_.status.clear();
        screen_ = Screen::Pair;
        shell_.header_focused = false;
    }

    void open_settings() {
        std::unique_lock<std::mutex> lock(m_);
        open_settings_locked();
    }

    void restore_defaults() {
        settings_.defaults();
        auth_.set_preferred_region("");
        request_refresh();
        settings_.save(storage_);
        sync_controller_settings();
        apply_language();
        settings_category_ = screens::kGroupAudioVideo;
        settings_focus_ = 0;
        settings_category_focus_ = false;
        refresh_settings_rows();
        sync_settings_selection_locked();
        LOGI("main", "Settings restored to defaults");
    }

    void apply_cycle_settings_locked(int dir) {
        if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size())) return;
        cycle_setting(dir);
        cycle_controller_setting(dir);
        apply_language();
        settings_.save(storage_);
        refresh_settings_rows();
        sync_settings_selection_locked();
    }

    static const char *update_dialog_name(int kind) {
        switch (kind) {
            case screens::update_dialog::kChecking: return "checking";
            case screens::update_dialog::kUpToDate: return "up_to_date";
            case screens::update_dialog::kAvailable: return "available";
            case screens::update_dialog::kNetworkError: return "network_error";
            case screens::update_dialog::kServerError: return "server_error";
            case screens::update_dialog::kBrowserError: return "browser_error";
            default: return "none";
        }
    }

    static const char *update_dialog_modal_name(int kind) {
        switch (kind) {
            case screens::update_dialog::kChecking: return "update_checking";
            case screens::update_dialog::kUpToDate: return "update_up_to_date";
            case screens::update_dialog::kAvailable: return "update_available";
            case screens::update_dialog::kNetworkError:
            case screens::update_dialog::kServerError: return "update_error";
            case screens::update_dialog::kBrowserError: return "update_browser_error";
            default: return "none";
        }
    }

    // Caller holds m_: true when the toast overlay may show on the active screen (no modal,
    // overlay, dialog, keyboard or full-screen busy/streaming surface).
    bool toast_visible_locked() const {
        if (shell_.overlay != screens::Overlay::None || shell_.confirm != screens::kConfirmNone) return false;
        switch (screen_) {
            case Screen::Home:
            case Screen::Consoles:
                return true;
            case Screen::Library:
                return !library_.keyboard_open;
            case Screen::Settings:
                return settings_confirm_action_ == 0 && update_dialog_ == screens::update_dialog::kNone;
            default:
                return false;
        }
    }

    void update_toast_clock() {
        std::lock_guard<std::mutex> lock(m_);
        toasts_.advance(clock_.monotonic_ms(), toast_visible_locked());
    }

    void close_update_dialog_locked() {
        if (update_dialog_ == screens::update_dialog::kChecking) manual_check_pending_ = false;
        update_dialog_ = screens::update_dialog::kNone;
        update_dialog_focus_ = 0;
        update_latest_version_.clear();
        update_dialog_url_.clear();
    }

    void apply_update_result_dialog_locked(const application::UpdateCheckResult &result) {
        if (result.status == application::UpdateCheckStatus::Available) {
            update_dialog_ = screens::update_dialog::kAvailable;
            update_latest_version_ = result.info.latest_version;
            update_dialog_url_ = result.info.release_url;
        } else if (result.status == application::UpdateCheckStatus::UpToDate) {
            update_dialog_ = screens::update_dialog::kUpToDate;
            update_latest_version_ = result.info.current_version;
            update_dialog_url_.clear();
        } else {
            update_dialog_ = (result.error_code == "update.network" || result.error_code == "update.http")
                                 ? screens::update_dialog::kNetworkError
                                 : screens::update_dialog::kServerError;
            update_latest_version_.clear();
            update_dialog_url_.clear();
        }
        // Two-button dialogs default to the safe secondary action (Close).
        update_dialog_focus_ = screens::update_dialog::two_buttons(update_dialog_) ? 1 : 0;
    }

    void start_update_check(bool automatic) {
        bool expected = false;
        if (!update_check_running_.compare_exchange_strong(expected, true)) return;
        if (update_thread_.joinable()) update_thread_.join();
        {
            std::lock_guard<std::mutex> lock(update_mutex_);
            update_result_ready_ = false;
        }
        LOGI("main", "Update check started (%s)", automatic ? "automatic" : "manual");
        update_thread_ = std::thread([this, automatic] {
            application::UpdateCheckResult result;
            try {
                result = application::check_for_update(update_port_, current_version_);
            } catch (const std::exception &e) {
                result.status = application::UpdateCheckStatus::Error;
                result.error_code = "update.exception";
                result.info.current_version = current_version_;
                LOGW("main", "Update check failed: %s", e.what());
            } catch (...) {
                result.status = application::UpdateCheckStatus::Error;
                result.error_code = "update.exception";
                result.info.current_version = current_version_;
            }
            std::lock_guard<std::mutex> lock(update_mutex_);
            update_result_ = result;
            update_result_auto_ = automatic;
            update_result_ready_ = true;
        });
    }

    void start_manual_update_check() {
        bool running = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            manual_check_pending_ = true;
            update_dialog_ = screens::update_dialog::kChecking;
            update_dialog_focus_ = 0;
            update_latest_version_.clear();
            update_dialog_url_.clear();
            running = update_check_running_.load();
        }
        if (!running) start_update_check(false);
    }

    void poll_update_check() {
        application::UpdateCheckResult result;
        bool auto_origin = false;
        {
            std::lock_guard<std::mutex> lock(update_mutex_);
            if (!update_result_ready_) return;
            update_result_ready_ = false;
            result = update_result_;
            auto_origin = update_result_auto_;
        }
        update_check_running_ = false;
        if (result.ok()) {
            if (result.available())
                LOGI("main", "Update available: %s (installed %s)", result.info.latest_version.c_str(),
                     result.info.current_version.c_str());
            else
                LOGI("main", "Update check: up to date (%s)", result.info.current_version.c_str());
        } else {
            LOGW("main", "Update check failed: %s", result.error_code.c_str());
        }
        std::lock_guard<std::mutex> lock(m_);
        if (manual_check_pending_) {
            manual_check_pending_ = false;
            if (screen_ == Screen::Settings) apply_update_result_dialog_locked(result);
            return;
        }
        if (auto_origin && result.available() && auto_notified_version_ != result.info.latest_version) {
            auto_notified_version_ = result.info.latest_version;
            const std::string text = i18n::tr_format("Update {version} available", result.info.latest_version);
            toasts_.push("update:" + result.info.latest_version, text, clock_.monotonic_ms());
        }
    }

    void maybe_auto_update_check() {
        application::UpdateAutoCheckGate gate;
        {
            std::lock_guard<std::mutex> lock(m_);
            gate.enabled = settings_.auto_update_check != 0;
            gate.preview_build = kPreviewBuild;
            gate.already_attempted = auto_update_attempted_;
            gate.check_in_flight = update_check_running_.load();
            gate.home_screen = screen_ == Screen::Home;
            gate.home_idle = job_finished_.load() && !after_cancel_;
            gate.modal_or_overlay =
                shell_.overlay != screens::Overlay::None || shell_.confirm != screens::kConfirmNone;
            gate.streaming_or_busy = screen_ == Screen::Streaming || screen_ == Screen::Busy ||
                                     screen_ == Screen::SignIn || screen_ == Screen::Pair ||
                                     screen_ == Screen::Error;
            gate.active_session = stream_ != nullptr || session_overlay_ || pip_live_ || pip_paused_ ||
                                  session_use_case_.active();
            if (!application::should_start_auto_update_check(gate)) return;
            auto_update_attempted_ = true;
        }
        start_update_check(true);
    }

    void activate_update_dialog_locked(std::unique_lock<std::mutex> &lock) {
        const int kind = update_dialog_;
        if (!screens::update_dialog::two_buttons(kind) || update_dialog_focus_ == 1) {
            close_update_dialog_locked();
            return;
        }
        if (kind == screens::update_dialog::kAvailable) {
            const std::string url = update_dialog_url_;
            lock.unlock();
            const bool opened = webos::open_browser_url(url);
            lock.lock();
            if (update_dialog_ != screens::update_dialog::kAvailable) return;
            if (opened) {
                close_update_dialog_locked();
            } else {
                update_dialog_ = screens::update_dialog::kBrowserError;
                update_dialog_focus_ = 0;
                update_latest_version_.clear();
                update_dialog_url_.clear();
            }
            return;
        }
        if (kind == screens::update_dialog::kNetworkError || kind == screens::update_dialog::kServerError) {
            lock.unlock();
            start_manual_update_check();
            lock.lock();
        }
    }

    void settings_key(UiAction k) {
        std::unique_lock<std::mutex> lock(m_);
        settings_key_locked(k, lock);
    }

    void settings_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
        if (update_dialog_ != screens::update_dialog::kNone) {
            if (k == UiAction::Left || k == UiAction::Right) {
                if (screens::update_dialog::two_buttons(update_dialog_)) update_dialog_focus_ ^= 1;
            } else if (k == UiAction::Back || k == UiAction::Exit) {
                close_update_dialog_locked();
            } else if (k == UiAction::Confirm) {
                activate_update_dialog_locked(lock);
            }
            return;
        }
        if (settings_confirm_action_ != 0) {
            if (k == UiAction::Left || k == UiAction::Right) {
                settings_dialog_focus_ ^= 1;
            } else if (k == UiAction::Back || k == UiAction::Exit) {
                settings_confirm_action_ = 0;
                settings_dialog_focus_ = 1;
            } else if (k == UiAction::Confirm) {
                const int action = settings_confirm_action_;
                const bool do_it = settings_dialog_focus_ == 0;
                settings_confirm_action_ = 0;
                settings_dialog_focus_ = 1;
                if (do_it) {
                    if (action == 1) {
                        lock.unlock();
                        sign_out();
                    } else if (action == 2) {
                        restore_defaults();
                    }
                }
            }
            return;
        }
        if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Menu) {
            settings_.save(storage_);
            LOGI("main", "Settings saved: max %u kbit/s, audio %d ms, %s, fps %s, locale %s, hud %d, codec %s, ipv6 %d, region %s",
                 Settings::kBitrates[std::clamp(settings_.bitrate, 0, Settings::kBitrateCount - 1)],
                 Settings::kAudio[std::clamp(settings_.audio, 0, Settings::kAudioCount - 1)],
                 Settings::kResolutions[std::clamp(settings_.resolution, 0, 3)],
                 settings_.fps_label(g_modern_tv).c_str(),
                 Settings::kLocales[std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1)], settings_.hud,
                 Settings::kCodecCodes[std::clamp(settings_.codec_profile, 0, 2)], settings_.prefer_ipv6,
                 settings_.region.empty() ? "auto" : settings_.region.c_str());
            if (session_overlay_ && stream_ && (k == UiAction::Back || k == UiAction::Exit)) {
                lock.unlock();
                resume_session();
                return;
            }
            close_settings_locked();
            return;
        }
        if (settings_rows_.empty()) return;
        sync_settings_selection_locked();
        const auto &rows = settings_rows_;

        if (k == UiAction::PageUp || k == UiAction::PageDown) {
            settings_category_ = next_setting_group_locked(settings_category_, k == UiAction::PageDown ? 1 : -1);
            settings_category_focus_ = false;
            const int first = first_row_in_group_locked(settings_category_);
            if (first >= 0) settings_focus_ = first;
            return;
        }
        if (settings_category_focus_) {
            if (k == UiAction::Up || k == UiAction::Down) {
                settings_category_ = next_setting_group_locked(settings_category_, k == UiAction::Down ? 1 : -1);
                const int first = first_row_in_group_locked(settings_category_);
                if (first >= 0) settings_focus_ = first;
            } else if (k == UiAction::Confirm || k == UiAction::Right) {
                settings_category_focus_ = false;
                const int first = first_row_in_group_locked(settings_category_);
                if (first >= 0) settings_focus_ = first;
            }
            return;
        }
        const int first = first_row_in_group_locked(settings_category_);
        int last_in_group = first;
        for (int i = 0; i < static_cast<int>(rows.size()); i++)
            if (rows[static_cast<size_t>(i)].group == settings_category_) last_in_group = i;
        settings_focus_ = std::clamp(settings_focus_, std::max(0, first), std::max(0, last_in_group));
        const bool is_action = rows[static_cast<size_t>(settings_focus_)].action;
        if (k == UiAction::Up) {
            if (settings_focus_ <= first) {
                settings_category_focus_ = true;
            } else {
                settings_focus_--;
                while (settings_focus_ > first && rows[static_cast<size_t>(settings_focus_)].group != settings_category_)
                    settings_focus_--;
            }
            return;
        }
        if (k == UiAction::Down) {
            if (settings_focus_ < last_in_group) {
                settings_focus_++;
                while (settings_focus_ < last_in_group &&
                       rows[static_cast<size_t>(settings_focus_)].group != settings_category_)
                    settings_focus_++;
            }
            return;
        }
        if (k == UiAction::Left || k == UiAction::Right) {
            if (is_action) {
                if (k == UiAction::Left) {
                    settings_category_focus_ = true;
                } else {
                    // Right on an action row activates it (same as Confirm).
                    k = UiAction::Confirm;
                }
            } else {
                apply_cycle_settings_locked(k == UiAction::Right ? 1 : -1);
                return;
            }
        }
        if (k == UiAction::Confirm) {
            if (is_action) {
                const std::string label = rows[static_cast<size_t>(settings_focus_)].label;
                if (label == "Controllers") {
                    lock.unlock();
                    open_controllers();
                    return;
                }
                if (label == "Check for updates") {
                    lock.unlock();
                    start_manual_update_check();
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
                apply_cycle_settings_locked(1);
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
        if (g_modern_tv) return;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (!pair_state_.can_pair || pair_state_.scanning) return;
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
        if (g_modern_tv || !pair_state_.can_pair) {
            if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Menu) {
                lock.unlock();
                return_to_settings();
            }
            return;
        }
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

    std::string home_hero_product_id_locked() const {
        if (home_.focus == -4 && home_.consoles.empty() && !home_.featured.empty()) {
            const int idx = std::clamp(home_.lower_focus, 0, static_cast<int>(home_.featured.size()) - 1);
            return home_.featured[static_cast<size_t>(idx)].product_id;
        }
        if (!home_.titles.empty()) {
            const int n = static_cast<int>(home_.titles.size());
            const int idx = (home_.focus >= 1 && home_.focus <= n)
                                ? home_.focus - 1
                                : std::clamp(std::max(1, home_.saved_jump_focus) - 1, 0, n - 1);
            return home_.titles[static_cast<size_t>(idx)].product_id;
        }
        return "";
    }

    struct ArtNeed {
        std::string product_id;
        bool hero = false;
    };

    std::vector<ArtNeed> collect_art_needs_locked() const {
        std::vector<ArtNeed> needs;
        const size_t max_textures = g_modern_tv ? 36 : 22;
        auto has = [&](const std::string &pid, bool hero) {
            for (const auto &n : needs)
                if (n.product_id == pid && n.hero == hero) return true;
            return false;
        };
        auto add = [&](const std::string &pid, bool hero) {
            if (pid.empty() || needs.size() >= max_textures || has(pid, hero)) return;
            needs.push_back({pid, hero});
        };
        const bool want_home = screen_ == Screen::Home || screen_ == Screen::Settings;
        // The Guide card is the only shell surface that draws last-played artwork.
        if (shell_.overlay == screens::Overlay::Guide && shell_.has_last_played)
            add(shell_.last_played.product_id, false);
        if (want_home && !home_.titles.empty()) {
            const int n = static_cast<int>(home_.titles.size());
            const int focus_idx = (home_.focus >= 1 && home_.focus <= n)
                                      ? home_.focus - 1
                                      : std::clamp(std::max(1, home_.saved_jump_focus) - 1, 0, n - 1);
            const int page = focus_idx / screens::kJumpPerPage;
            for (int i = page * screens::kJumpPerPage;
                 i < n && i < (page + 1) * screens::kJumpPerPage; i++)
                add(home_.titles[static_cast<size_t>(i)].product_id, false);
        }
        if (want_home && home_.consoles.empty() && !home_.featured.empty()) {
            const int n = static_cast<int>(home_.featured.size());
            const int page = std::clamp(home_.lower_focus, 0, n - 1) / screens::kLowerPerPage;
            for (int i = page * screens::kLowerPerPage;
                 i < n && i < (page + 1) * screens::kLowerPerPage; i++) {
                const std::string &pid = home_.featured[static_cast<size_t>(i)].product_id;
                add(pid, false);
                add(pid, true);
            }
        }
        if (want_home) add(home_hero_product_id_locked(), true);
        if (screen_ == Screen::Library && !library_.titles.empty()) {
            const int n = static_cast<int>(library_.titles.size());
            const int cols = screens::kLibraryColumns;
            const int visible_rows = screens::library_visible_rows(ui_.height(), library_.keyboard_open);
            const int focus_idx = (library_.focus >= 1 && library_.focus <= n) ? library_.focus - 1 : -1;
            const int saved = std::clamp(std::max(1, library_.saved_focus) - 1, 0, n - 1);
            const int scroll_row =
                library_.keyboard_open
                    ? 0
                    : application::grid_scroll_row_for_focus(
                          library_.scroll_row, focus_idx >= 0 ? focus_idx : saved, n, cols, visible_rows);
            const int start = scroll_row * cols;
            const int end = std::min(n, start + visible_rows * cols);
            for (int i = start; i < end; i++)
                add(library_.titles[static_cast<size_t>(i)].product_id, false);
        }
        auto add_lookahead = [&](const std::string &pid, bool hero) {
            if (needs.size() >= max_textures) return;
            add(pid, hero);
        };
        // Home Jump back in: prefetch next page thumbnails and the next card hero near the row end.
        if (want_home && home_.focus >= 1 && home_.focus <= static_cast<int>(home_.titles.size())) {
            const int focus = home_.focus - 1;
            const int n = static_cast<int>(home_.titles.size());
            const auto win = application::lookahead_window(focus, n, screens::kJumpPerPage, 2, 4);
            if (win.prefetch_next) {
                for (int i = win.next_start; i < win.next_start + win.next_count; i++)
                    add_lookahead(home_.titles[static_cast<size_t>(i)].product_id, false);
                add_lookahead(home_.titles[static_cast<size_t>(win.next_start)].product_id, true);
            }
        }
        // Home featured lower row: prefetch next page tile + hero pairs near the row end.
        if (want_home && home_.focus == -4 && home_.consoles.empty() && !home_.featured.empty()) {
            const int n = static_cast<int>(home_.featured.size());
            const int focus = std::clamp(home_.lower_focus, 0, n - 1);
            const auto win = application::lookahead_window(focus, n, screens::kLowerPerPage, 2, 2);
            if (win.prefetch_next) {
                for (int i = win.next_start; i < win.next_start + win.next_count; i++) {
                    const std::string &pid = home_.featured[static_cast<size_t>(i)].product_id;
                    add_lookahead(pid, false);
                    add_lookahead(pid, true);
                }
            }
        }
        // Library vertical grid: next-row thumbnails when focus nears the bottom visible row.
        if (screen_ == Screen::Library && !library_.keyboard_open && !library_.titles.empty()) {
            const int n = static_cast<int>(library_.titles.size());
            const int cols = screens::kLibraryColumns;
            const int visible_rows = screens::library_visible_rows(ui_.height(), false);
            const int focus_idx =
                (library_.focus >= 1 && library_.focus <= n) ? library_.focus - 1 : -1;
            const auto win = application::grid_window(
                focus_idx, n, cols, visible_rows, library_.scroll_row, 1, 1);
            if (win.prefetch_next) {
                for (int i = win.next_row_start; i < win.next_row_start + win.next_row_count; i++)
                    add_lookahead(library_.titles[static_cast<size_t>(i)].product_id, false);
            }
        }
        return needs;
    }

    std::set<std::string> visible_art_keys_locked() const {
        std::set<std::string> keep;
        for (const auto &need : collect_art_needs_locked())
            keep.insert(need.product_id + (need.hero ? "|h" : "|t"));
        return keep;
    }

    void refresh_art_pointers_locked() {
        auto bind_thumbs = [&](std::vector<screens::TitleTile> &tiles) {
            for (auto &t : tiles) {
                t.art = art_texture(t.product_id, false);
                t.hero_art = nullptr;
            }
        };
        bind_thumbs(home_.titles);
        bind_thumbs(home_.featured);
        bind_thumbs(library_.titles);
        const bool want_home = screen_ == Screen::Home || screen_ == Screen::Settings;
        if (want_home) {
            const bool lower_hero = home_.focus == -4 && home_.consoles.empty() && !home_.featured.empty();
            if (!lower_hero && !home_.titles.empty()) {
                const int n = static_cast<int>(home_.titles.size());
                const int idx = (home_.focus >= 1 && home_.focus <= n)
                                    ? home_.focus - 1
                                    : std::clamp(std::max(1, home_.saved_jump_focus) - 1, 0, n - 1);
                home_.titles[static_cast<size_t>(idx)].hero_art =
                    art_texture(home_.titles[static_cast<size_t>(idx)].product_id, true);
            }
            if (home_.consoles.empty() && !home_.featured.empty()) {
                const int n = static_cast<int>(home_.featured.size());
                const int page = std::clamp(home_.lower_focus, 0, n - 1) / screens::kLowerPerPage;
                for (int i = page * screens::kLowerPerPage;
                     i < n && i < (page + 1) * screens::kLowerPerPage; i++) {
                    auto &tile = home_.featured[static_cast<size_t>(i)];
                    tile.hero_art = art_texture(tile.product_id, true);
                }
            }
        }
        refresh_shell_locked();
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
        auto wants = collect_art_needs_locked();
        std::vector<std::string> product_ids;
        product_ids.reserve(wants.size());
        for (const auto &w : wants) {
            if (std::find(product_ids.begin(), product_ids.end(), w.product_id) == product_ids.end())
                product_ids.push_back(w.product_id);
        }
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
        for (const auto &w : wants) {
            mixs(w.product_id);
            mix(w.hero ? 1 : 0);
        }
        if (art_req_dirty_.exchange(false)) force = true;
        if (!force && art_hash_valid_ && sig == art_visible_hash_) return;
        art_visible_hash_ = sig;
        art_hash_valid_ = true;
        refresh_art_pointers_locked();
        if (product_ids.empty()) return;
        art_.request_meta(product_ids);
        for (const auto &w : wants) {
            const std::string key = w.product_id + (w.hero ? "|h" : "|t");
            if (art_tex_.count(key)) {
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
            auto apply_games = [&](std::vector<Game> &vec) {
                for (auto &t : vec) {
                    auto it = names.find(t.product_id);
                    if (it != names.end()) t.name = it->second;
                    if (loaded_ids.count(t.product_id)) t.meta_loaded = true;
                }
            };
            apply_games(recent_titles_);
            auto apply_tiles = [&](std::vector<screens::TitleTile> &tiles) {
                for (auto &t : tiles) {
                    auto it = names.find(t.product_id);
                    if (it != names.end()) t.name = it->second;
                    if (loaded_ids.count(t.product_id)) t.meta_loaded = true;
                }
            };
            apply_tiles(home_.titles);
            apply_tiles(home_.featured);
            // Names arriving after first paint can add/remove matches for the active Library
            // query and change facet counts; rebuild the filtered results while keeping focus.
            apply_filter_locked();
            refresh_art_pointers_locked();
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
        stop_stream();
        sign_in_.sign_out();
        {
            std::lock_guard<std::mutex> lock(m_);
            home_ = {};
            library_ = {};
            consoles_view_ = {};
            shell_ = {};
            recent_titles_.clear();
            library_titles_.clear();
            all_titles_.clear();
            consoles_.clear();
            settings_focus_ = 0;
            settings_category_ = 0;
            settings_category_focus_ = false;
            settings_confirm_action_ = 0;
            close_update_dialog_locked();
            pair_return_screen_ = Screen::Home;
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
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
        application::apply_preview_identity(p);
#endif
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
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
        application::apply_preview_identity(consoles);
#endif
        size_t recent_count = 0;
        for (const auto &t : titles) if (t.recent) recent_count++;
        if (catalog_error.empty() && !titles.empty()) {
            // Prefetch Store display metadata for the first visible Home/Library tiles so the first
            // paint already shows real game titles (not opaque IDs).
            std::vector<std::string> ids;
            auto push_pid = [&](const std::string &pid) {
                if (pid.empty() || ids.size() >= 18) return;
                if (std::find(ids.begin(), ids.end(), pid) == ids.end()) ids.push_back(pid);
            };
            std::vector<const Game *> recent;
            for (const auto &t : titles)
                if (t.recent) recent.push_back(&t);
            std::sort(recent.begin(), recent.end(),
                      [](const Game *a, const Game *b) { return a->recent_rank < b->recent_rank; });
            for (size_t i = 0; i < recent.size() && i < static_cast<size_t>(screens::kJumpPerPage); i++)
                push_pid(recent[i]->product_id);
            size_t library_prefetch = 0;
            for (const auto &t : titles) {
                if (library_prefetch >= 10) break;
                push_pid(t.product_id);
                library_prefetch++;
            }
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
#if !defined(XC_PREVIEW_BUILD) || !XC_PREVIEW_BUILD
        if (diagnostics_)
            diagnostics_->add_private_terms({p.gamertag, p.display_name, p.real_name});
#endif
        std::lock_guard<std::mutex> lock(m_);
        if (cancel_) throw Stream::Cancelled();
        shell_ = [&] {
            screens::Shell sh;
            sh.gamertag = p.gamertag;
            sh.display_name = p.display_name;
            sh.real_name = p.real_name;
            return sh;
        }();
        shell_.header_cursor = screens::shell_focus::kHome;
        home_ = {};
        library_ = {};
        consoles_view_ = {};
        home_.saved_jump_focus = 1;
        home_.lower_focus = 0;
        library_.filters = catalog_filter::kAll;
        library_.filter_cursor = 0;
        library_.query.clear();
        library_.keyboard_open = false;
        library_.key_focus = 0;
        library_.saved_focus = 1;
        library_.scroll_row = 0;
        set_titles(titles);
        set_consoles(consoles);
        if (home_.titles.empty())
            home_.focus = (!home_.consoles.empty() || !home_.featured.empty()) ? -4 : -2;
        else
            home_.focus = 1;
        library_.focus = library_titles_.empty() ? screens::kLibraryFocusFilters : 1;
        consoles_view_.focus = 0;
        consoles_view_.saved_focus = 0;
        shell_.overlay = screens::Overlay::None;
        shell_.confirm = screens::kConfirmNone;
        shell_.dialog_focus = 1;
        settings_focus_ = 0;
        settings_category_ = 0;
        settings_category_focus_ = false;
        refresh_settings_rows();
        sync_settings_selection_locked();
        last_refresh_ms_ = clock_.monotonic_ms();
        avatar_bytes_ = pic;
        avatar_dirty_ = true;
        screen_ = Screen::Home;
        normalize_shell_focus_locked();
    }

    // Worker-side cleanup after a start that succeeded but cannot be published (cancel/error).
    void abort_started_session() {
        session_use_case_.stop();
        sink_.close();
    }

    // Worker: publish a freshly started session to the app state, or tear it down on cancel.
    void finish_stream_start(bool cloud, const ConsoleId &console_id, const std::string &desc) {
        if (!stream_adapter_.stream()) {
            abort_started_session();
            throw std::runtime_error("The stream ended before it started.");
        }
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
        bool cancelled = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            cancelled = cancel_.load();
            if (!cancelled) {
                stream_kind_cloud_ = cloud;
                stream_console_id_ = cloud ? ConsoleId{} : console_id;
                stream_desc_ = desc;
                session_overlay_ = false;
                pip_live_ = false;
                pip_paused_ = false;
                screen_ = Screen::Streaming;
            }
        }
        if (cancelled) {
            abort_started_session();
            throw Stream::Cancelled();
        }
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
            abort_started_session();
            if (started.error().code == "cancelled") throw Stream::Cancelled();
            throw std::runtime_error(started.error().message_key);
        }
        finish_stream_start(true, ConsoleId{}, game_label(t));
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
            abort_started_session();
            if (started.error().code == "cancelled") throw Stream::Cancelled();
            throw std::runtime_error(started.error().message_key);
        }
        finish_stream_start(false, c.id, console_label(c));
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
        const bool shell_screen = screen == Screen::Home || screen == Screen::Library ||
                                  screen == Screen::Consoles;
        if (shell_screen || screen == Screen::Settings) {
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
            note += "; preview placeholder text identity unmasked (avatar retained)";
#else
            const int right = ui_.width() - ui::tok::kMargin;
            mask_pixel_rect(pixels, w, h, right - ui::tok::scaled(300), ui::tok::scaled(16),
                            ui::tok::scaled(316), ui::tok::scaled(68));
            if (shell_screen && shell_.overlay == screens::Overlay::Guide) {
                mask_pixel_rect(pixels, w, h, ui::tok::kGuideX, ui::tok::kGuideY, ui::tok::kGuideW,
                                ui::tok::kGuideMaskH);
            }
            if (shell_screen && shell_.overlay == screens::Overlay::Profile) {
                const int px = ui_.width() - ui::tok::kProfileRight - ui::tok::kProfileW;
                mask_pixel_rect(pixels, w, h, px, ui::tok::kProfileTop, ui::tok::kProfileW,
                                ui::tok::kProfileMaskH);
            }
            note += "; account chip masked";
#endif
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
            if (shell_.gamertag.empty()) {
                quit_ = true;  // cancelled before the start screen ever loaded
                return;
            }
            screen_ = screen = Screen::Home;
            normalize_shell_focus_locked();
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
        const bool shell_modal = shell_.overlay != screens::Overlay::None ||
                                 shell_.confirm != screens::kConfirmNone;
        bool pip_modal = pip_active &&
                         ((screen == Screen::Settings &&
                           (settings_confirm_action_ != 0 || update_dialog_ != screens::update_dialog::kNone)) ||
                          (screen == Screen::Pair && pair_state_.confirm_unpair) ||
                          ((screen == Screen::Home || screen == Screen::Library ||
                            screen == Screen::Consoles) && shell_modal));
        std::vector<std::string> toast_messages;
        if (toast_visible_locked()) {
            for (const auto &entry : toasts_.entries()) toast_messages.push_back(entry.text);
        }
        const int toast_height = screens::toast_overlay_height(ui_, toast_messages, pip_active);
        std::string pip_title = stream_desc_;
        if (avatar_dirty_) {
            if (avatar_) SDL_DestroyTexture(avatar_);
            avatar_ = avatar_bytes_.empty() ? nullptr : ui_.load_image(avatar_bytes_, true);
            avatar_dirty_ = false;
        }
        shell_.avatar = avatar_;
        shell_.pad_present = pad_present_;
        shell_.pad_name = pad_name_;
        shell_.hint_pad = last_input_pad_.load() && pad_present_;
        shell_.session_active = session_overlay_;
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
                screens::home(ui_, home_, shell_, pip_active);
                break;
            }
            case Screen::Library: {
                screens::library(ui_, library_, shell_, pip_active);
                break;
            }
            case Screen::Consoles: {
                screens::consoles(ui_, consoles_view_, shell_, pip_active);
                break;
            }
            case Screen::Settings: {
                screens::SettingsState sv;
                sv.focus = settings_focus_;
                sv.category = settings_category_;
                sv.category_focus = settings_category_focus_;
                sv.confirm_action = settings_confirm_action_;
                sv.dialog_focus = settings_dialog_focus_;
                sv.pip = pip_active;
                sv.hint_pad = shell_.hint_pad;
                sv.update_dialog = update_dialog_;
                sv.update_dialog_focus = update_dialog_focus_;
                sv.update_latest_version = update_latest_version_;
                sv.toast_height = toast_height;
                screens::settings(ui_, settings_rows_, sv, &home_, &shell_, t);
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
            (screen == Screen::Home || screen == Screen::Library || screen == Screen::Consoles ||
             screen == Screen::Settings || screen == Screen::Pair))
            screens::pip_overlay(ui_, pip_title, pip_live, pip_paused);
        if (!toast_messages.empty()) screens::toast_overlay(ui_, toast_messages, pip_active);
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
        {
            std::lock_guard<std::mutex> lock(m_);
            stream_ = nullptr;
        }
        pad_buttons_ = pending_release_ = 0;
        menu_open_ = false;
        stream_confirm_ = 0;
        stream_dialog_focus_ = 1;
        stream_kind_cloud_ = true;
        stream_console_id_.clear();
        stream_desc_.clear();
        stream_started_ = {};
        hud_lines_.clear();
        drawn_hud_lines_.clear();
        drawn_log_lines_.clear();
        drew_hud_ = false;
        drew_log_ = false;
        drew_transparent_ = false;
        drew_stream_hint_ = false;
        drew_stall_hint_ = false;
        drew_idle_ = 0;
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
    ports::UpdatePort &update_port_;
    ui::Ui &ui_;
    diagnostics::LocalDiagnostics *diagnostics_ = nullptr;
    VirtualInputSource *virtual_input_ = nullptr;
    std::string platform_release_;
    std::string current_version_;
    std::thread worker_;
    std::atomic<bool> job_finished_{true};
    std::thread update_thread_;
    std::atomic<bool> update_check_running_{false};
    std::mutex update_mutex_;
    bool update_result_ready_ = false;
    application::UpdateCheckResult update_result_;
    bool update_result_auto_ = false;
    bool manual_check_pending_ = false;
    int update_dialog_ = screens::update_dialog::kNone;
    int update_dialog_focus_ = 0;
    std::string update_latest_version_;
    std::string update_dialog_url_;
    bool auto_update_attempted_ = false;
    std::string auto_notified_version_;
    application::ToastState toasts_;
    std::mutex m_;
    Screen screen_ = Screen::Busy;
    screens::SignIn signin_;
    screens::Shell shell_;
    screens::Home home_;
    screens::LibraryState library_;
    screens::ConsolesState consoles_view_;
    std::vector<Game> recent_titles_;
    std::vector<Game> library_titles_;
    std::vector<Game> all_titles_;
    std::vector<Console> consoles_;
    screens::PairState pair_state_;
    Screen settings_return_screen_ = Screen::Home;
    Screen pair_return_screen_ = Screen::Home;
    int settings_category_ = 0;
    bool settings_category_focus_ = false;
    int settings_confirm_action_ = 0;  // 0 none, 1 sign out, 2 restore defaults
    int settings_dialog_focus_ = 1;
    std::vector<screens::SettingRow> settings_rows_;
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
    std::string ca_bundle;
    if (access("/etc/ssl/certs/ca-certificates.crt", R_OK) == 0) {
        ca_bundle = "/etc/ssl/certs/ca-certificates.crt";
        http::set_ca_bundle(ca_bundle);
    }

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
        update::HomebrewUpdateClient update_client(ca_bundle);
        PosixClock clock;

        ui::Ui ui(window.renderer(), {"/usr/share/fonts", home + "/fonts"});
        SDL_Texture *logo = nullptr;
        if (FILE *f = fopen("logo.png", "rb")) {
            std::string bytes;
            char buf[16384];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) bytes.append(buf, n);
            fclose(f);
            logo = ui.load_image_white(bytes, false);
        }
        screens::set_logo(logo);
        App app(auth_client, auth_client, sign_in_use_case, catalog_use_case, session_use_case, stream_adapter,
                storage, clock, window, http_client, artwork_client, sink, update_client, ui, diagnostics.get(),
                virtual_input.get(), release, std::string(XC_APP_VERSION));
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
