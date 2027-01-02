// Cross-OS Desktop composition root (Linux, macOS, Windows): wires ports/adapters and runs
// the shared shell with persisted display mode, HiDPI awareness, keyboard virtual Xbox pad,
// and optional OS credential store.
#include "tv_app.hpp"

#include <SDL2/SDL.h>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#elif defined(__APPLE__)
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "account_roster_store.hpp"
#include "adapters/desktop_gamepad_port.hpp"
#include "adapters/desktop_keyboard_pad.hpp"
#include "adapters/desktop_media_sink.hpp"
#include "adapters/desktop_platform_info.hpp"
#include "adapters/desktop_platform_port.hpp"
#include "adapters/desktop_secure_storage.hpp"
#include "adapters/desktop_video_upscaler_policy.hpp"
#include "adapters/desktop_window.hpp"
#include "application/catalog_use_case.hpp"
#include "application/session_use_case.hpp"
#include "application/settings.hpp"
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
#include "posix/log_queue.hpp"
#include "scoped_storage.hpp"
#include "screens.hpp"
#include "settings_store.hpp"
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

// Portable async bounded stderr logger + ring buffer (works cleanly on Linux, macOS, and Windows).
class DesktopLog : public ports::LogPort {
public:
    DesktopLog()
        : queue_(log_detail::LogQueueLimits{},
                 [this](const log_detail::LogRecord &record) { write_record(record); }) {
        queue_.start();
    }

    void log(ports::LogLevel level, const char *tag, const std::string &message) override {
        queue_.log(level, tag, message);
    }

    std::vector<std::string> tail(size_t n) const override {
        std::lock_guard<std::mutex> lock(ring_mutex_);
        const size_t count = std::min(n, ring_.size());
        return std::vector<std::string>(ring_.end() - static_cast<long>(count), ring_.end());
    }

private:
    void write_record(const log_detail::LogRecord &record) {
        const char lvl = record.level == ports::LogLevel::Debug ? 'D'
                         : record.level == ports::LogLevel::Info ? 'I'
                         : record.level == ports::LogLevel::Warn ? 'W'
                                                                 : 'E';
        const auto now = std::chrono::system_clock::now();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now.time_since_epoch()) %
                        1000;
        const std::time_t sec = std::chrono::system_clock::to_time_t(now);
        std::tm t{};
#if defined(_WIN32)
        localtime_s(&t, &sec);
#else
        localtime_r(&sec, &t);
#endif
        char prefix[128];
        const int n = std::snprintf(prefix, sizeof(prefix), "%02d:%02d:%02d.%03lld %c %-8s ",
                                    t.tm_hour, t.tm_min, t.tm_sec,
                                    static_cast<long long>(ms.count() < 0 ? ms.count() + 1000 : ms.count()),
                                    lvl, record.tag.c_str());
        std::string line;
        line.reserve(record.message.size() + sizeof(prefix));
        if (n > 0) line.append(prefix, std::min(static_cast<size_t>(n), sizeof(prefix) - 1));
        line.append(record.message);
        {
            std::lock_guard<std::mutex> lock(ring_mutex_);
            ring_.push_back(line);
            while (ring_.size() > 160) ring_.pop_front();
        }
        std::fwrite(line.data(), 1, line.size(), stderr);
        std::fputc('\n', stderr);
    }

    mutable std::mutex ring_mutex_;
    std::deque<std::string> ring_;
    log_detail::AsyncLogQueue queue_;
};

DesktopLog &desktop_log() {
    static DesktopLog sink;
    return sink;
}

void install_desktop_log() { ports::set_log_port(&desktop_log()); }

class DebugLogSink : public ports::LogPort {
public:
    DebugLogSink(DesktopLog &base, diagnostics::LocalDiagnostics *diag)
        : base_(base), diag_(diag),
          queue_(log_detail::LogQueueLimits{},
                 [this](const log_detail::LogRecord &record) { write_record(record); }) {
        queue_.start();
    }

    ~DebugLogSink() override {
        if (ports::log_port() == this) ports::set_log_port(&base_);
        queue_.stop();
    }

    void log(ports::LogLevel level, const char *tag, const std::string &message) override {
        queue_.log(level, tag, message);
    }

    std::vector<std::string> tail(size_t n) const override { return base_.tail(n); }
    void stop() { queue_.stop(); }

private:
    void write_record(const log_detail::LogRecord &record) {
        base_.log(record.level, record.tag.c_str(), record.message);
        if (diag_) diag_->record_log(record.level, record.tag.c_str(), record.message);
    }

    DesktopLog &base_;
    diagnostics::LocalDiagnostics *diag_;
    log_detail::AsyncLogQueue queue_;
};

#if defined(_WIN32)
std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                           static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                            static_cast<int>(utf8.size()), out.data(), needed) <= 0) {
        return {};
    }
    return out;
}

std::string wide_to_utf8(const wchar_t *wide) {
    if (!wide || wide[0] == L'\0') return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr) <= 0) {
        return {};
    }
    return out;
}

// Runtime DPI awareness setup (safe on Windows 7/8/10/11 via GetProcAddress):
// prefers Per-Monitor V2 -> Per-Monitor (Shcore) -> System DPI aware.
void enable_windows_dpi_awareness() {
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using SetDpiContextFn = BOOL(WINAPI *)(void *);
        auto set_ctx = reinterpret_cast<SetDpiContextFn>(
            reinterpret_cast<void *>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
        if (set_ctx) {
            // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (DPI_AWARENESS_CONTEXT)-4
            if (set_ctx(reinterpret_cast<void *>(static_cast<intptr_t>(-4)))) return;
        }
    }
    if (HMODULE shcore = LoadLibraryW(L"shcore.dll")) {
        using SetProcessDpiAwarenessFn = HRESULT(WINAPI *)(int);
        auto set_aw = reinterpret_cast<SetProcessDpiAwarenessFn>(
            reinterpret_cast<void *>(GetProcAddress(shcore, "SetProcessDpiAwareness")));
        if (set_aw && SUCCEEDED(set_aw(2))) {  // PROCESS_PER_MONITOR_DPI_AWARE = 2
            return;
        }
    }
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        using SetDpiAwareFn = BOOL(WINAPI *)();
        auto set_legacy = reinterpret_cast<SetDpiAwareFn>(
            reinterpret_cast<void *>(GetProcAddress(user32, "SetProcessDPIAware")));
        if (set_legacy) (void)set_legacy();
    }
}
#endif

std::string env_string(const char *name) {
#if defined(_WIN32)
    const std::wstring wname = utf8_to_wide(name);
    if (wname.empty()) return {};
    const DWORD needed = GetEnvironmentVariableW(wname.c_str(), nullptr, 0);
    if (needed == 0) return {};
    std::wstring buf(needed, L'\0');
    const DWORD got = GetEnvironmentVariableW(wname.c_str(), buf.data(), needed);
    if (got == 0 || got >= needed) return {};
    buf.resize(got);
    return wide_to_utf8(buf.c_str());
#else
    const char *val = std::getenv(name);
    return val ? std::string(val) : std::string{};
#endif
}

bool env_flag_enabled(const char *name) {
    const std::string val = env_string(name);
    return !val.empty() && val != "0";
}

int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string executable_dir() {
#if defined(_WIN32)
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return ".";
        if (len < buf.size() - 1) {
            buf.resize(len);
            break;
        }
        if (buf.size() >= 32768) return ".";
        buf.resize(buf.size() * 2);
    }
    const std::string path = wide_to_utf8(buf.c_str());
    const size_t sep = path.find_last_of("\\/");
    return sep == std::string::npos ? "." : path.substr(0, sep);
#elif defined(__APPLE__)
    uint32_t size = 0;
    (void)_NSGetExecutablePath(nullptr, &size);
    if (size == 0 || size > 16384) return ".";
    std::string raw(size, '\0');
    if (_NSGetExecutablePath(raw.data(), &size) != 0) return ".";
    char resolved[PATH_MAX];
    std::string path = ::realpath(raw.c_str(), resolved) ? std::string(resolved)
                                                         : std::string(raw.c_str());
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? "." : path.substr(0, slash);
#else
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0 || n >= static_cast<ssize_t>(sizeof(buf) - 1)) return ".";
    buf[n] = '\0';
    std::string path(buf);
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? "." : path.substr(0, slash);
#endif
}

bool file_exists(const std::string &path) {
#if defined(_WIN32)
    const std::wstring wpath = utf8_to_wide(path);
    return !wpath.empty() && GetFileAttributesW(wpath.c_str()) != INVALID_FILE_ATTRIBUTES;
#else
    return ::access(path.c_str(), F_OK) == 0;
#endif
}

bool is_readable_regular_file(const std::string &path) {
#if defined(_WIN32)
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) return false;
    const DWORD attr = GetFileAttributesW(wpath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) return false;
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    const bool ok = GetFileSizeEx(h, &sz) && sz.QuadPart > 0;
    CloseHandle(h);
    return ok;
#else
    struct stat st {};
    return ::access(path.c_str(), R_OK) == 0 && ::stat(path.c_str(), &st) == 0 &&
           S_ISREG(st.st_mode) && st.st_size > 0;
#endif
}

std::string read_file_bytes(const std::string &path, size_t max_bytes = 8u * 1024u * 1024u) {
#if defined(_WIN32)
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) return {};
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER sz{};
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0 ||
        !GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 ||
        static_cast<uint64_t>(sz.QuadPart) > max_bytes) {
        CloseHandle(h);
        return {};
    }
    std::string out;
    out.reserve(static_cast<size_t>(sz.QuadPart));
    char buf[16384];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(h, buf, static_cast<DWORD>(sizeof(buf)), &n, nullptr)) {
            out.clear();
            break;
        }
        if (n == 0) break;
        if (out.size() + static_cast<size_t>(n) > max_bytes) {
            out.clear();
            break;
        }
        out.append(buf, static_cast<size_t>(n));
    }
    CloseHandle(h);
    return out;
#else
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
#endif
}

bool mkdir_p_private(const std::string &dir) {
    if (dir.empty()) return false;
#if defined(_WIN32)
    std::string cur;
    size_t i = 0;
    if (dir.size() >= 2 && dir[1] == ':') {
        cur = dir.substr(0, 2);
        i = 2;
        if (i < dir.size() && (dir[i] == '\\' || dir[i] == '/')) {
            cur.push_back('\\');
            ++i;
        }
    }
    while (i <= dir.size()) {
        const size_t sep = dir.find_first_of("\\/", i);
        const std::string part =
            sep == std::string::npos ? dir.substr(i) : dir.substr(i, sep - i);
        if (!part.empty()) {
            if (!cur.empty() && cur.back() != '\\' && cur.back() != '/') cur.push_back('\\');
            cur += part;
            const std::wstring wcur = utf8_to_wide(cur);
            if (wcur.empty()) return false;
            if (!CreateDirectoryW(wcur.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
                return false;
            }
        }
        if (sep == std::string::npos) break;
        i = sep + 1;
    }
    return true;
#else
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
#endif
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
        "  --windowed     Start in a 1280x720 resizable window (overrides Steam Gaming Mode and saved setting)\n"
        "  -v, --version  Show version and exit\n"
        "  -h, --help     Show this help and exit\n"
        "\n"
        "Shortcuts:\n"
        "  F11 / Alt+Enter  Toggle borderless fullscreen\n"
        "  F1 / Tab         Open in-stream menu\n"
        "  F8               Toggle virtual Xbox keyboard controller (WASD/IJKL/Arrows/Space/C/E/R/Q/F/Shift)\n");
}

int openxcloud_desktop_main(int argc, char *argv[]) {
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

#if defined(_WIN32)
    enable_windows_dpi_awareness();
    SDL_SetMainReady();
#endif

    const DesktopOs os = current_desktop_os();
    const std::string conf_dir = resolve_os_config_dir(
        os, env_string("XDG_CONFIG_HOME"), env_string("HOME"),
        env_string("APPDATA"), env_string("USERPROFILE"));
    if (!mkdir_p_private(conf_dir)) {
        std::fprintf(stderr, "Unable to create config directory: %s\n", conf_dir.c_str());
        return 1;
    }

    const bool steam_gaming_mode =
        is_steam_gaming_mode(env_string("SteamDeck"), env_string("SteamGamepadUI"),
                             env_string("GAMESCOPE_WAYLAND_DISPLAY"));
    const std::string exe_dir = executable_dir();
    const bool debug = env_flag_enabled("XS_DEBUG") || file_exists(conf_dir + "/debug");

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
        debug_log = std::make_unique<DebugLogSink>(desktop_log(), diagnostics.get());
        ports::set_log_port(debug_log.get());
    } else {
        install_desktop_log();
    }
    ports::set_log_debug(debug);

    storage::FileStorage raw_storage(conf_dir);
    const bool keychain_opt_in = env_flag_enabled("XC_DESKTOP_KEYCHAIN");
    DesktopSecureStorage storage(raw_storage,
                                 create_platform_secret_backend(keychain_opt_in));

    int persisted_display_mode = 0;
    int persisted_video_upscaling = 0;
    {
        if (auto settings_raw = storage.load("settings.json"); settings_raw && settings_raw->has_value()) {
            SettingsState initial_settings;
            storage::load_settings_text(**settings_raw, initial_settings);
            persisted_display_mode = initial_settings.display_mode;
            persisted_video_upscaling = initial_settings.effective_video_upscaling();
        }
    }
    const bool start_fullscreen =
        resolve_initial_fullscreen(cli, steam_gaming_mode, persisted_display_mode);
    const bool prefer_opengl_renderer =
        should_hint_opengl_renderer_for_startup(os, persisted_video_upscaling);

    DesktopPlatformPort platform_port;
    LOGI("main",
         "OpenXCloud Desktop starting (version=%s, model=%s, os=%s, steam_mode=%s, "
         "fullscreen=%s, cred_store=%s, debug=%s)",
         XC_APP_VERSION, platform_port.device_model().c_str(), platform_port.release().c_str(),
         steam_gaming_mode ? "yes" : "no", start_fullscreen ? "yes" : "no",
         storage.backend_name(), debug ? "on" : "off");

    http::global_init();
    const std::string ca_bundle = find_first_file(desktop_ca_bundle_candidates(os, exe_dir));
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

    bool x11_egl_auto_hinted = false;
#if defined(__linux__)
#ifdef SDL_HINT_VIDEODRIVER
    constexpr const char *kSdlHintVideoDriver = SDL_HINT_VIDEODRIVER;
#else
    constexpr const char *kSdlHintVideoDriver = "SDL_VIDEODRIVER";
#endif
#ifdef SDL_HINT_VIDEO_X11_FORCE_EGL
    constexpr const char *kSdlHintVideoX11ForceEgl = SDL_HINT_VIDEO_X11_FORCE_EGL;
#else
    constexpr const char *kSdlHintVideoX11ForceEgl = "SDL_VIDEO_X11_FORCE_EGL";
#endif
    const LinuxSdlVideoHints linux_video_hints = choose_linux_sdl_video_hints(
        env_string("SDL_VIDEODRIVER"), env_string("SDL_VIDEO_X11_FORCE_EGL"),
        env_string("WAYLAND_DISPLAY"));
    if (linux_video_hints.set_x11_force_egl) {
        SDL_SetHint(kSdlHintVideoX11ForceEgl, "1");
        x11_egl_auto_hinted = true;
    }
    int sdl_video_rc = -1;
    if (linux_video_hints.set_wayland_driver) {
        // SDL < 2.0.22 (e.g. Ubuntu 22.04 AppImage's SDL 2.0.20) only reads SDL_VIDEODRIVER
        // from the environment; SDL >= 2.0.22 reads SDL_HINT_VIDEODRIVER (and sdl2-compat/SDL3
        // caches process env at SDL_Init time, so avoid setenv on SDL >= 2.0.22).
        SDL_version sdl_ver{};
        SDL_GetVersion(&sdl_ver);
        const bool legacy_env_videodriver =
            (sdl_ver.major == 2 && sdl_ver.minor == 0 && sdl_ver.patch < 22);
        SDL_SetHint(kSdlHintVideoDriver, "wayland");
        if (legacy_env_videodriver) {
            (void)::setenv("SDL_VIDEODRIVER", "wayland", 1);
        }
        sdl_video_rc = SDL_Init(SDL_INIT_VIDEO);
        if (legacy_env_videodriver) {
            (void)::unsetenv("SDL_VIDEODRIVER");
        }
        if (sdl_video_rc != 0) {
            LOGW("main", "Wayland SDL video init failed (%s); falling back to default video driver",
                 SDL_GetError());
            // SDL 2.24+ / sdl2-compat clears hints via nullptr; SDL 2.0.22 accepts "".
            if (!SDL_SetHintWithPriority(kSdlHintVideoDriver, nullptr, SDL_HINT_OVERRIDE)) {
                SDL_SetHintWithPriority(kSdlHintVideoDriver, "", SDL_HINT_OVERRIDE);
            }
            sdl_video_rc = SDL_Init(SDL_INIT_VIDEO);
        }
    } else {
        sdl_video_rc = SDL_Init(SDL_INIT_VIDEO);
    }
    if (sdl_video_rc != 0) {
#else
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
#endif
        LOGE("main", "SDL_Init failed: %s", SDL_GetError());
        if (debug_log) {
            install_desktop_log();
            debug_log->stop();
        }
        return 1;
    }
    const bool audio_ready = (SDL_InitSubSystem(SDL_INIT_AUDIO) == 0);
    if (!audio_ready) {
        LOGW("audio", "Initial SDL_INIT_AUDIO unavailable (continuing muted): %s", SDL_GetError());
    }

    DesktopWindow window;
    window.set_prefer_opengl_renderer(prefer_opengl_renderer);
    window.set_x11_egl_auto_hinted(x11_egl_auto_hinted);
    const auto win_res = window.open({kDefaultWindowWidth, kDefaultWindowHeight, start_fullscreen});
    if (!win_res) {
        LOGE("main", "Unable to open desktop SDL window: %s", win_res.error().message_key.c_str());
        SDL_Quit();
        if (debug_log) {
            install_desktop_log();
            debug_log->stop();
        }
        return 1;
    }
    platform_port.set_active_renderer_name(window.renderer_name());

    const std::string icon_path = find_first_file(desktop_icon_candidates(os, exe_dir));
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

        const std::vector<std::string> font_dirs =
            desktop_system_font_dirs(os, exe_dir, env_string("HOME"), env_string("WINDIR"));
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

            const std::string logo_path = find_first_file(desktop_logo_candidates(os, exe_dir));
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

            // Preserve explicit --windowed CLI override while App loads persisted display_mode.
            if (cli.fullscreen_override == FullscreenOverride::Windowed) {
                window.set_startup_fullscreen_lock(true);
            }
            App app(platform_port, gamepads, auth_client, auth_client, sign_in_use_case,
                    catalog_use_case, session_use_case, stream_adapter, storage, account_storage,
                    clock, window, http_client, artwork_client, sink, update_client, *ui,
                    diagnostics.get(), virtual_input.get(), platform_port.release(),
                    std::string(XC_APP_VERSION), &social_client, nullptr, nullptr);
            window.set_startup_fullscreen_lock(false);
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
                [&in_streaming, &desktop_gamepads, &cursor_auto_hide, &sink](bool active) {
                    in_streaming.store(active, std::memory_order_release);
                    if (!active) {
                        desktop_gamepads.cancel_all_rumble();
                        desktop_gamepads.release_keyboard_pad_keys();
                        sink.release_idle_video_frame();
                    }
                    const auto act = cursor_auto_hide.on_gameplay_state(active, steady_now_ms());
                    if (act == DesktopCursorAutoHide::Action::Show) {
                        SDL_ShowCursor(SDL_ENABLE);
                    }
                });

            app.set_event_filter_hook(
                [&window, &app, &sink, &cursor_auto_hide, &desktop_gamepads,
                 &in_streaming](const SDL_Event &e) {
                    if (e.type == SDL_WINDOWEVENT) {
                        if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
                            e.window.event == SDL_WINDOWEVENT_HIDDEN ||
                            e.window.event == SDL_WINDOWEVENT_MINIMIZED) {
                            desktop_gamepads.release_keyboard_pad_keys();
                        }
#if SDL_VERSION_ATLEAST(2, 0, 18)
                        if (e.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED) {
                            app.on_viewport_changed();
                        }
#endif
                        return false;
                    }
                    if (e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) {
                        const int sc = static_cast<int>(e.key.keysym.scancode);
                        const int sym = static_cast<int>(e.key.keysym.sym);
                        const uint16_t mod = static_cast<uint16_t>(e.key.keysym.mod);
                        if (is_fullscreen_toggle_key(sc, sym, mod)) {
                            if (e.type == SDL_KEYDOWN && e.key.repeat == 0) {
                                if (window.toggle_fullscreen()) {
                                    app.on_viewport_changed();
                                }
                            } else if (e.type == SDL_KEYUP &&
                                       desktop_gamepads.keyboard_pad_enabled()) {
                                // Ensure releasing Enter while Alt is held never leaves virtual kA stuck.
                                (void)desktop_gamepads.handle_keyboard_pad_key(sc, false);
                            }
                            return true;
                        }
                        if (is_keyboard_pad_toggle_key(sc, sym, mod)) {
                            if (e.type == SDL_KEYDOWN && e.key.repeat == 0) {
                                (void)desktop_gamepads.toggle_keyboard_pad();
                            }
                            return true;
                        }
                        const bool gameplay_now =
                            in_streaming.load(std::memory_order_acquire) &&
                            !app.stream_menu_open() &&
                            !app.stream_pad_lost_overlay_open() &&
                            !app.stream_idle_warning_open();
                        if (gameplay_now && desktop_gamepads.keyboard_pad_enabled()) {
                            if (is_desktop_stream_menu_key(sc, sym)) {
                                desktop_gamepads.release_keyboard_pad_keys();
                                return false;
                            }
                            if (e.type == SDL_KEYDOWN && e.key.repeat != 0 &&
                                DesktopKeyboardPad::is_mapped_scancode(sc)) {
                                return true;
                            }
                            if (desktop_gamepads.handle_keyboard_pad_key(sc, e.type == SDL_KEYDOWN)) {
                                return true;
                            }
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
                    desktop_gamepads.release_keyboard_pad_keys();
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
            desktop_gamepads.release_keyboard_pad_keys();
            sink.set_frame_ready_callback({});
            ui->set_video_underlay_hook({});
            app.set_streaming_change_callback({});
            app.set_event_filter_hook({});
            app.set_render_reset_hook({});
            app.set_boot_chime_hooks({}, {}, {});
            app.shutdown();
            app_ptr = nullptr;
            if (debug_log) {
                install_desktop_log();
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
        install_desktop_log();
        debug_log->stop();
    }
    LOGI("main", "Exit %d", ret);
    return ret;
}

}  // namespace

#if defined(_WIN32) && defined(XC_WIN32_GUI_SUBSYSTEM)
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    std::vector<std::string> args_storage;
    std::vector<char *> argv_ptrs;
    if (wargv && wargc > 0) {
        args_storage.reserve(static_cast<size_t>(wargc));
        argv_ptrs.reserve(static_cast<size_t>(wargc) + 1u);
        for (int i = 0; i < wargc; ++i) {
            args_storage.push_back(wide_to_utf8(wargv[i]));
        }
        LocalFree(wargv);
    } else {
        args_storage.emplace_back("openxcloud-desktop.exe");
    }
    for (std::string &s : args_storage) argv_ptrs.push_back(s.data());
    argv_ptrs.push_back(nullptr);

    // For CLI queries (--help/--version/unknown option), attach to the parent terminal only if
    // stdout is not already redirected to a pipe/file (so both interactive shells and CI capture work).
    const DesktopCliOptions cli =
        parse_cli_args(static_cast<int>(args_storage.size()), argv_ptrs.data());
    if (cli.show_help || cli.show_version || !cli.error.empty()) {
        const HANDLE out_h = GetStdHandle(STD_OUTPUT_HANDLE);
        if ((out_h == nullptr || out_h == INVALID_HANDLE_VALUE) &&
            AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE *fp = nullptr;
            (void)freopen_s(&fp, "CONOUT$", "w", stdout);
            (void)freopen_s(&fp, "CONOUT$", "w", stderr);
        }
    }
    return openxcloud_desktop_main(static_cast<int>(args_storage.size()), argv_ptrs.data());
}
#else
int main(int argc, char *argv[]) { return openxcloud_desktop_main(argc, argv); }
#endif
