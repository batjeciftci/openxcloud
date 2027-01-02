// Host tests for Android pure logic and debug loopback bridge:
//  - API-level & TV/touch capability rules (minSdk 21..36)
//  - Android TV remote / SDL scancode / KeyEvent input mapping
//  - MediaCodec Annex-B SPS/PPS CSD extraction, PiP clamping and keyframe/epoch/error recovery
//  - Debug loopback bridge auto-detection (raw NDJSON + HTTP/1.1 GET /state)
//  - Virtual touch gamepad layout, multi-touch tracking, auto-visibility & shell swipe gestures
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "diagnostics_local.hpp"
#include "viewport_policy.hpp"
#include "application/library_grid_layout.hpp"
#include "adapters/android_debug_bridge.hpp"
#include "adapters/android_fsr_policy.hpp"
#include "adapters/android_input_map.hpp"
#include "adapters/android_platform_info.hpp"
#include "adapters/android_rumble_policy.hpp"
#include "adapters/android_touch_gamepad.hpp"
#include "adapters/mediacodec_media_sink_policy.hpp"
// Keep run-host-tests.sh untouched (disjoint ownership) by compiling the pure unit here.
#include "adapters/android_touch_gamepad.cpp"

using namespace xs;
using namespace xs::android;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        g_checks++;                                                                          \
        if (!(cond)) {                                                                       \
            g_fail++;                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
        }                                                                                    \
    } while (0)

#define CHECK_EQ(a, b)                                                                        \
    do {                                                                                      \
        g_checks++;                                                                           \
        auto _a = (a);                                                                        \
        auto _b = (b);                                                                        \
        if (!(_a == _b)) {                                                                    \
            g_fail++;                                                                         \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);            \
        }                                                                                     \
    } while (0)

static void test_platform_info() {
    CHECK(!android_api_supported(19));
    CHECK(!android_api_supported(20));
    CHECK(android_api_supported(21));
    CHECK(android_api_supported(28));
    CHECK(android_api_supported(35));
    CHECK(android_api_supported(36));

    const AndroidDeviceInfo tv21{21, true, false, 0};
    CHECK(android_is_tv_mode(tv21));
    CHECK(!android_is_touch_mode(tv21));
    const auto c21 = android_capabilities(tv21);
    CHECK(c21.modern_decoder);
    CHECK(c21.supports_fluid_motion);
    CHECK(c21.supports_rumble);
    CHECK(!c21.supports_browser_open);
    CHECK(!ports::can_open_signin_in_browser(c21, "ABCD-EFGH"));
    CHECK(c21.supports_remote_exit_menu);
    CHECK(!c21.in_app_bluetooth_pairing);
    CHECK(!c21.list_paired_bluetooth);
    CHECK(!c21.exclusive_gamepad_hint);
    CHECK(c21.form_factor == ports::FormFactor::Tv);
    CHECK(c21.supports_companion_receiver);
    CHECK(!c21.supports_companion_sender);
    CHECK(!c21.supports_external_display_settings);
    CHECK(!c21.has_touchscreen);
    CHECK(!c21.stop_stream_on_background);
    CHECK_EQ(format_android_release(tv21), std::string("Android TV API 21"));

    // Form-factor policy: TV always wins over touchscreen and smallestScreenWidthDp.
    CHECK(android_form_factor(true, false, 0) == ports::FormFactor::Tv);
    CHECK(android_form_factor(true, true, 412) == ports::FormFactor::Tv);
    CHECK(android_form_factor(true, true, 800) == ports::FormFactor::Tv);
    CHECK(android_form_factor(false, true, 0) == ports::FormFactor::Phone);
    CHECK(android_form_factor(false, false, 0) == ports::FormFactor::Phone);
    CHECK(android_form_factor(false, true, 412) == ports::FormFactor::Phone);
    CHECK(android_form_factor(false, true, 599) == ports::FormFactor::Phone);
    CHECK(android_form_factor(false, true, 600) == ports::FormFactor::Tablet);
    CHECK(android_form_factor(false, true, 840) == ports::FormFactor::Tablet);
    CHECK(android_form_factor(false, false, 720) == ports::FormFactor::Tablet);

    const AndroidDeviceInfo tv_touch_box{34, true, true, 960};
    const auto c_tv_touch = android_capabilities(tv_touch_box);
    CHECK(c_tv_touch.form_factor == ports::FormFactor::Tv);
    CHECK(!c_tv_touch.supports_browser_open);
    CHECK(!ports::can_open_signin_in_browser(c_tv_touch, "ABCD-EFGH"));
    CHECK(!c_tv_touch.supports_external_display_settings);
    CHECK(c_tv_touch.has_touchscreen);
    CHECK(!ports::should_bypass_controller_preflight(c_tv_touch));

    const AndroidDeviceInfo phone36{36, false, true, 412};
    CHECK(!android_is_tv_mode(phone36));
    CHECK(android_is_touch_mode(phone36));
    const auto c36 = android_capabilities(phone36);
    CHECK(c36.modern_decoder);
    CHECK(c36.supports_rumble);
    CHECK(c36.supports_browser_open);
    CHECK(ports::can_open_signin_in_browser(c36, "ABCD-EFGH"));
    CHECK(c36.form_factor == ports::FormFactor::Phone);
    CHECK(!c36.supports_companion_receiver);
    CHECK(c36.supports_companion_sender);
    CHECK(c36.supports_external_display_settings);
    CHECK(c36.has_touchscreen);
    CHECK(!c36.stop_stream_on_background);
    CHECK(ports::should_bypass_controller_preflight(c36));
    CHECK_EQ(format_android_release(phone36), std::string("Android API 36"));

    const AndroidDeviceInfo tablet34{34, false, true, 800};
    const auto c_tab = android_capabilities(tablet34);
    CHECK(c_tab.form_factor == ports::FormFactor::Tablet);
    CHECK(c_tab.supports_browser_open);
    CHECK(ports::can_open_signin_in_browser(c_tab, "ABCD-EFGH"));
    CHECK(!c_tab.supports_companion_receiver);
    CHECK(c_tab.supports_companion_sender);
    CHECK(c_tab.supports_external_display_settings);
    CHECK(c_tab.has_touchscreen);
    CHECK(!c_tab.stop_stream_on_background);
    CHECK(ports::should_bypass_controller_preflight(c_tab));

    const AndroidDeviceInfo nontouch_phone{34, false, false, 412};
    const auto c_nt = android_capabilities(nontouch_phone);
    CHECK(c_nt.form_factor == ports::FormFactor::Phone);
    CHECK(c_nt.supports_external_display_settings);
    CHECK(!c_nt.has_touchscreen);
    CHECK(!ports::should_bypass_controller_preflight(c_nt));

    const AndroidDeviceInfo unsupported{19, true, false, 0};
    const auto c19 = android_capabilities(unsupported);
    CHECK(!c19.modern_decoder);
    CHECK(!c19.supports_fluid_motion);
    CHECK(!c19.supports_rumble);
    CHECK(!c19.supports_browser_open);
    CHECK(!c19.supports_companion_receiver);
    CHECK(!c19.supports_companion_sender);
    CHECK(!c19.supports_external_display_settings);
    CHECK(c19.form_factor == ports::FormFactor::Tv);

    // Issue #143: 7-inch 1920x1080 gaming handhelds (e.g. Logitech G Cloud, Android 11,
    // 315 ppi, densityDpi=320 -> sw540dp) must resolve to FormFactor::Tablet so they render on
    // the native 1920x1080 TabletLandscape canvas instead of PhoneLandscape's 1.5x zoomed 1280x720.
    const AndroidDeviceInfo g_cloud{30, false, true, 540, 1920, 1080, 315, 315, 320};
    CHECK(android_display_is_tablet_sized(g_cloud));
    const auto c_gcloud = android_capabilities(g_cloud);
    CHECK(c_gcloud.form_factor == ports::FormFactor::Tablet);
    CHECK(c_gcloud.supports_browser_open);
    CHECK(ports::can_open_signin_in_browser(c_gcloud, "ABCD-EFGH"));
    CHECK(c_gcloud.has_touchscreen);
    CHECK(c_gcloud.supports_companion_sender);
    CHECK(c_gcloud.supports_external_display_settings);
    CHECK(c_gcloud.supports_google_cast);
    CHECK(!c_gcloud.stop_stream_on_background);
    const auto vp_gcloud = ui::compute_logical_viewport(c_gcloud.form_factor, 1920, 1080);
    CHECK_EQ(vp_gcloud.width, 1920);
    CHECK_EQ(vp_gcloud.height, 1080);
    CHECK(!vp_gcloud.portrait);
    CHECK(!vp_gcloud.compact);
    const auto lm_gcloud = ui::compute_layout_mode(c_gcloud.form_factor, vp_gcloud.width, vp_gcloud.height);
    CHECK(lm_gcloud == ui::LayoutMode::TabletLandscape);
    const auto hl_gcloud = ui::home_layout_for_mode(lm_gcloud);
    CHECK_EQ(hl_gcloud.jump_cols, 6);
    CHECK_EQ(hl_gcloud.lower_cols, 3);
    CHECK(!hl_gcloud.responsive);
    CHECK_EQ(ui::library_columns_for_viewport(lm_gcloud, 1760), 6);
    CHECK_EQ(ui::compute_shell_chrome_metrics(lm_gcloud, vp_gcloud.width, {}).margin_x, 80);

    // Logitech G Cloud still resolves to Tablet if user raises Android Display Size (sw480/411dp)
    // or if firmware omits/corrupts xdpi/ydpi while reporting sw540dp at 1920x1080.
    const AndroidDeviceInfo g_cloud_large_font{30, false, true, 480, 1920, 1080, 315, 315, 360};
    CHECK(android_form_factor(g_cloud_large_font) == ports::FormFactor::Tablet);
    const AndroidDeviceInfo g_cloud_largest_font{30, false, true, 411, 1920, 1080, 315, 315, 420};
    CHECK(android_form_factor(g_cloud_largest_font) == ports::FormFactor::Tablet);
    const AndroidDeviceInfo g_cloud_no_dpi{30, false, true, 540, 1920, 1080, 0, 0, 320};
    CHECK(android_form_factor(g_cloud_no_dpi) == ports::FormFactor::Tablet);
    const AndroidDeviceInfo g_cloud_bogus_dpi{30, false, true, 540, 1920, 1080, 160, 160, 320};
    CHECK(android_form_factor(g_cloud_bogus_dpi) == ports::FormFactor::Tablet);

    // 7-inch 16:10 handheld/compact tablet (1920x1200, 323 dpi, sw540dp) also resolves to Tablet.
    const AndroidDeviceInfo handheld_16x10{33, false, true, 540, 1920, 1200, 323, 323, 320};
    CHECK(android_form_factor(handheld_16x10) == ports::FormFactor::Tablet);
    const auto vp_h1610 = ui::compute_logical_viewport(ports::FormFactor::Tablet, 1920, 1200);
    CHECK_EQ(vp_h1610.width, 1728);
    CHECK_EQ(vp_h1610.height, 1080);

    // True flagship 20:9 / 19.5:9 phones (even 6.8" diagonal!) stay Phone because their physical
    // short edge is < 3.25" (~2.52"-2.85").
    const AndroidDeviceInfo pixel9_pro_xl{35, false, true, 448, 1344, 2992, 486, 486, 480};
    CHECK(android_form_factor(pixel9_pro_xl) == ports::FormFactor::Phone);
    const auto vp_p9_port = ui::compute_logical_viewport(ports::FormFactor::Phone, 1344, 2992);
    CHECK_EQ(vp_p9_port.width, 720);
    CHECK(vp_p9_port.portrait);
    CHECK(vp_p9_port.compact);
    const auto vp_p9_land = ui::compute_logical_viewport(ports::FormFactor::Phone, 2992, 1344);
    CHECK_EQ(vp_p9_land.height, 720);
    CHECK(!vp_p9_land.portrait);
    CHECK(vp_p9_land.compact);

    const AndroidDeviceInfo s24_ultra{34, false, true, 411, 1440, 3120, 505, 505, 480};
    CHECK(android_form_factor(s24_ultra) == ports::FormFactor::Phone);
    const AndroidDeviceInfo phone_62{34, false, true, 411, 1080, 2400, 428, 428, 420};
    CHECK(android_form_factor(phone_62) == ports::FormFactor::Phone);
    const AndroidDeviceInfo phone_55_16x9{30, false, true, 411, 1080, 1920, 401, 401, 420};
    CHECK(android_form_factor(phone_55_16x9) == ports::FormFactor::Phone);
    // 6.0" 16:9 handheld with valid physical DPI (2.94" short edge) stays Phone for readable text.
    const AndroidDeviceInfo handheld_6in{33, false, true, 540, 1920, 1080, 367, 367, 320};
    CHECK(android_form_factor(handheld_6in) == ports::FormFactor::Phone);
    // Buggy phone HAL reporting 160 dpi alongside 420 densityDpi must never misclassify as Tablet.
    const AndroidDeviceInfo buggy_phone_hal{31, false, true, 411, 1080, 2400, 160, 160, 420};
    CHECK(android_form_factor(buggy_phone_hal) == ports::FormFactor::Phone);
    // Android TV stays strictly FormFactor::Tv regardless of physical DPI or resolution.
    const AndroidDeviceInfo tv_4k{34, true, false, 960, 3840, 2160, 80, 80, 320};
    CHECK(android_form_factor(tv_4k) == ports::FormFactor::Tv);
    CHECK(!android_is_automotive_mode(tv_4k));
    CHECK(!android_should_lock_streaming_orientation(tv_4k));
    CHECK(!android_should_stop_stream_on_background(tv_4k));
    const auto vp_tv = ui::compute_logical_viewport(ports::FormFactor::Tv, 3840, 2160);
    CHECK_EQ(vp_tv.width, 1920);
    CHECK_EQ(vp_tv.height, 1080);
    CHECK(ui::compute_layout_mode(ports::FormFactor::Tv, vp_tv.width, vp_tv.height) == ui::LayoutMode::Tv);

    // Phones, tablets, and 7" handhelds keep orientation lock and do not stop streams on background.
    CHECK(android_should_lock_streaming_orientation(phone36));
    CHECK(!android_should_stop_stream_on_background(phone36));
    CHECK(android_should_lock_streaming_orientation(tablet34));
    CHECK(!android_should_stop_stream_on_background(tablet34));
    CHECK(android_should_lock_streaming_orientation(g_cloud));
    CHECK(!android_should_stop_stream_on_background(g_cloud));

    // Android Automotive OS (AAOS) parked-app policy:
    // - Ultrawide landscape head units (1920x720, 1408x768) and portrait Polestar/Volvo displays
    //   (1080x1920) all resolve to FormFactor::Tablet (never 720p Phone zoom), disable Cast/Companion
    //   sender modes and orientation locking, keep touch + gamepad enabled, and stop streams on pause.
    CHECK(android_form_factor(false, true, 480, true) == ports::FormFactor::Tablet);
    CHECK(android_form_factor(false, true, 360, true) == ports::FormFactor::Tablet);
    CHECK(android_form_factor(true, true, 800, true) == ports::FormFactor::Tv);

    const AndroidDeviceInfo aaos_ultrawide{33, false, true, 480, 1920, 720, 160, 160, 240, true};
    CHECK(android_is_automotive_mode(aaos_ultrawide));
    CHECK(!android_is_tv_mode(aaos_ultrawide));
    CHECK(android_is_touch_mode(aaos_ultrawide));
    CHECK(!android_should_lock_streaming_orientation(aaos_ultrawide));
    CHECK(android_should_stop_stream_on_background(aaos_ultrawide));
    CHECK(android_form_factor(aaos_ultrawide) == ports::FormFactor::Tablet);
    const auto c_aaos_uw = android_capabilities(aaos_ultrawide);
    CHECK(c_aaos_uw.form_factor == ports::FormFactor::Tablet);
    CHECK(!c_aaos_uw.supports_browser_open);
    CHECK(!ports::can_open_signin_in_browser(c_aaos_uw, "ABCD-EFGH"));
    CHECK(c_aaos_uw.has_touchscreen);
    CHECK(c_aaos_uw.supports_rumble);
    CHECK(ports::should_bypass_controller_preflight(c_aaos_uw));
    CHECK(!c_aaos_uw.supports_google_cast);
    CHECK(!c_aaos_uw.supports_companion_sender);
    CHECK(!c_aaos_uw.supports_companion_receiver);
    CHECK(!c_aaos_uw.supports_external_display_settings);
    CHECK(c_aaos_uw.stop_stream_on_background);
    CHECK_EQ(format_android_release(aaos_ultrawide), std::string("Android Automotive API 33"));

    const AndroidDeviceInfo aaos_1408{34, false, true, 480, 1408, 768, 160, 160, 240, true};
    CHECK(android_is_automotive_mode(aaos_1408));
    CHECK(android_form_factor(aaos_1408) == ports::FormFactor::Tablet);
    const auto c_aaos_1408 = android_capabilities(aaos_1408);
    CHECK(c_aaos_1408.form_factor == ports::FormFactor::Tablet);
    CHECK(!c_aaos_1408.supports_browser_open);
    CHECK(!ports::can_open_signin_in_browser(c_aaos_1408, "ABCD-EFGH"));
    CHECK(c_aaos_1408.stop_stream_on_background);
    CHECK(!c_aaos_1408.supports_google_cast);
    CHECK(!c_aaos_1408.supports_companion_sender);
    CHECK(!android_should_lock_streaming_orientation(aaos_1408));
    CHECK(android_should_stop_stream_on_background(aaos_1408));

    const AndroidDeviceInfo aaos_portrait{34, false, true, 540, 1080, 1920, 180, 180, 240, true};
    CHECK(android_is_automotive_mode(aaos_portrait));
    CHECK(android_form_factor(aaos_portrait) == ports::FormFactor::Tablet);
    const auto c_aaos_port = android_capabilities(aaos_portrait);
    CHECK(c_aaos_port.form_factor == ports::FormFactor::Tablet);
    CHECK(!c_aaos_port.supports_browser_open);
    CHECK(!ports::can_open_signin_in_browser(c_aaos_port, "ABCD-EFGH"));
    CHECK(c_aaos_port.has_touchscreen);
    CHECK(!c_aaos_port.supports_google_cast);
    CHECK(!c_aaos_port.supports_companion_sender);
    CHECK(!c_aaos_port.supports_external_display_settings);
    CHECK(!android_should_lock_streaming_orientation(aaos_portrait));
    CHECK(android_should_stop_stream_on_background(aaos_portrait));
    const auto vp_aaos_port = ui::compute_logical_viewport(c_aaos_port.form_factor, 1080, 1920);
    CHECK_EQ(vp_aaos_port.width, 1080);
    CHECK_EQ(vp_aaos_port.height, 1920);
    CHECK(vp_aaos_port.portrait);
    CHECK(!vp_aaos_port.compact);
}

static void test_input_map() {
    // SDL scancode & keycode mapping for Android TV remotes.
    CHECK(map_key(kSdlScancodeUp, 0) == UiAction::Up);
    CHECK(map_key(kSdlScancodeDown, 0) == UiAction::Down);
    CHECK(map_key(kSdlScancodeLeft, 0) == UiAction::Left);
    CHECK(map_key(kSdlScancodeRight, 0) == UiAction::Right);
    CHECK(map_key(kSdlScancodeSelect, 0) == UiAction::Confirm);
    CHECK(map_key(kSdlScancodeReturn, 0) == UiAction::Confirm);
    CHECK(map_key(kSdlScancodeKpEnter, 0) == UiAction::Confirm);
    CHECK(map_key(kSdlScancodeAcBack, 0) == UiAction::Back);
    CHECK(map_key(kSdlScancodeEscape, 0) == UiAction::Back);
    CHECK(map_key(kSdlScancodeBackspace, 0) == UiAction::Back);
    CHECK(map_key(kSdlScancodeMenu, 0) == UiAction::Menu);
    CHECK(map_key(kSdlScancodeApplication, 0) == UiAction::Menu);
    CHECK(map_key(kSdlScancodePageUp, 0) == UiAction::PageUp);
    CHECK(map_key(kSdlScancodePageDown, 0) == UiAction::PageDown);
    CHECK(map_key(kSdlScancodeUnknown, kSdlKeyAcBack) == UiAction::Back);
    CHECK(map_key(kSdlScancodeUnknown, kSdlKeySelect) == UiAction::Confirm);
    CHECK(map_key(kSdlScancodeUnknown, kSdlKeyMenu) == UiAction::Menu);
    CHECK(map_key(kSdlScancodeUnknown, 0) == UiAction::None);

    // Streaming remote-to-gamepad mapping.
    CHECK_EQ(map_stream_pad_key(kSdlScancodeSelect, 0), GamepadButton::kA);
    CHECK_EQ(map_stream_pad_key(kSdlScancodeReturn, 0), GamepadButton::kA);
    CHECK_EQ(map_stream_pad_key(kSdlScancodeAcBack, 0), GamepadButton::kB);
    CHECK_EQ(map_stream_pad_key(kSdlScancodeAudioPlay, 0), GamepadButton::kMenu);
    CHECK_EQ(map_stream_pad_key(kSdlScancodePageUp, 0), GamepadButton::kLB);
    CHECK_EQ(map_stream_pad_key(kSdlScancodePageDown, 0), GamepadButton::kRB);
    CHECK_EQ(map_stream_pad_key(kSdlScancodeUp, 0), GamepadButton::kUp);
    CHECK_EQ(map_stream_pad_key(kSdlScancodeDown, 0), GamepadButton::kDown);
    CHECK_EQ(map_stream_pad_key(kSdlScancodeLeft, 0), GamepadButton::kLeft);
    CHECK_EQ(map_stream_pad_key(kSdlScancodeRight, 0), GamepadButton::kRight);
    CHECK_EQ(map_stream_pad_key(kSdlScancodeMenu, 0), uint16_t{0});

    CHECK(is_stream_menu_key(kSdlScancodeMenu, 0));
    CHECK(is_stream_menu_key(kSdlScancodeApplication, 0));
    CHECK(is_stream_menu_key(kSdlScancodeAcHome, 0));
    CHECK(is_stream_menu_key(kSdlScancodeUnknown, kSdlKeyMenu));
    CHECK(!is_stream_menu_key(kSdlScancodeAcBack, kSdlKeyAcBack));
    CHECK(!is_stream_menu_key(kSdlScancodeSelect, kSdlKeySelect));

    // Direct Android KeyEvent.KEYCODE_* mapping.
    CHECK(map_android_keycode(kAndroidKeyDpadUp) == UiAction::Up);
    CHECK(map_android_keycode(kAndroidKeyDpadDown) == UiAction::Down);
    CHECK(map_android_keycode(kAndroidKeyDpadLeft) == UiAction::Left);
    CHECK(map_android_keycode(kAndroidKeyDpadRight) == UiAction::Right);
    CHECK(map_android_keycode(kAndroidKeyDpadCenter) == UiAction::Confirm);
    CHECK(map_android_keycode(kAndroidKeyEnter) == UiAction::Confirm);
    CHECK(map_android_keycode(kAndroidKeyButtonA) == UiAction::Confirm);
    CHECK(map_android_keycode(kAndroidKeyBack) == UiAction::Back);
    CHECK(map_android_keycode(kAndroidKeyButtonB) == UiAction::Back);
    CHECK(map_android_keycode(kAndroidKeyMenu) == UiAction::Menu);
    CHECK(map_android_keycode(kAndroidKeyGuide) == UiAction::Menu);
    CHECK(map_android_keycode(kAndroidKeyChannelUp) == UiAction::PageUp);
    CHECK(map_android_keycode(kAndroidKeyChannelDown) == UiAction::PageDown);

    CHECK_EQ(map_android_stream_pad_keycode(kAndroidKeyButtonA), GamepadButton::kA);
    CHECK_EQ(map_android_stream_pad_keycode(kAndroidKeyButtonB), GamepadButton::kB);
    CHECK_EQ(map_android_stream_pad_keycode(kAndroidKeyButtonX), GamepadButton::kX);
    CHECK_EQ(map_android_stream_pad_keycode(kAndroidKeyButtonY), GamepadButton::kY);
    CHECK_EQ(map_android_stream_pad_keycode(kAndroidKeyMediaPlayPause), GamepadButton::kMenu);
    CHECK_EQ(map_android_stream_pad_keycode(kAndroidKeyChannelUp), GamepadButton::kLB);
    CHECK_EQ(map_android_stream_pad_keycode(kAndroidKeyChannelDown), GamepadButton::kRB);
    CHECK(is_android_stream_menu_keycode(kAndroidKeyMenu));
    CHECK(is_android_stream_menu_keycode(kAndroidKeyGuide));
    CHECK(is_android_stream_menu_keycode(kAndroidKeyInfo));
    CHECK(!is_android_stream_menu_keycode(kAndroidKeyBack));

    CHECK(looks_playstation("Wireless Controller"));
    CHECK(looks_playstation("wireless controller"));
    CHECK(looks_playstation("Sony Interactive Entertainment Wireless Controller"));
    CHECK(looks_playstation("DualSense Wireless Controller"));
    CHECK(looks_playstation("DualSense Edge Wireless Controller"));
    CHECK(looks_playstation("DualShock 4"));
    CHECK(looks_playstation("PS5 Controller"));
    CHECK(!looks_playstation("Xbox Wireless Controller"));
    CHECK(!looks_playstation("Xbox One Wireless Controller"));
    CHECK(!looks_playstation("X360 Wireless Controller"));
    CHECK(!looks_playstation("8BitDo Pro 2"));
    CHECK(!looks_playstation("8BitDo Ultimate Wireless Controller"));
    CHECK(!looks_playstation("NVIDIA Controller v01.04"));

    // Android <= 11 DualSense & DualSense Edge SDL GameController mapping overrides.
    const auto overrides = android_controller_mapping_overrides();
    CHECK(overrides.size() >= 2);
    std::string ds5_map;
    std::string ds5_edge_map;
    for (const char *raw : overrides) {
        CHECK(raw != nullptr);
        const std::string entry(raw);
        // Must never override Android 12+ standard ffff3f00 mappings.
        CHECK(entry.find("ffff3f00") == std::string::npos);
        if (entry.rfind("050000004c050000e60c0000fffe3f80,", 0) == 0) {
            ds5_map = entry;
        } else if (entry.rfind("050000004c050000f20d0000fffe3f80,", 0) == 0) {
            ds5_edge_map = entry;
        }
    }
    for (const std::string &entry : {ds5_map, ds5_edge_map}) {
        CHECK(!entry.empty());
        CHECK(entry.find(",a:b1,") != std::string::npos);
        CHECK(entry.find(",b:b17,") != std::string::npos);
        CHECK(entry.find(",x:b0,") != std::string::npos);
        CHECK(entry.find(",y:b2,") != std::string::npos);
        CHECK(entry.find(",a:b0,") == std::string::npos);
        CHECK(entry.find(",y:b17,") == std::string::npos);
        CHECK(entry.find(",back:b15,") != std::string::npos);
        CHECK(entry.find(",start:b16,") != std::string::npos);
        CHECK(entry.find(",guide:b5,") != std::string::npos);
        CHECK(entry.find(",leftshoulder:b3,") != std::string::npos);
        CHECK(entry.find(",rightshoulder:b18,") != std::string::npos);
        CHECK(entry.find(",leftstick:b4,") != std::string::npos);
        CHECK(entry.find(",rightstick:b6,") != std::string::npos);
        CHECK(entry.find(",lefttrigger:a2,") != std::string::npos);
        CHECK(entry.find(",righttrigger:a3,") != std::string::npos);
        CHECK(entry.find(",leftx:a0,") != std::string::npos);
        CHECK(entry.find(",lefty:a1,") != std::string::npos);
        CHECK(entry.find(",rightx:a4,") != std::string::npos);
        CHECK(entry.find(",righty:a5,") != std::string::npos);
        CHECK(entry.find(",dpup:b11,") != std::string::npos);
        CHECK(entry.find(",dpdown:b12,") != std::string::npos);
        CHECK(entry.find(",dpleft:b13,") != std::string::npos);
        CHECK(entry.find(",dpright:b14,") != std::string::npos);
    }
}

static void test_mediacodec_policy() {
    // Annex-B SPS + PPS + IDR extraction with mixed 3-byte and 4-byte start codes.
    const std::vector<uint8_t> keyframe_au = {
        0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x1F,        // 3-byte start code + SPS (NAL 7)
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80,  // 4-byte start code + PPS (NAL 8)
        0x00, 0x00, 0x01, 0x65, 0x88, 0x84               // 3-byte start code + IDR (NAL 5)
    };
    const H264Csd csd = extract_h264_csd(keyframe_au.data(), keyframe_au.size());
    CHECK(csd.valid());
    CHECK_EQ(csd.sps, (std::vector<uint8_t>{0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x1F}));
    CHECK_EQ(csd.pps, (std::vector<uint8_t>{0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80}));
    CHECK(annex_b_has_idr(keyframe_au.data(), keyframe_au.size()));

    const std::vector<uint8_t> delta_au = {0x00, 0x00, 0x00, 0x01, 0x41, 0x9A, 0x22};
    CHECK(!extract_h264_csd(delta_au.data(), delta_au.size()).valid());
    CHECK(!annex_b_has_idr(delta_au.data(), delta_au.size()));
    CHECK(!extract_h264_csd(nullptr, 0).valid());

    // Fullscreen Fit vs Stretch rect computation across 16:9, ultrawide phones and 4:3 tablets,
    // plus PiP invariance regardless of aspect mode.
    const auto full_1080 = clamp_display_rect(0, 0, 1920, 1080, 1920, 1080, VideoAspectMode::Fit);
    CHECK(full_1080.fullscreen);
    CHECK_EQ(full_1080.x, 0);
    CHECK_EQ(full_1080.y, 0);
    CHECK_EQ(full_1080.w, 1920);
    CHECK_EQ(full_1080.h, 1080);

    const auto full_1080_stretch = clamp_display_rect(0, 0, 1920, 1080, 1920, 1080, VideoAspectMode::Stretch);
    CHECK(full_1080_stretch.fullscreen);
    CHECK_EQ(full_1080_stretch.x, 0);
    CHECK_EQ(full_1080_stretch.y, 0);
    CHECK_EQ(full_1080_stretch.w, 1920);
    CHECK_EQ(full_1080_stretch.h, 1080);

    // 20:9 phone (2400x1080): Fit pillarboxes to centered 1920x1080; Stretch fills full 2400x1080.
    const auto fit_2400 = clamp_display_rect(0, 0, 1920, 1080, 2400, 1080, VideoAspectMode::Fit);
    CHECK(fit_2400.fullscreen);
    CHECK_EQ(fit_2400.x, 240);
    CHECK_EQ(fit_2400.y, 0);
    CHECK_EQ(fit_2400.w, 1920);
    CHECK_EQ(fit_2400.h, 1080);
    const auto stretch_2400 = clamp_display_rect(0, 0, 1920, 1080, 2400, 1080, VideoAspectMode::Stretch);
    CHECK(stretch_2400.fullscreen);
    CHECK_EQ(stretch_2400.x, 0);
    CHECK_EQ(stretch_2400.y, 0);
    CHECK_EQ(stretch_2400.w, 2400);
    CHECK_EQ(stretch_2400.h, 1080);

    // 19.5:9 phone (2340x1080): Fit pillarboxes to centered 1920x1080; Stretch fills full 2340x1080.
    const auto fit_2340 = clamp_display_rect(0, 0, 1920, 1080, 2340, 1080, VideoAspectMode::Fit);
    CHECK(fit_2340.fullscreen);
    CHECK_EQ(fit_2340.x, 210);
    CHECK_EQ(fit_2340.y, 0);
    CHECK_EQ(fit_2340.w, 1920);
    CHECK_EQ(fit_2340.h, 1080);
    const auto stretch_2340 = clamp_display_rect(0, 0, 1920, 1080, 2340, 1080, VideoAspectMode::Stretch);
    CHECK(stretch_2340.fullscreen);
    CHECK_EQ(stretch_2340.x, 0);
    CHECK_EQ(stretch_2340.y, 0);
    CHECK_EQ(stretch_2340.w, 2340);
    CHECK_EQ(stretch_2340.h, 1080);

    // 4:3 tablet (2048x1536): Fit letterboxes to centered 2048x1152; Stretch fills full 2048x1536.
    const auto fit_tablet = clamp_display_rect(0, 0, 1920, 1080, 2048, 1536, VideoAspectMode::Fit);
    CHECK(fit_tablet.fullscreen);
    CHECK_EQ(fit_tablet.x, 0);
    CHECK_EQ(fit_tablet.y, 192);
    CHECK_EQ(fit_tablet.w, 2048);
    CHECK_EQ(fit_tablet.h, 1152);
    const auto stretch_tablet = clamp_display_rect(0, 0, 1920, 1080, 2048, 1536, VideoAspectMode::Stretch);
    CHECK(stretch_tablet.fullscreen);
    CHECK_EQ(stretch_tablet.x, 0);
    CHECK_EQ(stretch_tablet.y, 0);
    CHECK_EQ(stretch_tablet.w, 2048);
    CHECK_EQ(stretch_tablet.h, 1536);

    const auto pip_4k = clamp_display_rect(1440, 810, 440, 248, 3840, 2160);
    CHECK(!pip_4k.fullscreen);
    CHECK_EQ(pip_4k.x, 2880);
    CHECK_EQ(pip_4k.y, 1620);
    CHECK_EQ(pip_4k.w, 880);
    CHECK_EQ(pip_4k.h, 496);

    // 2400x1080 phone PiP: exact 16:9 logical viewport mapping regardless of Fit vs Stretch mode.
    const auto pip_phone_fit = clamp_display_rect(100, 50, 480, 270, 2400, 1080, VideoAspectMode::Fit);
    const auto pip_phone_stretch = clamp_display_rect(100, 50, 480, 270, 2400, 1080, VideoAspectMode::Stretch);
    CHECK(!pip_phone_fit.fullscreen);
    CHECK_EQ(pip_phone_fit.x, 340);
    CHECK_EQ(pip_phone_fit.y, 50);
    CHECK_EQ(pip_phone_fit.w, 480);
    CHECK_EQ(pip_phone_fit.h, 270);
    CHECK(!pip_phone_stretch.fullscreen);
    CHECK_EQ(pip_phone_stretch.x, pip_phone_fit.x);
    CHECK_EQ(pip_phone_stretch.y, pip_phone_fit.y);
    CHECK_EQ(pip_phone_stretch.w, pip_phone_fit.w);
    CHECK_EQ(pip_phone_stretch.h, pip_phone_fit.h);

    // 4:3 tablet PiP: invariant across Fit vs Stretch mode.
    const auto pip_tablet_fit = clamp_display_rect(1440, 810, 440, 248, 2048, 1536, VideoAspectMode::Fit);
    const auto pip_tablet_stretch = clamp_display_rect(1440, 810, 440, 248, 2048, 1536, VideoAspectMode::Stretch);
    CHECK(!pip_tablet_fit.fullscreen);
    CHECK_EQ(pip_tablet_stretch.x, pip_tablet_fit.x);
    CHECK_EQ(pip_tablet_stretch.y, pip_tablet_fit.y);
    CHECK_EQ(pip_tablet_stretch.w, pip_tablet_fit.w);
    CHECK_EQ(pip_tablet_stretch.h, pip_tablet_fit.h);

    const auto clamped = clamp_display_rect(-50, 1000, 500, 300, 1920, 1080);
    CHECK(clamped.x >= 0 && clamped.y >= 0);
    CHECK(clamped.x + clamped.w <= 1920);
    CHECK(clamped.y + clamped.h <= 1080);

    // Policy state machine: surface gating, CSD configure, epoch drop, background, recovery.
    MediaCodecSinkPolicy p;
    p.set_video_info(1920, 1080, 60);
    CHECK(!p.surface_ready());
    CHECK(p.offer_video(0, true, 1000, csd).decision == MediaCodecVideoDecision::DropNoSurface);
    CHECK_EQ(p.video_dropped_no_surface(), uint64_t{1});

    p.set_surface_ready(true);
    CHECK(p.take_keyframe_request());

    // Delta before first configured keyframe is dropped and re-arms keyframe request.
    CHECK(p.offer_video(0, false, 1000, {}).decision == MediaCodecVideoDecision::DropGate);
    CHECK_EQ(p.video_dropped_gate(), uint64_t{1});
    CHECK(p.take_keyframe_request());

    // Keyframe without CSD cannot configure decoder yet.
    CHECK(p.offer_video(0, true, 1000, {}).decision == MediaCodecVideoDecision::DropGate);

    // Keyframe with valid CSD triggers NeedConfigure without prematurely clearing await_keyframe
    // or incrementing video_fed before queueInputBuffer succeeds.
    const auto first = p.offer_video(0, true, 1000, csd);
    CHECK(first.decision == MediaCodecVideoDecision::NeedConfigure);
    CHECK_EQ(first.pts_us, int64_t{0});
    CHECK(p.awaiting_keyframe());
    CHECK_EQ(p.video_fed(), uint64_t{0});
    p.note_decoder_configured(csd);
    CHECK(p.decoder_configured());
    CHECK(p.awaiting_keyframe());
    // TRY_AGAIN_LATER on that first IDR drops it, keeps await_keyframe, and arms a keyframe request.
    p.note_video_input_dropped();
    CHECK(p.awaiting_keyframe());
    CHECK_EQ(p.video_fed(), uint64_t{0});
    CHECK_EQ(p.video_dropped_input(), uint64_t{1});
    CHECK(p.take_keyframe_request());
    CHECK(p.offer_video(0, false, 1500, {}).decision == MediaCodecVideoDecision::DropGate);
    CHECK(p.take_keyframe_request());
    // Retried IDR that succeeds queueInputBuffer commits note_video_fed().
    const auto retry_idr = p.offer_video(0, true, 2500, csd);
    CHECK(retry_idr.decision == MediaCodecVideoDecision::Accept);
    CHECK_EQ(retry_idr.pts_us, int64_t{16667});
    p.note_video_fed();
    CHECK(!p.awaiting_keyframe());
    CHECK_EQ(p.video_fed(), uint64_t{1});

    // Subsequent delta accepted with RTP-derived monotonic PTS (1500 ticks @ 90kHz = 16667 us).
    const auto second = p.offer_video(0, false, 4000, {});
    CHECK(second.decision == MediaCodecVideoDecision::Accept);
    CHECK_EQ(second.pts_us, int64_t{33334});
    p.note_video_fed();
    CHECK_EQ(p.video_fed(), uint64_t{2});

    // TRY_AGAIN_LATER mid-stream on a delta frame re-arms await_keyframe and keyframe request
    // instead of silently corrupting the H.264 reference chain.
    const auto third = p.offer_video(0, false, 4500, {});
    CHECK(third.decision == MediaCodecVideoDecision::Accept);
    p.note_video_input_dropped();
    CHECK(p.awaiting_keyframe());
    CHECK_EQ(p.video_fed(), uint64_t{2});
    CHECK_EQ(p.video_dropped_input(), uint64_t{2});
    CHECK(p.take_keyframe_request());
    CHECK(p.offer_video(0, false, 5000, {}).decision == MediaCodecVideoDecision::DropGate);
    CHECK(p.take_keyframe_request());

    // Changed SPS/PPS on a new keyframe requests reconfiguration.
    H264Csd csd2 = csd;
    csd2.sps.back() ^= 0x01;
    const auto reconf = p.offer_video(0, true, 5500, csd2);
    CHECK(reconf.decision == MediaCodecVideoDecision::NeedConfigure);
    CHECK(reconf.csd_changed);
    p.note_decoder_configured(csd2);
    p.note_video_fed();

    // Stale pause epoch is rejected and requires a fresh keyframe on the new epoch.
    p.set_feed_epoch(4);
    CHECK(p.offer_video(0, true, 5500, csd2).decision == MediaCodecVideoDecision::DropEpoch);
    CHECK_EQ(p.video_dropped_epoch(), uint64_t{1});
    CHECK(p.offer_video(4, false, 5500, {}).decision == MediaCodecVideoDecision::DropGate);
    CHECK(p.offer_video(4, true, 5500, csd2).decision == MediaCodecVideoDecision::Accept);
    p.note_video_fed();

    // Surface replacement without surfaceDestroyed forces decoder reconfigure + keyframe request.
    p.note_surface_replaced();
    CHECK(p.surface_ready());
    CHECK(!p.decoder_configured());
    CHECK(p.awaiting_keyframe());
    CHECK(p.take_keyframe_request());
    CHECK(p.offer_video(4, false, 6000, {}).decision == MediaCodecVideoDecision::DropGate);
    CHECK(p.offer_video(4, true, 6500, csd2).decision == MediaCodecVideoDecision::NeedConfigure);
    p.note_decoder_configured(csd2);
    p.note_video_fed();

    // Background stop + unconfigure drops frames, schedules audio reset on resume only, and
    // reconfigures cleanly on resume.
    CHECK(!p.audio_reset_pending());
    p.set_background(true);
    p.note_decoder_unconfigured();
    CHECK(!p.decoder_configured());
    CHECK(!p.audio_reset_pending());
    CHECK(p.offer_video(4, true, 7000, csd2).decision == MediaCodecVideoDecision::DropBackground);
    CHECK(!p.take_keyframe_request());
    p.set_background(false);
    CHECK(p.take_keyframe_request());
    CHECK(p.audio_reset_pending());
    CHECK(p.take_audio_reset_pending());
    CHECK(!p.take_audio_reset_pending());
    CHECK(p.offer_video(4, false, 7500, {}).decision == MediaCodecVideoDecision::DropGate);
    CHECK(p.offer_video(4, true, 8000, csd2).decision == MediaCodecVideoDecision::NeedConfigure);
    p.note_decoder_configured(csd2);
    p.note_video_fed();

    // Audio queue policy honors 20 ms / 40 ms / 200 ms targets, drops incoming on moderate bursts
    // instead of flushing, and clears only on catastrophic backlog.
    CHECK_EQ(clamp_audio_target_ms(5), 20);
    CHECK_EQ(clamp_audio_target_ms(20), 20);
    CHECK_EQ(clamp_audio_target_ms(40), 40);
    CHECK_EQ(clamp_audio_target_ms(200), 200);
    CHECK_EQ(clamp_audio_target_ms(500), 200);
    const auto th20 = audio_queue_thresholds(20);
    CHECK_EQ(th20.target_bytes, uint32_t{20 * 192});
    CHECK_EQ(th20.drop_watermark_bytes, uint32_t{100 * 192});
    CHECK_EQ(th20.clear_backlog_bytes, uint32_t{260 * 192});
    CHECK(classify_audio_queue(40 * 192, 20) == AudioQueueDecision::Queue);
    // A normal Wi-Fi burst (several 20 ms packets) must queue, not hard-drop PCM.
    CHECK(classify_audio_queue(60 * 192, 20) == AudioQueueDecision::Queue);
    CHECK(classify_audio_queue(100 * 192, 20) == AudioQueueDecision::Queue);
    CHECK(classify_audio_queue(101 * 192, 20) == AudioQueueDecision::DropIncoming);
    CHECK(classify_audio_queue(260 * 192, 20) == AudioQueueDecision::DropIncoming);
    CHECK(classify_audio_queue(261 * 192, 20) == AudioQueueDecision::ClearAndQueue);
    const auto th40 = audio_queue_thresholds(40);
    CHECK_EQ(th40.target_bytes, uint32_t{40 * 192});
    CHECK_EQ(th40.drop_watermark_bytes, uint32_t{120 * 192});
    CHECK_EQ(th40.clear_backlog_bytes, uint32_t{260 * 192});
    CHECK(classify_audio_queue(120 * 192, 40) == AudioQueueDecision::Queue);
    CHECK(classify_audio_queue(121 * 192, 40) == AudioQueueDecision::DropIncoming);
    CHECK(classify_audio_queue(261 * 192, 40) == AudioQueueDecision::ClearAndQueue);
    CHECK_EQ(audio_queue_thresholds(60).drop_watermark_bytes, uint32_t{140 * 192});
    // 80 ms is where target + 80 meets 2x target; above it the 2x rule takes over.
    CHECK_EQ(audio_queue_thresholds(80).drop_watermark_bytes, uint32_t{160 * 192});
    CHECK_EQ(audio_queue_thresholds(80).clear_backlog_bytes, uint32_t{280 * 192});
    CHECK_EQ(audio_queue_thresholds(100).drop_watermark_bytes, uint32_t{200 * 192});
    CHECK_EQ(audio_queue_thresholds(100).clear_backlog_bytes, uint32_t{320 * 192});
    const auto th200 = audio_queue_thresholds(200);
    CHECK_EQ(th200.drop_watermark_bytes, uint32_t{400 * 192});
    CHECK_EQ(th200.clear_backlog_bytes, uint32_t{600 * 192});
    CHECK(classify_audio_queue(400 * 192, 200) == AudioQueueDecision::Queue);
    CHECK(classify_audio_queue(401 * 192, 200) == AudioQueueDecision::DropIncoming);
    CHECK(classify_audio_queue(600 * 192, 200) == AudioQueueDecision::DropIncoming);
    CHECK(classify_audio_queue(601 * 192, 200) == AudioQueueDecision::ClearAndQueue);

    // Prefill: paused device starts only once min(target, 100 ms) of PCM is queued.
    CHECK_EQ(audio_prefill_bytes(20), uint32_t{20 * 192});
    CHECK_EQ(audio_prefill_bytes(40), uint32_t{40 * 192});
    CHECK_EQ(audio_prefill_bytes(60), uint32_t{60 * 192});
    CHECK_EQ(audio_prefill_bytes(80), uint32_t{80 * 192});
    CHECK_EQ(audio_prefill_bytes(100), uint32_t{100 * 192});
    CHECK_EQ(audio_prefill_bytes(200), uint32_t{100 * 192});
    CHECK(!audio_prefill_reached(60 * 192 - 1, 60));
    CHECK(audio_prefill_reached(60 * 192, 60));
    CHECK(!audio_prefill_reached(40 * 192, 100));
    CHECK(!audio_prefill_reached(0, 40));
    CHECK(!audio_prefill_reached(40 * 192 - 1, 40));
    CHECK(audio_prefill_reached(40 * 192, 40));
    CHECK(audio_prefill_reached(20 * 192, 20));
    CHECK(!audio_prefill_reached(20 * 192 - 1, 20));
    CHECK(!audio_prefill_reached(1000, 40, 0, 2));

    // HDMI-sized SDL device buffers (have.size): prefill sits one 20 ms Opus frame above the device
    // buffer, so the SDL callback never zero-pads, and 0 < prefill < drop < clear always holds.
    {
        const uint32_t hdmi80 = 80 * 192;    // 15360 B
        const uint32_t hdmi120 = 120 * 192;  // 23040 B
        CHECK_EQ(audio_prefill_bytes(40, 48000, 2, hdmi80), uint32_t{100 * 192});
        CHECK_EQ(audio_prefill_bytes(40, 48000, 2, hdmi120), uint32_t{140 * 192});
        CHECK(!audio_prefill_reached(40 * 192, 40, 48000, 2, hdmi80));
        CHECK(!audio_prefill_reached(100 * 192 - 1, 40, 48000, 2, hdmi80));
        CHECK(audio_prefill_reached(100 * 192, 40, 48000, 2, hdmi80));
        CHECK(!audio_prefill_reached(120 * 192, 40, 48000, 2, hdmi120));
        CHECK(audio_prefill_reached(140 * 192, 40, 48000, 2, hdmi120));
        // A small device buffer never lowers the user's prefill target.
        CHECK_EQ(audio_prefill_bytes(100, 48000, 2, 480 * 4), uint32_t{100 * 192});
        for (const uint32_t dev : {0u, 1920u, hdmi80, hdmi120, 1000000u}) {
            for (const int ms : {20, 40, 60, 80, 100, 200}) {
                const auto th = audio_queue_thresholds(ms, 48000, 2, dev);
                CHECK(th.prefill_bytes > 0);
                CHECK(th.prefill_bytes < th.drop_watermark_bytes);
                CHECK(th.drop_watermark_bytes < th.clear_backlog_bytes);
            }
        }
        // PCM queued up to the prefill point must not be dropped or cleared.
        CHECK(classify_audio_queue(140 * 192, 40, 48000, 2, hdmi120) == AudioQueueDecision::Queue);
        CHECK(classify_audio_queue(220 * 192, 40, 48000, 2, hdmi120) == AudioQueueDecision::Queue);
        CHECK(classify_audio_queue(221 * 192, 40, 48000, 2, hdmi120) == AudioQueueDecision::DropIncoming);
        CHECK(classify_audio_queue(341 * 192, 40, 48000, 2, hdmi120) == AudioQueueDecision::ClearAndQueue);
        // Huge/broken device buffer is capped at 300 ms + one 20 ms frame without overflow.
        const auto huge = audio_queue_thresholds(40, 48000, 2, 1000000);
        CHECK_EQ(huge.prefill_bytes, uint32_t{320 * 192});
        CHECK_EQ(huge.drop_watermark_bytes, uint32_t{400 * 192});
        CHECK_EQ(huge.clear_backlog_bytes, uint32_t{520 * 192});
        const auto max_dev = audio_queue_thresholds(200, 48000, 2, 0xFFFFFFFFu);
        CHECK_EQ(max_dev.prefill_bytes, uint32_t{320 * 192});
        CHECK_EQ(max_dev.drop_watermark_bytes, uint32_t{400 * 192});
        CHECK_EQ(max_dev.clear_backlog_bytes, uint32_t{600 * 192});
    }

    // Fade-in: first frame silent, linear ramp, frames past the ramp untouched.
    {
        std::vector<int16_t> pcm(480 * 2, 10000);
        apply_pcm_fade_in(pcm.data(), 480, 2);
        CHECK_EQ(pcm[0], int16_t{0});
        CHECK_EQ(pcm[1], int16_t{0});
        CHECK(pcm[2] > 0 && pcm[2] < 200);
        CHECK(pcm[2 * 143] > 9000 && pcm[2 * 143] < 10000);
        CHECK_EQ(pcm[2 * 144], int16_t{10000});
        CHECK_EQ(pcm[2 * 479 + 1], int16_t{10000});
        for (int f = 1; f < 144; ++f) CHECK(pcm[2 * f] >= pcm[2 * (f - 1)]);
        std::vector<int16_t> shorter(10 * 2, -8000);
        apply_pcm_fade_in(shorter.data(), 10, 2);
        CHECK_EQ(shorter[0], int16_t{0});
        CHECK(shorter[2 * 9] < 0);
        apply_pcm_fade_in(nullptr, 10, 2);

        // Extreme samples ramp without overflow and zero frames touch nothing.
        std::vector<int16_t> loud(200 * 2, std::numeric_limits<int16_t>::min());
        apply_pcm_fade_in(loud.data(), 200, 2);
        CHECK_EQ(loud[0], int16_t{0});
        CHECK(loud[2 * 143] < 0 && loud[2 * 143] > std::numeric_limits<int16_t>::min());
        CHECK_EQ(loud[2 * 144], std::numeric_limits<int16_t>::min());
        std::vector<int16_t> untouched(4, 1234);
        apply_pcm_fade_in(untouched.data(), 0, 2);
        CHECK_EQ(untouched[0], int16_t{1234});
        CHECK_EQ(untouched[3], int16_t{1234});
    }

    // Sustained DropIncoming streak requires BOTH >= kMaxConsecutiveAudioDrops AND elapsed
    // wall-clock duration >= max(100 ms, 2 * device_buffer_ms) before escalating to ClearAndQueue.
    {
        CHECK_EQ(audio_drop_escalation_min_ms(0), 100);
        CHECK_EQ(audio_drop_escalation_min_ms(10 * 192), 100);
        CHECK_EQ(audio_drop_escalation_min_ms(80 * 192), 160);
        CHECK_EQ(audio_drop_escalation_min_ms(120 * 192), 240);
        CHECK_EQ(audio_drop_escalation_min_ms(160 * 192), 320);
        // Broken HAL buffer > 300 ms caps escalation window at 2 * 300 ms = 600 ms.
        CHECK_EQ(audio_drop_escalation_min_ms(1000000u), 600);

        MediaCodecSinkPolicy ap;
        const uint32_t drop_q = audio_queue_thresholds(40).drop_watermark_bytes + 1;
        const uint32_t ok_q = audio_queue_thresholds(40).target_bytes;
        const uint32_t clear_q = audio_queue_thresholds(40).clear_backlog_bytes + 1;
        static_assert(MediaCodecSinkPolicy::kMaxConsecutiveAudioDrops == 3,
                      "test assumes 3-frame minimum count alongside wall-clock gate");

        // Burst of 5 packets inside 4 ms (< 100 ms) must NOT falsely escalate to ClearAndQueue.
        for (int i = 0; i < 5; ++i) {
            CHECK(ap.classify_audio_queue_step(drop_q, 40, 1000 + i) == AudioQueueDecision::DropIncoming);
        }
        CHECK_EQ(ap.consecutive_audio_drops(), 5);
        // Still blocked at +99 ms, escalates at +100 ms.
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 1099) == AudioQueueDecision::DropIncoming);
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 1100) == AudioQueueDecision::ClearAndQueue);
        CHECK_EQ(ap.consecutive_audio_drops(), 0);

        // Large 120 ms AudioTrack device buffer requires 240 ms wall-clock duration:
        // 3 packets over 60 ms (one pull period) must NEVER trigger ClearAndQueue.
        const uint32_t dev120 = 120 * 192;
        const uint32_t drop_q120 = audio_queue_thresholds(40, 48000, 2, dev120).drop_watermark_bytes + 1;
        CHECK(ap.classify_audio_queue_step(drop_q120, 40, 2000, 48000, 2, dev120) ==
              AudioQueueDecision::DropIncoming);
        CHECK(ap.classify_audio_queue_step(drop_q120, 40, 2020, 48000, 2, dev120) ==
              AudioQueueDecision::DropIncoming);
        CHECK(ap.classify_audio_queue_step(drop_q120, 40, 2040, 48000, 2, dev120) ==
              AudioQueueDecision::DropIncoming);
        CHECK(ap.classify_audio_queue_step(drop_q120, 40, 2239, 48000, 2, dev120) ==
              AudioQueueDecision::DropIncoming);
        CHECK(ap.classify_audio_queue_step(drop_q120, 40, 2240, 48000, 2, dev120) ==
              AudioQueueDecision::ClearAndQueue);
        CHECK_EQ(ap.consecutive_audio_drops(), 0);

        // Only 2 drops spanning 500 ms must NOT escalate (count gate still applies).
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 3000) == AudioQueueDecision::DropIncoming);
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 3500) == AudioQueueDecision::DropIncoming);
        CHECK_EQ(ap.consecutive_audio_drops(), 2);
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 3520) == AudioQueueDecision::ClearAndQueue);
        CHECK_EQ(ap.consecutive_audio_drops(), 0);

        // Queue resets streak & timestamp.
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 4000) == AudioQueueDecision::DropIncoming);
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 4050) == AudioQueueDecision::DropIncoming);
        CHECK(ap.classify_audio_queue_step(ok_q, 40, 4060) == AudioQueueDecision::Queue);
        CHECK_EQ(ap.consecutive_audio_drops(), 0);
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 4200) == AudioQueueDecision::DropIncoming);
        CHECK_EQ(ap.consecutive_audio_drops(), 1);

        // Direct ClearAndQueue resets streak.
        CHECK(ap.classify_audio_queue_step(clear_q, 40, 4220) == AudioQueueDecision::ClearAndQueue);
        CHECK_EQ(ap.consecutive_audio_drops(), 0);

        // set_background() resets streak.
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 5000) == AudioQueueDecision::DropIncoming);
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 5050) == AudioQueueDecision::DropIncoming);
        ap.set_background(true);
        CHECK_EQ(ap.consecutive_audio_drops(), 0);
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 5200) == AudioQueueDecision::DropIncoming);
        ap.set_background(false);
        CHECK_EQ(ap.consecutive_audio_drops(), 0);

        // set_feed_epoch() resets streak.
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 6000) == AudioQueueDecision::DropIncoming);
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 6050) == AudioQueueDecision::DropIncoming);
        ap.set_feed_epoch(2);
        CHECK_EQ(ap.consecutive_audio_drops(), 0);
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 6200) == AudioQueueDecision::DropIncoming);
        ap.reset_audio_drop_streak();
        CHECK_EQ(ap.consecutive_audio_drops(), 0);

        // reset() resets streak.
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 7000) == AudioQueueDecision::DropIncoming);
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 7050) == AudioQueueDecision::DropIncoming);
        ap.reset();
        CHECK_EQ(ap.consecutive_audio_drops(), 0);
        CHECK(ap.classify_audio_queue_step(drop_q, 40, 7200) == AudioQueueDecision::DropIncoming);
    }

    // Unpaused ClearAndQueue contract: never pause an already-running audio device on clear.
    {
        const auto running_clear = audio_queue_recovery_action(AudioQueueDecision::ClearAndQueue, false);
        CHECK(running_clear.clear_queue);
        CHECK(!running_clear.pause_device);
        CHECK(!running_clear.next_paused);
        CHECK(running_clear.arm_fade_in);
        CHECK(running_clear.queue_packet);

        const auto paused_clear = audio_queue_recovery_action(AudioQueueDecision::ClearAndQueue, true);
        CHECK(paused_clear.clear_queue);
        CHECK(!paused_clear.pause_device);
        CHECK(paused_clear.next_paused);
        CHECK(paused_clear.arm_fade_in);
        CHECK(paused_clear.queue_packet);

        const auto drop_act = audio_queue_recovery_action(AudioQueueDecision::DropIncoming, false);
        CHECK(!drop_act.clear_queue);
        CHECK(!drop_act.pause_device);
        CHECK(!drop_act.next_paused);
        CHECK(drop_act.arm_fade_in);
        CHECK(!drop_act.queue_packet);

        const auto queue_act = audio_queue_recovery_action(AudioQueueDecision::Queue, false);
        CHECK(!queue_act.clear_queue);
        CHECK(!queue_act.pause_device);
        CHECK(!queue_act.next_paused);
        CHECK(!queue_act.arm_fade_in);
        CHECK(queue_act.queue_packet);
    }

    // Gentle drift-shedding: activates only in (drift_shed_watermark_bytes, drop_watermark_bytes],
    // sheds bounded ~1.5%-3.1% of 960 frames, and decimates linearly without endpoint clicks.
    {
        const uint32_t dev100 = 100 * 192;
        const auto th = audio_queue_thresholds(40, 48000, 2, dev100);
        CHECK_EQ(th.prefill_bytes, uint32_t{120 * 192});
        CHECK_EQ(th.drift_shed_watermark_bytes, uint32_t{160 * 192});
        CHECK_EQ(th.drop_watermark_bytes, uint32_t{200 * 192});
        CHECK_EQ(audio_drift_shed_frames(th.prefill_bytes, 960, 40, 48000, 2, dev100), 0);
        CHECK_EQ(audio_drift_shed_frames(th.drift_shed_watermark_bytes, 960, 40, 48000, 2, dev100), 0);
        const int low_shed =
            audio_drift_shed_frames(th.drift_shed_watermark_bytes + 1, 960, 40, 48000, 2, dev100);
        const int mid_shed = audio_drift_shed_frames(
            (th.drift_shed_watermark_bytes + th.drop_watermark_bytes) / 2, 960, 40, 48000, 2, dev100);
        const int high_shed =
            audio_drift_shed_frames(th.drop_watermark_bytes, 960, 40, 48000, 2, dev100);
        CHECK(low_shed >= 15 && low_shed <= 30);
        CHECK(mid_shed >= low_shed && mid_shed <= high_shed);
        CHECK(high_shed >= 24 && high_shed <= 32);
        CHECK_EQ(audio_drift_shed_frames(th.drop_watermark_bytes + 1, 960, 40, 48000, 2, dev100), 0);
        CHECK_EQ(audio_drift_shed_frames(th.drop_watermark_bytes, 32, 40, 48000, 2, dev100), 0);

        // Linear decimation preserves endpoints, constant DC (including extremes), and smooth ramp/sine.
        std::vector<int16_t> dc(960 * 2, std::numeric_limits<int16_t>::min());
        std::vector<int16_t> dc_out(936 * 2, 0);
        CHECK_EQ(decimate_pcm_linear(dc.data(), 960, 2, 936, dc_out.data()), 936);
        for (int16_t s : dc_out) CHECK_EQ(s, std::numeric_limits<int16_t>::min());

        std::vector<int16_t> sine(960 * 2, 0);
        for (int f = 0; f < 960; ++f) {
            const double angle = 2.0 * 3.14159265358979323846 * 440.0 * static_cast<double>(f) / 48000.0;
            sine[static_cast<size_t>(f) * 2] = static_cast<int16_t>(std::lround(std::sin(angle) * 20000.0));
            sine[static_cast<size_t>(f) * 2 + 1] =
                static_cast<int16_t>(std::lround(std::cos(angle) * 15000.0));
        }
        std::vector<int16_t> dec(936 * 2, 0);
        CHECK_EQ(decimate_pcm_linear(sine.data(), 960, 2, 936, dec.data()), 936);
        CHECK_EQ(dec[0], sine[0]);
        CHECK_EQ(dec[1], sine[1]);
        CHECK_EQ(dec[935 * 2], sine[959 * 2]);
        CHECK_EQ(dec[935 * 2 + 1], sine[959 * 2 + 1]);
        // Adjacent sample delta stays bounded (440 Hz @ 48 kHz max step ~1180; no spikes/clicks).
        for (int f = 1; f < 936; ++f) {
            const int diff_l = std::abs(static_cast<int>(dec[static_cast<size_t>(f) * 2]) -
                                        static_cast<int>(dec[static_cast<size_t>(f - 1) * 2]));
            const int diff_r = std::abs(static_cast<int>(dec[static_cast<size_t>(f) * 2 + 1]) -
                                        static_cast<int>(dec[static_cast<size_t>(f - 1) * 2 + 1]));
            CHECK(diff_l <= 1400);
            CHECK(diff_r <= 1100);
        }
    }

    // Transient output-error recovery resets consecutive errors only after a rendered frame.
    CHECK(p.note_decoder_error());
    CHECK_EQ(p.consecutive_errors(), 1);
    CHECK(p.take_keyframe_request());
    CHECK(p.offer_video(4, true, 9000, csd2).decision == MediaCodecVideoDecision::NeedConfigure);
    p.note_decoder_configured(csd2);
    CHECK_EQ(p.consecutive_errors(), 1);
    p.note_video_success();
    CHECK_EQ(p.consecutive_errors(), 0);

    // Repeated output errors across reconfigures without rendered frames reach fatal cleanly.
    for (int i = 0; i < MediaCodecSinkPolicy::kMaxConsecutiveErrors - 1; ++i) {
        CHECK(p.note_decoder_error());
        CHECK(!p.fatal());
        CHECK(p.take_keyframe_request());
        CHECK(p.offer_video(4, true, static_cast<uint32_t>(10000 + i * 1500), csd2).decision ==
              MediaCodecVideoDecision::NeedConfigure);
        p.note_decoder_configured(csd2);
    }
    CHECK(!p.note_decoder_error());
    CHECK(p.fatal());
    CHECK(!p.take_keyframe_request());

    // Staged AMediaCodec_configure() fallback tiers and low-latency session memory by API level.
    CHECK_EQ(kMediaCodecLowLatencyMinApi, 30);
    CHECK(std::string(kMediaCodecKeyLowLatency) == "low-latency");
    CHECK(!mediacodec_should_request_low_latency(21));
    CHECK(!mediacodec_should_request_low_latency(29));
    CHECK(mediacodec_should_request_low_latency(30));
    CHECK(mediacodec_should_request_low_latency(36));
    CHECK(!mediacodec_should_request_low_latency(30, true));
    CHECK(!mediacodec_should_request_low_latency(36, true));

    const auto tiers36 = mediacodec_configure_attempts(36);
    CHECK_EQ(tiers36.size(), size_t{3});
    CHECK(tiers36[0].set_max_input_size && tiers36[0].set_low_latency);
    CHECK(tiers36[1].set_max_input_size && !tiers36[1].set_low_latency);
    CHECK(!tiers36[2].set_max_input_size && !tiers36[2].set_low_latency);

    const auto tiers36_no_ll = mediacodec_configure_attempts(36, true);
    CHECK_EQ(tiers36_no_ll.size(), size_t{2});
    CHECK(tiers36_no_ll[0].set_max_input_size && !tiers36_no_ll[0].set_low_latency);
    CHECK(!tiers36_no_ll[1].set_max_input_size && !tiers36_no_ll[1].set_low_latency);

    const auto tiers30 = mediacodec_configure_attempts(30);
    CHECK_EQ(tiers30.size(), size_t{3});
    CHECK(tiers30[0].set_low_latency);

    const auto tiers29 = mediacodec_configure_attempts(29);
    CHECK_EQ(tiers29.size(), size_t{2});
    CHECK(tiers29[0].set_max_input_size && !tiers29[0].set_low_latency);
    CHECK(!tiers29[1].set_max_input_size && !tiers29[1].set_low_latency);

    const auto tiers21 = mediacodec_configure_attempts(21);
    CHECK_EQ(tiers21.size(), size_t{2});
    CHECK(!tiers21[0].set_low_latency && !tiers21[1].set_low_latency);

    // Stateful low-latency session fallback: transient all-tier failures (started_codec == nullptr)
    // must NOT disable low-latency, while a vendor rejection followed by a successful fallback tier
    // remembers low_latency_unsupported for the session until policy.reset().
    {
        MediaCodecSinkPolicy ll;
        CHECK(!ll.low_latency_unsupported());
        CHECK(ll.should_request_low_latency(34));
        CHECK(!ll.should_request_low_latency(29));
        CHECK_EQ(ll.configure_attempts(34).size(), size_t{3});

        // Transient all-tier failure (e.g. SurfaceView abandoned mid-configure during orientation lock):
        // low-latency tier failed AND fallback tiers also failed (configure_succeeded == false).
        // Must NOT latch low_latency_unsupported_; next configure still attempts low-latency first.
        ll.note_low_latency_configure_outcome(34, false, false, true);
        CHECK(!ll.low_latency_unsupported());
        CHECK(ll.should_request_low_latency(34));
        const auto retry_tiers = ll.configure_attempts(34);
        CHECK_EQ(retry_tiers.size(), size_t{3});
        CHECK(retry_tiers[0].set_low_latency);

        // Happy path on API 34 after surface recovers: low-latency active.
        const auto active_st = ll.note_low_latency_configure_outcome(34, true, true, false);
        CHECK(active_st == LowLatencyDecodeStatus::Active);
        CHECK(ll.low_latency_status() == LowLatencyDecodeStatus::Active);
        CHECK(std::string(low_latency_status_name(active_st)) == "active");
        CHECK(!ll.low_latency_unsupported());

        // Quirky vendor decoder fails configure with low-latency=1 and succeeds on non-low-latency tier.
        const auto fb_st = ll.note_low_latency_configure_outcome(34, true, false, true);
        CHECK(fb_st == LowLatencyDecodeStatus::FallbackAfterError);
        CHECK(std::string(low_latency_status_name(fb_st)) == "fallback_after_error");
        CHECK(ll.low_latency_unsupported());
        CHECK(!ll.should_request_low_latency(34));
        const auto fallback_tiers = ll.configure_attempts(34);
        CHECK_EQ(fallback_tiers.size(), size_t{2});
        CHECK(!fallback_tiers[0].set_low_latency && !fallback_tiers[1].set_low_latency);

        // Subsequent reconfigure in the same session skips low-latency without retrying it.
        const auto skip_st = ll.note_low_latency_configure_outcome(34, true, false, false);
        CHECK(skip_st == LowLatencyDecodeStatus::SkippedUnsupported);
        CHECK(std::string(low_latency_status_name(skip_st)) == "skipped_unsupported");
        CHECK_EQ(ll.configure_attempts(34).size(), size_t{2});

        // New session resets low-latency unsupported memory.
        ll.reset();
        CHECK(!ll.low_latency_unsupported());
        CHECK(ll.should_request_low_latency(34));
        CHECK_EQ(ll.configure_attempts(34).size(), size_t{3});

        // API < 30 reports SkippedApiTooLow and never marks low_latency_unsupported.
        const auto api29_st = ll.note_low_latency_configure_outcome(29, true, false, false);
        CHECK(api29_st == LowLatencyDecodeStatus::SkippedApiTooLow);
        CHECK(std::string(low_latency_status_name(api29_st)) == "skipped_api_lt_30");
        CHECK(!ll.low_latency_unsupported());
    }

    // AMediaCodec_dequeueInputBuffer() error classification: only TRY_AGAIN_LATER is transient.
    CHECK(classify_dequeue_input_result(0) == DequeueInputResult::BufferReady);
    CHECK(classify_dequeue_input_result(7) == DequeueInputResult::BufferReady);
    CHECK(classify_dequeue_input_result(-1) == DequeueInputResult::TryAgainLater);
    CHECK(classify_dequeue_input_result(-2) == DequeueInputResult::Error);
    CHECK(classify_dequeue_input_result(-10000) == DequeueInputResult::Error);
    CHECK(classify_dequeue_input_result(-10003) == DequeueInputResult::Error);
}

static std::string tcp_exchange(uint16_t port, const std::string &payload) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return {};
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return {};
    }
    size_t sent = 0;
    while (sent < payload.size()) {
        const ssize_t w = ::send(fd, payload.data() + sent, payload.size() - sent, 0);
        if (w <= 0) break;
        sent += static_cast<size_t>(w);
    }
    const bool is_http = payload.rfind("GET ", 0) == 0 || payload.rfind("POST ", 0) == 0 ||
                         payload.rfind("HEAD ", 0) == 0 || payload.rfind("OPTIONS ", 0) == 0;
    std::string out;
    char buf[4096];
    while (true) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
        if (!is_http && out.find('\n') != std::string::npos) break;
    }
    ::close(fd);
    return out;
}

static void test_debug_bridge() {
    const std::string sock = "/tmp/xc-android-bridge-test-" + std::to_string(getpid()) + ".sock";
    diagnostics::LocalDiagnosticsOptions opts;
    opts.socket_path = sock;
    diagnostics::DiagnosticHooks hooks;
    hooks.get_state = []() {
        ports::DiagnosticState st;
        st.screen = "home";
        st.webos_release = "Android TV API 34";
        return st;
    };
    diagnostics::LocalDiagnostics diag(opts, hooks);
    std::string err;
    CHECK(diag.start(&err));

    // Pick a high port unlikely to collide in parallel host test runs.
    const uint16_t port = static_cast<uint16_t>(29847 + (getpid() % 1000));
    AndroidDebugBridge bridge(sock, port);
    CHECK(bridge.start(&err));

    // 1. Raw LocalDiagnostics NDJSON line protocol.
    const std::string ndjson_reply = tcp_exchange(port, "{\"id\":7,\"cmd\":\"ping\"}\n");
    CHECK(ndjson_reply.find("\"id\":7") != std::string::npos);
    CHECK(ndjson_reply.find("\"ok\":true") != std::string::npos);
    CHECK(ndjson_reply.find("\"pong\":true") != std::string::npos);

    // 2. HTTP/1.1 GET /ping -> 200 OK JSON.
    const std::string http_ping = tcp_exchange(port, "GET /ping HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
    CHECK(http_ping.rfind("HTTP/1.1 200 OK\r\n", 0) == 0);
    CHECK(http_ping.find("Content-Type: application/json\r\n") != std::string::npos);
    CHECK(http_ping.find("\"pong\":true") != std::string::npos);

    // 3. HTTP/1.1 GET /state served while main thread pumps LocalDiagnostics::poll().
    std::atomic<bool> done{false};
    std::string http_state;
    std::thread client([&] {
        http_state = tcp_exchange(port, "GET /state HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
        done.store(true);
    });
    while (!done.load()) {
        diag.poll();
        usleep(5000);
    }
    client.join();
    CHECK(http_state.rfind("HTTP/1.1 200 OK\r\n", 0) == 0);
    CHECK(http_state.find("\"screen\":\"home\"") != std::string::npos);
    CHECK(http_state.find("\"ok\":true") != std::string::npos);

    // 4. POST /act and POST /marker with empty {} bodies produce valid JSON (no trailing comma).
    auto post_with_pump = [&](const std::string &req) {
        std::atomic<bool> req_done{false};
        std::string resp;
        std::thread t([&] {
            resp = tcp_exchange(port, req);
            req_done.store(true);
        });
        while (!req_done.load()) {
            diag.poll();
            usleep(5000);
        }
        t.join();
        return resp;
    };

    const std::string empty_act =
        post_with_pump("POST /act HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 2\r\n\r\n{}");
    CHECK(empty_act.rfind("HTTP/1.1 200 OK\r\n", 0) == 0);
    CHECK(empty_act.find("\"invalid_json\"") == std::string::npos);

    const std::string ws_marker =
        post_with_pump("POST /marker HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 5\r\n\r\n{   }");
    CHECK(ws_marker.rfind("HTTP/1.1 200 OK\r\n", 0) == 0);
    CHECK(ws_marker.find("\"invalid_json\"") == std::string::npos);

    // 5. Oversized HTTP request returns 413 Payload Too Large.
    const std::string big_hdr = "GET /state HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Pad: " +
                                std::string(17000, 'a') + "\r\n\r\n";
    const std::string too_large = tcp_exchange(port, big_hdr);
    CHECK(too_large.rfind("HTTP/1.1 413 Payload Too Large\r\n", 0) == 0);
    CHECK(too_large.find("\"frame_too_large\"") != std::string::npos);

    bridge.stop();
    diag.stop();
    ::unlink(sock.c_str());
}

static const TouchControlSpec &find_ctrl(const AndroidTouchGamepad &pad, TouchControlId id) {
    for (const auto &c : pad.controls()) {
        if (c.id == id) return c;
    }
    fprintf(stderr, "FAIL: missing touch control id %d\n", static_cast<int>(id));
    g_fail++;
    return pad.controls()[0];
}

static void test_touch_gamepad() {
    AndroidTouchGamepad pad(16.0f / 9.0f);

    // 1. TV-safe default: starts strictly hidden with zero active state.
    CHECK(pad.visibility() == TouchVisibility::Hidden);
    CHECK(!pad.is_visible());
    CHECK(!pad.has_overlay());
    CHECK_EQ(pad.current_state().buttons, uint16_t{0});
    CHECK_EQ(pad.current_state().lt, uint16_t{0});
    CHECK_EQ(pad.current_state().rt, uint16_t{0});

    // Physical noise while already hidden must not trigger state change or show overlay.
    GamepadState noise{};
    noise.lx = 2000;  // < 25% threshold (8192)
    CHECK(!is_physical_gamepad_active(noise));
    CHECK(!pad.on_physical_gamepad_input(noise));
    CHECK(pad.visibility() == TouchVisibility::Hidden);

    // 2. Layout single-source-of-truth check: circular buttons stay round on 16:9, 20:9 & 4:3.
    for (float aspect : {16.0f / 9.0f, 20.0f / 9.0f, 4.0f / 3.0f}) {
        pad.set_aspect(aspect);
        const int w = static_cast<int>(std::lround(1080.0f * aspect));
        const int h = 1080;
        const auto &a_btn = find_ctrl(pad, TouchControlId::A);
        const TouchPixelRect pr = control_to_pixel_rect(a_btn, w, h);
        CHECK(std::abs(pr.w - pr.h) <= 2);
        const auto &ls = find_ctrl(pad, TouchControlId::LeftStick);
        const auto &rs = find_ctrl(pad, TouchControlId::RightStick);
        CHECK(ls.cx + ls.rx < 0.45f);
        CHECK(rs.cx - rs.rx > 0.55f);
    }
    pad.set_aspect(16.0f / 9.0f);

    // 3. First touchscreen FingerDown while Hidden reveals controls WITHOUT pressing any hidden
    //    button or stick underneath (prevents accidental tap-through from Stream Quick Menu).
    const auto &btn_a = find_ctrl(pad, TouchControlId::A);
    const auto &btn_rt = find_ctrl(pad, TouchControlId::RT);
    const auto &btn_lb = find_ctrl(pad, TouchControlId::LB);
    const auto &btn_lt = find_ctrl(pad, TouchControlId::LT);
    const auto &btn_view = find_ctrl(pad, TouchControlId::View);
    const auto &btn_menu = find_ctrl(pad, TouchControlId::Menu);
    const auto &btn_guide = find_ctrl(pad, TouchControlId::Guide);
    const auto &btn_hide = find_ctrl(pad, TouchControlId::HideToggle);
    const auto &ls = find_ctrl(pad, TouchControlId::LeftStick);
    const auto &rs = find_ctrl(pad, TouchControlId::RightStick);

    // Reveal tap directly over A button while Hidden must NOT press A.
    pad.finger_down(99, btn_a.cx, btn_a.cy);
    CHECK(pad.visibility() == TouchVisibility::Visible);
    CHECK(pad.is_visible());
    CHECK(pad.has_overlay());
    CHECK_EQ(pad.current_state().buttons, uint16_t{0});
    CHECK(!pad.is_control_pressed(TouchControlId::A));
    pad.finger_up(99, btn_a.cx, btn_a.cy);
    CHECK_EQ(pad.current_state().buttons, uint16_t{0});

    // Simultaneous multi-touch once Visible: LeftStick + RightStick + A + RT tracked independently.
    pad.finger_down(1, ls.cx, ls.cy);
    CHECK_EQ(pad.current_state().lx, int16_t{0});
    CHECK_EQ(pad.current_state().ly, int16_t{0});

    // Small wobble inside center deadzone (8%) produces exact zero.
    pad.finger_motion(1, ls.cx + ls.rx * 0.05f, ls.cy - ls.ry * 0.04f);
    CHECK_EQ(pad.current_state().lx, int16_t{0});
    CHECK_EQ(pad.current_state().ly, int16_t{0});

    // Drag left stick far up-right (outside ring): circular clamp, Y up-positive in wire format!
    pad.finger_motion(1, ls.cx + ls.rx * 2.0f, ls.cy - ls.ry * 2.0f);
    const GamepadState ls_clamped = pad.current_state();
    CHECK(ls_clamped.lx > 20000 && ls_clamped.lx < 25000);
    CHECK(ls_clamped.ly > 20000 && ls_clamped.ly < 25000);
    const float ls_mag = std::hypot(static_cast<float>(ls_clamped.lx), static_cast<float>(ls_clamped.ly));
    CHECK(std::fabs(ls_mag - static_cast<float>(PadAxis::kMax)) < 150.0f);
    const auto visuals_clamped = pad.stick_visuals();
    CHECK(visuals_clamped[0].active);
    CHECK(visuals_clamped[0].knob_cx > ls.cx);
    CHECK(visuals_clamped[0].knob_cy < ls.cy);

    // Add RightStick (finger 2), A button (finger 3), and RT trigger (finger 4) simultaneously.
    pad.finger_down(2, rs.cx - rs.rx * 1.5f, rs.cy);
    pad.finger_down(3, btn_a.cx, btn_a.cy);
    pad.finger_down(4, btn_rt.cx, btn_rt.cy);
    pad.finger_down(5, btn_lb.cx, btn_lb.cy);
    pad.finger_down(6, btn_lt.cx, btn_lt.cy);
    pad.finger_down(7, btn_view.cx, btn_view.cy);
    pad.finger_down(8, btn_menu.cx, btn_menu.cy);

    const GamepadState multi = pad.current_state();
    CHECK(multi.lx > 20000);
    CHECK(multi.ly > 20000);
    CHECK_EQ(multi.rx, PadAxis::kMin);
    CHECK_EQ(multi.ry, int16_t{0});
    CHECK((multi.buttons & GamepadButton::kA) != 0);
    CHECK((multi.buttons & GamepadButton::kLB) != 0);
    CHECK((multi.buttons & GamepadButton::kView) != 0);
    CHECK((multi.buttons & GamepadButton::kMenu) != 0);
    CHECK_EQ(multi.rt, PadAxis::kTriggerMax);
    CHECK_EQ(multi.lt, PadAxis::kTriggerMax);

    // Independent release: releasing A leaves sticks & RT & other buttons untouched.
    pad.finger_up(3, btn_a.cx, btn_a.cy);
    const GamepadState after_a_up = pad.current_state();
    CHECK((after_a_up.buttons & GamepadButton::kA) == 0);
    CHECK((after_a_up.buttons & GamepadButton::kLB) != 0);
    CHECK_EQ(after_a_up.rt, PadAxis::kTriggerMax);
    CHECK_EQ(after_a_up.rx, PadAxis::kMin);
    CHECK(after_a_up.lx > 20000);

    // Release remaining fingers cleanly.
    pad.finger_up(1, ls.cx, ls.cy);
    pad.finger_up(2, rs.cx, rs.cy);
    pad.finger_up(4, btn_rt.cx, btn_rt.cy);
    pad.finger_up(5, btn_lb.cx, btn_lb.cy);
    pad.finger_up(6, btn_lt.cx, btn_lt.cy);
    pad.finger_up(7, btn_view.cx, btn_view.cy);
    pad.finger_up(8, btn_menu.cx, btn_menu.cy);
    CHECK_EQ(pad.current_state().buttons, uint16_t{0});
    CHECK_EQ(pad.current_state().lx, int16_t{0});
    CHECK_EQ(pad.current_state().rx, int16_t{0});
    CHECK_EQ(pad.current_state().lt, uint16_t{0});
    CHECK_EQ(pad.current_state().rt, uint16_t{0});

    // 4. Touch Guide button emits GamepadButton::kGuide while held and clears on release
    //    so App's GuideHoldDetector handles tap (Xbox Guide) vs hold (In-Stream menu).
    pad.finger_down(10, btn_guide.cx, btn_guide.cy);
    CHECK(pad.is_control_pressed(TouchControlId::Guide));
    CHECK((pad.current_state().buttons & GamepadButton::kGuide) != 0);
    pad.finger_up(10, btn_guide.cx, btn_guide.cy);
    CHECK(!pad.is_control_pressed(TouchControlId::Guide));
    CHECK((pad.current_state().buttons & GamepadButton::kGuide) == 0);

    // reset() releases a held Guide button cleanly so it cannot stick across pause/exit/menu open.
    pad.finger_down(10, btn_guide.cx, btn_guide.cy);
    CHECK((pad.current_state().buttons & GamepadButton::kGuide) != 0);
    pad.reset();
    CHECK(!pad.is_control_pressed(TouchControlId::Guide));
    CHECK((pad.current_state().buttons & GamepadButton::kGuide) == 0);

    // 5. Collapse (Hide) toggle -> Collapsed subtle handle -> Show handle restores Visible.
    // Virtual slot 0 stays attached (snapshot().visible == true) in both Visible and Collapsed
    // so collapsing does not trigger the Controller Disconnected modal.
    CHECK(pad.snapshot().visible);
    pad.finger_down(11, btn_hide.cx, btn_hide.cy);
    pad.finger_up(11, btn_hide.cx, btn_hide.cy);
    CHECK(pad.visibility() == TouchVisibility::Collapsed);
    CHECK(!pad.is_visible());
    CHECK(pad.has_overlay());
    CHECK(pad.snapshot().visible);
    CHECK_EQ(pad.snapshot().state.buttons, uint16_t{0});

    // Tapping outside the show handle while collapsed does not press controls or expand.
    pad.finger_down(12, btn_a.cx, btn_a.cy);
    pad.finger_up(12, btn_a.cx, btn_a.cy);
    CHECK(pad.visibility() == TouchVisibility::Collapsed);
    CHECK_EQ(pad.current_state().buttons, uint16_t{0});

    // Tapping the top-center show handle restores Visible mode.
    const auto &handle = pad.show_handle();
    pad.finger_down(13, handle.cx, handle.cy);
    pad.finger_up(13, handle.cx, handle.cy);
    CHECK(pad.visibility() == TouchVisibility::Visible);
    CHECK(pad.snapshot().visible);

    // 6. Auto-hide on physical gamepad input (button or stick > 25% or trigger > 25%).
    pad.finger_down(14, btn_a.cx, btn_a.cy);
    CHECK((pad.current_state().buttons & GamepadButton::kA) != 0);

    // Stick below 25% does NOT hide controls.
    GamepadState small_stick{};
    small_stick.rx = 6000;
    CHECK(!pad.on_physical_gamepad_input(small_stick));
    CHECK(pad.is_visible());
    CHECK((pad.current_state().buttons & GamepadButton::kA) != 0);

    // Stick > 25% hides controls and releases held touch button immediately.
    GamepadState real_stick{};
    real_stick.rx = 12000;
    CHECK(pad.on_physical_gamepad_input(real_stick));
    CHECK(pad.visibility() == TouchVisibility::Hidden);
    CHECK(!pad.has_overlay());
    CHECK(!pad.snapshot().visible);
    CHECK_EQ(pad.current_state().buttons, uint16_t{0});

    // Re-appears on next screen touch WITHOUT firing the underlying button on the reveal tap.
    pad.finger_down(15, btn_a.cx, btn_a.cy);
    CHECK(pad.is_visible());
    CHECK_EQ(pad.current_state().buttons, uint16_t{0});
    CHECK(!pad.is_control_pressed(TouchControlId::A));
    pad.finger_up(15, btn_a.cx, btn_a.cy);

    // Once Visible, tapping A presses it normally.
    pad.finger_down(16, btn_a.cx, btn_a.cy);
    CHECK((pad.current_state().buttons & GamepadButton::kA) != 0);

    // reset() releases all held buttons/axes (pause/exit safety) without hiding touch mode.
    pad.reset();
    CHECK(pad.is_visible());
    CHECK_EQ(pad.current_state().buttons, uint16_t{0});
    CHECK_EQ(pad.current_state().lx, int16_t{0});
    CHECK_EQ(pad.current_state().lt, uint16_t{0});

    // Physical button press also hides controls.
    GamepadState phys_btn{};
    phys_btn.buttons = GamepadButton::kB;
    CHECK(pad.on_physical_gamepad_input(phys_btn));
    CHECK(pad.visibility() == TouchVisibility::Hidden);

    // 7. Gamepad state merge favors OR buttons and strongest axis/trigger.
    GamepadState p{};
    p.buttons = GamepadButton::kB;
    p.lx = -10000;
    p.rt = 10000;
    GamepadState t{};
    t.buttons = GamepadButton::kA;
    t.lx = 20000;
    t.rt = PadAxis::kTriggerMax;
    const GamepadState merged = merge_gamepad_state(p, t);
    CHECK_EQ(merged.buttons, static_cast<uint16_t>(GamepadButton::kA | GamepadButton::kB));
    CHECK_EQ(merged.lx, int16_t{20000});
    CHECK_EQ(merged.rt, PadAxis::kTriggerMax);

    // 8. Logical coordinate mapping across 16:9 and pillarboxed 20:9 phone displays.
    int lx = 0, ly = 0;
    CHECK(map_touch_to_logical(0.5f, 0.5f, 1920, 1080, 1920, 1080, lx, ly));
    CHECK_EQ(lx, 960);
    CHECK_EQ(ly, 540);
    // On 2400x1080, logical 1920x1080 is centered with 240px pillarbox on each side.
    CHECK(map_touch_to_logical(0.1f, 0.5f, 2400, 1080, 1920, 1080, lx, ly));
    CHECK_EQ(lx, 0);
    CHECK_EQ(ly, 540);
    CHECK(map_touch_to_logical(0.9f, 0.5f, 2400, 1080, 1920, 1080, lx, ly));
    CHECK_EQ(lx, 1919);
    CHECK_EQ(ly, 540);

    // 9. Issue #163: Dedicated L3 (kLS), R3 (kRS), and 1-tap QuickMenu controls.
    {
        static_assert(AndroidTouchGamepad::kControlCount == 21,
                      "Expected 21 Visible controls including LS, RS, and QuickMenu");

        auto rects_overlap = [](const TouchPixelRect &a, const TouchPixelRect &b) {
            return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y;
        };
        auto hit_pad_for = [](const TouchControlSpec &c) {
            if (c.id == TouchControlId::LeftStick || c.id == TouchControlId::RightStick) return 1.05f;
            return (c.shape == TouchControlShape::Circle) ? 1.12f : 1.08f;
        };

        // 9a. Zero bounding-box/hit-target overlap across 16:9, 20:9, and 4:3 displays, plus
        //     circularity and screen-bounds invariants for LS, RS, QuickMenu, and Collapsed bar.
        const std::pair<int, int> viewports[] = {
            {1920, 1080},  // 16:9 phone/tablet
            {2400, 1080},  // 20:9 tall phone
            {1600, 1200},  // 4:3 narrow tablet
        };
        for (const auto &[vw, vh] : viewports) {
            AndroidTouchGamepad vp_pad(static_cast<float>(vw) / static_cast<float>(vh));
            const auto &c_ls = find_ctrl(vp_pad, TouchControlId::LS);
            const auto &c_rs = find_ctrl(vp_pad, TouchControlId::RS);
            const auto &c_qm = find_ctrl(vp_pad, TouchControlId::QuickMenu);
            CHECK_EQ(c_ls.button_bit, GamepadButton::kLS);
            CHECK_EQ(c_rs.button_bit, GamepadButton::kRS);
            CHECK_EQ(c_qm.button_bit, uint16_t{0});
            CHECK_EQ(std::string(c_ls.label), std::string("L3"));
            CHECK_EQ(std::string(c_rs.label), std::string("R3"));

            // LS and RS stay truly circular in physical pixels.
            const TouchPixelRect ls_px = control_to_pixel_rect(c_ls, vw, vh);
            const TouchPixelRect rs_px = control_to_pixel_rect(c_rs, vw, vh);
            CHECK(std::abs(ls_px.w - ls_px.h) <= 2);
            CHECK(std::abs(rs_px.w - rs_px.h) <= 2);

            // LS, RS, and QuickMenu stay strictly inside viewport bounds and never overlap any
            // neighboring control even with full hit-test padding applied to both boxes.
            const TouchControlId targets[] = {
                TouchControlId::LS,
                TouchControlId::RS,
                TouchControlId::QuickMenu,
            };
            for (const TouchControlId tid : targets) {
                const auto &target = find_ctrl(vp_pad, tid);
                TouchControlSpec t_pad = target;
                t_pad.rx *= hit_pad_for(target);
                t_pad.ry *= hit_pad_for(target);
                const TouchPixelRect tr = control_to_pixel_rect(t_pad, vw, vh);
                CHECK(tr.x >= 0 && tr.y >= 0 && tr.x + tr.w <= vw && tr.y + tr.h <= vh);
                for (const auto &other : vp_pad.controls()) {
                    if (other.id == target.id) continue;
                    TouchControlSpec o_pad = other;
                    o_pad.rx *= hit_pad_for(other);
                    o_pad.ry *= hit_pad_for(other);
                    const TouchPixelRect or_rect = control_to_pixel_rect(o_pad, vw, vh);
                    CHECK(!rects_overlap(tr, or_rect));
                }
            }

            // Collapsed top-center bar: collapsed_quick_menu() and show_handle() have zero
            // padded hit-box overlap and sit cleanly inside the viewport.
            TouchControlSpec cqm_pad = vp_pad.collapsed_quick_menu();
            cqm_pad.rx *= 1.18f;
            cqm_pad.ry *= 1.18f;
            TouchControlSpec sh_pad = vp_pad.show_handle();
            sh_pad.rx *= 1.18f;
            sh_pad.ry *= 1.18f;
            const TouchPixelRect cqm_r = control_to_pixel_rect(cqm_pad, vw, vh);
            const TouchPixelRect sh_r = control_to_pixel_rect(sh_pad, vw, vh);
            CHECK(cqm_r.x >= 0 && cqm_r.y >= 0 && cqm_r.x + cqm_r.w <= vw && cqm_r.y + cqm_r.h <= vh);
            CHECK(sh_r.x >= 0 && sh_r.y >= 0 && sh_r.x + sh_r.w <= vw && sh_r.y + sh_r.h <= vh);
            CHECK(!rects_overlap(cqm_r, sh_r));
        }

        // 9b. L3/R3 press & release plus simultaneous multitouch with LeftStick/RightStick drags.
        AndroidTouchGamepad click_pad(16.0f / 9.0f);
        click_pad.set_visibility(TouchVisibility::Visible);
        const auto &c_ls = find_ctrl(click_pad, TouchControlId::LS);
        const auto &c_rs = find_ctrl(click_pad, TouchControlId::RS);
        const auto &c_lstick = find_ctrl(click_pad, TouchControlId::LeftStick);
        const auto &c_rstick = find_ctrl(click_pad, TouchControlId::RightStick);
        const auto &c_qm = find_ctrl(click_pad, TouchControlId::QuickMenu);

        // Direct tap on LS sets kLS and never hijacks LeftStick axes.
        click_pad.finger_down(201, c_ls.cx, c_ls.cy);
        CHECK(click_pad.is_control_pressed(TouchControlId::LS));
        CHECK((click_pad.current_state().buttons & GamepadButton::kLS) != 0);
        CHECK_EQ(click_pad.current_state().lx, int16_t{0});
        CHECK_EQ(click_pad.current_state().ly, int16_t{0});
        click_pad.finger_up(201, c_ls.cx, c_ls.cy);
        CHECK(!click_pad.is_control_pressed(TouchControlId::LS));
        CHECK((click_pad.current_state().buttons & GamepadButton::kLS) == 0);

        // Direct tap on RS sets kRS and never hijacks RightStick axes.
        click_pad.finger_down(202, c_rs.cx, c_rs.cy);
        CHECK(click_pad.is_control_pressed(TouchControlId::RS));
        CHECK((click_pad.current_state().buttons & GamepadButton::kRS) != 0);
        CHECK_EQ(click_pad.current_state().rx, int16_t{0});
        CHECK_EQ(click_pad.current_state().ry, int16_t{0});
        click_pad.finger_up(202, c_rs.cx, c_rs.cy);
        CHECK(!click_pad.is_control_pressed(TouchControlId::RS));
        CHECK((click_pad.current_state().buttons & GamepadButton::kRS) == 0);

        // Simultaneous multitouch: LeftStick drag + L3 click + RightStick drag + R3 click.
        click_pad.finger_down(210, c_lstick.cx, c_lstick.cy);
        click_pad.finger_motion(210, c_lstick.cx + c_lstick.rx * 0.9f, c_lstick.cy);
        // Dragging stick finger over L3 stays captured by LeftStick and never triggers kLS.
        click_pad.finger_motion(210, c_ls.cx, c_ls.cy);
        CHECK(click_pad.current_state().lx > 20000);
        CHECK((click_pad.current_state().buttons & GamepadButton::kLS) == 0);

        // Second finger clicks L3 while LeftStick remains deflected.
        click_pad.finger_down(211, c_ls.cx, c_ls.cy);
        click_pad.finger_down(212, c_rstick.cx, c_rstick.cy);
        click_pad.finger_motion(212, c_rstick.cx, c_rstick.cy - c_rstick.ry * 0.9f);
        click_pad.finger_down(213, c_rs.cx, c_rs.cy);
        const GamepadState combo = click_pad.current_state();
        CHECK(combo.lx > 20000);
        CHECK(combo.ry > 20000);
        CHECK((combo.buttons & GamepadButton::kLS) != 0);
        CHECK((combo.buttons & GamepadButton::kRS) != 0);

        // Releasing L3/R3 clears kLS/kRS without dropping stick deflections.
        click_pad.finger_up(211, c_ls.cx, c_ls.cy);
        click_pad.finger_up(213, c_rs.cx, c_rs.cy);
        CHECK((click_pad.current_state().buttons & (GamepadButton::kLS | GamepadButton::kRS)) == 0);
        CHECK(click_pad.current_state().lx > 20000);
        CHECK(click_pad.current_state().ry > 20000);
        click_pad.finger_up(210, c_lstick.cx, c_lstick.cy);
        click_pad.finger_up(212, c_rstick.cx, c_rstick.cy);
        CHECK_EQ(click_pad.current_state().buttons, uint16_t{0});
        CHECK_EQ(click_pad.current_state().lx, int16_t{0});
        CHECK_EQ(click_pad.current_state().ry, int16_t{0});

        // 9c. QuickMenu 1-tap semantics in Visible & Collapsed modes, slide-off cancel, zero pad bits.
        CHECK(!click_pad.take_quick_menu_requested());
        const uint64_t qm_rev0 = click_pad.revision();
        click_pad.finger_down(220, c_qm.cx, c_qm.cy);
        CHECK(click_pad.is_control_pressed(TouchControlId::QuickMenu));
        CHECK(click_pad.revision() != qm_rev0);
        CHECK_EQ(click_pad.current_state().buttons, uint16_t{0});
        CHECK(!click_pad.take_quick_menu_requested());  // Does not fire before finger-up.
        click_pad.finger_up(220, c_qm.cx, c_qm.cy);
        CHECK(!click_pad.is_control_pressed(TouchControlId::QuickMenu));
        CHECK_EQ(click_pad.current_state().buttons, uint16_t{0});
        CHECK(click_pad.take_quick_menu_requested());
        CHECK(!click_pad.take_quick_menu_requested());  // Consumed exactly once.

        // Slide-off cancellation: finger-down inside QuickMenu, slide off before release -> ignored.
        click_pad.finger_down(221, c_qm.cx, c_qm.cy);
        CHECK(click_pad.is_control_pressed(TouchControlId::QuickMenu));
        click_pad.finger_motion(221, 0.50f, 0.50f);
        click_pad.finger_up(221, 0.50f, 0.50f);
        CHECK(!click_pad.is_control_pressed(TouchControlId::QuickMenu));
        CHECK(!click_pad.take_quick_menu_requested());
        CHECK_EQ(click_pad.current_state().buttons, uint16_t{0});

        // Slide-in rejection: finger-down outside QuickMenu, lift inside QuickMenu -> ignored.
        click_pad.finger_down(222, 0.50f, 0.50f);
        click_pad.finger_motion(222, c_qm.cx, c_qm.cy);
        click_pad.finger_up(222, c_qm.cx, c_qm.cy);
        CHECK(!click_pad.take_quick_menu_requested());

        // Collapsed mode: QuickMenu stays accessible in 1 tap alongside ShowHandle.
        click_pad.set_visibility(TouchVisibility::Collapsed);
        CHECK(click_pad.visibility() == TouchVisibility::Collapsed);
        const auto &c_qm_collapsed = click_pad.collapsed_quick_menu();
        click_pad.finger_down(223, c_qm_collapsed.cx, c_qm_collapsed.cy);
        CHECK(click_pad.is_control_pressed(TouchControlId::QuickMenu));
        CHECK(!click_pad.take_quick_menu_requested());
        CHECK(click_pad.visibility() == TouchVisibility::Collapsed);
        click_pad.finger_up(223, c_qm_collapsed.cx, c_qm_collapsed.cy);
        CHECK(!click_pad.is_control_pressed(TouchControlId::QuickMenu));
        CHECK(click_pad.visibility() == TouchVisibility::Collapsed);
        CHECK_EQ(click_pad.current_state().buttons, uint16_t{0});
        CHECK(click_pad.take_quick_menu_requested());
        CHECK(!click_pad.take_quick_menu_requested());

        // Collapsed mode slide-off cancellation does not misfire QuickMenu or expand controls.
        click_pad.finger_down(224, c_qm_collapsed.cx, c_qm_collapsed.cy);
        click_pad.finger_motion(224, 0.50f, 0.50f);
        click_pad.finger_up(224, 0.50f, 0.50f);
        CHECK(!click_pad.take_quick_menu_requested());
        CHECK(click_pad.visibility() == TouchVisibility::Collapsed);

        // Collapsed mode ShowHandle still expands cleanly to Visible without firing QuickMenu.
        const auto &c_sh = click_pad.show_handle();
        click_pad.finger_down(225, c_sh.cx, c_sh.cy);
        click_pad.finger_up(225, c_sh.cx, c_sh.cy);
        CHECK(click_pad.visibility() == TouchVisibility::Visible);
        CHECK(!click_pad.take_quick_menu_requested());

        // reset() clears held QuickMenu and any pending request while preserving quick_menu_enabled()
        // across both enabled (streaming) and disabled (Companion/GoogleCastController) modes.
        click_pad.finger_down(226, c_qm.cx, c_qm.cy);
        click_pad.finger_up(226, c_qm.cx, c_qm.cy);
        click_pad.reset();
        CHECK(!click_pad.take_quick_menu_requested());
        CHECK(click_pad.quick_menu_enabled());

        click_pad.set_quick_menu_enabled(false);
        click_pad.reset();
        CHECK(!click_pad.quick_menu_enabled());
        click_pad.finger_down(227, c_qm.cx, c_qm.cy);
        click_pad.finger_up(227, c_qm.cx, c_qm.cy);
        CHECK(!click_pad.take_quick_menu_requested());
        click_pad.set_quick_menu_enabled(true);
        CHECK(click_pad.quick_menu_enabled());
    }

    // 10. Shell touch gesture recognizer: tap slop, continuous vertical ScrollDelta/ScrollEnd,
    //    horizontal swipe separation, and multi-finger safety.
    ShellTouchGesture gesture;
    // Tap within kTapSlopLogical (16px) emits Tap on lift.
    gesture.on_down(1, 500, 500);
    CHECK(gesture.on_motion(1, 506, 509).kind == ShellGestureKind::None);  // ~10.8px < 16px
    CHECK(!gesture.dragging());
    const auto tap = gesture.on_up(1, 506, 509);
    CHECK(tap.kind == ShellGestureKind::Tap);
    CHECK_EQ(tap.x, 506);
    CHECK_EQ(tap.y, 509);

    // Continuous vertical drag past kTapSlopLogical emits natural-direction ScrollDelta and ScrollEnd,
    // and NEVER emits Tap on lift (even if finger moves back to original down coordinate).
    gesture.on_down(2, 500, 500);
    CHECK(gesture.on_motion(2, 502, 490).kind == ShellGestureKind::None);  // 10px < 16px
    const auto sd1 = gesture.on_motion(2, 502, 476);                       // total dy = -24
    CHECK(sd1.kind == ShellGestureKind::ScrollDelta);
    CHECK(std::fabs(sd1.dy - (-24.0f)) < 1e-4f);  // dragging finger UP -> negative dy (scroll down)
    CHECK(gesture.dragging());
    // Second finger touching/moving/lifting during drag MUST be ignored without disrupting finger 2.
    gesture.on_down(99, 100, 100);
    CHECK(gesture.on_motion(99, 100, 250).kind == ShellGestureKind::None);
    CHECK(gesture.on_up(99, 100, 250).kind == ShellGestureKind::None);
    CHECK(gesture.dragging());
    const auto sd2 = gesture.on_motion(2, 504, 446);  // incremental dy = -30
    CHECK(sd2.kind == ShellGestureKind::ScrollDelta);
    CHECK(std::fabs(sd2.dy - (-30.0f)) < 1e-4f);
    // Horizontal wiggle while dragging vertically must stay in ScrollDelta, never HorizontalSwipe.
    const auto sd3 = gesture.on_motion(2, 620, 500);  // back to y=500 (+54)
    CHECK(sd3.kind == ShellGestureKind::ScrollDelta);
    CHECK(std::fabs(sd3.dy - 54.0f) < 1e-4f);  // dragging finger DOWN -> positive dy (scroll up)
    const auto send = gesture.on_up(2, 500, 500);
    CHECK(send.kind == ShellGestureKind::ScrollEnd);
    CHECK(!gesture.active());
    CHECK(!gesture.dragging());

    // Horizontal drag past tap slop but below swipe threshold suppresses Tap on lift.
    gesture.on_down(3, 500, 500);
    CHECK(gesture.on_motion(3, 530, 502).kind == ShellGestureKind::None);  // 30px >= 16px, < 60px
    CHECK(gesture.on_up(3, 530, 502).kind == ShellGestureKind::None);

    // Horizontal swipe >= 60px emits SwipeRight/SwipeLeft and suppresses Tap on lift.
    gesture.on_down(4, 500, 500);
    CHECK(gesture.on_motion(4, 580, 500).kind == ShellGestureKind::SwipeRight);
    CHECK(gesture.on_up(4, 580, 500).kind == ShellGestureKind::None);

    gesture.on_down(5, 500, 500);
    CHECK(gesture.on_motion(5, 420, 500).kind == ShellGestureKind::SwipeLeft);
    gesture.reset();
    CHECK(!gesture.active());
}

static void test_touch_event_queue() {
    TouchEventQueue q;

    // 1. Consecutive Motion events for the same finger coalesce in place.
    q.push(TouchEventKind::Down, 1, 0.1f, 0.1f);
    for (int i = 0; i < 200; ++i) {
        q.push(TouchEventKind::Motion, 1, 0.2f + i * 0.001f, 0.5f);
    }
    CHECK_EQ(q.size(), size_t{2});
    auto drained = q.drain();
    CHECK_EQ(drained.size(), size_t{2});
    CHECK(drained[0].kind == TouchEventKind::Down);
    CHECK(drained[1].kind == TouchEventKind::Motion);
    CHECK(std::fabs(drained[1].x - 0.399f) < 1e-4f);

    // 2. Motion does NOT coalesce across a Down/Up boundary for the same finger.
    q.push(TouchEventKind::Down, 1, 0.1f, 0.1f);
    q.push(TouchEventKind::Motion, 1, 0.2f, 0.2f);
    q.push(TouchEventKind::Up, 1, 0.2f, 0.2f);
    q.push(TouchEventKind::Down, 1, 0.3f, 0.3f);
    q.push(TouchEventKind::Motion, 1, 0.4f, 0.4f);
    drained = q.drain();
    CHECK_EQ(drained.size(), size_t{5});
    CHECK(drained[1].kind == TouchEventKind::Motion && std::fabs(drained[1].x - 0.2f) < 1e-4f);
    CHECK(drained[2].kind == TouchEventKind::Up);
    CHECK(drained[4].kind == TouchEventKind::Motion && std::fabs(drained[4].x - 0.4f) < 1e-4f);

    // 3. Even when filled past kMaxMotionEvents across distinct fingers, Up/Down are NEVER dropped.
    for (size_t i = 0; i < TouchEventQueue::kMaxMotionEvents + 16; ++i) {
        q.push(TouchEventKind::Motion, static_cast<TouchFingerId>(i + 1), 0.5f, 0.5f);
    }
    CHECK_EQ(q.size(), TouchEventQueue::kMaxMotionEvents);
    q.push(TouchEventKind::Up, 999, 0.8f, 0.9f);
    q.push(TouchEventKind::Down, 1000, 0.1f, 0.2f);
    drained = q.drain();
    CHECK_EQ(drained.size(), TouchEventQueue::kMaxMotionEvents + 2);
    CHECK(drained[drained.size() - 2].kind == TouchEventKind::Up);
    CHECK_EQ(drained[drained.size() - 2].finger_id, TouchFingerId{999});
    CHECK(drained[drained.size() - 1].kind == TouchEventKind::Down);
    CHECK_EQ(drained[drained.size() - 1].finger_id, TouchFingerId{1000});
}

static void test_egl_attempts_and_startup_hints() {
    const auto attempts = android_egl_attempts();
    CHECK_EQ(attempts.size(), size_t{5});

    // Attempt 0: RGBA8888, depth=0, stencil=0, GLES 2.0, allow transparency.
    CHECK_EQ(attempts[0].red_size, 8);
    CHECK_EQ(attempts[0].green_size, 8);
    CHECK_EQ(attempts[0].blue_size, 8);
    CHECK_EQ(attempts[0].alpha_size, 8);
    CHECK_EQ(attempts[0].depth_size, 0);
    CHECK_EQ(attempts[0].stencil_size, 0);
    CHECK_EQ(attempts[0].gles_major, 2);
    CHECK_EQ(attempts[0].gles_minor, 0);
    CHECK(attempts[0].allow_transparency);
    CHECK(!attempts[0].reset_attributes);
    CHECK(!android_egl_attempt_is_opaque(attempts[0]));

    // Attempt 1: reset RGB defaults while keeping alpha=8 and transparency before opaque fallbacks.
    CHECK_EQ(std::string(attempts[1].label), std::string("rgba8888-transparent-fallback"));
    CHECK_EQ(attempts[1].alpha_size, 8);
    CHECK_EQ(attempts[1].depth_size, 0);
    CHECK_EQ(attempts[1].stencil_size, 0);
    CHECK_EQ(attempts[1].gles_major, 2);
    CHECK_EQ(attempts[1].gles_minor, 0);
    CHECK(attempts[1].allow_transparency);
    CHECK(attempts[1].reset_attributes);
    CHECK(!android_egl_attempt_is_opaque(attempts[1]));

    // Attempt 2: RGBA8888, depth=0, stencil=0, GLES 2.0, opaque EGL hint.
    CHECK_EQ(attempts[2].red_size, 8);
    CHECK_EQ(attempts[2].green_size, 8);
    CHECK_EQ(attempts[2].blue_size, 8);
    CHECK_EQ(attempts[2].alpha_size, 8);
    CHECK_EQ(attempts[2].depth_size, 0);
    CHECK_EQ(attempts[2].stencil_size, 0);
    CHECK_EQ(attempts[2].gles_major, 2);
    CHECK_EQ(attempts[2].gles_minor, 0);
    CHECK(!attempts[2].allow_transparency);
    CHECK(!attempts[2].reset_attributes);
    CHECK(android_egl_attempt_is_opaque(attempts[2]));

    // Attempt 3: RGB888 (alpha=0), depth=0, stencil=0, GLES 2.0.
    CHECK_EQ(attempts[3].red_size, 8);
    CHECK_EQ(attempts[3].green_size, 8);
    CHECK_EQ(attempts[3].blue_size, 8);
    CHECK_EQ(attempts[3].alpha_size, 0);
    CHECK_EQ(attempts[3].depth_size, 0);
    CHECK_EQ(attempts[3].stencil_size, 0);
    CHECK_EQ(attempts[3].gles_major, 2);
    CHECK_EQ(attempts[3].gles_minor, 0);
    CHECK(!attempts[3].allow_transparency);
    CHECK(!attempts[3].reset_attributes);
    CHECK(android_egl_attempt_is_opaque(attempts[3]));

    // Attempt 4: SDL_GL_ResetAttributes(), depth=0, stencil=0, GLES 2.0.
    CHECK(attempts[4].reset_attributes);
    CHECK_EQ(attempts[4].depth_size, 0);
    CHECK_EQ(attempts[4].stencil_size, 0);
    CHECK_EQ(attempts[4].gles_major, 2);
    CHECK_EQ(attempts[4].gles_minor, 0);
    CHECK(android_egl_attempt_is_opaque(attempts[4]));

    // All transparent attempts must strictly precede the first opaque fallback.
    bool seen_opaque = false;
    int transparent_count = 0;
    for (const auto &a : attempts) {
        if (android_egl_attempt_is_opaque(a)) {
            seen_opaque = true;
        } else {
            CHECK(!seen_opaque);
            ++transparent_count;
        }
    }
    CHECK(transparent_count >= 2);
    CHECK(android_egl_attempt_is_opaque({"no-alpha", 8, 8, 8, 0, 0, 0, 2, 0, true, false}));
    CHECK(android_egl_attempt_is_opaque({"hint-opaque", 8, 8, 8, 8, 0, 0, 2, 0, false, false}));

    // Startup hints policy: TV remote, accelerometer and HIDAPI disabled on all API levels;
    // API >= 30 selects non-openslES first-choice ("android" AudioTrack).
    for (int api : {21, 29, 30, 34, 36}) {
        const auto h = android_startup_hints(api);
        CHECK_EQ(std::string(h.tv_remote_as_joystick), std::string("0"));
        CHECK_EQ(std::string(h.accelerometer_as_joystick), std::string("0"));
        CHECK_EQ(std::string(h.joystick_hidapi), std::string("0"));
        const std::string drv(h.audio_driver);
        if (api >= 30) {
            CHECK(!drv.empty());
            CHECK(drv.rfind("android", 0) == 0);
            CHECK(drv.rfind("openslES", 0) != 0);
        } else {
            CHECK(drv.empty());
        }
    }
}

static void test_viewport_policy_and_dynamic_canvas() {
    // TV always stays locked to exact 1920x1080 regardless of output aspect ratio.
    for (auto dims : {std::pair{1920, 1080}, {1280, 720}, {3840, 2160}, {2400, 1080}, {1440, 1080}, {0, 0}, {-1, 100}}) {
        const auto vp = ui::compute_logical_viewport(ports::FormFactor::Tv, dims.first, dims.second);
        CHECK_EQ(vp.width, 1920);
        CHECK_EQ(vp.height, 1080);
        CHECK(!vp.portrait);
        CHECK(!vp.compact);
    }

    // Invalid/zero dims fall back safely to 1920x1080 on non-TV too.
    for (auto ff : {ports::FormFactor::Phone, ports::FormFactor::Tablet, ports::FormFactor::Desktop}) {
        const auto vp0 = ui::compute_logical_viewport(ff, 0, 1080);
        CHECK_EQ(vp0.width, 1920);
        CHECK_EQ(vp0.height, 1080);
        const auto vp1 = ui::compute_logical_viewport(ff, 1080, -1);
        CHECK_EQ(vp1.width, 1920);
        CHECK_EQ(vp1.height, 1080);
    }

    // PR B: Phone uses short_edge = 720 (16:9, 18:9, 20:9, portrait & landscape, clamped [1.0, 2.6]);
    // Tablet/Desktop use short_edge = 1080; TV stays locked to 1920x1080.
    const auto phone_16x9_l = ui::compute_logical_viewport(ports::FormFactor::Phone, 1920, 1080);
    CHECK_EQ(phone_16x9_l.width, 1280);
    CHECK_EQ(phone_16x9_l.height, 720);
    CHECK(!phone_16x9_l.portrait);
    CHECK(phone_16x9_l.compact);

    const auto phone_16x9_p = ui::compute_logical_viewport(ports::FormFactor::Phone, 1080, 1920);
    CHECK_EQ(phone_16x9_p.width, 720);
    CHECK_EQ(phone_16x9_p.height, 1280);
    CHECK(phone_16x9_p.portrait);
    CHECK(phone_16x9_p.compact);

    const auto phone_18x9_p = ui::compute_logical_viewport(ports::FormFactor::Phone, 1080, 2160);
    CHECK_EQ(phone_18x9_p.width, 720);
    CHECK_EQ(phone_18x9_p.height, 1440);
    CHECK(phone_18x9_p.portrait);
    CHECK(phone_18x9_p.compact);

    const auto phone_18x9_l = ui::compute_logical_viewport(ports::FormFactor::Phone, 2160, 1080);
    CHECK_EQ(phone_18x9_l.width, 1440);
    CHECK_EQ(phone_18x9_l.height, 720);
    CHECK(!phone_18x9_l.portrait);
    CHECK(phone_18x9_l.compact);

    const auto phone_20x9 = ui::compute_logical_viewport(ports::FormFactor::Phone, 2400, 1080);
    CHECK_EQ(phone_20x9.width, 1600);
    CHECK_EQ(phone_20x9.height, 720);
    CHECK(!phone_20x9.portrait);
    CHECK(phone_20x9.compact);

    const auto tablet_4x3 = ui::compute_logical_viewport(ports::FormFactor::Tablet, 2048, 1536);
    CHECK_EQ(tablet_4x3.width, 1440);
    CHECK_EQ(tablet_4x3.height, 1080);
    CHECK(!tablet_4x3.portrait);
    CHECK(!tablet_4x3.compact);

    const auto tablet_sq = ui::compute_logical_viewport(ports::FormFactor::Tablet, 1800, 1800);
    CHECK_EQ(tablet_sq.width, 1080);
    CHECK_EQ(tablet_sq.height, 1080);
    CHECK(!tablet_sq.portrait);
    CHECK(!tablet_sq.compact);

    const auto ultra = ui::compute_logical_viewport(ports::FormFactor::Phone, 3600, 1080);
    CHECK_EQ(ultra.width, 2160);  // 720 * 3.0
    CHECK_EQ(ultra.height, 720);
    CHECK_EQ(ultra.width & 1, 0);

    const auto phone_port = ui::compute_logical_viewport(ports::FormFactor::Phone, 1080, 2400);
    CHECK_EQ(phone_port.width, 720);
    CHECK_EQ(phone_port.height, 1600);
    CHECK(phone_port.portrait);
    CHECK(phone_port.compact);

    const auto tablet_port = ui::compute_logical_viewport(ports::FormFactor::Tablet, 1536, 2048);
    CHECK_EQ(tablet_port.width, 1080);
    CHECK_EQ(tablet_port.height, 1440);
    CHECK(tablet_port.portrait);
    CHECK(!tablet_port.compact);

    // LayoutMode classification across all form factors and orientations.
    CHECK(ui::compute_layout_mode(ports::FormFactor::Tv, 1920, 1080) == ui::LayoutMode::Tv);
    CHECK(ui::compute_layout_mode(ports::FormFactor::Tv, 720, 1600) == ui::LayoutMode::Tv);
    CHECK(ui::compute_layout_mode(ports::FormFactor::Phone, 720, 1600) == ui::LayoutMode::PhonePortrait);
    CHECK(ui::compute_layout_mode(ports::FormFactor::Phone, 1600, 720) == ui::LayoutMode::PhoneLandscape);
    CHECK(ui::compute_layout_mode(ports::FormFactor::Tablet, 1080, 1440) == ui::LayoutMode::TabletPortrait);
    CHECK(ui::compute_layout_mode(ports::FormFactor::Tablet, 1440, 1080) == ui::LayoutMode::TabletLandscape);
    CHECK(ui::compute_layout_mode(ports::FormFactor::Tablet, 1080, 1080) == ui::LayoutMode::TabletLandscape);

    // Single-source column counts across TV (6), TabletLandscape (4/5/6), TabletPortrait (3/4),
    // PhoneLandscape (3/4), and PhonePortrait (2).
    CHECK_EQ(ui::library_columns_for_viewport(ui::LayoutMode::Tv, 1760), 6);
    CHECK_EQ(ui::library_columns_for_viewport(ui::LayoutMode::Tv, 672), 6);
    CHECK_EQ(ui::library_columns_for_viewport(ui::LayoutMode::PhonePortrait, 672), 2);
    CHECK_EQ(ui::library_columns_for_viewport(ui::LayoutMode::PhoneLandscape, 1424), 4);
    CHECK_EQ(ui::library_columns_for_viewport(ui::LayoutMode::PhoneLandscape, 980), 3);
    CHECK_EQ(ui::library_columns_for_viewport(ui::LayoutMode::TabletPortrait, 1000), 3);
    CHECK_EQ(ui::library_columns_for_viewport(ui::LayoutMode::TabletPortrait, 1280), 4);
    CHECK_EQ(ui::library_columns_for_viewport(ui::LayoutMode::TabletLandscape, 1280), 4);
    CHECK_EQ(ui::library_columns_for_viewport(ui::LayoutMode::TabletLandscape, 1440), 5);
    CHECK_EQ(ui::library_columns_for_viewport(ui::LayoutMode::TabletLandscape, 1760), 6);

    // build_library_grid_layout D-pad & cell math parity for 2, 3, 4, and 6 columns.
    const std::vector<int64_t> epochs(10, 0);
    for (int cols : {2, 3, 4, 6}) {
        application::LibraryGridMetrics m;
        m.origin_x = 24;
        m.section_y = 300;
        m.header_h = 40;
        m.card_w = 200;
        m.card_h = 200;
        m.gap_x = 16;
        m.gap_y = 16;
        m.columns = cols;
        m.viewport_bottom = 1200;
        m.grouped = false;
        const auto layout = application::build_library_grid_layout(epochs, 0, m);
        CHECK_EQ(layout.row_count(), (10 + cols - 1) / cols);
        CHECK_EQ(layout.vertical_focus(0, 1), cols);
        CHECK_EQ(layout.vertical_focus(cols, -1), 0);
        CHECK_EQ(layout.horizontal_focus(cols - 1, 1), cols - 1);
        const auto cell = layout.cell_for_index(cols + 1, 0);
        CHECK_EQ(cell.col, 1);
        CHECK_EQ(cell.visual_row, 1);
        CHECK_EQ(cell.x, 24 + 216);
        CHECK_EQ(cell.y, 340 + 216);
    }

    // Single-source ShellChromeMetrics parity.
    const auto cm_tv = ui::compute_shell_chrome_metrics(ui::LayoutMode::Tv, 1920, {});
    CHECK_EQ(cm_tv.margin_x, 80);
    CHECK_EQ(cm_tv.header_bottom, 129);
    CHECK_EQ(cm_tv.bottom_bar_h, 0);
    const auto cm_pp = ui::compute_shell_chrome_metrics(ui::LayoutMode::PhonePortrait, 720, {56, 0, 42, 0});
    CHECK_EQ(cm_pp.margin_x, 20);
    CHECK_EQ(cm_pp.header_bottom, 132);
    CHECK_EQ(cm_pp.bottom_bar_h, 72);
    const auto cm_pl = ui::compute_shell_chrome_metrics(ui::LayoutMode::PhoneLandscape, 1600, {0, 56, 28, 56});
    CHECK_EQ(cm_pl.margin_x, 24);
    CHECK_EQ(cm_pl.header_bottom, 68);
    CHECK_EQ(cm_pl.bottom_bar_h, 0);

    // HomeLayoutDescriptor + D-pad navigation parity across TV, PhoneLandscape, PhonePortrait, TabletPortrait.
    const auto hl_tv = ui::home_layout_for_mode(ui::LayoutMode::Tv);
    CHECK_EQ(hl_tv.jump_cols, 6);
    CHECK_EQ(hl_tv.max_jump_slots, 6);
    CHECK(!hl_tv.has_recent_tile(5));
    CHECK(hl_tv.has_recent_tile(6));
    CHECK_EQ(hl_tv.jump_game_slots(6), 5);
    CHECK(!hl_tv.responsive);

    const auto hl_pl = ui::home_layout_for_mode(ui::LayoutMode::PhoneLandscape);
    CHECK_EQ(hl_pl.jump_cols, 4);
    CHECK_EQ(hl_pl.max_jump_slots, 4);
    CHECK(hl_pl.has_recent_tile(4));
    CHECK_EQ(hl_pl.jump_game_slots(10), 3);
    CHECK_EQ(hl_pl.jump_slot_count(10), 4);
    CHECK_EQ(hl_pl.clamped_lower_count(6), 3);
    CHECK_EQ(ui::home_step_jump_focus(hl_pl, 10, 4, 1, 0), 4);  // never escapes slot 4
    CHECK_EQ(ui::home_step_jump_focus(hl_pl, 10, 1, 0, -1), 0); // row 0 Up -> header
    CHECK_EQ(ui::home_step_jump_focus(hl_pl, 10, 2, 0, 1), -4); // row 0 Down -> lower shelf
    CHECK_EQ(ui::home_step_lower_focus(hl_pl, 6, 2, 1, 0), 2);   // clamped to 3 visible items

    const auto hl_pp = ui::home_layout_for_mode(ui::LayoutMode::PhonePortrait);
    CHECK_EQ(hl_pp.jump_cols, 2);
    CHECK_EQ(hl_pp.jump_rows, 3);
    CHECK(hl_pp.lower_stacked);
    CHECK_EQ(hl_pp.clamped_lower_count(5), 2);
    CHECK_EQ(ui::home_step_jump_focus(hl_pp, 10, 1, 0, 1), 3);   // 2x3 row 0 -> row 1
    CHECK_EQ(ui::home_step_jump_focus(hl_pp, 10, 3, 0, -1), 1);  // row 1 -> row 0
    CHECK_EQ(ui::home_step_jump_focus(hl_pp, 10, 2, 1, 0), 2);   // right edge of row 0 stays put
    CHECK_EQ(ui::home_step_jump_focus(hl_pp, 10, 5, 0, 1), -4);  // bottom row -> lower shelf
    CHECK_EQ(ui::home_step_lower_focus(hl_pp, 5, 0, 0, 1), 1);   // stacked lower Down moves 0 -> 1
    CHECK_EQ(ui::home_step_lower_focus(hl_pp, 5, 1, 0, -1), 0);  // stacked lower Up moves 1 -> 0
    CHECK_EQ(ui::home_step_lower_focus(hl_pp, 5, 0, 0, -1), -1); // stacked lower Up from 0 -> jump/header
    CHECK_EQ(ui::home_step_lower_focus(hl_pp, 5, 0, 1, 0), 0);   // horizontal ignored when stacked

    const auto hl_tp = ui::home_layout_for_mode(ui::LayoutMode::TabletPortrait);
    CHECK_EQ(hl_tp.jump_cols, 3);
    CHECK_EQ(hl_tp.jump_rows, 2);
    CHECK_EQ(ui::home_step_jump_focus(hl_tp, 10, 2, 0, 1), 5);   // 3x2 row 0 -> row 1
    CHECK_EQ(ui::home_step_jump_focus(hl_tp, 10, 4, 0, -1), 1);
    CHECK_EQ(ui::home_step_lower_focus(hl_tp, 5, 1, 1, 0), 1);   // clamped to 2 visible items

    // Responsive Consoles grid navigation + vertical scroll math.
    CHECK_EQ(ui::consoles_columns_for_mode(ui::LayoutMode::PhonePortrait), 1);
    CHECK_EQ(ui::consoles_columns_for_mode(ui::LayoutMode::PhoneLandscape), 2);
    CHECK_EQ(ui::consoles_columns_for_mode(ui::LayoutMode::TabletPortrait), 2);
    CHECK_EQ(ui::consoles_columns_for_mode(ui::LayoutMode::Tv), 6);
    CHECK_EQ(ui::consoles_step_grid_item(5, 0, 1, 0, 1), 1);   // 1-col Down
    CHECK_EQ(ui::consoles_step_grid_item(5, 0, 1, 0, -1), -1); // 1-col Up -> header
    CHECK_EQ(ui::consoles_step_grid_item(5, 0, 1, 1, 0), 0);   // 1-col ignores horizontal
    CHECK_EQ(ui::consoles_step_grid_item(5, 1, 2, 0, 1), 3);   // 2-col Down
    CHECK_EQ(ui::consoles_step_grid_item(5, 3, 2, 0, 1), 4);   // 2-col partial bottom row clamp
    CHECK_EQ(ui::consoles_step_grid_item(5, 4, 2, 0, -1), 2);  // 2-col Up
    CHECK_EQ(ui::consoles_step_grid_item(5, 0, 2, 0, -1), -1); // 2-col Up -> header
    CHECK_EQ(ui::responsive_scroll_row_for_focus(0, 4, 5, 2, 2), 1); // row 2 visible inside 2-row viewport
    CHECK_EQ(ui::responsive_scroll_row_for_focus(1, 0, 5, 2, 2), 0); // jumps back up cleanly

    // GameDetail D-pad axis parity across stacked portrait vs horizontal TV/landscape.
    CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 0, true, 0, 1), 1);
    CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 1, true, 0, -1), 0);
    CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 0, true, 0, -1), -1);
    CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 0, true, 1, 0), 0);
    CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 1, false, 1, 0), 2);
    CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 2, false, -1, 0), 1);
    CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 2, false, 0, -1), 0);
    CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::Tv, 0, true, 1, 0), 1);
    CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::Tv, 1, false, 0, -1), -1);
    CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhoneLandscape, 0, false, 1, 0), 1);

    // Search scroll parity on PhoneLandscape (1600x720): LibraryGridLayout reports 1 fully fitting row.
    {
        application::LibraryGridMetrics sm;
        sm.origin_x = 88;
        sm.section_y = 176;
        sm.header_h = 44;
        sm.card_w = 344;
        sm.card_h = 260;
        sm.gap_x = 16;
        sm.gap_y = 16;
        sm.columns = 4;
        sm.viewport_bottom = 676;
        sm.grouped = false;
        const std::vector<int64_t> se(12, 0);
        const auto sl = application::build_library_grid_layout(se, 0, sm);
        CHECK_EQ(sl.scroll_row_for_focus(0, 0), 0);
        CHECK_EQ(sl.scroll_row_for_focus(0, 4), 1);  // row 1 (y=496..756) does not fit under y=676
    }

    // physical_to_logical_insets: non-positive dims return zero insets safely.
    const auto zero_out = ui::physical_to_logical_insets({20, 30, 40, 50}, 0, 1080, 1920, 1080);
    CHECK_EQ(zero_out.top, 0);
    CHECK_EQ(zero_out.right, 0);
    CHECK_EQ(zero_out.bottom, 0);
    CHECK_EQ(zero_out.left, 0);
    const auto neg_log = ui::physical_to_logical_insets({20, 30, 40, 50}, 2400, 1080, -1, 1080);
    CHECK_EQ(neg_log.top, 0);
    CHECK_EQ(neg_log.right, 0);
    CHECK_EQ(neg_log.bottom, 0);
    CHECK_EQ(neg_log.left, 0);
    const auto zero_log_h = ui::physical_to_logical_insets({20, 30, 40, 50}, 2400, 1080, 2400, 0);
    CHECK_EQ(zero_log_h.top, 0);
    CHECK_EQ(zero_log_h.right, 0);
    CHECK_EQ(zero_log_h.bottom, 0);
    CHECK_EQ(zero_log_h.left, 0);

    // physical_to_logical_insets: ceil() rounding so nothing clips under cutouts, plus edge clamping.
    const auto exact = ui::physical_to_logical_insets({0, 48, 0, 96}, 2400, 1080, 2400, 1080);
    CHECK_EQ(exact.top, 0);
    CHECK_EQ(exact.right, 48);
    CHECK_EQ(exact.bottom, 0);
    CHECK_EQ(exact.left, 96);

    const auto rounded_up = ui::physical_to_logical_insets({1, 3, 2, 1}, 1600, 720, 2400, 1080);
    // 1 * 2400 / 1600 = 1.5 -> ceil = 2; 3 * 2400 / 1600 = 4.5 -> ceil = 5; 2 * 1080 / 720 = 3.
    CHECK_EQ(rounded_up.top, 2);
    CHECK_EQ(rounded_up.right, 5);
    CHECK_EQ(rounded_up.bottom, 3);
    CHECK_EQ(rounded_up.left, 2);

    const auto clamped = ui::physical_to_logical_insets({5000, 5000, -10, 5000}, 2400, 1080, 2400, 1080);
    CHECK_EQ(clamped.top, 360);    // 1080 / 3
    CHECK_EQ(clamped.right, 800);  // 2400 / 3
    CHECK_EQ(clamped.bottom, 0);
    CHECK_EQ(clamped.left, 800);   // 2400 / 3

    // clamp_display_rect with dynamic 2400x1080 canvas (fullscreen Fit/Stretch & PiP).
    const auto fs_fit_phone = clamp_display_rect(0, 0, 2400, 1080, 2400, 1080, VideoAspectMode::Fit, 2400, 1080);
    CHECK(fs_fit_phone.fullscreen);
    CHECK_EQ(fs_fit_phone.x, 240);
    CHECK_EQ(fs_fit_phone.y, 0);
    CHECK_EQ(fs_fit_phone.w, 1920);
    CHECK_EQ(fs_fit_phone.h, 1080);

    const auto fs_stretch_phone = clamp_display_rect(0, 0, 2400, 1080, 2400, 1080, VideoAspectMode::Stretch, 2400, 1080);
    CHECK(fs_stretch_phone.fullscreen);
    CHECK_EQ(fs_stretch_phone.x, 0);
    CHECK_EQ(fs_stretch_phone.w, 2400);
    CHECK_EQ(fs_stretch_phone.h, 1080);

    const auto fs_reset_zero = clamp_display_rect(0, 0, 0, 0, 2400, 1080, VideoAspectMode::Fit, 2400, 1080);
    CHECK(fs_reset_zero.fullscreen);
    CHECK_EQ(fs_reset_zero.x, 240);
    CHECK_EQ(fs_reset_zero.w, 1920);

    // PiP on 2400x1080 maps 1:1 with canvas_w=2400, canvas_h=1080.
    const auto pip_phone = clamp_display_rect(1800, 650, 500, 281, 2400, 1080, VideoAspectMode::Stretch, 2400, 1080);
    CHECK(!pip_phone.fullscreen);
    CHECK_EQ(pip_phone.x, 1800);
    CHECK_EQ(pip_phone.y, 650);
    CHECK_EQ(pip_phone.w, 500);
    CHECK_EQ(pip_phone.h, 281);

    // PiP on 4:3 tablet (logical 1440x1080 on physical 2048x1536, scale = 1536/1080 = 1.42222...).
    const auto pip_tab = clamp_display_rect(1040, 700, 320, 180, 2048, 1536, VideoAspectMode::Fit, 1440, 1080);
    CHECK(!pip_tab.fullscreen);
    CHECK(std::abs(pip_tab.x - 1479) <= 2);
    CHECK(std::abs(pip_tab.y - 996) <= 2);
    CHECK(std::abs(pip_tab.w - 455) <= 2);
    CHECK(std::abs(pip_tab.h - 256) <= 2);

    // Fullscreen Fit on 4:3 tablet preserves 16:9 letterboxed inside 2048x1536.
    const auto fs_tab = clamp_display_rect(0, 0, 1440, 1080, 2048, 1536, VideoAspectMode::Fit, 1440, 1080);
    CHECK(fs_tab.fullscreen);
    CHECK_EQ(fs_tab.x, 0);
    CHECK_EQ(fs_tab.w, 2048);
    CHECK_EQ(fs_tab.h, 1152);
    CHECK_EQ(fs_tab.y, 192);

    // map_touch_to_logical round-trip on 2400x1080 and 1440x1080.
    int lx = 0, ly = 0;
    CHECK(map_touch_to_logical(0.5f, 0.5f, 2400, 1080, 2400, 1080, lx, ly));
    CHECK_EQ(lx, 1200);
    CHECK_EQ(ly, 540);
    CHECK(map_touch_to_logical(0.1f, 0.25f, 2400, 1080, 2400, 1080, lx, ly));
    CHECK_EQ(lx, 240);
    CHECK_EQ(ly, 270);
    CHECK(map_touch_to_logical(0.75f, 0.5f, 2048, 1536, 1440, 1080, lx, ly));
    CHECK_EQ(lx, 1080);
    CHECK_EQ(ly, 540);
    CHECK(map_touch_to_logical(0.0f, 1.0f, 2048, 1536, 1440, 1080, lx, ly));
    CHECK_EQ(lx, 0);
    CHECK_EQ(ly, 1079);
}

static void test_portable_regression_fixes() {
    // 1. StreamMenuTouchBarrier: blocks tap-through during 1-frame close lag & swipe-dismiss.
    {
        StreamMenuTouchBarrier b;
        CHECK(!b.blocked());
        CHECK_EQ(b.active_finger_count(), 0);

        // Tap closes menu before post-close frame presents -> barrier stays active until frame presents.
        b.sync(true, false);
        b.note_touch(TouchEventKind::Down, 1);
        CHECK_EQ(b.active_finger_count(), 1);
        b.note_touch(TouchEventKind::Up, 1);
        CHECK_EQ(b.active_finger_count(), 0);
        b.sync(false, false);
        CHECK(b.blocked());

        // Stray second finger lands while menu is still visually painted -> tracked and stays blocked
        // even after the post-close frame presents, until that finger lifts.
        b.note_touch(TouchEventKind::Down, 2);
        b.sync(false, true);
        CHECK(b.blocked());
        b.note_touch(TouchEventKind::Up, 2);
        b.sync(false, true);
        CHECK(!b.blocked());

        // Swipe-dismiss while finger is still held on glass: stays blocked until finger lifts.
        b.sync(true, false);
        b.note_touch(TouchEventKind::Down, 3);
        b.sync(false, true);
        CHECK(b.blocked());
        CHECK_EQ(b.active_finger_count(), 1);
        b.note_touch(TouchEventKind::Motion, 3);
        b.sync(false, true);
        CHECK(b.blocked());
        b.note_touch(TouchEventKind::Up, 3);
        b.sync(false, true);
        CHECK(!b.blocked());

        // Physical controller closes menu with 0 fingers down and frame already presented -> clears immediately.
        b.sync(true, false);
        b.sync(false, true);
        CHECK(!b.blocked());

        // Re-opening menu or reset() clears any active barrier cleanly.
        b.sync(true, false);
        b.note_touch(TouchEventKind::Down, 4);
        b.sync(false, false);
        CHECK(b.blocked());
        b.sync(true, false);
        CHECK(!b.blocked());
        b.sync(false, false);
        CHECK(b.blocked());
        b.reset();
        CHECK(!b.blocked());
        CHECK_EQ(b.active_finger_count(), 0);
    }

    // 2. Clipped hit-rect intersection: scrolled-out rows never overlap header/tabs or Close X.
    {
        // Fully above clip band [180, 1400] -> empty.
        CHECK(ui::clip_hit_rect_vertical(24, 80, 672, 90, 180, 1400).empty());
        CHECK(ui::clip_hit_rect_vertical(24, 90, 672, 90, 180, 1400).empty());  // tangent at top

        // Partially overlapping top clip edge (e.g. scrolled-up row under Portrait category strip).
        const auto top_clip = ui::clip_hit_rect_vertical(24, 120, 672, 110, 180, 1400);
        CHECK(!top_clip.empty());
        CHECK_EQ(top_clip.x, 24);
        CHECK_EQ(top_clip.y, 180);
        CHECK_EQ(top_clip.w, 672);
        CHECK_EQ(top_clip.h, 50);

        // Partially overlapping bottom clip edge.
        const auto bot_clip = ui::clip_hit_rect_vertical(24, 1360, 672, 100, 180, 1400);
        CHECK(!bot_clip.empty());
        CHECK_EQ(bot_clip.y, 1360);
        CHECK_EQ(bot_clip.h, 40);

        // Fully below clip band -> empty.
        CHECK(ui::clip_hit_rect_vertical(24, 1400, 672, 100, 180, 1400).empty());
        CHECK(ui::clip_hit_rect_vertical(24, 1450, 672, 100, 180, 1400).empty());

        // Fully inside clip band -> unchanged.
        const auto inside = ui::clip_hit_rect_vertical(24, 300, 672, 94, 180, 1400);
        CHECK(!inside.empty());
        CHECK_EQ(inside.y, 300);
        CHECK_EQ(inside.h, 94);

        // Invalid clip range -> empty.
        CHECK(ui::clip_hit_rect_vertical(24, 300, 672, 94, 500, 500).empty());
        CHECK(ui::clip_hit_rect_vertical(24, 300, 672, 94, 600, 500).empty());
    }

    // 3. Stepper slider layout: zero chevron/value collision at narrow Portrait w=220, exact TV at w=300.
    {
        const auto tv_rest = ui::compute_stepper_slider_layout(1000, 300, false);
        CHECK_EQ(tv_rest.track_x, 1000);
        CHECK_EQ(tv_rest.track_w, 162);
        CHECK_EQ(tv_rest.label_max_w, 124);
        CHECK_EQ(tv_rest.label_x_right, 1300);

        const auto tv_edit = ui::compute_stepper_slider_layout(1000, 300, true);
        CHECK_EQ(tv_edit.track_x, 1024);
        CHECK_EQ(tv_edit.track_w, 114);
        CHECK_EQ(tv_edit.label_max_w, 124);
        CHECK(tv_edit.right_chevron_cx + tv_edit.chevron_size / 2 < tv_edit.label_x_right - tv_edit.label_max_w);

        for (int w : {180, 200, 220, 240, 259, 260, 300}) {
            const auto edit = ui::compute_stepper_slider_layout(400, w, true);
            const int left_chev_right = edit.left_chevron_cx + edit.chevron_size / 2;
            const int right_chev_left = edit.right_chevron_cx - edit.chevron_size / 2;
            const int right_chev_right = edit.right_chevron_cx + edit.chevron_size / 2;
            const int label_left = edit.label_x_right - edit.label_max_w;
            CHECK(left_chev_right <= edit.track_x);
            CHECK(edit.track_x + edit.track_w <= right_chev_left);
            CHECK(right_chev_right < label_left);
        }

        // Help Card max wrapped lines strictly fits inside hh=384 (avail_h = 384 - 82 - 24 = 278).
        const int lines_normal = ui::max_wrapped_lines_for_height(278, 34, 8);
        CHECK(lines_normal * 34 + (lines_normal - 1) * 8 <= 278);
        CHECK((lines_normal + 1) * 34 + lines_normal * 8 > 278);
        const int lines_xlarge = ui::max_wrapped_lines_for_height(278, 44, 8);
        CHECK(lines_xlarge * 44 + (lines_xlarge - 1) * 8 <= 278);
        CHECK((lines_xlarge + 1) * 44 + lines_xlarge * 8 > 278);
    }

    // 4. Floating PiP dock geometry: exact TV 1920x1080 parity + PhonePortrait bottom-bar clearance.
    {
        const auto tv = ui::compute_pip_dock_geom(ui::LayoutMode::Tv, 1920, 1080, {});
        CHECK_EQ(tv.px, 1420);
        CHECK_EQ(tv.py, 695);
        CHECK_EQ(tv.pw, 420);
        CHECK_EQ(tv.ph, 307);
        CHECK_EQ(tv.video_x, 1431);
        CHECK_EQ(tv.video_y, 737);
        CHECK_EQ(tv.video_w, 398);
        CHECK_EQ(tv.video_h, 223);

        const ui::SafeInsets pp_safe{56, 0, 42, 0};
        const auto pp_cm = ui::compute_shell_chrome_metrics(ui::LayoutMode::PhonePortrait, 720, pp_safe);
        const int pp_content_bottom = 1600 - pp_safe.bottom - pp_cm.bottom_bar_h;
        const auto pp = ui::compute_pip_dock_geom(ui::LayoutMode::PhonePortrait, 720, 1600, pp_safe);
        CHECK(pp.px >= 0 && pp.px + pp.pw <= 720);
        CHECK(pp.py >= pp_safe.top);
        CHECK(pp.py + pp.ph <= pp_content_bottom);  // clears 88px bottom nav bar + safe.bottom
        CHECK(pp_content_bottom - (pp.py + pp.ph) >= 12);

        const ui::SafeInsets pl_safe{0, 56, 28, 56};
        const auto pl = ui::compute_pip_dock_geom(ui::LayoutMode::PhoneLandscape, 1600, 720, pl_safe);
        CHECK(pl.px >= pl_safe.left && pl.px + pl.pw <= 1600 - pl_safe.right);
        CHECK(pl.py >= 0 && pl.py + pl.ph <= 720 - pl_safe.bottom);
    }

    // 5. Mouse / Samsung DeX pointer scaling: never double-scales when SDL logical size is active.
    {
        // Android 2400x1080 physical window with 1600x720 SDL logical canvas:
        // SDL_RendererEventWatch already delivered logical (800, 360) for center click.
        const auto dex_mid = ui::resolve_pointer_from_window(800, 360, 1600, 720, 2400, 1080, 1600, 720);
        CHECK_EQ(dex_mid.x, 800);
        CHECK_EQ(dex_mid.y, 360);
        const auto dex_edge = ui::resolve_pointer_from_window(1599, 719, 1600, 720, 2400, 1080, 1600, 720);
        CHECK_EQ(dex_edge.x, 1599);
        CHECK_EQ(dex_edge.y, 719);

        // 4K TV (3840x2160 physical) with 1920x1080 logical canvas: no double-scaling.
        const auto tv_4k = ui::resolve_pointer_from_window(1440, 810, 1920, 1080, 3840, 2160, 1920, 1080);
        CHECK_EQ(tv_4k.x, 1440);
        CHECK_EQ(tv_4k.y, 810);

        // Fallback when SDL logical size is NOT active (ren_lw == 0, ren_lh == 0): scales window -> UI.
        const auto fallback = ui::resolve_pointer_from_window(1200, 540, 0, 0, 2400, 1080, 1600, 720);
        CHECK_EQ(fallback.x, 800);
        CHECK_EQ(fallback.y, 360);

        // Out-of-bounds coords clamp safely into [0, ui_lw - 1] x [0, ui_lh - 1].
        const auto clamped_neg = ui::resolve_pointer_from_window(-40, -10, 1600, 720, 2400, 1080, 1600, 720);
        CHECK_EQ(clamped_neg.x, 0);
        CHECK_EQ(clamped_neg.y, 0);
        const auto clamped_hi = ui::resolve_pointer_from_window(9999, 9999, 1600, 720, 2400, 1080, 1600, 720);
        CHECK_EQ(clamped_hi.x, 1599);
        CHECK_EQ(clamped_hi.y, 719);
    }

    // 6. Viewport-change native video display-rect resync mode selection (TV fullscreen no-op +
    //    P0 Portrait PiP -> Landscape fullscreen resume on portable devices).
    {
        using ports::FormFactor;
        using ui::ViewportVideoResyncMode;
        using ui::resolve_viewport_video_resync;

        // TV fullscreen stream stays permanently 1920x1080 -> NoOp (prevents redundant mid-stream
        // NDL_DirectVideoSetArea calls on LG webOS 4 SDL resize events).
        CHECK(resolve_viewport_video_resync(FormFactor::Tv, true, false, false, false) ==
              ViewportVideoResyncMode::None);
        CHECK(resolve_viewport_video_resync(FormFactor::Tv, true, false, true, false) ==
              ViewportVideoResyncMode::None);
        // TV live PiP still resyncs PiP rect; paused PiP stays untouched.
        CHECK(resolve_viewport_video_resync(FormFactor::Tv, true, true, true, false) ==
              ViewportVideoResyncMode::PipRect);
        CHECK(resolve_viewport_video_resync(FormFactor::Tv, true, true, true, true) ==
              ViewportVideoResyncMode::None);

        // Phone, Tablet, and Desktop live PiP resyncs PiP rect; fullscreen stream (including
        // Portrait PiP -> Resume Fullscreen rotating to Landscape) MUST resync fullscreen rect
        // so mVideoLogical updates from 720x1600 to 1600x720.
        for (const FormFactor ff : {FormFactor::Phone, FormFactor::Tablet, FormFactor::Desktop}) {
            CHECK(resolve_viewport_video_resync(ff, true, true, true, false) ==
                  ViewportVideoResyncMode::PipRect);
            CHECK(resolve_viewport_video_resync(ff, true, false, false, false) ==
                  ViewportVideoResyncMode::Fullscreen);
            CHECK(resolve_viewport_video_resync(ff, true, false, true, false) ==
                  ViewportVideoResyncMode::Fullscreen);
            CHECK(resolve_viewport_video_resync(ff, true, true, true, true) ==
                  ViewportVideoResyncMode::None);
            CHECK(resolve_viewport_video_resync(ff, true, true, false, false) ==
                  ViewportVideoResyncMode::None);
            CHECK(resolve_viewport_video_resync(ff, false, false, false, false) ==
                  ViewportVideoResyncMode::None);
            CHECK(resolve_viewport_video_resync(ff, false, true, true, false) ==
                  ViewportVideoResyncMode::None);
        }
        // Inactive stream on TV -> NoOp.
        CHECK(resolve_viewport_video_resync(FormFactor::Tv, false, false, false, false) ==
              ViewportVideoResyncMode::None);
        CHECK(resolve_viewport_video_resync(FormFactor::Tv, false, true, true, false) ==
              ViewportVideoResyncMode::None);

        // Verify Android applyVideoSurfaceLayout parity: stale 720x1600 logical rect on a 1600x720
        // landscape canvas squashes to 1080x1080 (non-fullscreen), whereas resyncing to 1600x720
        // restores fullscreen fit inside 2400x1080.
        const auto stale = clamp_display_rect(0, 0, 720, 1600, 2400, 1080, VideoAspectMode::Fit, 1600, 720);
        CHECK(!stale.fullscreen);
        const auto resynced =
            clamp_display_rect(0, 0, 1600, 720, 2400, 1080, VideoAspectMode::Fit, 1600, 720);
        CHECK(resynced.fullscreen);
        CHECK_EQ(resynced.w, 1920);
        CHECK_EQ(resynced.h, 1080);
    }

    // 7. StreamMenuTouchBarrier swap-wait drain hardening (P2): stray Down queued during post-close
    //    SDL_RenderPresent wait stays suppressed until lifted, while empty drain clears immediately.
    {
        StreamMenuTouchBarrier b;
        TouchEventQueue q;
        AndroidTouchGamepad pad(16.0f / 9.0f);
        pad.set_visibility(TouchVisibility::Visible);
        const auto &btn_a = find_ctrl(pad, TouchControlId::A);

        // Tick N: menu open, finger 1 taps Close X -> menu closes before post-close frame presents.
        b.begin_batch(true);
        b.note_touch(TouchEventKind::Down, 1);
        b.note_touch(TouchEventKind::Up, 1);
        b.begin_batch(false);
        b.finish_batch(false, false);
        CHECK(b.blocked());

        // During Tick N+1's SDL_RenderPresent swap wait, a stray tap Down(7) lands on Button A;
        // then SDL_RenderPresent completes (post_close_presented == true).
        q.push(TouchEventKind::Down, 7, btn_a.cx, btn_a.cy);
        auto batch = q.drain();
        b.begin_batch(false);
        CHECK(b.blocked());
        for (const auto &ev : batch) {
            if (!b.consume_if_blocked(ev.kind, ev.finger_id)) {
                pad.finger_down(ev.finger_id, ev.x, ev.y);
            }
        }
        b.finish_batch(false, true);
        CHECK_EQ(pad.current_state().buttons, uint16_t{0});
        CHECK(b.blocked());
        CHECK_EQ(b.active_finger_count(), 1);

        // Tick N+2: finger 7 moves while still held -> remains suppressed.
        q.push(TouchEventKind::Motion, 7, btn_a.cx, btn_a.cy);
        batch = q.drain();
        b.begin_batch(false);
        for (const auto &ev : batch) {
            CHECK(b.consume_if_blocked(ev.kind, ev.finger_id));
        }
        b.finish_batch(false, true);
        CHECK(b.blocked());

        // Tick N+3: finger 7 lifts -> swallowed, then barrier clears after batch.
        q.push(TouchEventKind::Up, 7, btn_a.cx, btn_a.cy);
        batch = q.drain();
        b.begin_batch(false);
        for (const auto &ev : batch) {
            CHECK(b.consume_if_blocked(ev.kind, ev.finger_id));
        }
        b.finish_batch(false, true);
        CHECK(!b.blocked());
        CHECK_EQ(b.active_finger_count(), 0);

        // Tick N+4: fresh legitimate tap on Button A passes through cleanly, then lifts.
        q.push(TouchEventKind::Down, 8, btn_a.cx, btn_a.cy);
        batch = q.drain();
        b.begin_batch(false);
        for (const auto &ev : batch) {
            if (!b.consume_if_blocked(ev.kind, ev.finger_id)) {
                pad.finger_down(ev.finger_id, ev.x, ev.y);
            }
        }
        b.finish_batch(false, true);
        CHECK((pad.current_state().buttons & GamepadButton::kA) != 0);
        q.push(TouchEventKind::Up, 8, btn_a.cx, btn_a.cy);
        batch = q.drain();
        b.begin_batch(false);
        for (const auto &ev : batch) {
            if (!b.consume_if_blocked(ev.kind, ev.finger_id)) {
                pad.finger_up(ev.finger_id, ev.x, ev.y);
            }
        }
        b.finish_batch(false, true);
        CHECK_EQ(b.active_finger_count(), 0);

        // Empty-drain immediate clear: when no stray touch arrives during swap wait, Tick N+1
        // clears the barrier immediately so Tick N+2 accepts input with zero extra lag.
        b.begin_batch(true);
        b.finish_batch(true, false);
        b.begin_batch(false);
        b.finish_batch(false, false);
        CHECK(b.blocked());
        batch = q.drain();
        CHECK(batch.empty());
        b.begin_batch(false);
        b.finish_batch(false, true);
        CHECK(!b.blocked());
    }

    // 8. GameDetail focus navigation across Portrait (stacked Play -> Favorite / [Favorite | Back]),
    //    Landscape, and TV (horizontal [Play | Favorite]).
    {
        for (ui::LayoutMode port : {ui::LayoutMode::PhonePortrait, ui::LayoutMode::TabletPortrait}) {
            CHECK_EQ(ui::detail_step_focus_for_mode(port, 0, true, 0, -1), -1);
            CHECK_EQ(ui::detail_step_focus_for_mode(port, 0, true, 0, 1), 1);
            CHECK_EQ(ui::detail_step_focus_for_mode(port, 1, true, 0, -1), 0);
            CHECK_EQ(ui::detail_step_focus_for_mode(port, 1, true, 1, 0), 1);
            // Non-cloud-playable preserves [Favorite (1) | Back (2)].
            CHECK_EQ(ui::detail_step_focus_for_mode(port, 0, false, 0, 1), 1);
            CHECK_EQ(ui::detail_step_focus_for_mode(port, 1, false, 1, 0), 2);
            CHECK_EQ(ui::detail_step_focus_for_mode(port, 2, false, -1, 0), 1);
        }
        for (ui::LayoutMode land : {ui::LayoutMode::PhoneLandscape, ui::LayoutMode::TabletLandscape}) {
            CHECK_EQ(ui::detail_step_focus_for_mode(land, 0, true, 1, 0), 1);
            CHECK_EQ(ui::detail_step_focus_for_mode(land, 1, true, 1, 0), 1);
            CHECK_EQ(ui::detail_step_focus_for_mode(land, 1, true, -1, 0), 0);
            CHECK_EQ(ui::detail_step_focus_for_mode(land, 0, true, -1, 0), 0);
            CHECK_EQ(ui::detail_step_focus_for_mode(land, 0, true, 0, -1), -1);
        }
        CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::Tv, 0, true, 1, 0), 1);
        CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::Tv, 1, true, -1, 0), 0);
        CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::Tv, 1, true, 1, 0), 1);
    }

    // 9. Phone Controller Picker 2D D-pad navigation parity across Portrait (stacked list with
    //    2-button paired bar [0=Use as controller | 1=Forget] + 2-row footer [Scan | Manual IP] /
    //    [Close]) and Landscape (2-column body + 3-button footer).
    {
        // Portrait: 1 Paired TV (0), 2 Nearby TVs (1, 2), Footer Scan(3) | Manual(4), Close(5).
        for (ui::LayoutMode port : {ui::LayoutMode::PhonePortrait, ui::LayoutMode::TabletPortrait}) {
            // Paired row horizontal subfocus 0 -> 1 -> 1, back 1 -> 0 -> 0.
            auto f = ui::cast_picker_step_focus(port, 1, 2, {0, 0}, 1, 0);
            CHECK_EQ(f.focus, 0);
            CHECK_EQ(f.subfocus, 1);
            f = ui::cast_picker_step_focus(port, 1, 2, f, 1, 0);
            CHECK_EQ(f.focus, 0);
            CHECK_EQ(f.subfocus, 1);
            f = ui::cast_picker_step_focus(port, 1, 2, f, -1, 0);
            CHECK_EQ(f.focus, 0);
            CHECK_EQ(f.subfocus, 0);
            f = ui::cast_picker_step_focus(port, 1, 2, f, -1, 0);
            CHECK_EQ(f.focus, 0);
            CHECK_EQ(f.subfocus, 0);

            // Down walks stacked list -> Footer Row 1 Scan(3) -> Footer Row 2 Close(5).
            f = ui::cast_picker_step_focus(port, 1, 2, {0, 0}, 0, 1);
            CHECK_EQ(f.focus, 1);
            f = ui::cast_picker_step_focus(port, 1, 2, f, 0, 1);
            CHECK_EQ(f.focus, 2);
            f = ui::cast_picker_step_focus(port, 1, 2, f, 0, 1);
            CHECK_EQ(f.focus, 3);  // Scan again
            // Down from Scan again MUST go down to Close(5), NEVER right to Manual IP(4)!
            f = ui::cast_picker_step_focus(port, 1, 2, {3, 0}, 0, 1);
            CHECK_EQ(f.focus, 5);
            // Left from Close(5) MUST stay on Close(5), NEVER jump up to Manual IP(4)!
            f = ui::cast_picker_step_focus(port, 1, 2, {5, 0}, -1, 0);
            CHECK_EQ(f.focus, 5);
            // Up from Close(5) returns to Footer Row 1 Scan(3); Right moves to Manual IP(4).
            f = ui::cast_picker_step_focus(port, 1, 2, {5, 0}, 0, -1);
            CHECK_EQ(f.focus, 3);
            f = ui::cast_picker_step_focus(port, 1, 2, {3, 0}, 1, 0);
            CHECK_EQ(f.focus, 4);
            // Right from Manual IP(4) MUST stay on Manual IP(4), NEVER jump down to Close(5)!
            f = ui::cast_picker_step_focus(port, 1, 2, {4, 0}, 1, 0);
            CHECK_EQ(f.focus, 4);
            // Down from Manual IP(4) moves to Close(5); Up from Manual IP(4) returns to list(2).
            f = ui::cast_picker_step_focus(port, 1, 2, {4, 0}, 0, 1);
            CHECK_EQ(f.focus, 5);
            f = ui::cast_picker_step_focus(port, 1, 2, {4, 0}, 0, -1);
            CHECK_EQ(f.focus, 2);
        }

        // Landscape: 2-column body (Left Paired 0..1 | Right Nearby 2..3) over 1-row footer
        // [Scan(4) | Manual IP(5) | Close(6)].
        for (ui::LayoutMode land :
             {ui::LayoutMode::PhoneLandscape, ui::LayoutMode::TabletLandscape}) {
            // Crossing Right from Paired row 1 Forget(subfocus=1) enters Nearby row 1 (focus=3).
            auto f = ui::cast_picker_step_focus(land, 2, 2, {1, 1}, 1, 0);
            CHECK_EQ(f.focus, 3);
            // Crossing Left from Nearby row 1 (focus=3) returns to Paired row 1 Forget(subfocus=1).
            f = ui::cast_picker_step_focus(land, 2, 2, {3, 0}, -1, 0);
            CHECK_EQ(f.focus, 1);
            CHECK_EQ(f.subfocus, 1);

            // Down from Left column bottom (1) -> Scan(4); Down from Scan(4) stays on Scan(4)!
            f = ui::cast_picker_step_focus(land, 2, 2, {1, 0}, 0, 1);
            CHECK_EQ(f.focus, 4);
            f = ui::cast_picker_step_focus(land, 2, 2, {4, 0}, 0, 1);
            CHECK_EQ(f.focus, 4);

            // Down from Right column bottom (3) -> Close(6); Up from Close(6) -> Right column (3)!
            f = ui::cast_picker_step_focus(land, 2, 2, {3, 0}, 0, 1);
            CHECK_EQ(f.focus, 6);
            f = ui::cast_picker_step_focus(land, 2, 2, {6, 0}, 0, -1);
            CHECK_EQ(f.focus, 3);

            // Horizontal footer movement: Scan(4) <-> Manual(5) <-> Close(6).
            CHECK_EQ(ui::cast_picker_step_focus(land, 2, 2, {4, 0}, 1, 0).focus, 5);
            CHECK_EQ(ui::cast_picker_step_focus(land, 2, 2, {5, 0}, 1, 0).focus, 6);
            CHECK_EQ(ui::cast_picker_step_focus(land, 2, 2, {6, 0}, -1, 0).focus, 5);
            CHECK_EQ(ui::cast_picker_step_focus(land, 2, 2, {5, 0}, -1, 0).focus, 4);

            // Empty Paired column fallback: Up from Scan(2) lands on Nearby bottom (1).
            CHECK_EQ(ui::cast_picker_step_focus(land, 0, 2, {2, 0}, 0, -1).focus, 1);
            // Empty Nearby column fallback: Up from Close(4) lands on Paired bottom (1).
            CHECK_EQ(ui::cast_picker_step_focus(land, 2, 0, {4, 0}, 0, -1).focus, 1);
            // Both columns empty: Up from any footer button stays safely on footer.
            CHECK_EQ(ui::cast_picker_step_focus(land, 0, 0, {2, 0}, 0, -1).focus, 2);
        }
    }

    // 10. Continuous portable touch drag-scroll math: natural direction, [0, max_scroll] clamping,
    //     resize re-clamp, D-pad focus sync, scrollbar metrics, TV zero-mutation invariant, and
    //     clipped hit-rects under non-zero scroll_px across Library, Settings, Consoles, GameDetail.
    {
        CHECK(!ui::supports_touch_drag_scroll(ui::LayoutMode::Tv));
        CHECK(ui::supports_touch_drag_scroll(ui::LayoutMode::PhonePortrait));
        CHECK(ui::supports_touch_drag_scroll(ui::LayoutMode::PhoneLandscape));
        CHECK(ui::supports_touch_drag_scroll(ui::LayoutMode::TabletPortrait));
        CHECK(ui::supports_touch_drag_scroll(ui::LayoutMode::TabletLandscape));

        // Natural scroll direction: finger UP (dy < 0) increases scroll_px; finger DOWN (dy > 0) decreases.
        CHECK_EQ(ui::apply_touch_scroll_delta(0, -120.0f, 600, ui::LayoutMode::PhonePortrait), 120);
        CHECK_EQ(ui::apply_touch_scroll_delta(120, -80.0f, 600, ui::LayoutMode::PhonePortrait), 200);
        CHECK_EQ(ui::apply_touch_scroll_delta(200, 60.0f, 600, ui::LayoutMode::PhonePortrait), 140);
        // Clamped strictly to [0, max_scroll].
        CHECK_EQ(ui::apply_touch_scroll_delta(550, -200.0f, 600, ui::LayoutMode::PhonePortrait), 600);
        CHECK_EQ(ui::apply_touch_scroll_delta(40, 200.0f, 600, ui::LayoutMode::PhonePortrait), 0);
        // Non-overflowing content (max_scroll <= 0) and non-finite deltas never produce invalid offsets.
        CHECK_EQ(ui::apply_touch_scroll_delta(0, -100.0f, 0, ui::LayoutMode::PhonePortrait), 0);
        CHECK_EQ(ui::apply_touch_scroll_delta(50, -100.0f, -10, ui::LayoutMode::PhonePortrait), 0);
        CHECK_EQ(ui::apply_touch_scroll_delta(150, std::numeric_limits<float>::quiet_NaN(), 600,
                                              ui::LayoutMode::PhonePortrait),
                 150);
        // TV zero-mutation invariant: FormFactor::Tv MUST always stay 0!
        CHECK_EQ(ui::apply_touch_scroll_delta(0, -150.0f, 600, ui::LayoutMode::Tv), 0);
        CHECK_EQ(ui::apply_touch_scroll_delta(200, -50.0f, 600, ui::LayoutMode::Tv), 0);
        CHECK_EQ(ui::clamp_scroll_px(250, 600, ui::LayoutMode::Tv), 0);
        CHECK_EQ(ui::sync_scroll_px_for_item(250, 500, 90, 400, 600, 12, ui::LayoutMode::Tv), 0);

        // Resize / rotation re-clamp when viewport grows and max_scroll shrinks.
        CHECK_EQ(ui::clamp_scroll_px(540, 320, ui::LayoutMode::PhoneLandscape), 320);
        CHECK_EQ(ui::clamp_scroll_px(540, 0, ui::LayoutMode::TabletLandscape), 0);

        // D-pad focus sync after touch drag: visible item does not jump; off-screen item scrolls minimally.
        CHECK_EQ(ui::sync_scroll_px_for_item(200, 260, 90, 400, 800, 12, ui::LayoutMode::PhonePortrait), 200);
        CHECK_EQ(ui::sync_scroll_px_for_item(400, 120, 90, 400, 800, 12, ui::LayoutMode::PhonePortrait), 108);
        CHECK_EQ(ui::sync_scroll_px_for_item(100, 560, 90, 400, 800, 12, ui::LayoutMode::PhonePortrait), 262);
        CHECK_EQ(ui::sync_scroll_px_for_item(100, 0, 90, 400, 800, 12, ui::LayoutMode::PhonePortrait), 0);

        // Slim scrollbar metrics: hidden when no overflow, clamped thumb within track when overflowing.
        CHECK(!ui::compute_scrollbar_metrics(200, 500, 500, 480, 0).visible);
        const auto sb_top = ui::compute_scrollbar_metrics(200, 500, 500, 1000, 0);
        CHECK(sb_top.visible);
        CHECK_EQ(sb_top.thumb_y, 200);
        CHECK_EQ(sb_top.thumb_h, 250);
        const auto sb_bot = ui::compute_scrollbar_metrics(200, 500, 500, 1000, 500);
        CHECK_EQ(sb_bot.thumb_y + sb_bot.thumb_h, 700);

        // Clipped hit-rect verification under non-zero scroll_px:
        // Scrolled-out GameDetail Play button above header_bottom (156) cannot steal taps from Back pill;
        // scrolled-out bottom tile below content_bottom_y (1470) cannot steal taps from bottom nav bar.
        const auto detail_btn_scrolled_out =
            ui::clip_hit_rect_vertical(24, 540 - 480, 672, 86, 156, 1470);  // y=60..146 < 156
        CHECK(detail_btn_scrolled_out.empty());
        const auto detail_btn_partial =
            ui::clip_hit_rect_vertical(24, 540 - 420, 672, 86, 156, 1470);  // y=120..206 -> clipped [156, 206]
        CHECK(!detail_btn_partial.empty());
        CHECK_EQ(detail_btn_partial.y, 156);
        CHECK_EQ(detail_btn_partial.h, 50);
        // Point on pinned Back pill (y=100) is strictly outside the clipped Play button rect.
        CHECK(!(100 >= detail_btn_partial.y && 100 < detail_btn_partial.y + detail_btn_partial.h));
        // Bottom Library tile overlapping bottom nav bar [1470, 1600] clips strictly at 1470.
        const auto lib_tile_bottom =
            ui::clip_hit_rect_vertical(24, 1380, 328, 328, 350, 1470);
        CHECK(!lib_tile_bottom.empty());
        CHECK_EQ(lib_tile_bottom.y, 1380);
        CHECK_EQ(lib_tile_bottom.y + lib_tile_bottom.h, 1470);
        // Point inside bottom nav bar (y=1510) cannot hit the clipped tile.
        CHECK(!(1510 >= lib_tile_bottom.y && 1510 < lib_tile_bottom.y + lib_tile_bottom.h));

        // PR #133 Review Finding #2: Consoles rotation from non-scrolling landscape (focus=5, scroll_px=0)
        // to responsive PhonePortrait (cols=1, pitch=172, visible_rows=4, max_scroll=520) starts touch
        // drag cleanly from the exact rendered offset without jumping back to 0.
        const int con_rot_px = ui::effective_consoles_portable_scroll_px(
            true, false, 0, 0, 5, 5, false, 6, 1, 4, 172, 520, -3);
        CHECK_EQ(con_rot_px, 344);  // row 2 * 172 puts focused row 5 cleanly in view
        const int con_after_drag =
            ui::apply_touch_scroll_delta(con_rot_px, -30.0f, 520, ui::LayoutMode::PhonePortrait);
        CHECK_EQ(con_after_drag, 374);  // smooth +30px from 344, zero snap-to-top!

        // PR #133 Review Finding #4: D-pad Down from focused header on scrolled Consoles & GameDetail
        // restores visibility so focus never lands on an off-screen clipped card or Play button.
        CHECK_EQ(ui::sync_scroll_px_for_item(450, 0, 156, 700, 520, 0, ui::LayoutMode::PhonePortrait), 0);
        // GameDetail Play button at buttons_top - content_top = 340, scrolled down to 450 -> scrolls up cleanly.
        const int detail_synced =
            ui::sync_scroll_px_for_item(450, 340, 176, 1200, 600, 16, ui::LayoutMode::PhonePortrait);
        CHECK_EQ(detail_synced, 324);  // 340 - 16 edge pad brings Play button fully into viewport

        // PR #133 Review Finding #5: wrapped_block_advance_px() matches screens::draw_wrapped()
        // exact vertical advance (including trailing line_gap per drawn line; zero +4/+12 px drift).
        CHECK_EQ(ui::wrapped_block_advance_px(0, 30, 6), 0);
        CHECK_EQ(ui::wrapped_block_advance_px(1, 30, 6), 36);
        CHECK_EQ(ui::wrapped_block_advance_px(2, 56, 6), 124);
        CHECK_EQ(ui::wrapped_block_advance_px(11, 28, 6), 374);
    }

    // 11. Wireless Phone Controller Picker 2-button paired bar ([0=Use as controller | 1=Forget])
    //     plus Controller Mode top-center status bar & [Disconnect] pill hit-test isolation vs
    //     AndroidTouchGamepad.
    {
        // 11a. Portrait multi-row paired list preserves 2-button subfocus [0, 1] and vertical stepping.
        for (ui::LayoutMode port : {ui::LayoutMode::PhonePortrait, ui::LayoutMode::TabletPortrait}) {
            CHECK_EQ(ui::cast_picker_step_focus(port, 2, 1, {0, 0}, 1, 0).subfocus, 1);
            CHECK_EQ(ui::cast_picker_step_focus(port, 2, 1, {0, 1}, 1, 0).subfocus, 1);
            CHECK_EQ(ui::cast_picker_step_focus(port, 2, 1, {0, 1}, -1, 0).subfocus, 0);
            auto f = ui::cast_picker_step_focus(port, 2, 1, {0, 1}, 0, 1);
            CHECK_EQ(f.focus, 1);
            CHECK_EQ(f.subfocus, 1);  // preserves button column across stacked paired cards
            f = ui::cast_picker_step_focus(port, 2, 1, {1, 0}, 0, -1);
            CHECK_EQ(f.focus, 0);
            CHECK_EQ(f.subfocus, 0);
        }

        // 11b. Landscape 2-button paired card: crossing Right from Forget(1) enters Nearby column,
        //      and crossing Left from Nearby returns to Forget(1); Down from bottom row -> Scan.
        for (ui::LayoutMode land : {ui::LayoutMode::PhoneLandscape, ui::LayoutMode::TabletLandscape}) {
            auto f = ui::cast_picker_step_focus(land, 2, 2, {0, 0}, 1, 0);
            CHECK_EQ(f.focus, 0);
            CHECK_EQ(f.subfocus, 1);
            f = ui::cast_picker_step_focus(land, 2, 2, {0, 1}, 1, 0);
            CHECK_EQ(f.focus, 2);  // Nearby row 0
            f = ui::cast_picker_step_focus(land, 2, 2, {2, 0}, -1, 0);
            CHECK_EQ(f.focus, 0);
            CHECK_EQ(f.subfocus, 1);
            f = ui::cast_picker_step_focus(land, 2, 2, {1, 0}, 0, 1);
            CHECK_EQ(f.focus, 4);  // Scan footer
            f = ui::cast_picker_step_focus(land, 2, 2, {4, 0}, 0, -1);
            CHECK_EQ(f.focus, 1);
            CHECK_EQ(f.subfocus, 0);
        }

        // 11c. Hit-test isolation on PhoneLandscape (1600x720, 1440x720, 1280x720):
        //      Top-center status bar and [Disconnect] pill MUST NOT overlap LT/LB/RT/RB shoulders
        //      or ANY other AndroidTouchGamepad control (including hit-padding!).
        struct ModeCase {
            int w;
            int h;
            ui::SafeInsets safe;
        };
        const ModeCase cases[] = {
            {1600, 720, {0, 48, 0, 48}},
            {1440, 720, {0, 36, 0, 36}},
            {1280, 720, {0, 0, 0, 0}},
        };
        auto rects_overlap = [](int ax, int ay, int aw, int ah, int bx, int by, int bw, int bh) {
            return ax < bx + bw && ax + aw > bx && ay < by + bh && ay + ah > by;
        };
        for (const auto &mc : cases) {
            const ui::CompanionControllerBarLayout bar =
                ui::compute_companion_controller_bar(mc.w, mc.h, mc.safe);
            CHECK(bar.bar_w > 0 && bar.bar_h > 0);
            CHECK(bar.disconnect_w >= 120 && bar.disconnect_h >= 40);
            CHECK(bar.disconnect_x >= bar.bar_x &&
                  bar.disconnect_x + bar.disconnect_w <= bar.bar_x + bar.bar_w);
            CHECK(bar.disconnect_contains(bar.disconnect_x + bar.disconnect_w / 2,
                                          bar.disconnect_y + bar.disconnect_h / 2));
            CHECK(!bar.disconnect_contains(bar.bar_x + 4, bar.bar_y + bar.bar_h / 2));

            AndroidTouchGamepad pad(static_cast<float>(mc.w) / static_cast<float>(mc.h));
            pad.set_visibility(TouchVisibility::Visible);
            for (const auto &ctrl : pad.controls()) {
                // Include generous 1.12x hit padding around every touch control.
                TouchControlSpec padded = ctrl;
                padded.rx *= 1.12f;
                padded.ry *= 1.12f;
                const TouchPixelRect cr = control_to_pixel_rect(padded, mc.w, mc.h);
                CHECK(!rects_overlap(bar.bar_x, bar.bar_y, bar.bar_w, bar.bar_h,
                                     cr.x, cr.y, cr.w, cr.h));
                CHECK(!rects_overlap(bar.disconnect_x, bar.disconnect_y, bar.disconnect_w,
                                     bar.disconnect_h, cr.x, cr.y, cr.w, cr.h));
            }
            // Verify tapping the center of [Disconnect] normalized coords does not trigger any
            // gamepad button even if tested against AndroidTouchGamepad directly.
            const float dcx = (bar.disconnect_x + bar.disconnect_w * 0.5f) / static_cast<float>(mc.w);
            const float dcy = (bar.disconnect_y + bar.disconnect_h * 0.5f) / static_cast<float>(mc.h);
            pad.finger_down(77, dcx, dcy);
            CHECK_EQ(pad.current_state().buttons, uint16_t{0});
            CHECK_EQ(pad.current_state().lt, uint16_t{0});
            CHECK_EQ(pad.current_state().rt, uint16_t{0});
            CHECK_EQ(pad.current_state().lx, int16_t{0});
            CHECK_EQ(pad.current_state().rx, int16_t{0});
            pad.finger_up(77, dcx, dcy);
        }

        // 11d. [PR #139 P2-3] Disabling HideToggle collapse during Screen::CompanionController:
        //      tapping HideToggle or calling set_visibility(Collapsed) MUST NOT collapse controls,
        //      and disabling collapse while Collapsed immediately restores Visible.
        {
            AndroidTouchGamepad pad(16.0f / 9.0f);
            CHECK(pad.collapse_enabled());
            pad.set_visibility(TouchVisibility::Visible);
            const TouchControlSpec *hide_ctrl = nullptr;
            const TouchControlSpec *a_ctrl = nullptr;
            for (const auto &c : pad.controls()) {
                if (c.id == TouchControlId::HideToggle) hide_ctrl = &c;
                if (c.id == TouchControlId::A) a_ctrl = &c;
            }
            CHECK(hide_ctrl != nullptr);
            CHECK(a_ctrl != nullptr);

            // Normal streaming default: tapping HideToggle collapses controls.
            pad.finger_down(1, hide_ctrl->cx, hide_ctrl->cy);
            pad.finger_up(1, hide_ctrl->cx, hide_ctrl->cy);
            CHECK(pad.visibility() == TouchVisibility::Collapsed);

            // Entering CompanionController disables collapse and restores Visible immediately.
            pad.set_collapse_enabled(false);
            CHECK(!pad.collapse_enabled());
            CHECK(pad.visibility() == TouchVisibility::Visible);

            // Tapping HideToggle and set_visibility(Collapsed) are ignored while disabled.
            pad.finger_down(2, hide_ctrl->cx, hide_ctrl->cy);
            pad.finger_up(2, hide_ctrl->cx, hide_ctrl->cy);
            CHECK(pad.visibility() == TouchVisibility::Visible);
            pad.set_visibility(TouchVisibility::Collapsed);
            CHECK(pad.visibility() == TouchVisibility::Visible);

            // Regular gamepad buttons stay fully responsive while collapse is disabled.
            pad.finger_down(3, a_ctrl->cx, a_ctrl->cy);
            CHECK((pad.current_state().buttons & GamepadButton::kA) != 0);
            pad.finger_up(3, a_ctrl->cx, a_ctrl->cy);
            CHECK_EQ(pad.current_state().buttons, uint16_t{0});

            // Re-enabling collapse on exit restores HideToggle behavior for streaming.
            pad.set_collapse_enabled(true);
            CHECK(pad.collapse_enabled());
            pad.finger_down(4, hide_ctrl->cx, hide_ctrl->cy);
            pad.finger_up(4, hide_ctrl->cx, hide_ctrl->cy);
            CHECK(pad.visibility() == TouchVisibility::Collapsed);
        }

        // 12a. External display streaming bar clearance & button isolation across landscape sizes:
        //      Top status bar, [Menu], and [End] MUST NOT overlap any AndroidTouchGamepad control
        //      (including 1.12x hit padding) and tapping [Menu]/[End] must trigger zero pad state.
        {
            const ModeCase ext_cases[] = {
                {1600, 720, {0, 48, 0, 48}},
                {1440, 720, {0, 36, 0, 36}},
                {1280, 720, {0, 0, 0, 0}},
                {1920, 1080, {0, 0, 0, 0}},
            };
            for (const auto &mc : ext_cases) {
                const ui::ExternalDisplayBarLayout bar =
                    ui::compute_external_display_bar(mc.w, mc.h, mc.safe);
                CHECK(bar.bar_w > 0 && bar.bar_h > 0);
                CHECK(bar.menu_w >= 96 && bar.menu_h >= 40);
                CHECK(bar.end_w >= 96 && bar.end_h >= 40);
                CHECK(bar.menu_x >= bar.bar_x);
                CHECK(bar.menu_x + bar.menu_w < bar.end_x);
                CHECK(bar.end_x + bar.end_w <= bar.bar_x + bar.bar_w);
                CHECK(bar.menu_contains(bar.menu_x + bar.menu_w / 2, bar.menu_y + bar.menu_h / 2));
                CHECK(!bar.end_contains(bar.menu_x + bar.menu_w / 2, bar.menu_y + bar.menu_h / 2));
                CHECK(bar.end_contains(bar.end_x + bar.end_w / 2, bar.end_y + bar.end_h / 2));
                CHECK(!bar.menu_contains(bar.end_x + bar.end_w / 2, bar.end_y + bar.end_h / 2));
                CHECK(bar.any_button_contains(bar.menu_x + 4, bar.menu_y + 4));
                CHECK(bar.any_button_contains(bar.end_x + 4, bar.end_y + 4));
                CHECK(!bar.any_button_contains(bar.bar_x + 8, bar.bar_y + bar.bar_h / 2));

                AndroidTouchGamepad pad(static_cast<float>(mc.w) / static_cast<float>(mc.h));
                pad.set_visibility(TouchVisibility::Visible);
                for (const auto &ctrl : pad.controls()) {
                    TouchControlSpec padded = ctrl;
                    padded.rx *= 1.12f;
                    padded.ry *= 1.12f;
                    const TouchPixelRect cr = control_to_pixel_rect(padded, mc.w, mc.h);
                    CHECK(!rects_overlap(bar.bar_x, bar.bar_y, bar.bar_w, bar.bar_h,
                                         cr.x, cr.y, cr.w, cr.h));
                    CHECK(!rects_overlap(bar.menu_x, bar.menu_y, bar.menu_w, bar.menu_h,
                                         cr.x, cr.y, cr.w, cr.h));
                    CHECK(!rects_overlap(bar.end_x, bar.end_y, bar.end_w, bar.end_h,
                                         cr.x, cr.y, cr.w, cr.h));
                }
                const float mcx = (bar.menu_x + bar.menu_w * 0.5f) / static_cast<float>(mc.w);
                const float mcy = (bar.menu_y + bar.menu_h * 0.5f) / static_cast<float>(mc.h);
                pad.finger_down(81, mcx, mcy);
                CHECK_EQ(pad.current_state().buttons, uint16_t{0});
                CHECK_EQ(pad.current_state().lt, uint16_t{0});
                CHECK_EQ(pad.current_state().rt, uint16_t{0});
                pad.finger_up(81, mcx, mcy);

                const float ecx = (bar.end_x + bar.end_w * 0.5f) / static_cast<float>(mc.w);
                const float ecy = (bar.end_y + bar.end_h * 0.5f) / static_cast<float>(mc.h);
                pad.finger_down(82, ecx, ecy);
                CHECK_EQ(pad.current_state().buttons, uint16_t{0});
                CHECK_EQ(pad.current_state().lt, uint16_t{0});
                CHECK_EQ(pad.current_state().rt, uint16_t{0});
                pad.finger_up(82, ecx, ecy);
            }
        }

        // 12b. External display phone touch-controller lock & collapse restore policy.
        {
            AndroidTouchGamepad pad(16.0f / 9.0f);
            CHECK(pad.collapse_enabled());
            CHECK(pad.visibility() == TouchVisibility::Hidden);

            // External display connects during streaming with no physical pad: force Visible and lock collapse off.
            CHECK(sync_external_display_touch_mode(pad, true, true, false, false));
            CHECK(!pad.collapse_enabled());
            CHECK(pad.visibility() == TouchVisibility::Visible);
            pad.set_visibility(TouchVisibility::Collapsed);
            CHECK(pad.visibility() == TouchVisibility::Visible);

            // External display disconnects mid-stream: restore collapse_enabled(true).
            CHECK(sync_external_display_touch_mode(pad, true, false, false, false));
            CHECK(pad.collapse_enabled());
            pad.set_visibility(TouchVisibility::Collapsed);
            CHECK(pad.visibility() == TouchVisibility::Collapsed);

            // Re-plugging external display while Collapsed restores Visible immediately.
            CHECK(sync_external_display_touch_mode(pad, true, true, false, false));
            CHECK(!pad.collapse_enabled());
            CHECK(pad.visibility() == TouchVisibility::Visible);

            // Stream ends while external display is still attached: restore collapse_enabled(true).
            CHECK(sync_external_display_touch_mode(pad, false, true, false, false));
            CHECK(pad.collapse_enabled());

            // Physical pad attached during external display stream: lock collapse off, keep Hidden.
            pad.set_visibility(TouchVisibility::Hidden);
            CHECK(sync_external_display_touch_mode(pad, true, true, true, false));
            CHECK(!pad.collapse_enabled());
            CHECK(pad.visibility() == TouchVisibility::Hidden);

            // CompanionController active keeps collapse locked off even when streaming is inactive.
            pad.set_collapse_enabled(false);
            CHECK(!sync_external_display_touch_mode(pad, false, false, false, true));
            CHECK(!pad.collapse_enabled());
        }

        // 12c. Streaming touch routing with controller-lost overlay, idle warning, and narrow multi-window bar.
        {
            const StreamTouchRoute normal_ext = resolve_stream_touch_route(false, false, false, true);
            CHECK(!normal_ext.shell_modal && normal_ext.external_bar && normal_ext.touch_gamepad);

            const StreamTouchRoute normal_phone = resolve_stream_touch_route(false, false, false, false);
            CHECK(!normal_phone.shell_modal && !normal_phone.external_bar && normal_phone.touch_gamepad);

            // Controller-disconnected overlay must route touches to shell modal so [Continue anyway]
            // is tappable and neither touch_gamepad nor hidden ext_bar steals taps.
            const StreamTouchRoute pad_lost_ext = resolve_stream_touch_route(false, true, false, true);
            CHECK(pad_lost_ext.shell_modal && !pad_lost_ext.external_bar && !pad_lost_ext.touch_gamepad);

            const StreamTouchRoute menu_ext = resolve_stream_touch_route(true, false, false, true);
            CHECK(menu_ext.shell_modal && !menu_ext.external_bar && !menu_ext.touch_gamepad);

            // Idle warning suppresses invisible ext_bar hit-testing while keeping touch input active.
            const StreamTouchRoute idle_ext = resolve_stream_touch_route(false, false, true, true);
            CHECK(!idle_ext.shell_modal && !idle_ext.external_bar && idle_ext.touch_gamepad);

            // Narrow split-screen/freeform multi-window layout keeps [Menu] and [End] inside bar bounds.
            const ui::ExternalDisplayBarLayout narrow = ui::compute_external_display_bar(480, 720, {});
            CHECK(narrow.bar_w >= 240);
            CHECK(narrow.menu_x >= narrow.bar_x);
            CHECK(narrow.menu_x + narrow.menu_w < narrow.end_x);
            CHECK(narrow.end_x + narrow.end_w <= narrow.bar_x + narrow.bar_w);
        }

        // 13. Google Cast Android capability gating, GameDetail Cast D-pad parity,
        //     Google Cast Picker 2D D-pad parity, and Cast Controller bar clearance.
        {
            // 13a. supports_google_cast enabled on Android Phone & Tablet, disabled on Android TV.
            AndroidDeviceInfo phone_info{34, false, true, 412};
            AndroidDeviceInfo tablet_info{34, false, true, 800};
            AndroidDeviceInfo tv_info{34, true, false, 960};
            CHECK(android_capabilities(phone_info).supports_google_cast);
            CHECK(android_capabilities(tablet_info).supports_google_cast);
            CHECK(!android_capabilities(tv_info).supports_google_cast);

            // 13b. GameDetail D-pad focus with can_cast=true across Portrait, Landscape, and TV.
            // Portrait: Play (0) -> Down -> Favorite (1) -> Right -> Cast (3) -> Up -> Play (0).
            CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 0, true, 0, 1, true), 1);
            CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 1, true, 1, 0, true), 3);
            CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 3, true, -1, 0, true), 1);
            CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 3, true, 0, -1, true), 0);
            CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhonePortrait, 0, true, 0, -1, true), -1);
            // Landscape: Play (0) <-> Favorite (1) <-> Cast (3).
            CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhoneLandscape, 0, true, 1, 0, true), 1);
            CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhoneLandscape, 1, true, 1, 0, true), 3);
            CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhoneLandscape, 3, true, -1, 0, true), 1);
            CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::PhoneLandscape, 3, true, 0, -1, true), -1);
            // TV always ignores can_cast=true so TV GameDetail stays strictly unchanged!
            CHECK_EQ(ui::detail_step_focus_for_mode(ui::LayoutMode::Tv, 1, true, 1, 0, true), 1);

            // 13c. Google Cast Picker 2D D-pad parity in Portrait & Landscape (2 devices + ext shortcut).
            // Slots: 0=dev0, 1=dev1, 2=Scan, 3=External display, 4=Close.
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhonePortrait, 2, true, 0, 0, 1), 1);
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhonePortrait, 2, true, 1, 0, 1), 3);
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhonePortrait, 2, true, 3, 0, 1), 2);
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhonePortrait, 2, true, 2, 1, 0), 4);
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhonePortrait, 2, true, 4, -1, 0), 2);
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhonePortrait, 2, true, 2, 0, -1), 3);
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhonePortrait, 2, true, 3, 0, -1), 1);
            // Landscape: 0 -> 1 -> 2 (Scan) <-> 3 (External) <-> 4 (Close); Up from footer -> 1.
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhoneLandscape, 2, true, 1, 0, 1), 2);
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhoneLandscape, 2, true, 2, 1, 0), 3);
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhoneLandscape, 2, true, 3, 1, 0), 4);
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhoneLandscape, 2, true, 4, -1, 0), 3);
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhoneLandscape, 2, true, 4, 0, -1), 1);
            // Zero devices without external shortcut: 0=Scan <-> 1=Close (never traps focus).
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhonePortrait, 0, false, 0, 1, 0), 1);
            CHECK_EQ(ui::google_cast_picker_step_focus(ui::LayoutMode::PhonePortrait, 0, false, 1, -1, 0), 0);

            // 13d. GoogleCastController bar stays strictly clear of AndroidTouchGamepad controls!
            struct CastViewportCase {
                int w;
                int h;
                ui::SafeInsets safe;
            };
            const CastViewportCase cases[] = {
                {1560, 720, {0, 44, 0, 44}},
                {1280, 720, {0, 0, 0, 0}},
                {1920, 1080, {28, 0, 28, 0}},
            };
            for (const auto &vc : cases) {
                const auto bar = ui::compute_google_cast_controller_bar(vc.w, vc.h, vc.safe);
                CHECK(bar.bar_w >= 240);
                CHECK(bar.route_x >= bar.bar_x);
                CHECK(bar.route_x + bar.route_w < bar.stop_x);
                CHECK(bar.stop_x + bar.stop_w <= bar.bar_x + bar.bar_w);
                CHECK(bar.stop_contains(bar.stop_x + bar.stop_w / 2, bar.stop_y + bar.stop_h / 2));
                CHECK(!bar.stop_contains(bar.route_x + bar.route_w / 2, bar.route_y + bar.route_h / 2));

                AndroidTouchGamepad pad(static_cast<float>(vc.w) / static_cast<float>(vc.h));
                pad.set_collapse_enabled(false);
                pad.set_visibility(TouchVisibility::Visible);
                for (const auto &ctrl : pad.controls()) {
                    if (ctrl.id == TouchControlId::HideToggle) continue;
                    TouchControlSpec padded = ctrl;
                    padded.rx *= 1.12f;
                    padded.ry *= 1.12f;
                    const TouchPixelRect cr = control_to_pixel_rect(padded, vc.w, vc.h);
                    CHECK(!rects_overlap(bar.bar_x, bar.bar_y, bar.bar_w, bar.bar_h,
                                         cr.x, cr.y, cr.w, cr.h));
                }
                const float scx = (bar.stop_x + bar.stop_w * 0.5f) / static_cast<float>(vc.w);
                const float scy = (bar.stop_y + bar.stop_h * 0.5f) / static_cast<float>(vc.h);
                pad.finger_down(91, scx, scy);
                CHECK_EQ(pad.current_state().buttons, uint16_t{0});
                pad.finger_up(91, scx, scy);
            }

            // 13e. GoogleCastController keeps HideToggle disabled unconditionally (even with a
            //      physical controller attached/active) and physical+touch merge never zeroes held
            //      physical triggers/sticks when tapping the screen.
            {
                AndroidTouchGamepad pad(16.0f / 9.0f);
                CHECK(pad.collapse_enabled());

                // Enter GoogleCastController with physical controller attached: Hidden, collapse locked off.
                sync_google_cast_controller_touch_mode(pad, true, true, false);
                CHECK(!pad.collapse_enabled());
                CHECK(pad.visibility() == TouchVisibility::Hidden);

                // Player holds RT + left stick on physical BT pad, then taps screen to unhide touch controls.
                GamepadState phys{};
                phys.rt = 52000;
                phys.lx = 24000;
                phys.buttons = GamepadButton::kRB;

                pad.finger_down(101, 0.5f, 0.5f);
                pad.finger_up(101, 0.5f, 0.5f);
                CHECK(pad.visibility() == TouchVisibility::Visible);
                CHECK(!pad.collapse_enabled());

                // Tapping HideToggle must NOT collapse on the matte controller surface.
                pad.set_visibility(TouchVisibility::Collapsed);
                CHECK(pad.visibility() == TouchVisibility::Visible);

                // Merged state preserves physical triggers, stick, and buttons while touch is idle.
                const GamepadState merged_idle = merge_gamepad_state(phys, pad.current_state());
                CHECK_EQ(merged_idle.rt, phys.rt);
                CHECK_EQ(merged_idle.lx, phys.lx);
                CHECK_EQ(merged_idle.buttons, phys.buttons);

                // Pressing touch A merges cleanly with physical RT + stick without clobbering either.
                const TouchControlSpec *btn_a = nullptr;
                for (const auto &c : pad.controls()) {
                    if (c.id == TouchControlId::A) {
                        btn_a = &c;
                        break;
                    }
                }
                CHECK(btn_a != nullptr);
                if (btn_a) {
                    pad.finger_down(102, btn_a->cx, btn_a->cy);
                    const GamepadState merged_both = merge_gamepad_state(phys, pad.current_state());
                    CHECK_EQ(merged_both.rt, phys.rt);
                    CHECK_EQ(merged_both.lx, phys.lx);
                    CHECK((merged_both.buttons & GamepadButton::kRB) != 0);
                    CHECK((merged_both.buttons & GamepadButton::kA) != 0);
                    pad.finger_up(102, btn_a->cx, btn_a->cy);
                }

                // Subsequent physical gamepad activity hides touch overlay while keeping collapse disabled.
                CHECK(pad.on_physical_gamepad_input(phys));
                CHECK(pad.visibility() == TouchVisibility::Hidden);
                CHECK(!pad.collapse_enabled());

                // Exiting GoogleCastController while CompanionController is active keeps collapse disabled.
                sync_google_cast_controller_touch_mode(pad, false, false, true);
                CHECK(!pad.collapse_enabled());

                // Exiting with no other controller mode restores collapse_enabled(true).
                sync_google_cast_controller_touch_mode(pad, false, false, false);
                CHECK(pad.collapse_enabled());
            }
        }
    }
}

static void test_rumble_policy() {
    // Amplitude mapping: 0 stays 0, non-zero never drops to 0 (invalid for createOneShot), >100 clamps to 255.
    CHECK_EQ(rumble_percent_to_amplitude(-10), 0);
    CHECK_EQ(rumble_percent_to_amplitude(0), 0);
    CHECK_EQ(rumble_percent_to_amplitude(1), 3);
    CHECK_EQ(rumble_percent_to_amplitude(50), 128);
    CHECK_EQ(rumble_percent_to_amplitude(100), 255);
    CHECK_EQ(rumble_percent_to_amplitude(255), 255);

    // Combined amplitude preserves full strength for single-motor hits and clamps cleanly.
    CHECK_EQ(combined_rumble_amplitude(0, 0), 0);
    CHECK_EQ(combined_rumble_amplitude(100, 0), 255);
    CHECK_EQ(combined_rumble_amplitude(0, 100), 255);
    CHECK_EQ(combined_rumble_amplitude(100, 100), 255);
    CHECK_EQ(combined_rumble_amplitude(25, 75), rumble_percent_to_amplitude(75));
    CHECK(combined_rumble_amplitude(1, 0) >= 1);
    CHECK(combined_rumble_amplitude(0, 1) >= 1);

    // Stop detection: 0/0 always produces cancel=true and duration_ms=0 regardless of incoming duration.
    RumbleState stop_req{};
    stop_req.left_motor = 0;
    stop_req.right_motor = 0;
    stop_req.duration_ms = 500;
    const AndroidRumbleCommand stop_cmd = normalize_android_rumble(stop_req);
    CHECK(stop_cmd.cancel);
    CHECK_EQ(stop_cmd.duration_ms, uint32_t{0});
    CHECK_EQ(stop_cmd.low_amp, 0);
    CHECK_EQ(stop_cmd.high_amp, 0);
    CHECK_EQ(stop_cmd.combined_amp, 0);

    // Default duration applies when duration_ms == 0 on active rumble.
    RumbleState default_dur{};
    default_dur.left_motor = 60;
    default_dur.right_motor = 20;
    default_dur.duration_ms = 0;
    const AndroidRumbleCommand def_cmd = normalize_android_rumble(default_dur);
    CHECK(!def_cmd.cancel);
    CHECK_EQ(def_cmd.low_pct, 60);
    CHECK_EQ(def_cmd.high_pct, 20);
    CHECK_EQ(def_cmd.low_amp, 153);
    CHECK_EQ(def_cmd.high_amp, 51);
    CHECK_EQ(def_cmd.combined_amp, 153);
    CHECK_EQ(def_cmd.duration_ms, kAndroidRumbleDefaultDurationMs);

    // Duration clamping: excessive Xbox durations cap at kAndroidRumbleMaxDurationMs (5000 ms),
    // and out-of-range percentages clamp to 100 / 255.
    RumbleState huge_req{};
    huge_req.left_motor = 200;
    huge_req.right_motor = 0;
    huge_req.duration_ms = 65535;
    const AndroidRumbleCommand huge_cmd = normalize_android_rumble(huge_req);
    CHECK(!huge_cmd.cancel);
    CHECK_EQ(huge_cmd.low_pct, 100);
    CHECK_EQ(huge_cmd.high_pct, 0);
    CHECK_EQ(huge_cmd.low_amp, 255);
    CHECK_EQ(huge_cmd.high_amp, 0);
    CHECK_EQ(huge_cmd.combined_amp, 255);
    CHECK_EQ(huge_cmd.duration_ms, kAndroidRumbleMaxDurationMs);

    RumbleState min_dur{};
    min_dur.right_motor = 40;
    min_dur.duration_ms = 1;
    const AndroidRumbleCommand min_cmd = normalize_android_rumble(min_dur);
    CHECK(!min_cmd.cancel);
    CHECK_EQ(min_cmd.duration_ms, uint32_t{1});
    CHECK_EQ(min_cmd.low_amp, 0);
    CHECK_EQ(min_cmd.high_amp, 102);
    CHECK_EQ(min_cmd.combined_amp, 102);

    // System device vibrator eligibility: strictly false on TV and AAOS, true on Phone & Tablet/handhelds.
    CHECK(!android_allows_device_vibrator(ports::FormFactor::Tv, false));
    CHECK(!android_allows_device_vibrator(ports::FormFactor::Tv, true));
    CHECK(!android_allows_device_vibrator(ports::FormFactor::Tablet, true));
    CHECK(!android_allows_device_vibrator(ports::FormFactor::Phone, true));
    CHECK(android_allows_device_vibrator(ports::FormFactor::Phone, false));
    CHECK(android_allows_device_vibrator(ports::FormFactor::Tablet, false));

    // Verify end-to-end with real AndroidDeviceInfo profiles (TV, AAOS, phone, 7" handheld).
    const AndroidDeviceInfo tv_box{34, true, false, 960};
    const AndroidDeviceInfo aaos_hu{33, false, true, 480, 1920, 720, 160, 160, 240, true};
    const AndroidDeviceInfo phone_kishi{35, false, true, 412, 1080, 2400, 428, 428, 420, false};
    const AndroidDeviceInfo odin_handheld{33, false, true, 540, 1920, 1080, 315, 315, 320, false};
    CHECK(!android_allows_device_vibrator(android_capabilities(tv_box).form_factor, tv_box.is_automotive));
    CHECK(!android_allows_device_vibrator(android_capabilities(aaos_hu).form_factor, aaos_hu.is_automotive));
    CHECK(android_allows_device_vibrator(android_capabilities(phone_kishi).form_factor, phone_kishi.is_automotive));
    CHECK(android_allows_device_vibrator(android_capabilities(odin_handheld).form_factor, odin_handheld.is_automotive));

    // Only slot 0 may fall back to the handheld device vibrator; slots 1..3 and TV/AAOS never may.
    CHECK(android_slot_allows_device_vibrator(0, true));
    CHECK(!android_slot_allows_device_vibrator(0, false));
    CHECK(!android_slot_allows_device_vibrator(1, true));
    CHECK(!android_slot_allows_device_vibrator(2, true));
    CHECK(!android_slot_allows_device_vibrator(3, true));
    CHECK(!android_slot_allows_device_vibrator(-1, true));
    CHECK(!android_slot_allows_device_vibrator(4, true));

    // SDL2-compatible CRC-16/ARC over InputDevice descriptors.
    CHECK_EQ(android_rumble_descriptor_crc16(""), uint16_t{0});
    CHECK_EQ(android_rumble_descriptor_crc16("123456789"), uint16_t{0xBB3Du});
    const uint16_t crc_pad_a = android_rumble_descriptor_crc16("5b8e3e00112233445566778899aabbccddeeff01");
    const uint16_t crc_pad_b = android_rumble_descriptor_crc16("5b8e3e00112233445566778899aabbccddeeff02");
    CHECK(crc_pad_a != 0);
    CHECK(crc_pad_b != 0);
    CHECK(crc_pad_a != crc_pad_b);

    // Multi-slot InputDevice targeting: twin identical Xbox Wireless Controllers disambiguated by CRC-16.
    {
        const std::vector<AndroidRumbleInputCandidate> twin_xbox = {
            {10, "Xbox Wireless Controller", 0x045Eu, 0x02FDu, crc_pad_a},
            {11, "Xbox Wireless Controller", 0x045Eu, 0x02FDu, crc_pad_b},
        };
        std::array<int, kAndroidRumbleMaxSlots> bindings = {-1, -1, -1, -1};
        const AndroidRumbleDeviceIdentity slot0_id{"Xbox Wireless Controller", 0x045Eu, 0x02FDu, crc_pad_a};
        const AndroidRumbleDeviceIdentity slot1_id{"Xbox Wireless Controller", 0x045Eu, 0x02FDu, crc_pad_b};

        // Even if slot 1 queries first, it hits device 11 and leaves device 10 for slot 0.
        const int picked1 = select_android_rumble_device(1, slot1_id, twin_xbox, bindings);
        CHECK_EQ(picked1, 11);
        bindings[1] = picked1;
        const int picked0 = select_android_rumble_device(0, slot0_id, twin_xbox, bindings);
        CHECK_EQ(picked0, 10);
        bindings[0] = picked0;

        // Twin controllers without descriptor CRC still bind distinct unclaimed devices.
        std::array<int, kAndroidRumbleMaxSlots> nocrc_bindings = {-1, -1, -1, -1};
        const AndroidRumbleDeviceIdentity nocrc_id{"Xbox Wireless Controller", 0x045Eu, 0x02FDu, 0};
        const int p0 = select_android_rumble_device(0, nocrc_id, twin_xbox, nocrc_bindings);
        CHECK_EQ(p0, 10);
        nocrc_bindings[0] = p0;
        const int p1 = select_android_rumble_device(1, nocrc_id, twin_xbox, nocrc_bindings);
        CHECK_EQ(p1, 11);

        // Non-vibrating Razer Kishi on slot 0 must NOT hijack slot 1's vibrating Xbox controller.
        const std::vector<AndroidRumbleInputCandidate> only_slot1_vibrates = {
            {11, "Xbox Wireless Controller", 0x045Eu, 0x02FDu, crc_pad_b},
        };
        const AndroidRumbleDeviceIdentity kishi_id{"Razer Kishi", 0x1532u, 0x0708u,
                                                   android_rumble_descriptor_crc16("kishi-usb-0")};
        const std::array<int, kAndroidRumbleMaxSlots> empty_bindings = {-1, -1, -1, -1};
        CHECK_EQ(select_android_rumble_device(0, kishi_id, only_slot1_vibrates, empty_bindings), -1);
        CHECK_EQ(select_android_rumble_device(1, slot1_id, only_slot1_vibrates, empty_bindings), 11);

        // Unidentified target built from null/empty SDL names keeps name empty (never synthetic
        // "Controller N"), so !has_identity() matches an unclaimed vibrating device instead of failing.
        const AndroidRumbleDeviceIdentity empty_sdl_id =
            make_android_rumble_identity(nullptr, "", 0, 0, 0);
        CHECK(empty_sdl_id.name.empty());
        CHECK(!empty_sdl_id.has_identity());
        CHECK_EQ(select_android_rumble_device(0, empty_sdl_id, twin_xbox, empty_bindings), 10);
        CHECK_EQ(select_android_rumble_device(1, empty_sdl_id, twin_xbox, nocrc_bindings), 11);

        // make_android_rumble_identity prefers non-empty joystick name and falls back to controller name.
        const AndroidRumbleDeviceIdentity joy_pref =
            make_android_rumble_identity("Wireless Controller", "PS4 Controller", 0x054Cu, 0x09CCu, 0x1234u);
        CHECK(joy_pref.name == "Wireless Controller");
        CHECK(joy_pref.has_identity());
        const AndroidRumbleDeviceIdentity ctrl_fallback =
            make_android_rumble_identity("", "Xbox Wireless Controller", 0, 0, 0);
        CHECK(ctrl_fallback.name == "Xbox Wireless Controller");
        CHECK(ctrl_fallback.has_identity());

        // Sticky self-binding keeps the same device across repeated packets.
        const std::array<int, kAndroidRumbleMaxSlots> sticky_bindings = {-1, 11, -1, -1};
        CHECK_EQ(select_android_rumble_device(1, nocrc_id, twin_xbox, sticky_bindings), 11);

        // Out-of-range slots never match.
        CHECK_EQ(select_android_rumble_device(-1, slot0_id, twin_xbox, empty_bindings), -1);
        CHECK_EQ(select_android_rumble_device(4, slot0_id, twin_xbox, empty_bindings), -1);
    }

    // Per-slot fallback rumble state isolation: cancel/SDL-recovery/disconnect on one slot
    // never silences another active player's pad, and only slot 0 allows handheld device vibrator.
    {
        AndroidRumbleFallbackTracker tracker;
        CHECK(!tracker.any_active());
        CHECK_EQ(tracker.active_mask(), uint8_t{0});

        const AndroidRumbleCommand active_cmd = normalize_android_rumble(RumbleState{80, 40, 0, 0, 300});
        const AndroidRumbleCommand cancel_cmd = normalize_android_rumble(RumbleState{});

        // Slot 0 and slot 1 both fall back to JNI; only slot 0 gets allow_device_vibrator=true.
        const auto d0 = tracker.plan_sdl_rumble(0, false, active_cmd, true);
        CHECK(d0.action == AndroidRumbleFallbackAction::VibrateSlot);
        CHECK_EQ(d0.slot, 0);
        CHECK(d0.allow_device_vibrator);
        tracker.mark_active(0);

        const auto d1 = tracker.plan_sdl_rumble(1, false, active_cmd, true);
        CHECK(d1.action == AndroidRumbleFallbackAction::VibrateSlot);
        CHECK_EQ(d1.slot, 1);
        CHECK(!d1.allow_device_vibrator);
        tracker.mark_active(1);

        const auto d2 = tracker.plan_sdl_rumble(2, false, active_cmd, true);
        CHECK(d2.action == AndroidRumbleFallbackAction::VibrateSlot);
        CHECK(!d2.allow_device_vibrator);
        tracker.mark_active(2);

        CHECK_EQ(tracker.active_mask(), uint8_t{0x07});

        // Slot 3 succeeding in SDL must NOT cancel slots 0/1/2.
        const auto d3_sdl = tracker.plan_sdl_rumble(3, true, active_cmd, true);
        CHECK(d3_sdl.action == AndroidRumbleFallbackAction::None);
        CHECK_EQ(tracker.active_mask(), uint8_t{0x07});

        // Slot 0 recovering SDL rumble cancels ONLY slot 0; slots 1 and 2 stay active.
        const auto d0_sdl = tracker.plan_sdl_rumble(0, true, active_cmd, true);
        CHECK(d0_sdl.action == AndroidRumbleFallbackAction::CancelSlot);
        CHECK_EQ(d0_sdl.slot, 0);
        CHECK(tracker.clear_active(0));
        CHECK(!tracker.is_active(0));
        CHECK(tracker.is_active(1));
        CHECK(tracker.is_active(2));
        CHECK_EQ(tracker.active_mask(), uint8_t{0x06});

        // Canceling an inactive slot is a no-op (avoids redundant Binder IPC).
        const auto d0_cancel = tracker.plan_sdl_rumble(0, false, cancel_cmd, true);
        CHECK(d0_cancel.action == AndroidRumbleFallbackAction::None);

        // Canceling slot 1 cancels ONLY slot 1; slot 2 stays active.
        const auto d1_cancel = tracker.plan_sdl_rumble(1, false, cancel_cmd, true);
        CHECK(d1_cancel.action == AndroidRumbleFallbackAction::CancelSlot);
        CHECK_EQ(d1_cancel.slot, 1);
        CHECK(tracker.clear_active(1));
        CHECK(!tracker.is_active(1));
        CHECK(tracker.is_active(2));

        // Disconnecting slot 1 (already inactive) returns 0; disconnecting slot 2 cancels only slot 2.
        tracker.mark_active(0);
        CHECK_EQ(tracker.active_mask(), uint8_t{0x05});
        CHECK_EQ(tracker.take_cancel_mask(AndroidRumbleFallbackTracker::slot_bit(1)), uint8_t{0});
        CHECK_EQ(tracker.active_mask(), uint8_t{0x05});
        CHECK_EQ(tracker.take_cancel_mask(AndroidRumbleFallbackTracker::slot_bit(2)), uint8_t{0x04});
        CHECK_EQ(tracker.active_mask(), uint8_t{0x01});
        CHECK(tracker.is_active(0));

        // Stop / stream exit cancels all remaining active fallback slots.
        tracker.mark_active(3);
        CHECK_EQ(tracker.take_all_active(), uint8_t{0x09});
        CHECK(!tracker.any_active());
        CHECK_EQ(tracker.take_all_active(), uint8_t{0});
    }
}

static void test_fsr_policy() {
    // Out-of-range upscaling modes normalize fail-closed to Off (matching Desktop Wave 3A).
    CHECK_EQ(clamp_android_upscaling_mode(-10), kAndroidUpscalingModeOff);
    CHECK_EQ(clamp_android_upscaling_mode(-1), kAndroidUpscalingModeOff);
    CHECK_EQ(clamp_android_upscaling_mode(0), kAndroidUpscalingModeOff);
    CHECK_EQ(clamp_android_upscaling_mode(1), kAndroidUpscalingModeSharpen);
    CHECK_EQ(clamp_android_upscaling_mode(2), kAndroidUpscalingModeFsr1);
    CHECK_EQ(clamp_android_upscaling_mode(3), kAndroidUpscalingModeOff);
    CHECK_EQ(clamp_android_upscaling_mode(999), kAndroidUpscalingModeOff);

    CHECK_EQ(clamp_android_sharpness_pct(-5), 0);
    CHECK_EQ(clamp_android_sharpness_pct(0), 0);
    CHECK_EQ(clamp_android_sharpness_pct(50), 50);
    CHECK_EQ(clamp_android_sharpness_pct(100), 100);
    CHECK_EQ(clamp_android_sharpness_pct(150), 100);

    // Surface routing truth table: FSR surface allowed ONLY when opted in, GLES 3.0 present,
    // not disabled/suspended due to failure, and external Presentation display is inactive.
    CHECK(!android_should_use_fsr_surface(0, true, false, false));
    CHECK(!android_should_use_fsr_surface(-1, true, false, false));
    CHECK(!android_should_use_fsr_surface(3, true, false, false));
    CHECK(!android_should_use_fsr_surface(99, true, false, false));
    CHECK(!android_should_use_fsr_surface(1, false, false, false));
    CHECK(!android_should_use_fsr_surface(2, false, false, false));
    CHECK(!android_should_use_fsr_surface(1, true, true, false));
    CHECK(!android_should_use_fsr_surface(2, true, true, false));
    CHECK(!android_should_use_fsr_surface(1, true, false, true));
    CHECK(!android_should_use_fsr_surface(2, true, false, true));
    CHECK(android_should_use_fsr_surface(1, true, false, false));
    CHECK(android_should_use_fsr_surface(2, true, false, false));

    // RCAS sharpness contract: 0% maps strictly to 0.0 (unsharpened identity pass),
    // and 25%..100% increase monotonically via exp2(-stops) up to 1.0.
    CHECK(std::fabs(android_rcas_sharpness_stops(-20) - 2.0f) < 1e-5f);
    CHECK(std::fabs(android_rcas_sharpness_stops(0) - 2.0f) < 1e-5f);
    CHECK(std::fabs(android_rcas_sharpness_stops(50) - 1.0f) < 1e-5f);
    CHECK(std::fabs(android_rcas_sharpness_stops(100) - 0.0f) < 1e-5f);
    CHECK(std::fabs(android_rcas_sharpness_stops(200) - 0.0f) < 1e-5f);

    CHECK(std::fabs(android_rcas_sharpness_scale(-10) - 0.0f) < 1e-6f);
    CHECK(std::fabs(android_rcas_sharpness_scale(0) - 0.0f) < 1e-6f);
    const float s25 = android_rcas_sharpness_scale(25);
    const float s50 = android_rcas_sharpness_scale(50);
    const float s75 = android_rcas_sharpness_scale(75);
    const float s100 = android_rcas_sharpness_scale(100);
    CHECK(s25 > 0.0f && s25 < s50);
    CHECK(std::fabs(s50 - 0.50f) < 1e-5f);
    CHECK(s50 < s75 && s75 < s100);
    CHECK(std::fabs(s100 - 1.00f) < 1e-5f);
    CHECK(std::fabs(android_rcas_sharpness_scale(200) - 1.00f) < 1e-5f);
    float prev_scale = android_rcas_sharpness_scale(0);
    for (int pct = 10; pct <= 100; pct += 10) {
        const float cur = android_rcas_sharpness_scale(pct);
        CHECK(cur > prev_scale);
        prev_scale = cur;
    }

    // EASU spatial upscaling eligibility: FSR 1.0 only, valid positive dims, dst > src.
    CHECK(!android_should_run_easu_pass(0, 1280, 720, 3840, 2160));
    CHECK(!android_should_run_easu_pass(1, 1280, 720, 3840, 2160));
    CHECK(!android_should_run_easu_pass(3, 1280, 720, 3840, 2160));
    CHECK(!android_should_run_easu_pass(2, 0, 720, 1920, 1080));
    CHECK(!android_should_run_easu_pass(2, 1280, -1, 1920, 1080));
    CHECK(!android_should_run_easu_pass(2, 1280, 720, 0, 1080));
    CHECK(!android_should_run_easu_pass(2, 1920, 1080, 1920, 1080));  // 1:1 bypasses EASU
    CHECK(!android_should_run_easu_pass(2, 1920, 1080, 1280, 720));   // downscale bypasses EASU
    CHECK(android_should_run_easu_pass(2, 1280, 720, 1920, 1080));
    CHECK(android_should_run_easu_pass(2, 1920, 1080, 3840, 2160));
    CHECK(android_should_run_easu_pass(2, 1920, 1080, 2400, 1080));   // ultrawide stretch X
    CHECK(android_should_run_easu_pass(2, 1920, 1080, 1920, 1200));   // 16:10 stretch Y

    // Stateful routing tracker: distinguishes surface rebinds from zero-restart live updates,
    // and enforces sticky permanent init failure.
    {
        AndroidUpscalingPolicy policy(true);
        CHECK_EQ(policy.mode(), kAndroidUpscalingModeOff);
        CHECK_EQ(policy.sharpness_pct(), kAndroidSharpnessDefaultPct);
        CHECK(!policy.using_fsr_surface());

        // Sharpness change while Off remembers value without touching the surface.
        auto d = policy.apply_config(0, 75);
        CHECK(d.action == AndroidUpscalingRouteAction::NoChange);
        CHECK(!d.requires_surface_rebind());
        CHECK(!d.use_fsr_surface);
        CHECK_EQ(policy.sharpness_pct(), 75);

        // Opting into RCAS flips from direct SurfaceView to VideoFsrRenderer.
        d = policy.apply_config(1, 75);
        CHECK(d.action == AndroidUpscalingRouteAction::SwitchToFsrSurface);
        CHECK(d.requires_surface_rebind());
        CHECK(d.use_fsr_surface);
        CHECK(policy.using_fsr_surface());

        // Identical config is a no-op.
        d = policy.apply_config(1, 75);
        CHECK(d.action == AndroidUpscalingRouteAction::NoChange);
        CHECK(!d.requires_surface_rebind());

        // Sharpness tweak and RCAS <-> FSR 1.0 transitions update live with ZERO decoder restart.
        d = policy.apply_config(1, 85);
        CHECK(d.action == AndroidUpscalingRouteAction::UpdateParametersLive);
        CHECK(!d.requires_surface_rebind());
        CHECK(d.use_fsr_surface);
        CHECK_EQ(d.sharpness_pct, 85);

        d = policy.apply_config(2, 85);
        CHECK(d.action == AndroidUpscalingRouteAction::UpdateParametersLive);
        CHECK(!d.requires_surface_rebind());
        CHECK(d.use_fsr_surface);
        CHECK_EQ(d.mode, kAndroidUpscalingModeFsr1);

        d = policy.apply_config(1, 40);
        CHECK(d.action == AndroidUpscalingRouteAction::UpdateParametersLive);
        CHECK(!d.requires_surface_rebind());
        CHECK_EQ(d.mode, kAndroidUpscalingModeSharpen);
        CHECK_EQ(d.sharpness_pct, 40);

        // External Presentation display forces direct SurfaceView, then restores FSR on unplug.
        d = policy.set_external_display_active(true);
        CHECK(d.action == AndroidUpscalingRouteAction::SwitchToDirectSurface);
        CHECK(d.requires_surface_rebind());
        CHECK(!d.use_fsr_surface);
        CHECK(!policy.using_fsr_surface());

        // Config changes during external display are stored without activating FSR.
        d = policy.apply_config(2, 65);
        CHECK(d.action == AndroidUpscalingRouteAction::NoChange);
        CHECK(!d.use_fsr_surface);
        CHECK_EQ(policy.mode(), kAndroidUpscalingModeFsr1);
        CHECK_EQ(policy.sharpness_pct(), 65);

        d = policy.set_external_display_active(false);
        CHECK(d.action == AndroidUpscalingRouteAction::SwitchToFsrSurface);
        CHECK(d.requires_surface_rebind());
        CHECK(d.use_fsr_surface);
        CHECK_EQ(d.mode, kAndroidUpscalingModeFsr1);
        CHECK_EQ(d.sharpness_pct, 65);

        // Permanent init/shader failure falls back to direct SurfaceView and stays latched across
        // both surfaceCreated and explicit user upscaling changes.
        d = policy.note_fsr_init_failed();
        CHECK(d.action == AndroidUpscalingRouteAction::SwitchToDirectSurface);
        CHECK(d.requires_surface_rebind());
        CHECK(!d.use_fsr_surface);
        CHECK(policy.fsr_init_failed());
        CHECK(policy.fsr_permanently_failed());
        CHECK(!policy.fsr_transient_suspended());

        d = policy.note_surface_created();
        CHECK(d.action == AndroidUpscalingRouteAction::NoChange);
        CHECK(!d.use_fsr_surface);

        d = policy.apply_config(2, 100);
        CHECK(d.action == AndroidUpscalingRouteAction::NoChange);
        CHECK(!d.use_fsr_surface);

        // Second init failure report is idempotent.
        d = policy.note_fsr_init_failed();
        CHECK(d.action == AndroidUpscalingRouteAction::NoChange);
        CHECK(!d.use_fsr_surface);
    }

    // Bounded transient runtime EGL failure recovery: allows up to kAndroidFsrMaxTransientRecoveries
    // (2) recoveries on surfaceCreated or user upscaling change, then latches permanently fail-closed.
    {
        AndroidUpscalingPolicy policy(true);
        CHECK(policy.apply_config(2, 50).action == AndroidUpscalingRouteAction::SwitchToFsrSurface);
        CHECK(policy.using_fsr_surface());

        // Transient failure #1 suspends FSR without permanently disabling it.
        auto d = policy.note_fsr_runtime_failure();
        CHECK(d.action == AndroidUpscalingRouteAction::SwitchToDirectSurface);
        CHECK(d.requires_surface_rebind());
        CHECK(!d.use_fsr_surface);
        CHECK(policy.fsr_transient_suspended());
        CHECK(!policy.fsr_permanently_failed());
        CHECK_EQ(policy.fsr_transient_failures(), 1);

        // Recovery #1 on surfaceCreated re-enables FSR cleanly.
        d = policy.note_surface_created();
        CHECK(d.action == AndroidUpscalingRouteAction::SwitchToFsrSurface);
        CHECK(d.requires_surface_rebind());
        CHECK(d.use_fsr_surface);
        CHECK(!policy.fsr_transient_suspended());
        CHECK(!policy.fsr_permanently_failed());

        // Transient failure #2 suspends FSR again (budget not yet exceeded).
        d = policy.note_fsr_runtime_failure();
        CHECK(d.action == AndroidUpscalingRouteAction::SwitchToDirectSurface);
        CHECK(policy.fsr_transient_suspended());
        CHECK(!policy.fsr_permanently_failed());
        CHECK_EQ(policy.fsr_transient_failures(), 2);

        // Recovery #2 via explicit user upscaling config change re-enables FSR.
        d = policy.apply_config(1, 75);
        CHECK(d.action == AndroidUpscalingRouteAction::SwitchToFsrSurface);
        CHECK(d.requires_surface_rebind());
        CHECK(d.use_fsr_surface);
        CHECK_EQ(d.mode, kAndroidUpscalingModeSharpen);
        CHECK_EQ(d.sharpness_pct, 75);
        CHECK(!policy.fsr_transient_suspended());

        // Transient failure #3 exceeds max recovery budget (2) and latches permanently fail-closed.
        d = policy.note_fsr_runtime_failure();
        CHECK(d.action == AndroidUpscalingRouteAction::SwitchToDirectSurface);
        CHECK(d.requires_surface_rebind());
        CHECK(!d.use_fsr_surface);
        CHECK(policy.fsr_permanently_failed());
        CHECK(!policy.fsr_transient_suspended());
        CHECK_EQ(policy.fsr_transient_failures(), 3);

        // Neither surfaceCreated nor apply_config can recover once the retry cap is exhausted.
        CHECK(policy.note_surface_created().action == AndroidUpscalingRouteAction::NoChange);
        CHECK(!policy.using_fsr_surface());
        CHECK(policy.apply_config(2, 100).action == AndroidUpscalingRouteAction::NoChange);
        CHECK(!policy.using_fsr_surface());
    }

    // Out-of-range mode disables active FSR fail-closed; GLES 2.0-only device never enables FSR.
    {
        AndroidUpscalingPolicy policy(true);
        CHECK(policy.apply_config(2, 50).action == AndroidUpscalingRouteAction::SwitchToFsrSurface);
        const auto invalid_hi = policy.apply_config(3, 50);
        CHECK(invalid_hi.action == AndroidUpscalingRouteAction::SwitchToDirectSurface);
        CHECK(invalid_hi.requires_surface_rebind());
        CHECK_EQ(policy.mode(), kAndroidUpscalingModeOff);
        CHECK(!policy.using_fsr_surface());

        CHECK(policy.apply_config(2, 50).action == AndroidUpscalingRouteAction::SwitchToFsrSurface);
        const auto off = policy.apply_config(0, 50);
        CHECK(off.action == AndroidUpscalingRouteAction::SwitchToDirectSurface);
        CHECK(off.requires_surface_rebind());
        CHECK(!policy.using_fsr_surface());

        AndroidUpscalingPolicy legacy_gpu(false);
        const auto d = legacy_gpu.apply_config(2, 80);
        CHECK(d.action == AndroidUpscalingRouteAction::NoChange);
        CHECK(!d.use_fsr_surface);
        CHECK(!legacy_gpu.using_fsr_surface());
    }

    // Platform capability gating: supports_video_upscaling mirrors supports_gles30 on supported APIs.
    {
        AndroidDeviceInfo phone{};
        phone.api_level = 34;
        phone.has_touchscreen = true;
        phone.supports_gles30 = false;
        CHECK(!android_capabilities(phone).supports_video_upscaling);

        phone.supports_gles30 = true;
        CHECK(android_capabilities(phone).supports_video_upscaling);

        AndroidDeviceInfo tv{};
        tv.api_level = 30;
        tv.is_tv = true;
        tv.supports_gles30 = false;
        CHECK(!android_capabilities(tv).supports_video_upscaling);
        tv.supports_gles30 = true;
        CHECK(android_capabilities(tv).supports_video_upscaling);

        AndroidDeviceInfo legacy_api{};
        legacy_api.api_level = kAndroidMinSdk - 1;
        legacy_api.supports_gles30 = true;
        CHECK(!android_capabilities(legacy_api).supports_video_upscaling);
    }
}

int main() {
    test_platform_info();
    test_egl_attempts_and_startup_hints();
    test_input_map();
    test_rumble_policy();
    test_fsr_policy();
    test_mediacodec_policy();
    test_debug_bridge();
    test_touch_gamepad();
    test_touch_event_queue();
    test_viewport_policy_and_dynamic_canvas();
    test_portable_regression_fixes();
    printf("android-platform: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
