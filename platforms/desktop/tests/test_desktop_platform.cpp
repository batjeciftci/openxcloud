// Deterministic host tests for Linux Desktop & Steam Deck platform policy:
// XDG config path, Steam Gaming Mode detection, CLI flags, HTTPS URL guard,
// key mapping, fullscreen shortcuts, cursor auto-hide, locale & device model.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "adapters/desktop_platform_info.hpp"

using namespace xs;
using namespace xs::desktop;

namespace {

int g_checks = 0;
int g_fail = 0;

#define CHECK(cond)                                                                     \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(cond)) {                                                                  \
            ++g_fail;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                               \
    } while (0)

#define CHECK_EQ(a, b)                                                                  \
    do {                                                                                \
        ++g_checks;                                                                     \
        auto _a = (a);                                                                  \
        auto _b = (b);                                                                  \
        if (!(_a == _b)) {                                                              \
            ++g_fail;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                               \
    } while (0)

void test_config_dir_resolution() {
    CHECK_EQ(resolve_config_dir("/tmp/xdg", "/home/user"), std::string("/tmp/xdg/openxcloud"));
    CHECK_EQ(resolve_config_dir("/tmp/xdg///", "/home/user"), std::string("/tmp/xdg/openxcloud"));
    CHECK_EQ(resolve_config_dir("", "/home/user"), std::string("/home/user/.config/openxcloud"));
    CHECK_EQ(resolve_config_dir("", "/home/user/"), std::string("/home/user/.config/openxcloud"));
    CHECK_EQ(resolve_config_dir("", ""), std::string("./.openxcloud"));

    // macOS config directory resolution.
    CHECK_EQ(resolve_macos_config_dir("/Users/alice"),
             std::string("/Users/alice/Library/Application Support/OpenXCloud"));
    CHECK_EQ(resolve_macos_config_dir("/Users/alice/"),
             std::string("/Users/alice/Library/Application Support/OpenXCloud"));
    CHECK_EQ(resolve_macos_config_dir(""), std::string("./.openxcloud"));

    // Windows config directory resolution (%APPDATA% -> %USERPROFILE% fallback).
    CHECK_EQ(resolve_windows_config_dir("C:\\Users\\Alice\\AppData\\Roaming", "C:\\Users\\Alice"),
             std::string("C:\\Users\\Alice\\AppData\\Roaming\\OpenXCloud"));
    CHECK_EQ(resolve_windows_config_dir("C:\\Users\\Alice\\AppData\\Roaming\\", "C:\\Users\\Alice"),
             std::string("C:\\Users\\Alice\\AppData\\Roaming\\OpenXCloud"));
    CHECK_EQ(resolve_windows_config_dir("", "C:\\Users\\Alice"),
             std::string("C:\\Users\\Alice\\AppData\\Roaming\\OpenXCloud"));
    CHECK_EQ(resolve_windows_config_dir("", ""), std::string(".\\.openxcloud"));

    // Cross-OS dispatch helper.
    CHECK_EQ(resolve_os_config_dir(DesktopOs::Linux, "/xdg", "/home/u", "C:\\AppData", "C:\\U"),
             std::string("/xdg/openxcloud"));
    CHECK_EQ(resolve_os_config_dir(DesktopOs::MacOS, "/xdg", "/Users/u", "C:\\AppData", "C:\\U"),
             std::string("/Users/u/Library/Application Support/OpenXCloud"));
    CHECK_EQ(resolve_os_config_dir(DesktopOs::Windows, "/xdg", "/home/u", "C:\\AppData", "C:\\U"),
             std::string("C:\\AppData\\OpenXCloud"));
}

void test_steam_gaming_mode_and_cli() {
    CHECK(!is_steam_gaming_mode("", "", ""));
    CHECK(!is_steam_gaming_mode("0", "0", ""));
    CHECK(is_steam_gaming_mode("1", "", ""));
    CHECK(is_steam_gaming_mode("", "1", ""));
    CHECK(is_steam_gaming_mode("", "", "gamescope-0"));

    {
        const char *argv[] = {"openxcloud-desktop"};
        const auto opts = parse_cli_args(1, argv);
        CHECK(opts.error.empty() && !opts.show_help && !opts.show_version);
        CHECK(!resolve_initial_fullscreen(opts, false));
        CHECK(resolve_initial_fullscreen(opts, true));
        // Persisted display_mode=1 (Fullscreen) is honored when CLI override is Auto.
        CHECK(resolve_initial_fullscreen(opts, false, 1));
        CHECK(resolve_initial_fullscreen(opts, true, 0));
        CHECK(!resolve_initial_fullscreen(opts, false, 0));
    }
    {
        const char *argv[] = {"openxcloud-desktop", "--fullscreen"};
        const auto opts = parse_cli_args(2, argv);
        CHECK(opts.error.empty());
        CHECK(resolve_initial_fullscreen(opts, false));
        CHECK(resolve_initial_fullscreen(opts, true));
        CHECK(resolve_initial_fullscreen(opts, false, 0));
    }
    {
        const char *argv[] = {"openxcloud-desktop", "--windowed"};
        const auto opts = parse_cli_args(2, argv);
        CHECK(opts.error.empty());
        CHECK(!resolve_initial_fullscreen(opts, false));
        CHECK(!resolve_initial_fullscreen(opts, true));
        // Explicit --windowed overrides persisted Fullscreen as well as Steam Gaming Mode.
        CHECK(!resolve_initial_fullscreen(opts, false, 1));
        CHECK(!resolve_initial_fullscreen(opts, true, 1));
    }
    {
        const char *argv[] = {"openxcloud-desktop", "--help"};
        CHECK(parse_cli_args(2, argv).show_help);
    }
    {
        const char *argv[] = {"openxcloud-desktop", "--version"};
        CHECK(parse_cli_args(2, argv).show_version);
    }
    {
        const char *argv[] = {"openxcloud-desktop", "--bogus"};
        CHECK(!parse_cli_args(2, argv).error.empty());
    }
}

void test_os_asset_and_font_paths() {
    const auto linux_fonts = desktop_system_font_dirs(DesktopOs::Linux, "/app/bin", "/home/u", "");
    CHECK(!linux_fonts.empty());
    CHECK_EQ(linux_fonts[0], std::string("/app/bin/../share/openxcloud/fonts"));

    const auto mac_fonts = desktop_system_font_dirs(DesktopOs::MacOS, "/App.app/Contents/MacOS", "/Users/u", "");
    CHECK(!mac_fonts.empty());
    CHECK_EQ(mac_fonts[0], std::string("/App.app/Contents/MacOS/../Resources/fonts"));
    CHECK(std::find(mac_fonts.begin(), mac_fonts.end(), "/Users/u/Library/Fonts") != mac_fonts.end());

    const auto win_fonts = desktop_system_font_dirs(DesktopOs::Windows, "C:\\OpenXCloud", "", "D:\\Win");
    CHECK_EQ(win_fonts.size(), size_t(3));
    CHECK_EQ(win_fonts[0], std::string("C:\\OpenXCloud\\fonts"));
    CHECK_EQ(win_fonts[2], std::string("D:\\Win\\Fonts"));

    const auto mac_ca = desktop_ca_bundle_candidates(DesktopOs::MacOS, "/App.app/Contents/MacOS");
    CHECK_EQ(mac_ca[0], std::string("/App.app/Contents/MacOS/../Resources/ca-certificates.crt"));
    const auto win_ca = desktop_ca_bundle_candidates(DesktopOs::Windows, "C:\\OpenXCloud");
    CHECK_EQ(win_ca[0], std::string("C:\\OpenXCloud\\ca-certificates.crt"));
}

void test_https_url_validation() {
    CHECK(is_valid_https_url("https://microsoft.com/link"));
    CHECK(is_valid_https_url("https://github.com/batjeciftci/openxcloud/releases"));
    CHECK(!is_valid_https_url("http://microsoft.com/link"));
    CHECK(!is_valid_https_url("file:///etc/passwd"));
    CHECK(!is_valid_https_url("javascript:alert(1)"));
    CHECK(!is_valid_https_url("https://"));
    CHECK(!is_valid_https_url("https://example.com/bad space"));
    CHECK(!is_valid_https_url("https://example.com/\nnewline"));
    CHECK(!is_valid_https_url("https://.leadingdot"));
    CHECK(!is_valid_https_url(std::string("https://example.com/") + std::string(2100, 'a')));
}

void test_capabilities_and_key_mapping() {
    const auto caps = desktop_capabilities();
    CHECK(caps.modern_decoder);
    CHECK(caps.supports_rumble);
    CHECK(caps.supports_browser_open);
    CHECK(caps.supports_fluid_motion);
    CHECK(caps.supports_remote_exit_menu);
    CHECK(caps.supports_display_mode);
    CHECK(caps.supports_video_upscaling);
    CHECK(!caps.supports_google_cast);
    CHECK(!caps.supports_companion_sender);
    CHECK(!caps.supports_companion_receiver);
    CHECK_EQ(caps.form_factor, ports::FormFactor::Desktop);
    CHECK(ports::is_portable_form_factor(caps.form_factor));

    CHECK_EQ(map_desktop_key(kSdlScancodeEscape, 0), UiAction::Back);
    CHECK_EQ(map_desktop_key(kSdlScancodeBackspace, 0), UiAction::Back);
    CHECK_EQ(map_desktop_key(kSdlScancodeReturn, 0), UiAction::Confirm);
    CHECK_EQ(map_desktop_key(kSdlScancodeF1, 0), UiAction::Menu);
    CHECK_EQ(map_desktop_key(kSdlScancodeTab, 0), UiAction::Menu);

    CHECK(is_desktop_stream_menu_key(kSdlScancodeF1, 0));
    CHECK(is_desktop_stream_menu_key(kSdlScancodeTab, 0));
    CHECK(!is_desktop_stream_menu_key(kSdlScancodeEscape, 0));

    CHECK(is_fullscreen_toggle_key(kSdlScancodeF11, 0, 0));
    CHECK(is_fullscreen_toggle_key(0, kSdlKeyF11, 0));
    CHECK(is_fullscreen_toggle_key(kSdlScancodeReturn, 0, kSdlKmodLAlt));
    CHECK(is_fullscreen_toggle_key(kSdlScancodeKpEnter, 0, kSdlKmodRAlt));
    CHECK(!is_fullscreen_toggle_key(kSdlScancodeReturn, 0, 0));

    CHECK(is_keyboard_pad_toggle_key(kSdlScancodeF8, 0, 0));
    CHECK(is_keyboard_pad_toggle_key(0, kSdlKeyF8, 0));
    CHECK(!is_keyboard_pad_toggle_key(kSdlScancodeF8, 0, kSdlKmodLAlt));
    CHECK(!is_keyboard_pad_toggle_key(kSdlScancodeF8, 0, kSdlKmodLCtrl));
    CHECK(!is_keyboard_pad_toggle_key(kSdlScancodeF11, 0, 0));

    CHECK_EQ(map_desktop_stream_pad_key(kSdlScancodeReturn, 0), GamepadButton::kA);
    CHECK_EQ(map_desktop_stream_pad_key(kSdlScancodeEscape, 0), GamepadButton::kB);

    CHECK(looks_playstation_desktop("Sony Interactive Entertainment DualSense Wireless Controller"));
    CHECK(!looks_playstation_desktop("Steam Deck Controller"));
    CHECK(!looks_playstation_desktop("Microsoft X-Box Series X Pad"));
}

void test_cursor_auto_hide() {
    DesktopCursorAutoHide hide;
    CHECK_EQ(hide.tick(5000), DesktopCursorAutoHide::Action::None);
    CHECK(!hide.hidden());

    // Enter gameplay at t=1000: stays visible until t=3000.
    CHECK_EQ(hide.on_gameplay_state(true, 1000), DesktopCursorAutoHide::Action::None);
    CHECK_EQ(hide.tick(2999), DesktopCursorAutoHide::Action::None);
    CHECK(!hide.hidden());
    CHECK_EQ(hide.tick(3000), DesktopCursorAutoHide::Action::Hide);
    CHECK(hide.hidden());

    // Mouse motion shows cursor and resets 2.0s timer.
    CHECK_EQ(hide.on_mouse_motion(3500), DesktopCursorAutoHide::Action::Show);
    CHECK(!hide.hidden());
    CHECK_EQ(hide.tick(5499), DesktopCursorAutoHide::Action::None);
    CHECK_EQ(hide.tick(5500), DesktopCursorAutoHide::Action::Hide);
    CHECK(hide.hidden());

    // Leaving gameplay (menu open / return to Home) restores cursor immediately.
    CHECK_EQ(hide.on_gameplay_state(false, 6000), DesktopCursorAutoHide::Action::Show);
    CHECK(!hide.hidden());
    CHECK_EQ(hide.tick(99999), DesktopCursorAutoHide::Action::None);
}

void test_locale_device_model_and_network() {
    CHECK_EQ(parse_locale_env("nl_NL.UTF-8"), std::string("nl-NL"));
    CHECK_EQ(parse_locale_env("tr_TR.utf8@euro"), std::string("tr-TR"));
    CHECK_EQ(parse_locale_env("C"), std::string("en-US"));
    CHECK_EQ(parse_locale_env("POSIX"), std::string("en-US"));
    CHECK_EQ(parse_locale_env(""), std::string("en-US"));

    const char *os_rel = "NAME=\"SteamOS\"\nPRETTY_NAME=\"SteamOS Holo\"\nID=steamos\n";
    CHECK_EQ(parse_os_release_pretty_name(os_rel), std::string("SteamOS Holo"));
    CHECK_EQ(format_desktop_device_model("Valve", "Jupiter", "SteamOS Holo"), std::string("Valve Jupiter"));
    CHECK_EQ(format_desktop_device_model("System manufacturer", "To Be Filled By O.E.M.", "Arch Linux"),
             std::string("Arch Linux"));
    CHECK_EQ(format_desktop_device_model("", "", ""), std::string("Linux Desktop"));
    CHECK_EQ(format_desktop_device_model("Apple", "Mac15,3", "macOS 15.0", "macOS Desktop"),
             std::string("Apple Mac15,3"));
    CHECK_EQ(format_desktop_device_model("", "", "", "Windows Desktop"),
             std::string("Windows Desktop"));

    CHECK_EQ(classify_linux_link_hint(true, true), LinkHint::Ethernet);
    CHECK_EQ(classify_linux_link_hint(false, true), LinkHint::Wifi);
    CHECK_EQ(classify_linux_link_hint(false, false), LinkHint::Unknown);
    CHECK(is_virtual_net_interface("lo"));
    CHECK(is_virtual_net_interface("lo0"));
    CHECK(is_virtual_net_interface("docker0"));
    CHECK(is_virtual_net_interface("veth1234"));
    CHECK(is_virtual_net_interface("wg0"));
    CHECK(is_virtual_net_interface("utun0"));
    CHECK(is_virtual_net_interface("utun4"));
    CHECK(is_virtual_net_interface("awdl0"));
    CHECK(is_virtual_net_interface("llw0"));
    CHECK(is_virtual_net_interface("anpi0"));
    CHECK(is_virtual_net_interface("anpi1"));
    CHECK(is_virtual_net_interface("bridge0"));
    CHECK(is_virtual_net_interface("ap1"));
    CHECK(!is_virtual_net_interface("eth0"));
    CHECK(!is_virtual_net_interface("wlan0"));
    CHECK(!is_virtual_net_interface("enp4s0"));
    CHECK(!is_virtual_net_interface("en0"));
    CHECK(!is_virtual_net_interface("en1"));
}

void test_sanitized_child_env_and_path_search() {
    auto contains = [](const std::vector<std::string> &v, const std::string &needle) {
        return std::find(v.begin(), v.end(), needle) != v.end();
    };
    auto has_prefix = [](const std::vector<std::string> &v, const std::string &prefix) {
        for (const auto &s : v) {
            if (s.rfind(prefix, 0) == 0) return true;
        }
        return false;
    };

    // AppRun when original LD_LIBRARY_PATH was unset: remove LD_LIBRARY_PATH and markers.
    {
        const std::vector<std::string> env = {
            "PATH=/usr/bin:/bin",
            "LD_LIBRARY_PATH=/tmp/.mount_oxc/usr/lib",
            "XC_ORIG_LD_LIBRARY_PATH_SET=",
            "XC_ORIG_LD_LIBRARY_PATH=",
            "DISPLAY=:0",
        };
        const auto sanitized = build_sanitized_child_env(env);
        CHECK(contains(sanitized, "PATH=/usr/bin:/bin"));
        CHECK(contains(sanitized, "DISPLAY=:0"));
        CHECK(!has_prefix(sanitized, "LD_LIBRARY_PATH="));
        CHECK(!has_prefix(sanitized, "XC_ORIG_LD_LIBRARY_PATH"));
    }

    // AppRun when original LD_LIBRARY_PATH was set: restore original value verbatim.
    {
        const std::vector<std::string> env = {
            "HOME=/home/deck",
            "LD_LIBRARY_PATH=/tmp/.mount_oxc/usr/lib:/opt/custom/lib",
            "XC_ORIG_LD_LIBRARY_PATH_SET=1",
            "XC_ORIG_LD_LIBRARY_PATH=/opt/custom/lib",
        };
        const auto sanitized = build_sanitized_child_env(env);
        CHECK(contains(sanitized, "HOME=/home/deck"));
        CHECK(contains(sanitized, "LD_LIBRARY_PATH=/opt/custom/lib"));
        CHECK(!has_prefix(sanitized, "XC_ORIG_LD_LIBRARY_PATH"));
    }

    // Non-AppRun invocation (no marker): preserve LD_LIBRARY_PATH untouched.
    {
        const std::vector<std::string> env = {
            "PATH=/usr/bin",
            "LD_LIBRARY_PATH=/custom/lib",
        };
        const auto sanitized = build_sanitized_child_env(env);
        CHECK(contains(sanitized, "PATH=/usr/bin"));
        CHECK(contains(sanitized, "LD_LIBRARY_PATH=/custom/lib"));
    }

    // PATH search candidates.
    {
        const auto cands = path_search_candidates("xdg-open", "/usr/local/bin:/usr/bin/:/bin");
        CHECK_EQ(cands.size(), size_t(3));
        CHECK_EQ(cands[0], std::string("/usr/local/bin/xdg-open"));
        CHECK_EQ(cands[1], std::string("/usr/bin/xdg-open"));
        CHECK_EQ(cands[2], std::string("/bin/xdg-open"));

        const auto fallback = path_search_candidates("xdg-open", "");
        CHECK_EQ(fallback.size(), size_t(3));
        CHECK_EQ(fallback[1], std::string("/usr/bin/xdg-open"));
    }
}

void test_linux_sdl_video_hints() {
    // Wayland session without overrides: auto-hint Wayland driver AND X11 EGL fallback.
    {
        const auto h = choose_linux_sdl_video_hints("", "", "wayland-0");
        CHECK(h.set_wayland_driver);
        CHECK(h.set_x11_force_egl);
    }
    // Pure X11 session without overrides: do not hint Wayland, do hint X11 EGL.
    {
        const auto h = choose_linux_sdl_video_hints("", "", "");
        CHECK(!h.set_wayland_driver);
        CHECK(h.set_x11_force_egl);
    }
    // Explicit SDL_VIDEODRIVER=x11 override on Wayland: never override driver, still hint EGL.
    {
        const auto h = choose_linux_sdl_video_hints("x11", "", "wayland-1");
        CHECK(!h.set_wayland_driver);
        CHECK(h.set_x11_force_egl);
    }
    // Explicit SDL_VIDEODRIVER=wayland override: respect user override (no auto-hint mutation).
    {
        const auto h = choose_linux_sdl_video_hints("wayland", "", "wayland-1");
        CHECK(!h.set_wayland_driver);
        CHECK(h.set_x11_force_egl);
    }
    // Explicit SDL_VIDEO_X11_FORCE_EGL=0 override: respect GLX preference, keep Wayland hint.
    {
        const auto h = choose_linux_sdl_video_hints("", "0", "wayland-0");
        CHECK(h.set_wayland_driver);
        CHECK(!h.set_x11_force_egl);
    }
    // Explicit SDL_VIDEO_X11_FORCE_EGL=1 override on X11: do not mutate user override.
    {
        const auto h = choose_linux_sdl_video_hints("", "1", "");
        CHECK(!h.set_wayland_driver);
        CHECK(!h.set_x11_force_egl);
    }
    // Both explicit overrides set: neither auto-hint is applied.
    {
        const auto h = choose_linux_sdl_video_hints("x11", "0", "wayland-0");
        CHECK(!h.set_wayland_driver);
        CHECK(!h.set_x11_force_egl);
    }
}

void test_linux_restart_target() {
    const auto is_valid_appimage = [](std::string_view p) {
        return p == "/home/deck/Apps/OpenXCloud.AppImage";
    };

    // Valid absolute executable $APPIMAGE: prefer $APPIMAGE with sanitized child env.
    {
        const auto t = resolve_linux_restart_target(
            "/home/deck/Apps/OpenXCloud.AppImage",
            "/tmp/.mount_OpenXC1234/usr/bin/openxcloud-desktop",
            is_valid_appimage);
        CHECK_EQ(t.executable_path, std::string("/home/deck/Apps/OpenXCloud.AppImage"));
        CHECK(t.use_sanitized_env);
    }

    // Relative $APPIMAGE must be rejected even if the filesystem predicate would return true.
    {
        const auto always_true = [](std::string_view) { return true; };
        const auto t = resolve_linux_restart_target(
            "./OpenXCloud.AppImage",
            "/opt/openxcloud/usr/bin/openxcloud-desktop",
            always_true);
        CHECK_EQ(t.executable_path, std::string("/opt/openxcloud/usr/bin/openxcloud-desktop"));
        CHECK(!t.use_sanitized_env);
    }

    // Missing or non-executable $APPIMAGE falls back to /proc/self/exe with preserved env.
    {
        const auto t = resolve_linux_restart_target(
            "/home/deck/Apps/Deleted.AppImage",
            "/opt/openxcloud/usr/bin/openxcloud-desktop",
            is_valid_appimage);
        CHECK_EQ(t.executable_path, std::string("/opt/openxcloud/usr/bin/openxcloud-desktop"));
        CHECK(!t.use_sanitized_env);
    }

    // Empty $APPIMAGE (tarball/system install) uses /proc/self/exe with preserved env.
    {
        const auto t = resolve_linux_restart_target(
            "",
            "/usr/local/bin/openxcloud-desktop",
            is_valid_appimage);
        CHECK_EQ(t.executable_path, std::string("/usr/local/bin/openxcloud-desktop"));
        CHECK(!t.use_sanitized_env);
    }

    // Null predicate rejects $APPIMAGE safely and falls back to /proc/self/exe.
    {
        const auto t = resolve_linux_restart_target(
            "/home/deck/Apps/OpenXCloud.AppImage",
            "/usr/local/bin/openxcloud-desktop",
            {});
        CHECK_EQ(t.executable_path, std::string("/usr/local/bin/openxcloud-desktop"));
        CHECK(!t.use_sanitized_env);
    }

    // Missing or relative /proc/self/exe with invalid $APPIMAGE yields empty target.
    {
        const auto t1 = resolve_linux_restart_target("", "", is_valid_appimage);
        CHECK(t1.executable_path.empty());
        CHECK(!t1.use_sanitized_env);

        const auto t2 = resolve_linux_restart_target("rel.AppImage", "relative/bin", is_valid_appimage);
        CHECK(t2.executable_path.empty());
        CHECK(!t2.use_sanitized_env);
    }
}

// Reference Microsoft CommandLineToArgvW parser for round-trip verification of
// format_win32_command_line().
std::vector<std::string> parse_win32_command_line_reference(std::string_view cmd) {
    std::vector<std::string> args;
    size_t i = 0;
    const size_t n = cmd.size();
    while (i < n) {
        while (i < n && (cmd[i] == ' ' || cmd[i] == '\t')) ++i;
        if (i >= n) break;
        std::string arg;
        bool in_quotes = false;
        while (i < n) {
            if (!in_quotes && (cmd[i] == ' ' || cmd[i] == '\t')) break;
            if (cmd[i] == '\\') {
                size_t bs = 0;
                while (i < n && cmd[i] == '\\') {
                    ++bs;
                    ++i;
                }
                if (i < n && cmd[i] == '"') {
                    arg.append(bs / 2u, '\\');
                    if ((bs % 2u) == 1u) {
                        arg.push_back('"');
                    } else {
                        in_quotes = !in_quotes;
                    }
                    ++i;
                } else {
                    arg.append(bs, '\\');
                }
            } else if (cmd[i] == '"') {
                in_quotes = !in_quotes;
                ++i;
            } else {
                arg.push_back(cmd[i]);
                ++i;
            }
        }
        args.push_back(std::move(arg));
    }
    return args;
}

void test_win32_command_line_formatting() {
    CHECK_EQ(format_win32_command_line({}), std::string(""));

    // Plain paths and flags require no quotes.
    CHECK_EQ(format_win32_command_line({"C:\\OpenXCloud\\openxcloud-desktop.exe", "--fullscreen"}),
             std::string("C:\\OpenXCloud\\openxcloud-desktop.exe --fullscreen"));

    // Paths with spaces get quoted while internal backslashes not preceding quotes stay single.
    CHECK_EQ(format_win32_command_line(
                 {"C:\\Program Files\\OpenXCloud\\openxcloud-desktop.exe", "--windowed"}),
             std::string("\"C:\\Program Files\\OpenXCloud\\openxcloud-desktop.exe\" --windowed"));

    // Embedded quotes and backslashes before quotes.
    CHECK_EQ(format_win32_command_line({"a\"b"}), std::string("\"a\\\"b\""));
    CHECK_EQ(format_win32_command_line({"a\\\"b"}), std::string("\"a\\\\\\\"b\""));
    CHECK_EQ(format_win32_command_line({"a\\\\\"b"}), std::string("\"a\\\\\\\\\\\"b\""));

    // Trailing backslashes inside quoted args are doubled so they do not escape the closing quote.
    CHECK_EQ(format_win32_command_line({"C:\\Program Files\\"}),
             std::string("\"C:\\Program Files\\\\\""));
    CHECK_EQ(format_win32_command_line({"dir with space\\\\"}),
             std::string("\"dir with space\\\\\\\\\""));
    // Unquoted trailing backslash needs no escaping.
    CHECK_EQ(format_win32_command_line({"C:\\OpenXCloud\\"}), std::string("C:\\OpenXCloud\\"));

    // Empty arguments become "".
    CHECK_EQ(format_win32_command_line({"app.exe", "", "--flag"}),
             std::string("app.exe \"\" --flag"));

    // Tabs trigger quoting.
    CHECK_EQ(format_win32_command_line({"a\tb"}), std::string("\"a\tb\""));

    // Round-trip verification through CommandLineToArgvW rules.
    const std::vector<std::vector<std::string>> cases = {
        {"C:\\OpenXCloud\\openxcloud-desktop.exe"},
        {"C:\\Program Files\\OpenXCloud\\openxcloud-desktop.exe", "--fullscreen"},
        {"app.exe", "", "arg with spaces", "tab\targ", "quote\"inside", "bs\\\"quote",
         "C:\\Trail Space\\", "C:\\Two\\\\", "\\\\server\\share name\\", "\""},
    };
    for (const auto &argv : cases) {
        const std::string formatted = format_win32_command_line(argv);
        const auto parsed = parse_win32_command_line_reference(formatted);
        CHECK_EQ(parsed, argv);
    }
}

}  // namespace

int main() {
    test_config_dir_resolution();
    test_steam_gaming_mode_and_cli();
    test_os_asset_and_font_paths();
    test_https_url_validation();
    test_capabilities_and_key_mapping();
    test_cursor_auto_hide();
    test_locale_device_model_and_network();
    test_sanitized_child_env_and_path_search();
    test_linux_sdl_video_hints();
    test_linux_restart_target();
    test_win32_command_line_formatting();
    if (g_fail != 0) {
        std::fprintf(stderr, "desktop-platform: %d/%d checks FAILED\n", g_fail, g_checks);
        return 1;
    }
    std::printf("desktop-platform: %d checks passed\n", g_checks);
    return 0;
}
