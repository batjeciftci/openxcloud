// webOS TV composition root: owns ports/adapters, runs the SDL event/render loop and signs in.
#include "app/tv/tv_app.hpp"

#include <SDL2/SDL.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

#include "adapters/audio/boot_chime_player.hpp"
#include "adapters/diagnostics/local/diagnostics_local.hpp"
#include "adapters/input/virtual/virtual_input.hpp"
#include "adapters/platform/posix/clock.hpp"
#include "adapters/platform/posix/log.hpp"
#include "adapters/protocol/update/update_client.hpp"
#include "adapters/protocol/xbox/artwork_client.hpp"
#include "adapters/protocol/xbox/auth.hpp"
#include "adapters/protocol/xbox/catalog.hpp"
#include "adapters/protocol/xbox/http.hpp"
#include "adapters/protocol/xbox/social_client.hpp"
#include "adapters/storage/file/file_storage.hpp"
#include "adapters/transport/webrtc/audio_decoder.hpp"
#include "adapters/transport/webrtc/stream_session_adapter.hpp"
#include "adapters/ui/sdl/screens.hpp"
#include "adapters/ui/sdl/ui.hpp"
#include "core/application/catalog_use_case.hpp"
#include "core/application/session_use_case.hpp"
#include "core/application/sign_in_use_case.hpp"
#include "core/application/ui_automation.hpp"
#include "ss4s.h"
#include "webos/adapters/evdev/evdev_gamepad_port.hpp"
#include "webos/adapters/sdl_window.hpp"
#include "webos/adapters/ss4s_media_sink.hpp"
#include "webos/adapters/webos_network.hpp"
#include "webos/adapters/webos_platform.hpp"
#include "webos/adapters/webos_platform_port.hpp"

#ifndef XC_APP_VERSION
#define XC_APP_VERSION "dev"
#endif

using namespace xs;
using namespace xs::webos;
using namespace xs::tv::app_detail;

namespace {

// Debug-only log sink: queues raw records on the caller thread and mirrors them from one
// background writer into the async posix log and the local diagnostics bridge.
class DebugLogSink : public ports::LogPort {
public:
    DebugLogSink(PosixLog &posix, diagnostics::LocalDiagnostics *diag)
        : posix_(posix), diag_(diag),
          queue_(log_detail::LogQueueLimits{},
                 [this](const log_detail::LogRecord &record) { write_record(record); }) {
        queue_.start();
    }
    ~DebugLogSink() override {
        if (ports::log_port() == this) ports::set_log_port(&posix_);
        queue_.stop();
    }
    void log(ports::LogLevel level, const char *tag, const std::string &message) override {
        queue_.log(level, tag, message);
    }
    std::vector<std::string> tail(size_t n) const override { return posix_.tail(n); }
    void stop() { queue_.stop(); }

private:
    void write_record(const log_detail::LogRecord &record) {
        posix_.log(record.level, record.tag.c_str(), record.message);
        if (diag_) diag_->record_log(record.level, record.tag.c_str(), record.message);
    }

    PosixLog &posix_;
    diagnostics::LocalDiagnostics *diag_;
    log_detail::AsyncLogQueue queue_;
};

constexpr int64_t kSs4sLogMinIntervalMs = 1000;

// SS4S reports per-frame NDL feed failures while holding its NDL lock. Drop info/debug/verbose
// and rate-limit warnings/errors on the caller before the bounded stack format + async enqueue.
bool ss4s_log_allowed(SS4S_LogLevel level) {
    size_t slot = 0;
    if (level == SS4S_LogLevelWarn) {
        slot = 1;
    } else if (level != SS4S_LogLevelError && level != SS4S_LogLevelFatal) {
        return false;
    }
    static std::atomic<int64_t> last_ms[2] = {
        std::atomic<int64_t>{-kSs4sLogMinIntervalMs},
        std::atomic<int64_t>{-kSs4sLogMinIntervalMs},
    };
    const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
    int64_t prev = last_ms[slot].load(std::memory_order_relaxed);
    if (now_ms - prev < kSs4sLogMinIntervalMs) return false;
    return last_ms[slot].compare_exchange_strong(prev, now_ms, std::memory_order_relaxed);
}

}  // namespace

extern "C" void xcloud_ss4s_log(SS4S_LogLevel level, const char *tag, const char *fmt, ...) {
    if (!fmt || !ss4s_log_allowed(level)) return;
    ports::LogPort *port = ports::log_port();
    if (!port) return;
    char message[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof message, fmt, args);
    va_end(args);
    const ports::LogLevel mapped =
        level == SS4S_LogLevelWarn ? ports::LogLevel::Warn : ports::LogLevel::Error;
    port->log(mapped, tag ? tag : "ss4s", std::string(message));
}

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
            bool queued = false;
            switch (act.kind) {
                case application::UiActKind::Tab:
                    queued = vi->enqueue_semantic_click(screens::hit::kTabBase + act.index);
                    break;
                case application::UiActKind::Filter:
                    queued = vi->enqueue_semantic_click(screens::hit::kFilterBase + act.index);
                    break;
                case application::UiActKind::PointerMove:
                    queued = vi->enqueue_pointer_move(act.x, act.y);
                    break;
                case application::UiActKind::PointerClick:
                    queued = vi->enqueue_pointer_click(act.x, act.y);
                    break;
                default:
                    queued = vi->enqueue_remote(application::to_ui_action(act.kind));
                    break;
            }
            if (queued) {
                SDL_Event wake{};
                wake.type = SDL_USEREVENT;
                SDL_PushEvent(&wake);
            }
            return queued;
        };
        hooks.clear_input = [vi]() { vi->clear(); };
        diagnostics = std::make_unique<diagnostics::LocalDiagnostics>(std::move(opts), std::move(hooks));
    }
    std::unique_ptr<DebugLogSink> debug_log;
    if (diagnostics) {
        debug_log = std::make_unique<DebugLogSink>(posix_log(), diagnostics.get());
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

    // Capability probe: cloudgame_active window hint only on webOS 8.3+ (not on legacy webOS 3.5-4).
    WebosPlatformPort platform_port;
    std::string release = platform_port.release();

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
    config.loggingFunction = xcloud_ss4s_log;
    if (SS4S_Init(argc, argv, &config) != 0) {
        LOGE("main", "SS4S_Init failed");
        return 1;
    }
    SdlWindow window(platform_port.capabilities().exclusive_gamepad_hint);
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
    // fallback so video still loads if audio never opens (legacy webOS is a no-op).
    SS4S_PlayerSetWaitAudioVideoReady(player, true);
    int ret = 0;
    {
        storage::FileStorage storage(home + "/conf");
        Auth auth(storage, "tokens.json");
        XboxAuthClient auth_client(auth);
        CurlHttpClient http_client;
        XboxCatalogClient catalog_client(http_client, auth_client);
        XboxSocialClient social_client(http_client, auth_client,
                                       [&auth_client] { return auth_client.xbl_credential(); });
        application::CatalogUseCase catalog_use_case(catalog_client);
        application::SignInUseCase sign_in_use_case(auth_client);

        AudioDecoder decoder;
        Ss4sSink sink(player, decoder);
        XboxArtworkClient artwork_client(http_client);
        StreamSessionAdapter stream_adapter(auth_client, sink);
        application::SessionUseCase session_use_case(stream_adapter, stream_adapter, stream_adapter);
        update::HomebrewUpdateClient update_client(ca_bundle, update_channel());
        PosixClock clock;

        ui::Ui ui(window.renderer(), {"/usr/share/fonts", home + "/fonts"});
        SDL_Texture *logo = nullptr;
        SDL_Texture *logo_mask = nullptr;
        if (FILE *f = fopen("logo.png", "rb")) {
            std::string bytes;
            char buf[16384];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, f)) > 0) bytes.append(buf, n);
            fclose(f);
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
            logo = ui.load_image(bytes, false);
            if (FILE *mf = fopen("logo_mask.png", "rb")) {
                std::string mbytes;
                char mbuf[16384];
                size_t mn;
                while ((mn = fread(mbuf, 1, sizeof mbuf, mf)) > 0) mbytes.append(mbuf, mn);
                fclose(mf);
                if (!mbytes.empty()) logo_mask = ui.load_image_white(mbytes, false);
            }
#else
            logo = ui.load_image_white(bytes, false);
#endif
        }
        screens::set_logo(logo);
        screens::set_logo_mask(logo_mask ? logo_mask : logo);
        audio::BootChimePlayer boot_chime;
        EvdevGamepadPort gamepads;
        App app(platform_port, gamepads, auth_client, auth_client, sign_in_use_case, catalog_use_case,
                session_use_case, stream_adapter, storage, clock, window, http_client, artwork_client, sink,
                update_client, ui, diagnostics.get(), virtual_input.get(), release, std::string(XC_APP_VERSION),
                &social_client);
        app_ptr = &app;
        app.set_boot_chime_hooks([&boot_chime] { boot_chime.prepare(); },
                                 [&boot_chime] { return boot_chime.try_play(); },
                                 [&boot_chime] { boot_chime.stop(); });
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
        while (true) {
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (!app.tick(t)) break;
            boot_chime.poll();
        }
        boot_chime.stop();
        app.shutdown();
        app_ptr = nullptr;
        // Swap to the process-lifetime async log first, then flush the debug writer before
        // diagnostics teardown so no new caller can reach the debug sink while it shuts down.
        if (debug_log) {
            install_posix_log();
            debug_log->stop();
        }
        if (diagnostics) diagnostics->stop();
        screens::set_logo_mask(nullptr);
        screens::set_logo(nullptr);
        if (logo_mask && logo_mask != logo) SDL_DestroyTexture(logo_mask);
        if (logo) SDL_DestroyTexture(logo);
    }
    SS4S_PlayerClose(player);
    window.close();
    SS4S_Quit();
    SDL_Quit();
    LOGI("main", "Exit %d", ret);
    return ret;
}
