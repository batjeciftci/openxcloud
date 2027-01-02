// Pure Cross-OS Desktop platform policy (Linux, macOS, Windows): OS config path resolution,
// Steam Gaming Mode detection, CLI flag parsing, persisted display mode, HTTPS URL validation,
// keyboard mapping, cursor auto-hide, locale/device-model/link classification, asset paths.
// Pure C++17: zero SDL2 or OS headers; host-testable.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "domain/input.hpp"
#include "domain/stats.hpp"
#include "ports/platform_port.hpp"

namespace xs::desktop {

enum class DesktopOs : uint8_t {
    Linux = 0,
    MacOS = 1,
    Windows = 2,
};

inline constexpr DesktopOs current_desktop_os() {
#if defined(_WIN32)
    return DesktopOs::Windows;
#elif defined(__APPLE__)
    return DesktopOs::MacOS;
#else
    return DesktopOs::Linux;
#endif
}

// SDL2 scancode / keycode constants used in pure host-testable key mapping.
inline constexpr int kSdlScancodeReturn = 40;
inline constexpr int kSdlScancodeEscape = 41;
inline constexpr int kSdlScancodeBackspace = 42;
inline constexpr int kSdlScancodeTab = 43;
inline constexpr int kSdlScancodeF1 = 58;
inline constexpr int kSdlScancodeF8 = 65;
inline constexpr int kSdlScancodeF11 = 68;
inline constexpr int kSdlScancodePageUp = 75;
inline constexpr int kSdlScancodePageDown = 78;
inline constexpr int kSdlScancodeRight = 79;
inline constexpr int kSdlScancodeLeft = 80;
inline constexpr int kSdlScancodeDown = 81;
inline constexpr int kSdlScancodeUp = 82;
inline constexpr int kSdlScancodeKpEnter = 88;
inline constexpr int kSdlScancodeApplication = 101;
inline constexpr int kSdlScancodeMenu = 118;
inline constexpr int kSdlScancodeSelect = 119;
inline constexpr int kSdlScancodeAcBack = 270;

inline constexpr int kSdlKeyBackspace = 8;
inline constexpr int kSdlKeyTab = 9;
inline constexpr int kSdlKeyReturn = 13;
inline constexpr int kSdlKeyEscape = 27;
inline constexpr int kSdlKeyF1 = 0x4000003a;
inline constexpr int kSdlKeyF8 = 0x40000041;
inline constexpr int kSdlKeyF11 = 0x40000044;
inline constexpr int kSdlKeyKpEnter = 0x40000058;
inline constexpr int kSdlKeyMenu = 0x40000076;
inline constexpr int kSdlKeySelect = 0x40000077;
inline constexpr int kSdlKeyAcBack = 0x4000010e;

inline constexpr uint16_t kSdlKmodLAlt = 0x0100;
inline constexpr uint16_t kSdlKmodRAlt = 0x0200;
inline constexpr uint16_t kSdlKmodAlt = kSdlKmodLAlt | kSdlKmodRAlt;
inline constexpr uint16_t kSdlKmodLCtrl = 0x0040;
inline constexpr uint16_t kSdlKmodRCtrl = 0x0080;
inline constexpr uint16_t kSdlKmodCtrl = kSdlKmodLCtrl | kSdlKmodRCtrl;
inline constexpr uint16_t kSdlKmodLGui = 0x0400;
inline constexpr uint16_t kSdlKmodRGui = 0x0800;
inline constexpr uint16_t kSdlKmodGui = kSdlKmodLGui | kSdlKmodRGui;

inline constexpr int kDefaultWindowWidth = 1280;
inline constexpr int kDefaultWindowHeight = 720;

enum class FullscreenOverride : uint8_t {
    Auto = 0,
    Fullscreen,
    Windowed,
};

struct DesktopCliOptions {
    FullscreenOverride fullscreen_override = FullscreenOverride::Auto;
    bool show_help = false;
    bool show_version = false;
    std::string error;
};

ports::PlatformCapabilities desktop_capabilities();

std::string resolve_config_dir(std::string_view xdg_config_home, std::string_view home);
std::string resolve_macos_config_dir(std::string_view home);
std::string resolve_windows_config_dir(std::string_view appdata, std::string_view userprofile);
std::string resolve_os_config_dir(DesktopOs os, std::string_view xdg_config_home,
                                  std::string_view home, std::string_view appdata,
                                  std::string_view userprofile);

bool is_steam_gaming_mode(std::string_view steam_deck, std::string_view steam_gamepad_ui,
                          std::string_view gamescope_wayland_display);

DesktopCliOptions parse_cli_args(int argc, const char *const *argv);

bool resolve_initial_fullscreen(const DesktopCliOptions &opts, bool steam_gaming_mode,
                                int persisted_display_mode = 0);

std::vector<std::string> desktop_system_font_dirs(DesktopOs os, std::string_view exe_dir,
                                                  std::string_view home, std::string_view windir);
std::vector<std::string> desktop_ca_bundle_candidates(DesktopOs os, std::string_view exe_dir);
std::vector<std::string> desktop_icon_candidates(DesktopOs os, std::string_view exe_dir);
std::vector<std::string> desktop_logo_candidates(DesktopOs os, std::string_view exe_dir);

bool is_valid_https_url(std::string_view url);

// Builds a sanitized child environment for launching host desktop utilities (e.g. xdg-open)
// from an AppImage/portable bundle: restores the pre-AppRun LD_LIBRARY_PATH (or removes it
// if unset originally) and strips XC_ORIG_LD_LIBRARY_PATH* bookkeeping variables.
std::vector<std::string> build_sanitized_child_env(const std::vector<std::string> &parent_env);

// Expands executable search candidates across a colon-separated PATH string (falling back
// to POSIX default /usr/local/bin:/usr/bin:/bin when path_env is empty).
std::vector<std::string> path_search_candidates(std::string_view exe_name, std::string_view path_env);

// Linux SDL2 video backend hints for automatic VA-API -> OpenGL DMABUF/EGL zero-copy.
// Respects explicit user SDL_VIDEODRIVER / SDL_VIDEO_X11_FORCE_EGL overrides.
struct LinuxSdlVideoHints {
    bool set_wayland_driver = false;
    bool set_x11_force_egl = false;
};

LinuxSdlVideoHints choose_linux_sdl_video_hints(std::string_view env_video_driver,
                                                std::string_view env_x11_force_egl,
                                                std::string_view wayland_display);

// Target resolution for post-teardown Linux self-restart.
// Prefers $APPIMAGE (with sanitized env to strip stale mount LD_LIBRARY_PATH) when valid,
// otherwise falls back to /proc/self/exe preserving tarball AppRun LD_LIBRARY_PATH.
struct LinuxRestartTarget {
    std::string executable_path;
    bool use_sanitized_env = false;
};

LinuxRestartTarget resolve_linux_restart_target(
    std::string_view appimage_env, std::string_view proc_self_exe,
    const std::function<bool(std::string_view)> &is_executable_regular_file_fn);

// Formats argv into a Windows CreateProcessW lpCommandLine string matching Microsoft
// CommandLineToArgvW quoting and backslash escaping rules.
std::string format_win32_command_line(const std::vector<std::string> &argv);

// Post-teardown Desktop self-restart (call strictly after App/window/SDL/log teardown).
// Returns false on failure; does not return on successful POSIX exec.
bool execute_desktop_self_restart(const std::vector<std::string> &orig_argv);

UiAction map_desktop_key(int scancode, int keycode);
uint16_t map_desktop_stream_pad_key(int scancode, int keycode);
bool is_desktop_stream_menu_key(int scancode, int keycode);
bool is_fullscreen_toggle_key(int scancode, int keycode, uint16_t keymod);
bool is_keyboard_pad_toggle_key(int scancode, int keycode, uint16_t keymod);

bool looks_playstation_desktop(std::string_view name);

std::string parse_locale_env(std::string_view raw);
std::string parse_os_release_pretty_name(std::string_view content);
std::string format_desktop_device_model(std::string_view dmi_vendor, std::string_view dmi_product,
                                        std::string_view os_pretty,
                                        std::string_view fallback = "Linux Desktop");
LinkHint classify_desktop_link_hint(bool has_wired_up, bool has_wireless_up);
LinkHint classify_linux_link_hint(bool has_wired_up, bool has_wireless_up);
bool is_virtual_net_interface(std::string_view iface);

// Pure time-driven cursor auto-hide state machine for active streaming gameplay.
// Hides cursor after kHideDelayMs of no mouse motion during pure gameplay; shows immediately
// on mouse motion or when leaving pure gameplay (menus, overlays, shell screens).
class DesktopCursorAutoHide {
public:
    static constexpr int64_t kHideDelayMs = 2000;

    enum class Action : uint8_t {
        None = 0,
        Show,
        Hide,
    };

    void reset() {
        gameplay_active_ = false;
        hidden_by_stream_ = false;
        last_motion_ms_ = 0;
    }

    Action on_gameplay_state(bool active, int64_t now_ms) {
        if (active == gameplay_active_) return Action::None;
        gameplay_active_ = active;
        if (active) {
            last_motion_ms_ = now_ms;
            return Action::None;
        }
        if (hidden_by_stream_) {
            hidden_by_stream_ = false;
            return Action::Show;
        }
        return Action::None;
    }

    Action on_mouse_motion(int64_t now_ms) {
        last_motion_ms_ = now_ms;
        if (hidden_by_stream_) {
            hidden_by_stream_ = false;
            return Action::Show;
        }
        return Action::None;
    }

    Action tick(int64_t now_ms) {
        if (!gameplay_active_ || hidden_by_stream_) return Action::None;
        if (now_ms >= last_motion_ms_ && (now_ms - last_motion_ms_) >= kHideDelayMs) {
            hidden_by_stream_ = true;
            return Action::Hide;
        }
        return Action::None;
    }

    bool hidden() const { return hidden_by_stream_; }

private:
    bool gameplay_active_ = false;
    bool hidden_by_stream_ = false;
    int64_t last_motion_ms_ = 0;
};

}  // namespace xs::desktop
