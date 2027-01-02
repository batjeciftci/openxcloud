#include "adapters/desktop_platform_info.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <fcntl.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <unistd.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#if !defined(_WIN32)
extern char **environ;
#endif

namespace xs::desktop {

namespace {

std::string trim_copy(std::string_view sv) {
    size_t start = 0;
    while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) ++start;
    size_t end = sv.size();
    while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) --end;
    return std::string(sv.substr(start, end - start));
}

std::string strip_trailing_slashes(std::string_view sv) {
    size_t end = sv.size();
    while (end > 1 && sv[end - 1] == '/') --end;
    return std::string(sv.substr(0, end));
}

std::string strip_trailing_win_seps(std::string_view sv) {
    size_t end = sv.size();
    while (end > 1 && (sv[end - 1] == '\\' || sv[end - 1] == '/')) {
        if (end == 3 && sv[1] == ':') break;
        --end;
    }
    return std::string(sv.substr(0, end));
}

bool is_generic_dmi_placeholder(std::string_view s) {
    if (s.empty()) return true;
    std::string lower;
    lower.reserve(s.size());
    for (unsigned char c : s) lower.push_back(static_cast<char>(std::tolower(c)));
    return lower == "to be filled by o.e.m." || lower == "system product name" ||
           lower == "system manufacturer" || lower == "default string" ||
           lower == "not specified" || lower == "none" || lower == "unknown";
}

}  // namespace

ports::PlatformCapabilities desktop_capabilities() {
    ports::PlatformCapabilities caps;
    caps.modern_decoder = true;
    caps.in_app_bluetooth_pairing = false;
    caps.list_paired_bluetooth = false;
    caps.exclusive_gamepad_hint = false;
    caps.supports_browser_open = true;
    caps.supports_store_update = false;
    caps.supports_full_screenshot = false;
    caps.supports_audio_buffer_query = false;
    caps.supports_remote_exit_menu = true;
    caps.supports_fluid_motion = true;
    caps.supports_rumble = true;
    caps.supports_companion_receiver = false;
    caps.supports_companion_sender = false;
    caps.supports_external_display_settings = false;
    caps.supports_google_cast = false;
    caps.supports_display_mode = true;
    caps.supports_video_upscaling = true;
    caps.stop_stream_on_background = false;
    caps.form_factor = ports::FormFactor::Desktop;
    caps.has_touchscreen = false;
    return caps;
}

std::string resolve_config_dir(std::string_view xdg_config_home, std::string_view home) {
    if (!xdg_config_home.empty()) {
        std::string base = strip_trailing_slashes(xdg_config_home);
        if (base == "/") return "/openxcloud";
        return base + "/openxcloud";
    }
    if (!home.empty()) {
        std::string base = strip_trailing_slashes(home);
        if (base == "/") return "/.config/openxcloud";
        return base + "/.config/openxcloud";
    }
    return "./.openxcloud";
}

std::string resolve_macos_config_dir(std::string_view home) {
    if (!home.empty()) {
        std::string base = strip_trailing_slashes(home);
        if (base == "/") return "/Library/Application Support/OpenXCloud";
        return base + "/Library/Application Support/OpenXCloud";
    }
    return "./.openxcloud";
}

std::string resolve_windows_config_dir(std::string_view appdata, std::string_view userprofile) {
    if (!appdata.empty()) {
        std::string base = strip_trailing_win_seps(appdata);
        if (!base.empty() && (base.back() == '\\' || base.back() == '/')) {
            return base + "OpenXCloud";
        }
        return base + "\\OpenXCloud";
    }
    if (!userprofile.empty()) {
        std::string base = strip_trailing_win_seps(userprofile);
        if (!base.empty() && (base.back() == '\\' || base.back() == '/')) {
            return base + "AppData\\Roaming\\OpenXCloud";
        }
        return base + "\\AppData\\Roaming\\OpenXCloud";
    }
    return ".\\.openxcloud";
}

std::string resolve_os_config_dir(DesktopOs os, std::string_view xdg_config_home,
                                  std::string_view home, std::string_view appdata,
                                  std::string_view userprofile) {
    switch (os) {
        case DesktopOs::MacOS: return resolve_macos_config_dir(home);
        case DesktopOs::Windows: return resolve_windows_config_dir(appdata, userprofile);
        case DesktopOs::Linux: return resolve_config_dir(xdg_config_home, home);
    }
    return resolve_config_dir(xdg_config_home, home);
}

bool is_steam_gaming_mode(std::string_view steam_deck, std::string_view steam_gamepad_ui,
                          std::string_view gamescope_wayland_display) {
    return steam_deck == "1" || steam_gamepad_ui == "1" || !gamescope_wayland_display.empty();
}

DesktopCliOptions parse_cli_args(int argc, const char *const *argv) {
    DesktopCliOptions opts;
    if (!argv || argc <= 1) return opts;
    for (int i = 1; i < argc; ++i) {
        if (!argv[i]) continue;
        const std::string_view arg(argv[i]);
        if (arg == "--fullscreen") {
            opts.fullscreen_override = FullscreenOverride::Fullscreen;
        } else if (arg == "--windowed") {
            opts.fullscreen_override = FullscreenOverride::Windowed;
        } else if (arg == "--help" || arg == "-h") {
            opts.show_help = true;
        } else if (arg == "--version" || arg == "-v") {
            opts.show_version = true;
        } else if (opts.error.empty()) {
            opts.error = "Unknown option: " + std::string(arg);
        }
    }
    return opts;
}

bool resolve_initial_fullscreen(const DesktopCliOptions &opts, bool steam_gaming_mode,
                                int persisted_display_mode) {
    switch (opts.fullscreen_override) {
        case FullscreenOverride::Fullscreen: return true;
        case FullscreenOverride::Windowed: return false;
        case FullscreenOverride::Auto: return steam_gaming_mode || (persisted_display_mode == 1);
    }
    return steam_gaming_mode || (persisted_display_mode == 1);
}

std::vector<std::string> desktop_system_font_dirs(DesktopOs os, std::string_view exe_dir,
                                                  std::string_view home, std::string_view windir) {
    const std::string exe(exe_dir.empty() ? "." : exe_dir);
    switch (os) {
        case DesktopOs::MacOS: {
            std::vector<std::string> dirs = {
                exe + "/../Resources/fonts",
                exe + "/../share/openxcloud/fonts",
                exe + "/fonts",
            };
            if (!home.empty()) {
                dirs.push_back(strip_trailing_slashes(home) + "/Library/Fonts");
            }
            dirs.push_back("/Library/Fonts");
            dirs.push_back("/System/Library/Fonts/Supplemental");
            dirs.push_back("/System/Library/Fonts");
            return dirs;
        }
        case DesktopOs::Windows: {
            const std::string win_root =
                windir.empty() ? std::string("C:\\Windows") : strip_trailing_win_seps(windir);
            return {
                exe + "\\fonts",
                exe + "\\..\\share\\openxcloud\\fonts",
                win_root + "\\Fonts",
            };
        }
        case DesktopOs::Linux:
        default:
            return {
                exe + "/../share/openxcloud/fonts",
                exe + "/fonts",
                "/usr/share/fonts/TTF",
                "/usr/share/fonts/truetype/dejavu",
                "/usr/share/fonts/truetype/liberation",
                "/usr/share/fonts/truetype/noto",
                "/usr/share/fonts/noto",
                "/usr/share/fonts/liberation",
                "/usr/share/fonts/Adwaita",
                "/usr/share/fonts",
            };
    }
}

std::vector<std::string> desktop_ca_bundle_candidates(DesktopOs os, std::string_view exe_dir) {
    const std::string exe(exe_dir.empty() ? "." : exe_dir);
    switch (os) {
        case DesktopOs::MacOS:
            return {
                exe + "/../Resources/ca-certificates.crt",
                exe + "/../share/openxcloud/ca-certificates.crt",
                exe + "/ca-certificates.crt",
                "/etc/ssl/cert.pem",
            };
        case DesktopOs::Windows:
            return {
                exe + "\\ca-certificates.crt",
                exe + "\\..\\share\\openxcloud\\ca-certificates.crt",
            };
        case DesktopOs::Linux:
        default:
            return {
                exe + "/../share/openxcloud/ca-certificates.crt",
                exe + "/ca-certificates.crt",
                "/etc/ssl/certs/ca-certificates.crt",
                "/etc/pki/tls/certs/ca-bundle.crt",
                "/etc/ssl/cert.pem",
            };
    }
}

std::vector<std::string> desktop_icon_candidates(DesktopOs os, std::string_view exe_dir) {
    const std::string exe(exe_dir.empty() ? "." : exe_dir);
    switch (os) {
        case DesktopOs::MacOS:
            return {
                exe + "/../Resources/icon.png",
                exe + "/../share/openxcloud/icon.png",
                exe + "/icon.png",
                "brand/openxcloud-app-icon-512.png",
            };
        case DesktopOs::Windows:
            return {
                exe + "\\icon.png",
                exe + "\\..\\share\\openxcloud\\icon.png",
                "brand\\openxcloud-app-icon-512.png",
            };
        case DesktopOs::Linux:
        default:
            return {
                exe + "/../share/openxcloud/icon.png",
                exe + "/../share/icons/hicolor/512x512/apps/io.github.batjeciftci.openxcloud.png",
                exe + "/icon.png",
                "brand/openxcloud-app-icon-512.png",
            };
    }
}

std::vector<std::string> desktop_logo_candidates(DesktopOs os, std::string_view exe_dir) {
    const std::string exe(exe_dir.empty() ? "." : exe_dir);
    switch (os) {
        case DesktopOs::MacOS:
            return {
                exe + "/../Resources/logo.png",
                exe + "/../share/openxcloud/logo.png",
                exe + "/logo.png",
                "brand/openxcloud-logo.png",
            };
        case DesktopOs::Windows:
            return {
                exe + "\\logo.png",
                exe + "\\..\\share\\openxcloud\\logo.png",
                "brand\\openxcloud-logo.png",
            };
        case DesktopOs::Linux:
        default:
            return {
                exe + "/../share/openxcloud/logo.png",
                exe + "/logo.png",
                "brand/openxcloud-logo.png",
            };
    }
}

bool is_valid_https_url(std::string_view url) {
    constexpr std::string_view kPrefix = "https://";
    constexpr size_t kMaxUrlLen = 2048;
    if (url.size() <= kPrefix.size() || url.size() > kMaxUrlLen) return false;
    if (url.substr(0, kPrefix.size()) != kPrefix) return false;
    for (unsigned char c : url) {
        if (c <= 0x20 || c >= 0x7f) return false;
    }
    const std::string_view rest = url.substr(kPrefix.size());
    const size_t delim = rest.find_first_of("/?#");
    const std::string_view authority = delim == std::string_view::npos ? rest : rest.substr(0, delim);
    if (authority.empty()) return false;
    if (authority.front() == '.' || authority.front() == ':') return false;
    return true;
}

std::vector<std::string> build_sanitized_child_env(const std::vector<std::string> &parent_env) {
    constexpr std::string_view kLdKey = "LD_LIBRARY_PATH=";
    constexpr std::string_view kOrigSetKey = "XC_ORIG_LD_LIBRARY_PATH_SET=";
    constexpr std::string_view kOrigValKey = "XC_ORIG_LD_LIBRARY_PATH=";

    bool has_orig_marker = false;
    bool orig_was_set = false;
    std::string orig_ld_value;
    for (const std::string &entry : parent_env) {
        if (entry.rfind(kOrigSetKey, 0) == 0) {
            has_orig_marker = true;
            orig_was_set = entry.size() > kOrigSetKey.size();
        } else if (entry.rfind(kOrigValKey, 0) == 0) {
            orig_ld_value = entry.substr(kOrigValKey.size());
        }
    }

    std::vector<std::string> out;
    out.reserve(parent_env.size() + 1u);
    for (const std::string &entry : parent_env) {
        if (entry.rfind(kOrigSetKey, 0) == 0 || entry.rfind(kOrigValKey, 0) == 0) {
            continue;
        }
        if (has_orig_marker && entry.rfind(kLdKey, 0) == 0) {
            continue;
        }
        out.push_back(entry);
    }
    if (has_orig_marker && orig_was_set) {
        out.push_back(std::string(kLdKey) + orig_ld_value);
    }
    return out;
}

std::vector<std::string> path_search_candidates(std::string_view exe_name, std::string_view path_env) {
    std::vector<std::string> candidates;
    if (exe_name.empty()) return candidates;
    if (exe_name.find('/') != std::string_view::npos) {
        candidates.emplace_back(exe_name);
        return candidates;
    }
    const std::string_view effective_path =
        path_env.empty() ? std::string_view("/usr/local/bin:/usr/bin:/bin") : path_env;
    size_t pos = 0;
    while (pos <= effective_path.size()) {
        const size_t colon = effective_path.find(':', pos);
        const std::string_view dir = (colon == std::string_view::npos)
                                         ? effective_path.substr(pos)
                                         : effective_path.substr(pos, colon - pos);
        if (!dir.empty()) {
            std::string full(dir);
            if (full.back() != '/') full.push_back('/');
            full.append(exe_name);
            candidates.push_back(std::move(full));
        }
        if (colon == std::string_view::npos) break;
        pos = colon + 1;
    }
    return candidates;
}

LinuxSdlVideoHints choose_linux_sdl_video_hints(std::string_view env_video_driver,
                                                std::string_view env_x11_force_egl,
                                                std::string_view wayland_display) {
    LinuxSdlVideoHints hints;
    if (env_x11_force_egl.empty()) {
        hints.set_x11_force_egl = true;
    }
    if (env_video_driver.empty() && !wayland_display.empty()) {
        hints.set_wayland_driver = true;
    }
    return hints;
}

LinuxRestartTarget resolve_linux_restart_target(
    std::string_view appimage_env, std::string_view proc_self_exe,
    const std::function<bool(std::string_view)> &is_executable_regular_file_fn) {
    if (!appimage_env.empty() && appimage_env.front() == '/' &&
        appimage_env.find('\0') == std::string_view::npos &&
        is_executable_regular_file_fn && is_executable_regular_file_fn(appimage_env)) {
        return LinuxRestartTarget{std::string(appimage_env), true};
    }
    if (!proc_self_exe.empty() && proc_self_exe.front() == '/' &&
        proc_self_exe.find('\0') == std::string_view::npos) {
        return LinuxRestartTarget{std::string(proc_self_exe), false};
    }
    return LinuxRestartTarget{};
}

std::string format_win32_command_line(const std::vector<std::string> &argv) {
    std::string out;
    for (size_t idx = 0; idx < argv.size(); ++idx) {
        if (idx > 0) out.push_back(' ');
        const std::string &arg = argv[idx];
        const bool needs_quotes =
            arg.empty() || arg.find_first_of(" \t\n\v\"") != std::string::npos;
        if (!needs_quotes) {
            out.append(arg);
            continue;
        }
        out.push_back('"');
        size_t backslashes = 0;
        for (char c : arg) {
            if (c == '\\') {
                ++backslashes;
            } else if (c == '"') {
                out.append(backslashes * 2u + 1u, '\\');
                out.push_back('"');
                backslashes = 0;
            } else {
                if (backslashes > 0) {
                    out.append(backslashes, '\\');
                    backslashes = 0;
                }
                out.push_back(c);
            }
        }
        if (backslashes > 0) {
            out.append(backslashes * 2u, '\\');
        }
        out.push_back('"');
    }
    return out;
}

bool execute_desktop_self_restart(const std::vector<std::string> &orig_argv) {
#if defined(_WIN32)
    auto utf8_to_wide = [](std::string_view utf8) -> std::wstring {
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
    };
    auto wide_to_utf8 = [](const wchar_t *wide) -> std::string {
        if (!wide || wide[0] == L'\0') return {};
        const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
        if (needed <= 1) return {};
        std::string out(static_cast<size_t>(needed - 1), '\0');
        if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr) <= 0) {
            return {};
        }
        return out;
    };

    std::wstring exe_w(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, exe_w.data(), static_cast<DWORD>(exe_w.size()));
        if (len == 0) return false;
        if (len < exe_w.size() - 1) {
            exe_w.resize(len);
            break;
        }
        if (exe_w.size() >= 32768) return false;
        exe_w.resize(exe_w.size() * 2);
    }
    const std::string exe_utf8 = wide_to_utf8(exe_w.c_str());
    if (exe_utf8.empty()) return false;

    std::vector<std::string> restart_argv;
    restart_argv.reserve(orig_argv.empty() ? 1u : orig_argv.size());
    restart_argv.push_back(exe_utf8);
    for (size_t i = 1; i < orig_argv.size(); ++i) {
        restart_argv.push_back(orig_argv[i]);
    }
    std::wstring cmdline_w = utf8_to_wide(format_win32_command_line(restart_argv));
    if (cmdline_w.empty()) return false;
    cmdline_w.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe_w.c_str(), cmdline_w.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        nullptr, &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#elif defined(__APPLE__)
    uint32_t size = 0;
    (void)_NSGetExecutablePath(nullptr, &size);
    if (size == 0 || size > 16384) return false;
    std::string raw(size, '\0');
    if (_NSGetExecutablePath(raw.data(), &size) != 0) return false;
    char resolved[PATH_MAX];
    std::string exe_path = ::realpath(raw.c_str(), resolved) ? std::string(resolved)
                                                             : std::string(raw.c_str());
    if (exe_path.empty()) return false;

    std::vector<std::string> argv_storage;
    argv_storage.reserve(orig_argv.empty() ? 1u : orig_argv.size());
    argv_storage.push_back(exe_path);
    for (size_t i = 1; i < orig_argv.size(); ++i) {
        argv_storage.push_back(orig_argv[i]);
    }
    std::vector<char *> argv_ptrs;
    argv_ptrs.reserve(argv_storage.size() + 1u);
    for (std::string &arg : argv_storage) argv_ptrs.push_back(arg.data());
    argv_ptrs.push_back(nullptr);

    ::execv(exe_path.c_str(), argv_ptrs.data());

    // Fallback when direct execv fails: launch a fresh instance via /usr/bin/open -n.
    std::string open_target = exe_path;
    const std::string_view bundle_marker = ".app/Contents/MacOS/";
    const size_t marker_pos = exe_path.find(bundle_marker);
    if (marker_pos != std::string::npos) {
        open_target = exe_path.substr(0, marker_pos + 4u);
    }

    std::vector<std::string> open_storage;
    open_storage.push_back("/usr/bin/open");
    open_storage.push_back("-n");
    open_storage.push_back(open_target);
    if (orig_argv.size() > 1) {
        open_storage.push_back("--args");
        for (size_t i = 1; i < orig_argv.size(); ++i) {
            open_storage.push_back(orig_argv[i]);
        }
    }
    std::vector<char *> open_argv;
    open_argv.reserve(open_storage.size() + 1u);
    for (std::string &arg : open_storage) open_argv.push_back(arg.data());
    open_argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    if (::posix_spawn_file_actions_init(&actions) != 0) return false;
    ::posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDWR, 0);
    ::posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_RDWR, 0);
    ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_RDWR, 0);

    posix_spawnattr_t attr;
    if (::posix_spawnattr_init(&attr) != 0) {
        ::posix_spawn_file_actions_destroy(&actions);
        return false;
    }
    ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);

    pid_t pid = -1;
    const int spawn_rc = ::posix_spawn(&pid, "/usr/bin/open", &actions, &attr, open_argv.data(),
                                       environ);
    ::posix_spawnattr_destroy(&attr);
    ::posix_spawn_file_actions_destroy(&actions);
    return spawn_rc == 0 && pid > 0;
#else
    const char *appimage_raw = std::getenv("APPIMAGE");
    const std::string_view appimage_sv =
        appimage_raw ? std::string_view(appimage_raw) : std::string_view{};

    std::string proc_self_exe;
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0 && n < static_cast<ssize_t>(sizeof(buf) - 1)) {
        buf[n] = '\0';
        proc_self_exe.assign(buf, static_cast<size_t>(n));
    }

    auto is_exec_regular = [](std::string_view p) -> bool {
        const std::string path(p);
        struct stat st {};
        return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
               ::access(path.c_str(), X_OK) == 0;
    };
    const LinuxRestartTarget target =
        resolve_linux_restart_target(appimage_sv, proc_self_exe, is_exec_regular);
    if (target.executable_path.empty()) return false;

    std::vector<std::string> argv_storage;
    argv_storage.reserve(orig_argv.empty() ? 1u : orig_argv.size());
    argv_storage.push_back(target.executable_path);
    for (size_t i = 1; i < orig_argv.size(); ++i) {
        argv_storage.push_back(orig_argv[i]);
    }
    std::vector<char *> argv_ptrs;
    argv_ptrs.reserve(argv_storage.size() + 1u);
    for (std::string &arg : argv_storage) argv_ptrs.push_back(arg.data());
    argv_ptrs.push_back(nullptr);

    if (target.use_sanitized_env) {
        std::vector<std::string> parent_env;
        if (environ) {
            for (char **ep = environ; *ep != nullptr; ++ep) {
                parent_env.emplace_back(*ep);
            }
        }
        std::vector<std::string> child_env = build_sanitized_child_env(parent_env);
        std::vector<char *> child_envp;
        child_envp.reserve(child_env.size() + 1u);
        for (std::string &entry : child_env) child_envp.push_back(entry.data());
        child_envp.push_back(nullptr);
        ::execve(target.executable_path.c_str(), argv_ptrs.data(), child_envp.data());
        return false;
    }

    ::execv(target.executable_path.c_str(), argv_ptrs.data());
    return false;
#endif
}

UiAction map_desktop_key(int scancode, int keycode) {
    switch (scancode) {
        case kSdlScancodeUp: return UiAction::Up;
        case kSdlScancodeDown: return UiAction::Down;
        case kSdlScancodeLeft: return UiAction::Left;
        case kSdlScancodeRight: return UiAction::Right;
        case kSdlScancodeReturn:
        case kSdlScancodeKpEnter:
        case kSdlScancodeSelect:
            return UiAction::Confirm;
        case kSdlScancodeEscape:
        case kSdlScancodeBackspace:
        case kSdlScancodeAcBack:
            return UiAction::Back;
        case kSdlScancodeF1:
        case kSdlScancodeTab:
        case kSdlScancodeMenu:
        case kSdlScancodeApplication:
            return UiAction::Menu;
        case kSdlScancodePageUp: return UiAction::PageUp;
        case kSdlScancodePageDown: return UiAction::PageDown;
        default: break;
    }
    switch (keycode) {
        case kSdlKeyReturn:
        case kSdlKeyKpEnter:
        case kSdlKeySelect:
            return UiAction::Confirm;
        case kSdlKeyEscape:
        case kSdlKeyBackspace:
        case kSdlKeyAcBack:
            return UiAction::Back;
        case kSdlKeyF1:
        case kSdlKeyTab:
        case kSdlKeyMenu:
            return UiAction::Menu;
        default: return UiAction::None;
    }
}

uint16_t map_desktop_stream_pad_key(int scancode, int keycode) {
    switch (scancode) {
        case kSdlScancodeUp: return GamepadButton::kUp;
        case kSdlScancodeDown: return GamepadButton::kDown;
        case kSdlScancodeLeft: return GamepadButton::kLeft;
        case kSdlScancodeRight: return GamepadButton::kRight;
        case kSdlScancodeReturn:
        case kSdlScancodeKpEnter:
        case kSdlScancodeSelect:
            return GamepadButton::kA;
        case kSdlScancodeEscape:
        case kSdlScancodeBackspace:
        case kSdlScancodeAcBack:
            return GamepadButton::kB;
        case kSdlScancodePageUp: return GamepadButton::kLB;
        case kSdlScancodePageDown: return GamepadButton::kRB;
        default: break;
    }
    switch (keycode) {
        case kSdlKeyReturn:
        case kSdlKeyKpEnter:
        case kSdlKeySelect:
            return GamepadButton::kA;
        case kSdlKeyEscape:
        case kSdlKeyBackspace:
        case kSdlKeyAcBack:
            return GamepadButton::kB;
        default: return 0;
    }
}

bool is_desktop_stream_menu_key(int scancode, int keycode) {
    if (scancode == kSdlScancodeF1 || scancode == kSdlScancodeTab ||
        scancode == kSdlScancodeMenu || scancode == kSdlScancodeApplication) {
        return true;
    }
    return keycode == kSdlKeyF1 || keycode == kSdlKeyTab || keycode == kSdlKeyMenu;
}

bool is_fullscreen_toggle_key(int scancode, int keycode, uint16_t keymod) {
    if (scancode == kSdlScancodeF11 || keycode == kSdlKeyF11) return true;
    const bool alt = (keymod & kSdlKmodAlt) != 0;
    if (!alt) return false;
    return scancode == kSdlScancodeReturn || scancode == kSdlScancodeKpEnter ||
           keycode == kSdlKeyReturn || keycode == kSdlKeyKpEnter;
}

bool is_keyboard_pad_toggle_key(int scancode, int keycode, uint16_t keymod) {
    if ((keymod & (kSdlKmodAlt | kSdlKmodCtrl | kSdlKmodGui)) != 0) return false;
    return scancode == kSdlScancodeF8 || keycode == kSdlKeyF8;
}

bool looks_playstation_desktop(std::string_view name) {
    std::string lower;
    lower.reserve(name.size());
    for (unsigned char c : name) lower.push_back(static_cast<char>(std::tolower(c)));
    static const char *const kNonPs[] = {"xbox", "x360", "steam", "8bitdo", "nintendo", "switch"};
    for (const char *hint : kNonPs) {
        if (lower.find(hint) != std::string::npos) return false;
    }
    static const char *const kPsHints[] = {"dualshock", "dualsense", "playstation", "sony",
                                           "054c", "ps4", "ps5", "wireless controller"};
    for (const char *hint : kPsHints) {
        if (lower.find(hint) != std::string::npos) return true;
    }
    return false;
}

std::string parse_locale_env(std::string_view raw) {
    std::string s = trim_copy(raw);
    const size_t dot = s.find('.');
    if (dot != std::string::npos) s.resize(dot);
    const size_t at = s.find('@');
    if (at != std::string::npos) s.resize(at);
    std::replace(s.begin(), s.end(), '_', '-');
    if (s.size() < 2 || s == "C" || s == "POSIX") return "en-US";
    return s;
}

std::string parse_os_release_pretty_name(std::string_view content) {
    size_t pos = 0;
    while (pos < content.size()) {
        const size_t nl = content.find('\n', pos);
        const std::string_view line =
            nl == std::string_view::npos ? content.substr(pos) : content.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? content.size() : nl + 1;
        constexpr std::string_view kKey = "PRETTY_NAME=";
        if (line.size() > kKey.size() && line.substr(0, kKey.size()) == kKey) {
            std::string val = trim_copy(line.substr(kKey.size()));
            if (val.size() >= 2 &&
                ((val.front() == '"' && val.back() == '"') ||
                 (val.front() == '\'' && val.back() == '\''))) {
                val = val.substr(1, val.size() - 2);
            }
            if (!val.empty()) return val;
        }
    }
    return {};
}

std::string format_desktop_device_model(std::string_view dmi_vendor, std::string_view dmi_product,
                                        std::string_view os_pretty, std::string_view fallback) {
    const std::string vendor = trim_copy(dmi_vendor);
    const std::string product = trim_copy(dmi_product);
    const std::string os = trim_copy(os_pretty);

    const bool valid_vendor = !is_generic_dmi_placeholder(vendor);
    const bool valid_product = !is_generic_dmi_placeholder(product);
    if (valid_product) {
        if (valid_vendor && product.find(vendor) == std::string::npos) {
            return vendor + " " + product;
        }
        return product;
    }
    if (!os.empty()) return os;
    return fallback.empty() ? std::string("Linux Desktop") : std::string(fallback);
}

LinkHint classify_desktop_link_hint(bool has_wired_up, bool has_wireless_up) {
    if (has_wired_up) return LinkHint::Ethernet;
    if (has_wireless_up) return LinkHint::Wifi;
    return LinkHint::Unknown;
}

LinkHint classify_linux_link_hint(bool has_wired_up, bool has_wireless_up) {
    return classify_desktop_link_hint(has_wired_up, has_wireless_up);
}

bool is_virtual_net_interface(std::string_view iface) {
    if (iface.empty() || iface == "lo" || iface == "lo0") return true;
    static const char *const kPrefixes[] = {
        "docker", "veth", "virbr", "br-", "cni", "flannel", "tun", "tap", "wg", "tailscale",
        "podman", "utun", "awdl", "llw", "anpi", "bridge", "ap",
    };
    for (const char *p : kPrefixes) {
        const std::string_view pv(p);
        if (iface.size() >= pv.size() && iface.substr(0, pv.size()) == pv) return true;
    }
    return false;
}

}  // namespace xs::desktop
