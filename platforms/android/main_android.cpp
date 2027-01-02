// Android & Android TV composition root (SDL_main): wires ports/adapters and runs the shared TV shell.
#include "tv_app.hpp"

#if defined(__ANDROID__)

#include <SDL2/SDL.h>
#include <android/log.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "boot_chime_player.hpp"
#include "google_cast_service.hpp"
#include "posix_companion_service.hpp"
#include "diagnostics_local.hpp"
#include "composite_gamepad_port.hpp"
#include "virtual_input.hpp"
#include "posix/clock.hpp"
#include "posix/log.hpp"
#include "update_client.hpp"
#include "artwork_client.hpp"
#include "auth.hpp"
#include "catalog.hpp"
#include "http.hpp"
#include "social_client.hpp"
#include "xbox_protocol.hpp"
#include "account_roster_store.hpp"
#include "file_storage.hpp"
#include "scoped_storage.hpp"
#include "audio_decoder.hpp"
#include "stream_session_adapter.hpp"
#include "screens.hpp"
#include "ui.hpp"
#include "viewport_policy.hpp"
#include "adapters/android_debug_bridge.hpp"
#include "adapters/android_gamepad_port.hpp"
#include "adapters/android_jni_bridge.hpp"
#include "adapters/android_platform_port.hpp"
#include "adapters/android_rumble_policy.hpp"
#include "adapters/android_touch_gamepad.hpp"
#include "adapters/android_touch_overlay.hpp"
#include "adapters/android_window.hpp"
#include "adapters/mediacodec_media_sink.hpp"
#include "application/catalog_use_case.hpp"
#include "application/session_use_case.hpp"
#include "application/sign_in_use_case.hpp"
#include "application/ui_automation.hpp"

#ifndef XC_APP_VERSION
#define XC_APP_VERSION "dev"
#endif

using namespace xs;
using namespace xs::android;
using namespace xs::tv::app_detail;

namespace {

android_LogPriority to_android_prio(ports::LogLevel level) {
    switch (level) {
        case ports::LogLevel::Debug: return ANDROID_LOG_DEBUG;
        case ports::LogLevel::Info: return ANDROID_LOG_INFO;
        case ports::LogLevel::Warn: return ANDROID_LOG_WARN;
        case ports::LogLevel::Error: return ANDROID_LOG_ERROR;
    }
    return ANDROID_LOG_INFO;
}

class AndroidLogSink : public ports::LogPort {
public:
    AndroidLogSink(PosixLog &posix, diagnostics::LocalDiagnostics *diag)
        : posix_(posix), diag_(diag),
          queue_(log_detail::LogQueueLimits{},
                 [this](const log_detail::LogRecord &record) { write_record(record); }) {
        queue_.start();
    }

    ~AndroidLogSink() override {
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
        __android_log_print(to_android_prio(record.level), "OpenXCloud", "[%s] %s",
                            record.tag.empty() ? "app" : record.tag.c_str(), record.message.c_str());
        posix_.log(record.level, record.tag.c_str(), record.message);
        if (diag_) diag_->record_log(record.level, record.tag.c_str(), record.message);
    }

    PosixLog &posix_;
    diagnostics::LocalDiagnostics *diag_;
    log_detail::AsyncLogQueue queue_;
};

std::string read_file_bytes(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    std::string out;
    char buf[16384];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
    return out;
}

struct TouchEventBridge {
    std::mutex mutex;
    TouchEventQueue queue;
    std::atomic<bool> backgrounded{false};
    std::atomic<bool> reset_pending{false};
    std::atomic<bool> foreground_resume_pending{false};
    std::atomic<bool> render_reset_pending{false};
    std::atomic<uint32_t> audio_device_removed_id{0};

    void push_touch(const SDL_TouchFingerEvent &tf) {
        TouchEventKind kind = TouchEventKind::Down;
        if (tf.type == SDL_FINGERMOTION) kind = TouchEventKind::Motion;
        else if (tf.type == SDL_FINGERUP) kind = TouchEventKind::Up;
        std::lock_guard<std::mutex> lock(mutex);
        queue.push(kind, static_cast<TouchFingerId>(tf.fingerId), tf.x, tf.y);
    }

    std::vector<QueuedTouchEvent> drain() {
        std::lock_guard<std::mutex> lock(mutex);
        return queue.drain();
    }
};

// SDL event filter may run on the Android Java UI thread; only record data under a tiny mutex
// and flip atomics. Returning 1 keeps events in SDL's queue so SDL_WaitEventTimeout wakes up.
int SDLCALL android_touch_event_filter(void *userdata, SDL_Event *event) {
    if (!userdata || !event) return 1;
    auto *bridge = static_cast<TouchEventBridge *>(userdata);
    switch (event->type) {
        case SDL_FINGERDOWN:
        case SDL_FINGERMOTION:
        case SDL_FINGERUP:
            bridge->push_touch(event->tfinger);
            break;
        case SDL_APP_WILLENTERBACKGROUND:
        case SDL_APP_DIDENTERBACKGROUND:
            bridge->backgrounded.store(true, std::memory_order_release);
            bridge->reset_pending.store(true, std::memory_order_release);
            break;
        case SDL_APP_WILLENTERFOREGROUND:
        case SDL_APP_DIDENTERFOREGROUND:
            bridge->backgrounded.store(false, std::memory_order_release);
            bridge->foreground_resume_pending.store(true, std::memory_order_release);
            break;
        case SDL_RENDER_DEVICE_RESET:
        case SDL_RENDER_TARGETS_RESET:
            bridge->render_reset_pending.store(true, std::memory_order_release);
            break;
        case SDL_WINDOWEVENT:
            if (event->window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                event->window.event == SDL_WINDOWEVENT_RESIZED ||
                event->window.event == SDL_WINDOWEVENT_EXPOSED) {
                bridge->render_reset_pending.store(true, std::memory_order_release);
            }
            break;
        case SDL_AUDIODEVICEREMOVED:
            if (!event->adevice.iscapture && event->adevice.which != 0) {
                bridge->audio_device_removed_id.store(event->adevice.which, std::memory_order_release);
            }
            break;
        default:
            break;
    }
    return 1;
}

void push_wake_event() {
    SDL_Event wake{};
    wake.type = SDL_USEREVENT;
    SDL_PushEvent(&wake);
}

}  // namespace

int main(int argc, char *argv[]) {
    (void)argc;
    (void)argv;

    jni::init();
    const std::string files_dir = jni::get_files_dir();
    const std::string conf_dir = files_dir + "/conf";
    ::mkdir(conf_dir.c_str(), 0700);

    // Strictly gated on BuildConfig.DEBUG == true AND intent boolean extra xc_debug == true.
    // Release builds always return false from is_debug_build() and never start diagnostics.
    const bool debug_build = jni::is_debug_build();
    const bool debug_diag = debug_build && jni::is_debug_diagnostics_requested();

    std::unique_ptr<VirtualInputSource> virtual_input;
    std::unique_ptr<diagnostics::LocalDiagnostics> diagnostics;
    std::unique_ptr<AndroidDebugBridge> debug_bridge;
    App *app_ptr = nullptr;

    if (debug_diag) {
        virtual_input = std::make_unique<VirtualInputSource>();
        VirtualInputSource *vi = virtual_input.get();
        diagnostics::LocalDiagnosticsOptions opts;
        opts.socket_path = conf_dir + "/diagnostics.sock";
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

    auto log_sink = std::make_unique<AndroidLogSink>(posix_log(), diagnostics.get());
    ports::set_log_port(log_sink.get());
    ports::set_log_debug(debug_diag);

    AndroidPlatformPort platform_port;
    LOGI("main", "OpenXCloud Android starting (%s, version=%s, debug_diag=%s)", platform_port.release().c_str(),
         XC_APP_VERSION, debug_diag ? "on" : "off");

    http::global_init();
    std::string ca_bundle = files_dir + "/ca-certificates.crt";
    std::string ca_dir;
    struct stat ca_stat {};
    if (::access(ca_bundle.c_str(), R_OK) == 0 && ::stat(ca_bundle.c_str(), &ca_stat) == 0 &&
        S_ISREG(ca_stat.st_mode) && ca_stat.st_size > 0) {
        http::set_ca_bundle(ca_bundle);
        LOGI("main", "Bundled CA store ready: %s", ca_bundle.c_str());
    } else {
        // Verification stays on: fall back to Android's hashed system trust store.
        ca_bundle.clear();
        constexpr const char *kSystemCaDir = "/system/etc/security/cacerts";
        if (::access(kSystemCaDir, R_OK | X_OK) == 0) {
            ca_dir = kSystemCaDir;
            http::set_ca_dir(ca_dir);
            LOGW("main", "Bundled CA store missing or unreadable; using system CA dir %s", kSystemCaDir);
        } else {
            LOGW("main", "Bundled CA store missing and system CA dir unreadable; using curl default");
        }
    }

    {
        const http::ClientCertLookup cert = http::load_client_cert_from_dir(conf_dir);
        if (cert.status == http::ClientCertStatus::Valid) {
            http::set_client_cert(cert.config);
            set_samsung_tv_identity(true, "");
            LOGI("main", "Samsung BYO mTLS client certificate configured");
        } else if (cert.status != http::ClientCertStatus::Absent) {
            LOGW("main", "Samsung BYO mTLS client certificate incomplete or invalid; BYO mTLS disabled");
        }
    }

    const AndroidStartupHints hints = android_startup_hints(platform_port.device_info().api_level);
    SDL_SetHint(SDL_HINT_TV_REMOTE_AS_JOYSTICK, hints.tv_remote_as_joystick);
    SDL_SetHint(SDL_HINT_ACCELEROMETER_AS_JOYSTICK, hints.accelerometer_as_joystick);
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, hints.joystick_hidapi);
    if (hints.audio_driver && hints.audio_driver[0] != '\0') {
        SDL_SetHint(SDL_HINT_AUDIODRIVER, hints.audio_driver);
    }

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        const std::string reason = std::string("Video initialization failed: ") + SDL_GetError();
        LOGE("main", "SDL_Init failed: %s", SDL_GetError());
        jni::report_startup_failure(reason);
        install_posix_log();
        log_sink->stop();
        return 1;
    }

    // Initialize SDL audio once so BootChimePlayer and streaming reuse it without subsystem
    // init/quit thrashing against SDLAudioManager.AudioDeviceCallback.
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        LOGW("audio", "Initial SDL_INIT_AUDIO unavailable (continuing muted): %s", SDL_GetError());
    }

    AndroidWindow window;
    const auto win_res = window.open({1920, 1080, true});
    if (!win_res) {
        const std::string reason = "Display initialization failed: " + win_res.error().message_key;
        LOGE("main", "Unable to open Android SDL window: %s", win_res.error().message_key.c_str());
        jni::report_startup_failure(reason);
        SDL_Quit();
        install_posix_log();
        log_sink->stop();
        return 1;
    }

    int ret = 0;
    {
        PosixClock clock;
        storage::FileStorage storage(conf_dir);
        storage::AccountRosterStore roster_store(storage);
        const AccountRoster initial_roster =
            roster_store.load_or_migrate(static_cast<int64_t>(clock.unix_seconds()));
        std::string initial_account_id = initial_roster.active_id;
        if (!application::is_valid_account_id(initial_account_id))
            initial_account_id = storage::kLegacyDefaultAccountId;
        storage::ScopedStoragePort account_storage(storage, initial_account_id);
        Auth auth(account_storage, "tokens.json");
        XboxAuthClient auth_client(auth);
        CurlHttpClient http_client;
        XboxCatalogClient catalog_client(http_client, auth_client);
        XboxSocialClient social_client(http_client, auth_client,
                                       [&auth_client] { return auth_client.xbl_credential(); });
        application::CatalogUseCase catalog_use_case(catalog_client);
        application::SignInUseCase sign_in_use_case(auth_client);

        AudioDecoder decoder;
        MediaCodecMediaSink sink(decoder, platform_port.device_info().api_level);
        XboxArtworkClient artwork_client(http_client);
        StreamSessionAdapter stream_adapter(auth_client, sink);
        application::SessionUseCase session_use_case(stream_adapter, stream_adapter, stream_adapter);
        update::HomebrewUpdateClient update_client(ca_bundle, update_channel(), ca_dir);

        std::unique_ptr<ui::Ui> ui;
        try {
            ui = std::make_unique<ui::Ui>(window.renderer(),
                                          std::vector<std::string>{files_dir + "/fonts", "/system/fonts"});
        } catch (const std::exception &e) {
            const std::string reason = std::string("UI initialization failed: ") + e.what();
            LOGE("main", "UI font load failed: %s", e.what());
            jni::report_startup_failure(reason);
            ret = 1;
        }

        if (ret == 0 && ui) {
            SDL_Texture *logo = nullptr;
            const std::string logo_bytes = read_file_bytes(files_dir + "/logo.png");
            if (!logo_bytes.empty()) {
                logo = ui->load_image_white(logo_bytes, false);
            }
            screens::set_logo(logo);
            screens::set_logo_mask(logo);

            const ports::FormFactor form_factor = platform_port.capabilities().form_factor;
            const bool allow_device_vibrator =
                android_allows_device_vibrator(form_factor, platform_port.device_info().is_automotive);

            audio::BootChimePlayer boot_chime;
            AndroidGamepadPort android_gamepads(allow_device_vibrator);
            CompositeGamepadPort gamepads(android_gamepads);
            AndroidTouchGamepad touch_gamepad;
            AndroidTouchOverlay touch_overlay;
            ShellTouchGesture shell_gesture;
            StreamMenuTouchBarrier touch_barrier;
            TouchEventBridge touch_bridge;

            std::atomic<bool> in_streaming{false};
            std::atomic<bool> in_companion_controller{false};
            std::atomic<bool> in_google_cast_controller{false};
            bool prev_menu_open = false;
            bool prev_ctrl_confirm = false;
            bool prev_gcast_confirm = false;
            bool disconnect_finger_active = false;
            TouchFingerId disconnect_finger_id = 0;
            bool gcast_stop_finger_active = false;
            TouchFingerId gcast_stop_finger_id = 0;
            bool ext_bar_finger_active = false;
            TouchFingerId ext_bar_finger_id = 0;
            int ext_bar_button = 0;  // 1 = Menu, 2 = End
            uint32_t last_ext_display_gen = UINT32_MAX;
            bool last_ext_display_active = false;
            bool last_drawn_overlay = false;
            bool force_overlay_redraw = false;
            uint64_t last_drawn_rev = 0;

            auto has_physical_controller = []() -> bool {
                if (SDL_WasInit(SDL_INIT_GAMECONTROLLER) == 0) return false;
                const int num_js = SDL_NumJoysticks();
                for (int i = 0; i < num_js; ++i) {
                    if (SDL_IsGameController(i)) return true;
                }
                return false;
            };

            const bool lock_streaming_orientation =
                android_should_lock_streaming_orientation(platform_port.device_info());
            ui->set_form_factor(form_factor);
            uint64_t last_insets_gen = UINT64_MAX;
            ui::SafeInsets last_safe_insets{};
            int last_canvas_w = 0;
            int last_canvas_h = 0;

            auto sync_touch_aspect = [&window, &touch_gamepad]() {
                int out_w = 0;
                int out_h = 0;
                SDL_GetRendererOutputSize(window.renderer(), &out_w, &out_h);
                if (out_w > 0 && out_h > 0) {
                    touch_gamepad.set_aspect(static_cast<float>(out_w) / static_cast<float>(out_h));
                }
            };
            auto sync_viewport = [&window, &ui, &sync_touch_aspect, form_factor,
                                  &last_insets_gen, &last_safe_insets, &last_canvas_w, &last_canvas_h]() {
                int out_w = 0;
                int out_h = 0;
                SDL_GetRendererOutputSize(window.renderer(), &out_w, &out_h);
                const ui::LogicalViewport vp = ui::compute_logical_viewport(form_factor, out_w, out_h);
                const bool size_changed = window.sync_logical_size(vp.width, vp.height);
                ui->refresh_render_state();
                // Read generation before values to match release-before-fetch_add in nativeSetSafeInsets.
                last_insets_gen = jni::safe_insets_generation();
                const jni::SafeInsetsPx px = jni::get_safe_insets_px();
                const ui::SafeInsets logical_insets =
                    (form_factor == ports::FormFactor::Tv)
                        ? ui::SafeInsets{}
                        : ui::physical_to_logical_insets({px.top, px.right, px.bottom, px.left},
                                                         out_w, out_h, vp.width, vp.height);
                const bool insets_changed = (logical_insets != last_safe_insets);
                last_safe_insets = logical_insets;
                ui->set_safe_insets_logical(logical_insets);
                if (vp.width != last_canvas_w || vp.height != last_canvas_h) {
                    last_canvas_w = vp.width;
                    last_canvas_h = vp.height;
                    jni::set_video_canvas_size(vp.width, vp.height);
                }
                sync_touch_aspect();
                return size_changed || insets_changed;
            };
            sync_viewport();

            android_gamepads.set_touch_state_provider(
                [&touch_gamepad, &in_streaming, &in_google_cast_controller]() -> TouchSnapshot {
                    if (!in_streaming.load(std::memory_order_acquire) &&
                        !in_google_cast_controller.load(std::memory_order_acquire)) {
                        return {};
                    }
                    return touch_gamepad.snapshot();
                });
            android_gamepads.set_physical_input_callback(
                [&touch_gamepad, &force_overlay_redraw, &in_companion_controller](
                    const GamepadState &raw) {
                    if (in_companion_controller.load(std::memory_order_acquire)) return;
                    if (touch_gamepad.on_physical_gamepad_input(raw)) {
                        force_overlay_redraw = true;
                        push_wake_event();
                    }
                });

            window.set_streaming_change_callback(
                [&in_streaming, &in_companion_controller, &in_google_cast_controller,
                 &android_gamepads, &gamepads, &touch_gamepad, &shell_gesture, &touch_barrier, &prev_menu_open,
                 &ext_bar_finger_active, &ext_bar_button, &last_ext_display_gen,
                 &last_ext_display_active, &last_drawn_overlay, &force_overlay_redraw,
                 &last_drawn_rev, &platform_port, &has_physical_controller,
                 lock_streaming_orientation](bool active) {
                    const bool prev = in_streaming.exchange(active, std::memory_order_acq_rel);
                    if (prev == active) return;
                    const bool ctrl_active =
                        in_companion_controller.load(std::memory_order_acquire);
                    const bool gcast_active =
                        in_google_cast_controller.load(std::memory_order_acquire);
                    const bool hold_locks = companion::should_hold_streaming_session_locks(
                        active, ctrl_active, gcast_active);
                    prev_menu_open = false;
                    ext_bar_finger_active = false;
                    ext_bar_button = 0;
                    const bool ext_now = jni::external_display_active();
                    last_ext_display_gen = jni::external_display_generation();
                    last_ext_display_active = ext_now;
                    if (active) {
                        if (lock_streaming_orientation) jni::set_streaming_orientation(true);
                        jni::set_streaming_wifi_lock(true);
                        touch_gamepad.reset();
                        touch_gamepad.set_quick_menu_enabled(true);
                        shell_gesture.reset();
                        touch_barrier.reset();
                        force_overlay_redraw = false;
                        const auto caps = platform_port.capabilities();
                        const bool physical_pad_attached = has_physical_controller();
                        if (ports::should_bypass_controller_preflight(caps) && !physical_pad_attached &&
                            touch_gamepad.visibility() == TouchVisibility::Hidden) {
                            touch_gamepad.set_visibility(TouchVisibility::Visible);
                            force_overlay_redraw = true;
                        }
                        if (sync_external_display_touch_mode(touch_gamepad, true, ext_now,
                                                             physical_pad_attached, ctrl_active || gcast_active)) {
                            force_overlay_redraw = true;
                        }
                        last_drawn_overlay = false;
                        last_drawn_rev = UINT64_MAX;
                    } else {
                        for (int i = 0; i < AndroidGamepadPort::kMaxPads; ++i) {
                            gamepads.set_rumble(i, {});
                        }
                        android_gamepads.cancel_all_rumble_fallback();
                        sync_external_display_touch_mode(touch_gamepad, false, ext_now, false,
                                                         ctrl_active || gcast_active);
                        if (!hold_locks) {
                            if (lock_streaming_orientation) jni::set_streaming_orientation(false);
                            jni::set_streaming_wifi_lock(false);
                        }
                        if (!ctrl_active && !gcast_active) {
                            touch_gamepad.reset();
                            shell_gesture.reset();
                            touch_barrier.reset();
                            force_overlay_redraw = false;
                            last_drawn_overlay = false;
                        }
                    }
                });

            SDL_SetEventFilter(android_touch_event_filter, &touch_bridge);

            companion::PosixCompanionService companion_service(storage, clock);
            companion_service.set_controller_input_callback(
                [&gamepads](const GamepadState &state, bool present, const std::string &name) {
                    gamepads.on_companion_input(state, present, name);
                });
            cast::GoogleCastServiceOptions gcast_opts;
            gcast_opts.set_multicast_lock = [&platform_port](bool active) {
                platform_port.set_cast_discovery_multicast_lock(active);
            };
            gcast_opts.locale_provider = [&platform_port]() { return platform_port.system_locale(); };
            gcast_opts.tz_offset_provider = [&platform_port]() { return platform_port.tz_offset_minutes(); };
            cast::GoogleCastService google_cast_service(auth_client, std::move(gcast_opts));

            App app(platform_port, gamepads, auth_client, auth_client, sign_in_use_case, catalog_use_case,
                    session_use_case, stream_adapter, storage, account_storage, clock, window, http_client,
                    artwork_client, sink, update_client, *ui, diagnostics.get(), virtual_input.get(),
                    platform_port.release(), std::string(XC_APP_VERSION), &social_client,
                    &companion_service, &google_cast_service);
            app_ptr = &app;
            app.set_boot_chime_hooks([&boot_chime] { boot_chime.prepare(); },
                                     [&boot_chime] { return boot_chime.try_play(); },
                                     [&boot_chime] { boot_chime.stop(); });
            app.set_render_reset_hook([&ui, &logo, &logo_bytes] {
                screens::set_logo_mask(nullptr);
                screens::set_logo(nullptr);
                if (logo) {
                    SDL_DestroyTexture(logo);
                    logo = nullptr;
                }
                if (!logo_bytes.empty()) {
                    logo = ui->load_image_white(logo_bytes, false);
                }
                screens::set_logo(logo);
                screens::set_logo_mask(logo);
            });
            auto process_touch_events = [&](bool allow_viewport_sync) {
                if (allow_viewport_sync) {
                    if (touch_bridge.reset_pending.exchange(false, std::memory_order_acq_rel)) {
                        touch_gamepad.reset();
                        touch_gamepad.set_quick_menu_enabled(true);
                        shell_gesture.reset();
                        touch_barrier.reset();
                        disconnect_finger_active = false;
                        gcast_stop_finger_active = false;
                        ext_bar_finger_active = false;
                        ext_bar_button = 0;
                        if (in_google_cast_controller.load(std::memory_order_acquire)) {
                            google_cast_service.send_input(GamepadState{});
                        }
                    }
                    bool viewport_changed = false;
                    if (touch_bridge.foreground_resume_pending.exchange(false, std::memory_order_acq_rel)) {
                        if (sync_viewport()) viewport_changed = true;
                        force_overlay_redraw = true;
                        last_drawn_rev = UINT64_MAX;
                    }
                    if (touch_bridge.render_reset_pending.exchange(false, std::memory_order_acq_rel)) {
                        if (sync_viewport()) viewport_changed = true;
                        force_overlay_redraw = true;
                    }
                    if (jni::safe_insets_generation() != last_insets_gen) {
                        if (sync_viewport()) viewport_changed = true;
                        force_overlay_redraw = true;
                    }
                    if (viewport_changed) {
                        app.on_viewport_changed();
                        push_wake_event();
                    }
                }

                const bool streaming = in_streaming.load(std::memory_order_acquire);
                bool ctrl_mode =
                    !streaming && in_companion_controller.load(std::memory_order_acquire);
                bool gcast_mode = !streaming && !ctrl_mode &&
                                  in_google_cast_controller.load(std::memory_order_acquire);
                const bool ext_display_active = jni::external_display_active();
                if (allow_viewport_sync) {
                    const uint32_t ext_gen = jni::external_display_generation();
                    if (ext_gen != last_ext_display_gen || ext_display_active != last_ext_display_active) {
                        last_ext_display_gen = ext_gen;
                        last_ext_display_active = ext_display_active;
                        ext_bar_finger_active = false;
                        ext_bar_button = 0;
                        sync_external_display_touch_mode(touch_gamepad, streaming, ext_display_active,
                                                         has_physical_controller(), ctrl_mode || gcast_mode);
                        if (streaming) {
                            force_overlay_redraw = true;
                            last_drawn_rev = UINT64_MAX;
                            app.request_stream_overlay_redraw();
                        }
                        push_wake_event();
                    }
                }

                // Drain queued touches BEFORE any barrier-clearing check so a stray Down landing
                // during the post-close SDL_RenderPresent swap wait is processed under the active
                // barrier rather than leaking into touch_gamepad.
                const auto events = touch_bridge.drain();

                const uint64_t rev_before = touch_gamepad.revision();
                bool menu_open = streaming && app.stream_menu_open();
                bool pad_lost_open = streaming && app.stream_pad_lost_overlay_open();
                bool idle_warning = streaming && app.stream_idle_warning_open();
                StreamTouchRoute stream_route =
                    streaming ? resolve_stream_touch_route(menu_open, pad_lost_open, idle_warning,
                                                           ext_display_active)
                              : StreamTouchRoute{};
                bool ctrl_confirm = ctrl_mode && app.companion_controller_confirm_open();
                bool gcast_confirm = gcast_mode && app.google_cast_controller_confirm_open();
                if (streaming) {
                    prev_ctrl_confirm = false;
                    prev_gcast_confirm = false;
                    disconnect_finger_active = false;
                    gcast_stop_finger_active = false;
                    if (!prev_menu_open && stream_route.shell_modal) {
                        // Stream menu or controller-lost overlay just opened; release held touch
                        // controls immediately so kGuide or buttons are not stuck.
                        touch_gamepad.reset();
                        ext_bar_finger_active = false;
                        ext_bar_button = 0;
                        last_drawn_overlay = false;
                    } else if (prev_menu_open && !stream_route.shell_modal) {
                        force_overlay_redraw = true;
                        last_drawn_rev = UINT64_MAX;
                    }
                    prev_menu_open = stream_route.shell_modal;
                    touch_barrier.begin_batch(stream_route.shell_modal);
                } else if (ctrl_mode) {
                    prev_menu_open = false;
                    prev_gcast_confirm = false;
                    gcast_stop_finger_active = false;
                    ext_bar_finger_active = false;
                    ext_bar_button = 0;
                    if (!prev_ctrl_confirm && ctrl_confirm) {
                        touch_gamepad.reset();
                        companion_service.update_controller_input(GamepadState{});
                        disconnect_finger_active = false;
                    } else if (prev_ctrl_confirm && !ctrl_confirm) {
                        force_overlay_redraw = true;
                        last_drawn_rev = UINT64_MAX;
                    }
                    prev_ctrl_confirm = ctrl_confirm;
                    touch_barrier.begin_batch(ctrl_confirm);
                } else if (gcast_mode) {
                    prev_menu_open = false;
                    prev_ctrl_confirm = false;
                    disconnect_finger_active = false;
                    ext_bar_finger_active = false;
                    ext_bar_button = 0;
                    if (!prev_gcast_confirm && gcast_confirm) {
                        touch_gamepad.reset();
                        google_cast_service.send_input(GamepadState{});
                        gcast_stop_finger_active = false;
                    } else if (prev_gcast_confirm && !gcast_confirm) {
                        force_overlay_redraw = true;
                        last_drawn_rev = UINT64_MAX;
                    }
                    prev_gcast_confirm = gcast_confirm;
                    touch_barrier.begin_batch(gcast_confirm);
                } else {
                    prev_menu_open = false;
                    prev_ctrl_confirm = false;
                    prev_gcast_confirm = false;
                    disconnect_finger_active = false;
                    gcast_stop_finger_active = false;
                    ext_bar_finger_active = false;
                    ext_bar_button = 0;
                    touch_barrier.reset();
                }

                if (events.empty()) {
                    if (streaming) {
                        touch_barrier.finish_batch(stream_route.shell_modal,
                                                   app.stream_post_menu_frame_presented());
                    } else if (ctrl_mode) {
                        touch_barrier.finish_batch(
                            ctrl_confirm, app.companion_controller_post_confirm_frame_presented());
                    } else if (gcast_mode) {
                        touch_barrier.finish_batch(
                            gcast_confirm, app.google_cast_controller_post_confirm_frame_presented());
                    }
                    return touch_gamepad.revision() != rev_before;
                }
                sync_touch_aspect();

                int out_w = 0;
                int out_h = 0;
                SDL_GetRendererOutputSize(window.renderer(), &out_w, &out_h);
                const ui::CompanionControllerBarLayout ctrl_bar =
                    ctrl_mode ? ui::compute_companion_controller_bar(ui->width(), ui->height(),
                                                                     ui->safe_insets())
                              : ui::CompanionControllerBarLayout{};
                const ui::GoogleCastControllerBarLayout gcast_bar =
                    gcast_mode ? ui::compute_google_cast_controller_bar(ui->width(), ui->height(),
                                                                        ui->safe_insets())
                               : ui::GoogleCastControllerBarLayout{};
                const ui::ExternalDisplayBarLayout ext_bar =
                    (streaming && stream_route.external_bar)
                        ? ui::compute_external_display_bar(ui->width(), ui->height(),
                                                           ui->safe_insets())
                        : ui::ExternalDisplayBarLayout{};

                bool gcast_touch_updated = false;
                bool ctrl_touch_updated = false;
                bool stream_touch_updated = false;
                for (const auto &ev : events) {
                    if (gcast_mode && !gcast_confirm) {
                        shell_gesture.reset();
                        if (touch_barrier.consume_if_blocked(ev.kind, ev.finger_id)) {
                            continue;
                        }
                        int lx = 0;
                        int ly = 0;
                        const bool mapped = map_touch_to_logical(
                            ev.x, ev.y, out_w, out_h, ui->width(), ui->height(), lx, ly);
                        if (ev.kind == TouchEventKind::Down && !gcast_stop_finger_active &&
                            mapped && gcast_bar.stop_contains(lx, ly)) {
                            gcast_stop_finger_active = true;
                            gcast_stop_finger_id = ev.finger_id;
                            continue;
                        }
                        if (gcast_stop_finger_active && ev.finger_id == gcast_stop_finger_id) {
                            if (ev.kind == TouchEventKind::Up) {
                                gcast_stop_finger_active = false;
                                if (mapped && gcast_bar.stop_contains(lx, ly)) {
                                    app.click_pointer_logical(lx, ly);
                                    push_wake_event();
                                    gcast_confirm = app.google_cast_controller_confirm_open();
                                    if (gcast_confirm) {
                                        touch_gamepad.reset();
                                        google_cast_service.send_input(GamepadState{});
                                        gcast_touch_updated = false;
                                        prev_gcast_confirm = true;
                                        touch_barrier.begin_batch(true);
                                    }
                                }
                            }
                            continue;
                        }
                        if (ev.kind == TouchEventKind::Down) {
                            touch_gamepad.finger_down(ev.finger_id, ev.x, ev.y);
                        } else if (ev.kind == TouchEventKind::Motion) {
                            touch_gamepad.finger_motion(ev.finger_id, ev.x, ev.y);
                        } else if (ev.kind == TouchEventKind::Up) {
                            touch_gamepad.finger_up(ev.finger_id, ev.x, ev.y);
                        }
                        gcast_touch_updated = true;
                    } else if (ctrl_mode && !ctrl_confirm) {
                        shell_gesture.reset();
                        if (touch_barrier.consume_if_blocked(ev.kind, ev.finger_id)) {
                            continue;
                        }
                        int lx = 0;
                        int ly = 0;
                        const bool mapped = map_touch_to_logical(
                            ev.x, ev.y, out_w, out_h, ui->width(), ui->height(), lx, ly);
                        if (ev.kind == TouchEventKind::Down && !disconnect_finger_active &&
                            mapped && ctrl_bar.disconnect_contains(lx, ly)) {
                            disconnect_finger_active = true;
                            disconnect_finger_id = ev.finger_id;
                            continue;
                        }
                        if (disconnect_finger_active && ev.finger_id == disconnect_finger_id) {
                            if (ev.kind == TouchEventKind::Up) {
                                disconnect_finger_active = false;
                                if (mapped && ctrl_bar.disconnect_contains(lx, ly)) {
                                    app.click_pointer_logical(lx, ly);
                                    push_wake_event();
                                    ctrl_confirm = app.companion_controller_confirm_open();
                                    if (ctrl_confirm) {
                                        touch_gamepad.reset();
                                        companion_service.update_controller_input(GamepadState{});
                                        ctrl_touch_updated = false;
                                        prev_ctrl_confirm = true;
                                        touch_barrier.begin_batch(true);
                                    }
                                }
                            }
                            continue;
                        }
                        if (ev.kind == TouchEventKind::Down) {
                            touch_gamepad.finger_down(ev.finger_id, ev.x, ev.y);
                        } else if (ev.kind == TouchEventKind::Motion) {
                            touch_gamepad.finger_motion(ev.finger_id, ev.x, ev.y);
                        } else if (ev.kind == TouchEventKind::Up) {
                            touch_gamepad.finger_up(ev.finger_id, ev.x, ev.y);
                        }
                        ctrl_touch_updated = true;
                    } else if (streaming && stream_route.touch_gamepad) {
                        shell_gesture.reset();
                        if (touch_barrier.consume_if_blocked(ev.kind, ev.finger_id)) {
                            continue;
                        }
                        if (stream_route.external_bar) {
                            int lx = 0;
                            int ly = 0;
                            const bool mapped = map_touch_to_logical(
                                ev.x, ev.y, out_w, out_h, ui->width(), ui->height(), lx, ly);
                            if (ev.kind == TouchEventKind::Down && !ext_bar_finger_active && mapped) {
                                if (ext_bar.menu_contains(lx, ly)) {
                                    ext_bar_finger_active = true;
                                    ext_bar_finger_id = ev.finger_id;
                                    ext_bar_button = 1;
                                    continue;
                                }
                                if (ext_bar.end_contains(lx, ly)) {
                                    ext_bar_finger_active = true;
                                    ext_bar_finger_id = ev.finger_id;
                                    ext_bar_button = 2;
                                    continue;
                                }
                            }
                            if (ext_bar_finger_active && ev.finger_id == ext_bar_finger_id) {
                                if (ev.kind == TouchEventKind::Up) {
                                    const int btn = ext_bar_button;
                                    ext_bar_finger_active = false;
                                    ext_bar_button = 0;
                                    const bool hit_ok = mapped &&
                                                        ((btn == 1 && ext_bar.menu_contains(lx, ly)) ||
                                                         (btn == 2 && ext_bar.end_contains(lx, ly)));
                                    if (hit_ok) {
                                        app.click_pointer_logical(lx, ly);
                                        push_wake_event();
                                        menu_open = app.stream_menu_open();
                                        pad_lost_open = app.stream_pad_lost_overlay_open();
                                        idle_warning = app.stream_idle_warning_open();
                                        stream_route = resolve_stream_touch_route(
                                            menu_open, pad_lost_open, idle_warning, ext_display_active);
                                        if (stream_route.shell_modal) {
                                            touch_gamepad.reset();
                                            stream_touch_updated = false;
                                            prev_menu_open = true;
                                            touch_barrier.begin_batch(true);
                                        }
                                    }
                                }
                                continue;
                            }
                        } else {
                            ext_bar_finger_active = false;
                            ext_bar_button = 0;
                        }
                        if (ev.kind == TouchEventKind::Down) {
                            touch_gamepad.finger_down(ev.finger_id, ev.x, ev.y);
                        } else if (ev.kind == TouchEventKind::Motion) {
                            touch_gamepad.finger_motion(ev.finger_id, ev.x, ev.y);
                        } else if (ev.kind == TouchEventKind::Up) {
                            touch_gamepad.finger_up(ev.finger_id, ev.x, ev.y);
                            if (touch_gamepad.take_quick_menu_requested()) {
                                app.virtual_stream_action(UiAction::Menu);
                                push_wake_event();
                                menu_open = app.stream_menu_open();
                                pad_lost_open = app.stream_pad_lost_overlay_open();
                                idle_warning = app.stream_idle_warning_open();
                                stream_route = resolve_stream_touch_route(
                                    menu_open, pad_lost_open, idle_warning, ext_display_active);
                                if (stream_route.shell_modal) {
                                    touch_gamepad.reset();
                                    stream_touch_updated = false;
                                    prev_menu_open = true;
                                    last_drawn_overlay = false;
                                    touch_barrier.begin_batch(true);
                                    continue;
                                }
                            }
                        }
                        stream_touch_updated = true;
                    } else {
                        touch_barrier.note_touch(ev.kind, ev.finger_id);
                        touch_gamepad.reset();
                        disconnect_finger_active = false;
                        gcast_stop_finger_active = false;
                        ext_bar_finger_active = false;
                        ext_bar_button = 0;
                        int lx = 0;
                        int ly = 0;
                        if (!map_touch_to_logical(ev.x, ev.y, out_w, out_h, ui->width(), ui->height(), lx, ly)) {
                            continue;
                        }
                        if (ev.kind == TouchEventKind::Down) {
                            if (!streaming && !ctrl_mode && !gcast_mode) {
                                app.cancel_scroll_momentum();
                            }
                            shell_gesture.on_down(ev.finger_id, lx, ly);
                        } else if (ev.kind == TouchEventKind::Motion) {
                            const auto g = shell_gesture.on_motion(ev.finger_id, lx, ly);
                            if (g.kind == ShellGestureKind::ScrollDelta) {
                                if (!streaming && !ctrl_mode && !gcast_mode) {
                                    app.scroll_pointer_logical(g.dy);
                                    push_wake_event();
                                }
                            } else if (g.kind == ShellGestureKind::SwipeLeft) {
                                if (!streaming && !ctrl_mode && !gcast_mode) {
                                    app.handle_touch_swipe(UiAction::Right);
                                    push_wake_event();
                                }
                            } else if (g.kind == ShellGestureKind::SwipeRight) {
                                if (!streaming && !ctrl_mode && !gcast_mode) {
                                    app.handle_touch_swipe(UiAction::Left);
                                    push_wake_event();
                                }
                            }
                        } else if (ev.kind == TouchEventKind::Up) {
                            const auto g = shell_gesture.on_up(ev.finger_id, lx, ly);
                            if (g.kind == ShellGestureKind::ScrollEnd) {
                                if (!streaming && !ctrl_mode && !gcast_mode) {
                                    app.end_scroll_pointer();
                                    push_wake_event();
                                }
                            } else if (g.kind == ShellGestureKind::Tap) {
                                app.click_pointer_logical(g.x, g.y);
                                push_wake_event();
                                if (streaming) {
                                    menu_open = app.stream_menu_open();
                                    pad_lost_open = app.stream_pad_lost_overlay_open();
                                    idle_warning = app.stream_idle_warning_open();
                                    stream_route = resolve_stream_touch_route(
                                        menu_open, pad_lost_open, idle_warning, ext_display_active);
                                    if (prev_menu_open && !stream_route.shell_modal) {
                                        force_overlay_redraw = true;
                                        last_drawn_rev = UINT64_MAX;
                                    }
                                    prev_menu_open = stream_route.shell_modal;
                                    touch_barrier.begin_batch(stream_route.shell_modal);
                                } else if (ctrl_mode) {
                                    const bool now_ctrl =
                                        !in_streaming.load(std::memory_order_acquire) &&
                                        in_companion_controller.load(std::memory_order_acquire);
                                    if (!now_ctrl) {
                                        ctrl_mode = false;
                                        ctrl_confirm = false;
                                        prev_ctrl_confirm = false;
                                        disconnect_finger_active = false;
                                        touch_gamepad.reset();
                                        shell_gesture.reset();
                                        break;
                                    }
                                    ctrl_confirm = app.companion_controller_confirm_open();
                                    if (prev_ctrl_confirm && !ctrl_confirm) {
                                        force_overlay_redraw = true;
                                        last_drawn_rev = UINT64_MAX;
                                    }
                                    prev_ctrl_confirm = ctrl_confirm;
                                    touch_barrier.begin_batch(ctrl_confirm);
                                } else if (gcast_mode) {
                                    const bool now_gcast =
                                        !in_streaming.load(std::memory_order_acquire) &&
                                        in_google_cast_controller.load(std::memory_order_acquire);
                                    if (!now_gcast) {
                                        gcast_mode = false;
                                        gcast_confirm = false;
                                        prev_gcast_confirm = false;
                                        gcast_stop_finger_active = false;
                                        touch_gamepad.reset();
                                        shell_gesture.reset();
                                        break;
                                    }
                                    gcast_confirm = app.google_cast_controller_confirm_open();
                                    if (prev_gcast_confirm && !gcast_confirm) {
                                        force_overlay_redraw = true;
                                        last_drawn_rev = UINT64_MAX;
                                    }
                                    prev_gcast_confirm = gcast_confirm;
                                    touch_barrier.begin_batch(gcast_confirm);
                                }
                            }
                        }
                    }
                }
                // Forward drained touch input ONCE per batch instead of inside the per-event loop.
                if (gcast_touch_updated && !gcast_confirm) {
                    android_gamepads.poll();
                } else if (ctrl_touch_updated && !ctrl_confirm) {
                    companion_service.update_controller_input(touch_gamepad.current_state());
                } else if (stream_touch_updated && streaming && !stream_route.shell_modal) {
                    gamepads.poll();
                }
                if (streaming) {
                    touch_barrier.finish_batch(stream_route.shell_modal,
                                               app.stream_post_menu_frame_presented());
                } else if (ctrl_mode) {
                    touch_barrier.finish_batch(
                        ctrl_confirm, app.companion_controller_post_confirm_frame_presented());
                } else if (gcast_mode) {
                    touch_barrier.finish_batch(
                        gcast_confirm, app.google_cast_controller_post_confirm_frame_presented());
                }
                return touch_gamepad.revision() != rev_before;
            };

            app.set_stream_overlay_hook(
                [&app, &touch_bridge, &touch_overlay, &touch_gamepad, &last_drawn_overlay,
                 &last_drawn_rev, &force_overlay_redraw, &process_touch_events](SDL_Renderer *ren) {
                    if (touch_bridge.backgrounded.load(std::memory_order_acquire)) return;
                    const bool modal_open = app.companion_controller_confirm_open() ||
                                            app.google_cast_controller_confirm_open() ||
                                            app.stream_menu_open() ||
                                            app.stream_pad_lost_overlay_open() ||
                                            app.stream_idle_warning_open();
                    if (!modal_open) {
                        // Drain and forward queued touch gamepad input BEFORE SDL_RenderPresent()
                        // blocks on VSync; leave modal Confirm/Cancel taps for top-of-loop dispatch
                        // when ui_.hits_ holds the complete frame hit map.
                        (void)process_touch_events(false);
                    }
                    touch_overlay.render(ren, touch_gamepad);
                    last_drawn_overlay = touch_gamepad.has_overlay();
                    last_drawn_rev = touch_gamepad.revision();
                    force_overlay_redraw = false;
                });
            app.set_companion_controller_change_callback(
                [&in_companion_controller, &in_streaming, &in_google_cast_controller,
                 &touch_gamepad, &shell_gesture, &touch_barrier, &prev_ctrl_confirm,
                 &disconnect_finger_active, &last_drawn_overlay, &force_overlay_redraw,
                 &last_drawn_rev](bool active) {
                    const bool prev =
                        in_companion_controller.exchange(active, std::memory_order_acq_rel);
                    if (prev == active) return;
                    touch_gamepad.reset();
                    shell_gesture.reset();
                    touch_barrier.reset();
                    prev_ctrl_confirm = false;
                    disconnect_finger_active = false;
                    if (active) {
                        jni::set_video_visible(false);
                        jni::set_streaming_orientation(true);
                        jni::set_streaming_wifi_lock(true);
                        touch_gamepad.set_collapse_enabled(false);
                        touch_gamepad.set_quick_menu_enabled(false);
                        touch_gamepad.set_visibility(TouchVisibility::Visible);
                        last_drawn_overlay = false;
                        last_drawn_rev = UINT64_MAX;
                        force_overlay_redraw = true;
                    } else {
                        const bool gcast_active =
                            in_google_cast_controller.load(std::memory_order_acquire);
                        if (!gcast_active) {
                            touch_gamepad.set_collapse_enabled(true);
                            touch_gamepad.set_quick_menu_enabled(true);
                        }
                        if (!companion::should_hold_streaming_session_locks(
                                in_streaming.load(std::memory_order_acquire), false, gcast_active)) {
                            jni::set_streaming_orientation(false);
                            jni::set_streaming_wifi_lock(false);
                        }
                        last_drawn_overlay = false;
                        force_overlay_redraw = false;
                    }
                });
            app.set_google_cast_controller_change_callback(
                [&in_google_cast_controller, &in_streaming, &in_companion_controller,
                 &touch_gamepad, &shell_gesture, &touch_barrier, &prev_gcast_confirm,
                 &gcast_stop_finger_active, &last_drawn_overlay, &force_overlay_redraw,
                 &last_drawn_rev, &has_physical_controller](bool active) {
                    const bool prev =
                        in_google_cast_controller.exchange(active, std::memory_order_acq_rel);
                    if (prev == active) return;
                    touch_gamepad.reset();
                    shell_gesture.reset();
                    touch_barrier.reset();
                    prev_gcast_confirm = false;
                    gcast_stop_finger_active = false;
                    if (active) {
                        jni::set_video_visible(false);
                        jni::set_streaming_orientation(true);
                        jni::set_streaming_wifi_lock(true);
                        sync_google_cast_controller_touch_mode(
                            touch_gamepad, true, has_physical_controller(),
                            in_companion_controller.load(std::memory_order_acquire));
                        last_drawn_overlay = false;
                        last_drawn_rev = UINT64_MAX;
                        force_overlay_redraw = true;
                    } else {
                        const bool ctrl_active =
                            in_companion_controller.load(std::memory_order_acquire);
                        sync_google_cast_controller_touch_mode(touch_gamepad, false, false,
                                                               ctrl_active);
                        if (!companion::should_hold_streaming_session_locks(
                                in_streaming.load(std::memory_order_acquire), ctrl_active, false)) {
                            jni::set_streaming_orientation(false);
                            jni::set_streaming_wifi_lock(false);
                        }
                        last_drawn_overlay = false;
                        force_overlay_redraw = false;
                    }
                });

            if (diagnostics) {
                std::string diag_error;
                if (diagnostics->start(&diag_error)) {
                    LOGI("diag", "Local diagnostics bridge ready at %s", diagnostics->socket_path().c_str());
                    debug_bridge =
                        std::make_unique<AndroidDebugBridge>(diagnostics->socket_path(), kDebugDiagnosticsPort);
                    std::string tcp_error;
                    if (debug_bridge->start(&tcp_error)) {
                        LOGI("diag", "Debug loopback bridge listening on 127.0.0.1:%u",
                             static_cast<unsigned>(debug_bridge->port()));
                    } else {
                        LOGW("diag", "Debug loopback bridge unavailable: %s", tcp_error.c_str());
                        debug_bridge.reset();
                    }
                } else {
                    LOGW("diag", "Local diagnostics bridge unavailable: %s", diag_error.c_str());
                }
            }

            auto schedule_overlay_redraw = [&]() {
                const bool streaming_now = in_streaming.load(std::memory_order_acquire);
                const bool ctrl_mode_now =
                    !streaming_now && in_companion_controller.load(std::memory_order_acquire);
                const bool gcast_mode_now = !streaming_now && !ctrl_mode_now &&
                                            in_google_cast_controller.load(std::memory_order_acquire);
                const bool backgrounded = touch_bridge.backgrounded.load(std::memory_order_acquire);
                if (backgrounded) return;
                if (streaming_now && !app.stream_menu_open() && !app.stream_pad_lost_overlay_open()) {
                    const bool has_overlay = touch_gamepad.has_overlay();
                    const uint64_t rev = touch_gamepad.revision();
                    if (force_overlay_redraw || has_overlay != last_drawn_overlay ||
                        (has_overlay && rev != last_drawn_rev)) {
                        app.request_stream_overlay_redraw();
                        last_drawn_overlay = has_overlay;
                        last_drawn_rev = rev;
                        force_overlay_redraw = false;
                    }
                } else if (ctrl_mode_now && !app.companion_controller_confirm_open()) {
                    const uint64_t rev = touch_gamepad.revision();
                    if (force_overlay_redraw || rev != last_drawn_rev) {
                        app.mark_ui_dirty();
                        push_wake_event();
                        last_drawn_rev = rev;
                        force_overlay_redraw = false;
                    }
                } else if (gcast_mode_now && !app.google_cast_controller_confirm_open()) {
                    const uint64_t rev = touch_gamepad.revision();
                    if (force_overlay_redraw || rev != last_drawn_rev) {
                        app.mark_ui_dirty();
                        push_wake_event();
                        last_drawn_rev = rev;
                        force_overlay_redraw = false;
                    }
                }
            };

            app.start_gamepads();
            app.load_home();
            const auto t0 = std::chrono::steady_clock::now();
            while (true) {
                // Drain queued touches and forward input BEFORE draw()/SDL_RenderPresent() runs.
                (void)process_touch_events(true);
                schedule_overlay_redraw();

                const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                if (!app.tick(t)) break;
                if (const uint32_t removed_audio_id =
                        touch_bridge.audio_device_removed_id.exchange(0, std::memory_order_acq_rel);
                    removed_audio_id != 0) {
                    sink.on_audio_device_removed(removed_audio_id);
                }
                boot_chime.poll();

                // Drain touches that woke SDL_WaitEventTimeout without triggering a draw().
                (void)process_touch_events(true);
                schedule_overlay_redraw();
            }
            SDL_SetEventFilter(nullptr, nullptr);
            boot_chime.stop();
            app.shutdown();
            companion_service.set_controller_input_callback({});
            jni::set_streaming_wifi_lock(false);
            jni::set_stream_keep_alive(false);
            jni::set_companion_multicast_lock(false);
            jni::set_cast_discovery_multicast_lock(false);
            app_ptr = nullptr;

            if (debug_bridge) {
                debug_bridge->stop();
                debug_bridge.reset();
            }
            install_posix_log();
            log_sink->stop();
            if (diagnostics) diagnostics->stop();

            screens::set_logo_mask(nullptr);
            screens::set_logo(nullptr);
            if (logo) SDL_DestroyTexture(logo);
        }
        sink.close();
    }

    window.close();
    SDL_Quit();
    if (ports::log_port() == log_sink.get()) {
        install_posix_log();
        log_sink->stop();
    }
    LOGI("main", "Exit %d", ret);
    return ret;
}

#endif  // defined(__ANDROID__)
