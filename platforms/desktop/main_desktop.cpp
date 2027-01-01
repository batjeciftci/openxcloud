// Linux Desktop & Steam Deck composition root: wires ports/adapters and runs the shared shell.
#include "tv_app.hpp"

#include <SDL2/SDL.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "account_roster_store.hpp"
#include "adapters/desktop_gamepad_port.hpp"
#include "adapters/desktop_media_sink.hpp"
#include "adapters/desktop_platform_info.hpp"
#include "adapters/desktop_platform_port.hpp"
#include "adapters/desktop_window.hpp"
#include "application/catalog_use_case.hpp"
#include "application/session_use_case.hpp"
#include "application/sign_in_use_case.hpp"
#include "application/ui_automation.hpp"
#include "artwork_client.hpp"
#include "audio_decoder.hpp"
#include "auth.hpp"
#include "boot_chime_player.hpp"
#include "catalog.hpp"
#include "composite_gamepad_port.hpp"
#include "diagnostics_local.hpp"
#include "file_storage.hpp"
#include "http.hpp"
#include "posix/clock.hpp"
#include "posix/log.hpp"
#include "scoped_storage.hpp"
#include "screens.hpp"
#include "social_client.hpp"
#include "stream_session_adapter.hpp"
#include "ui.hpp"
#include "update_client.hpp"
#include "virtual_input.hpp"
#include "xbox_protocol.hpp"

#ifndef XC_APP_VERSION
#define XC_APP_VERSION "dev"
#endif

using namespace xs;
using namespace xs::desktop;
using namespace xs::tv::app_detail;

namespace {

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

std::string env_string(const char *name) {
    const char *val = std::getenv(name);
    return val ? std::string(val) : std::string{};
}

int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string executable_dir() {
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0 || n >= static_cast<ssize_t>(sizeof(buf) - 1)) return ".";
    buf[n] = '\0';
    std::string path(buf);
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? "." : path.substr(0, slash);
}

bool is_readable_regular_file(const std::string &path) {
    struct stat st {};
    return ::access(path.c_str(), R_OK) == 0 && ::stat(path.c_str(), &st) == 0 &&
           S_ISREG(st.st_mode) && st.st_size > 0;
}

std::string read_file_bytes(const std::string &path, size_t max_bytes = 8u * 1024u * 1024u) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return {};
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        static_cast<size_t>(st.st_size) > max_bytes) {
        ::close(fd);
        return {};
    }
    std::string out;
    out.reserve(static_cast<size_t>(st.st_size));
    char buf[16384];
    ssize_t n = 0;
    while ((n = ::read(fd, buf, sizeof(buf))) > 0) {
        if (out.size() + static_cast<size_t>(n) > max_bytes) {
            out.clear();
            break;
        }
        out.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return out;
}

bool mkdir_p_private(const std::string &dir) {
    if (dir.empty()) return false;
    std::string cur;
    size_t i = 0;
    if (dir[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= dir.size()) {
        const size_t slash = dir.find('/', i);
        const std::string part =
            slash == std::string::npos ? dir.substr(i) : dir.substr(i, slash - i);
        if (!part.empty()) {
            if (!cur.empty() && cur.back() != '/') cur.push_back('/');
            cur += part;
            const bool is_leaf = (slash == std::string::npos);
            const mode_t mode = is_leaf ? 0700 : 0755;
            if (::mkdir(cur.c_str(), mode) != 0 && errno != EEXIST) {
                return false;
            }
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    (void)::chmod(dir.c_str(), 0700);
    return true;
}

std::string find_first_file(const std::vector<std::string> &candidates) {
    for (const auto &c : candidates) {
        if (!c.empty() && is_readable_regular_file(c)) return c;
    }
    return {};
}

void print_usage() {
    std::printf(
        "Usage: openxcloud-desktop [options]\n"
        "\n"
        "Options:\n"
        "  --fullscreen   Start in borderless fullscreen mode\n"
        "  --windowed     Start in a 1280x720 resizable window (overrides Steam Gaming Mode)\n"
        "  -v, --version  Show version and exit\n"
        "  -h, --help     Show this help and exit\n"
        "\n"
        "Shortcuts:\n"
        "  F11 / Alt+Enter  Toggle borderless fullscreen\n"
        "  F1 / Tab         Open in-stream menu\n");
}

}  // namespace

int main(int argc, char *argv[]) {
    const DesktopCliOptions cli = parse_cli_args(argc, argv);
    if (cli.show_help) {
        print_usage();
        return 0;
    }
    if (cli.show_version) {
        std::printf("OpenXCloud %s\n", XC_APP_VERSION);
        return 0;
    }
    if (!cli.error.empty()) {
        std::fprintf(stderr, "%s\n", cli.error.c_str());
        print_usage();
        return 2;
    }

    const std::string conf_dir = resolve_config_dir(env_string("XDG_CONFIG_HOME"), env_string("HOME"));
    if (!mkdir_p_private(conf_dir)) {
        std::fprintf(stderr, "Unable to create config directory: %s\n", conf_dir.c_str());
        return 1;
    }

    const bool steam_gaming_mode =
        is_steam_gaming_mode(env_string("SteamDeck"), env_string("SteamGamepadUI"),
                             env_string("GAMESCOPE_WAYLAND_DISPLAY"));
    const bool start_fullscreen = resolve_initial_fullscreen(cli, steam_gaming_mode);
    const std::string exe_dir = executable_dir();

    const bool debug = (std::getenv("XS_DEBUG") != nullptr && std::strcmp(std::getenv("XS_DEBUG"), "0") != 0) ||
                       (::access((conf_dir + "/debug").c_str(), F_OK) == 0);

    std::unique_ptr<VirtualInputSource> virtual_input;
    std::unique_ptr<diagnostics::LocalDiagnostics> diagnostics;
    App *app_ptr = nullptr;

    if (debug) {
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

    std::unique_ptr<DebugLogSink> debug_log;
    if (diagnostics) {
        debug_log = std::make_unique<DebugLogSink>(posix_log(), diagnostics.get());
        ports::set_log_port(debug_log.get());
    } else {
        install_posix_log();
    }
    ports::set_log_debug(debug);

    DesktopPlatformPort platform_port;
    LOGI("main", "OpenXCloud Desktop starting (version=%s, model=%s, steam_mode=%s, fullscreen=%s, debug=%s)",
         XC_APP_VERSION, platform_port.device_model().c_str(),
         steam_gaming_mode ? "yes" : "no", start_fullscreen ? "yes" : "no",
         debug ? "on" : "off");

    http::global_init();
    const std::string ca_bundle = find_first_file({
        exe_dir + "/../share/openxcloud/ca-certificates.crt",
        exe_dir + "/ca-certificates.crt",
        "/etc/ssl/certs/ca-certificates.crt",
        "/etc/pki/tls/certs/ca-bundle.crt",
        "/etc/ssl/cert.pem",
    });
    if (!ca_bundle.empty()) {
        http::set_ca_bundle(ca_bundle);
        LOGI("main", "CA bundle: %s", ca_bundle.c_str());
    } else {
        LOGI("main", "CA bundle: system default");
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

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        LOGE("main", "SDL_Init failed: %s", SDL_GetError());
        if (debug_log) {
            install_posix_log();
            debug_log->stop();
        }
        return 1;
    }
    const bool audio_ready = (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0);
    if (!audio_ready) {
        LOGW("audio", "Initial SDL_INIT_AUDIO unavailable (continuing muted): %s", SDL_GetError());
    }

    DesktopWindow window;
    const auto win_res = window.open({kDefaultWindowWidth, kDefaultWindowHeight, start_fullscreen});
    if (!win_res) {
        LOGE("main", "Unable to open desktop SDL window: %s", win_res.error().message_key.c_str());
        SDL_Quit();
        if (debug_log) {
            install_posix_log();
            debug_log->stop();
        }
        return 1;
    }

    const std::string icon_path = find_first_file({
        exe_dir + "/../share/openxcloud/icon.png",
        exe_dir + "/../share/icons/hicolor/512x512/apps/io.github.batjeciftci.openxcloud.png",
        exe_dir + "/icon.png",
        "brand/openxcloud-app-icon-512.png",
    });
    if (!icon_path.empty()) {
        const std::string icon_bytes = read_file_bytes(icon_path);
        const ui::DecodedImage icon_img = ui::decode_image(icon_bytes);
        if (icon_img.width > 0 && icon_img.height > 0 && !icon_img.rgba.empty()) {
            window.set_icon_from_rgba(icon_img.rgba.data(), icon_img.width, icon_img.height);
        }
    }

    int ret = 0;
    {
        PosixClock clock;
        storage::FileStorage storage(conf_dir);
        storage::AccountRosterStore roster_store(storage);
        const AccountRoster initial_roster =
            roster_store.load_or_migrate(static_cast<int64_t>(clock.unix_seconds()));
        std::string initial_account_id = initial_roster.active_id;
        if (!application::is_valid_account_id(initial_account_id)) {
            initial_account_id = storage::kLegacyDefaultAccountId;
        }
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
        DesktopMediaSink sink(decoder);
        XboxArtworkClient artwork_client(http_client);
        StreamSessionAdapter stream_adapter(auth_client, sink);
        application::SessionUseCase session_use_case(stream_adapter, stream_adapter, stream_adapter);
        update::HomebrewUpdateClient update_client(ca_bundle, update_channel());

        const std::vector<std::string> font_dirs = {
            exe_dir + "/../share/openxcloud/fonts",
            exe_dir + "/fonts",
            "/usr/share/fonts/TTF",
            "/usr/share/fonts/truetype/dejavu",
            "/usr/share/fonts/truetype/liberation",
            "/usr/share/fonts/truetype/noto",
            "/usr/share/fonts/noto",
            "/usr/share/fonts/liberation",
            "/usr/share/fonts/Adwaita",
            "/usr/share/fonts",
        };
        std::unique_ptr<ui::Ui> ui;
        try {
            ui = std::make_unique<ui::Ui>(window.renderer(), font_dirs);
        } catch (const std::exception &e) {
            LOGE("main", "UI font load failed: %s", e.what());
            ret = 1;
        }

        if (ret == 0 && ui) {
            ui->set_video_underlay_hook([&sink](SDL_Renderer *ren, const SDL_Rect *dst) {
                sink.render_video(ren, dst);
            });

            const std::string logo_path = find_first_file({
                exe_dir + "/../share/openxcloud/logo.png",
                exe_dir + "/logo.png",
                "brand/openxcloud-logo.png",
            });
            const std::string logo_bytes = logo_path.empty() ? std::string{} : read_file_bytes(logo_path);
            SDL_Texture *logo = nullptr;
            if (!logo_bytes.empty()) {
                logo = ui->load_image_white(logo_bytes, false);
            }
            screens::set_logo(logo);
            screens::set_logo_mask(logo);

            audio::BootChimePlayer boot_chime;
            DesktopGamepadPort desktop_gamepads;
            CompositeGamepadPort gamepads(desktop_gamepads);

            // Declared before App so callback captures outlive ~App() on any stack unwind.
            std::atomic<bool> in_streaming{false};
            DesktopCursorAutoHide cursor_auto_hide;
            bool prev_gameplay = false;

            App app(platform_port, gamepads, auth_client, auth_client, sign_in_use_case,
                    catalog_use_case, session_use_case, stream_adapter, storage, account_storage,
                    clock, window, http_client, artwork_client, sink, update_client, *ui,
                    diagnostics.get(), virtual_input.get(), platform_port.release(),
                    std::string(XC_APP_VERSION), &social_client, nullptr, nullptr);
            app_ptr = &app;

            sink.set_frame_ready_callback([&app_ptr]() {
                if (app_ptr) app_ptr->mark_video_frame_ready();
            });

            if (audio_ready) {
                app.set_boot_chime_hooks([&boot_chime] { boot_chime.prepare(); },
                                         [&boot_chime] { return boot_chime.try_play(); },
                                         [&boot_chime] { boot_chime.stop(); });
            }

            app.set_render_reset_hook([&ui, &sink, &logo, &logo_bytes] {
                sink.reset_render_resources();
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

            app.set_streaming_change_callback(
                [&in_streaming, &desktop_gamepads, &cursor_auto_hide](bool active) {
                    in_streaming.store(active, std::memory_order_release);
                    if (!active) {
                        desktop_gamepads.cancel_all_rumble();
                    }
                    const auto act = cursor_auto_hide.on_gameplay_state(active, steady_now_ms());
                    if (act == DesktopCursorAutoHide::Action::Show) {
                        SDL_ShowCursor(SDL_ENABLE);
                    }
                });

            app.set_event_filter_hook([&window, &app, &sink, &cursor_auto_hide](const SDL_Event &e) {
                if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) {
                    const int sc = static_cast<int>(e.key.keysym.scancode);
                    const int sym = static_cast<int>(e.key.keysym.sym);
                    const uint16_t mod = static_cast<uint16_t>(e.key.keysym.mod);
                    if (is_fullscreen_toggle_key(sc, sym, mod)) {
                        if (e.type == SDL_KEYDOWN && e.key.repeat == 0) {
                            if (window.toggle_fullscreen()) {
                                app.on_viewport_changed();
                            }
                        }
                        return true;
                    }
                }
                if (e.type == SDL_AUDIODEVICEREMOVED) {
                    if (!e.adevice.iscapture && e.adevice.which != 0) {
                        sink.on_audio_device_removed(static_cast<uint32_t>(e.adevice.which));
                    }
                    return true;
                }
                if (e.type == SDL_MOUSEMOTION) {
                    const auto act = cursor_auto_hide.on_mouse_motion(steady_now_ms());
                    if (act == DesktopCursorAutoHide::Action::Show ||
                        SDL_ShowCursor(SDL_QUERY) == SDL_DISABLE) {
                        SDL_ShowCursor(SDL_ENABLE);
                    }
                }
                return false;
            });

            if (diagnostics) {
                std::string diag_error;
                if (diagnostics->start(&diag_error)) {
                    LOGI("diag", "Local diagnostics bridge ready at %s (0600 Unix socket)",
                         diagnostics->socket_path().c_str());
                } else {
                    LOGW("diag", "Local diagnostics bridge unavailable: %s", diag_error.c_str());
                }
            }

            app.start_gamepads();
            app.load_home();
            const auto t0 = std::chrono::steady_clock::now();
            while (true) {
                const double t =
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                if (!app.tick(t)) break;
                boot_chime.poll();
                const int64_t now_ms = steady_now_ms();
                const bool gameplay = in_streaming.load(std::memory_order_acquire) &&
                                      !app.stream_menu_open() &&
                                      !app.stream_pad_lost_overlay_open() &&
                                      !app.stream_idle_warning_open();
                if (prev_gameplay && !gameplay) {
                    desktop_gamepads.cancel_all_rumble();
                }
                prev_gameplay = gameplay;
                auto cursor_act = cursor_auto_hide.on_gameplay_state(gameplay, now_ms);
                if (cursor_act == DesktopCursorAutoHide::Action::None) {
                    cursor_act = cursor_auto_hide.tick(now_ms);
                }
                if (cursor_act == DesktopCursorAutoHide::Action::Hide) {
                    SDL_ShowCursor(SDL_DISABLE);
                } else if (cursor_act == DesktopCursorAutoHide::Action::Show) {
                    SDL_ShowCursor(SDL_ENABLE);
                }
            }

            boot_chime.stop();
            desktop_gamepads.cancel_all_rumble();
            sink.set_frame_ready_callback({});
            ui->set_video_underlay_hook({});
            app.set_streaming_change_callback({});
            app.set_event_filter_hook({});
            app.set_render_reset_hook({});
            app.set_boot_chime_hooks({}, {}, {});
            app.shutdown();
            app_ptr = nullptr;
            if (debug_log) {
                install_posix_log();
                debug_log->stop();
            }
            if (diagnostics) diagnostics->stop();
            sink.close();
            sink.reset_render_resources();
            screens::set_logo_mask(nullptr);
            screens::set_logo(nullptr);
            if (logo) {
                SDL_DestroyTexture(logo);
                logo = nullptr;
            }
        }
    }

    window.close();
    SDL_Quit();
    if (debug_log) {
        install_posix_log();
        debug_log->stop();
    }
    LOGI("main", "Exit %d", ret);
    return ret;
}
