#include "adapters/android_platform_info.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace xs::android {

bool android_api_supported(int api_level) { return api_level >= kAndroidMinSdk; }

bool android_is_tv_mode(const AndroidDeviceInfo &info) { return info.is_tv; }

bool android_is_automotive_mode(const AndroidDeviceInfo &info) {
    return !info.is_tv && info.is_automotive;
}

bool android_is_touch_mode(const AndroidDeviceInfo &info) { return !info.is_tv && info.has_touchscreen; }

bool android_should_lock_streaming_orientation(const AndroidDeviceInfo &info) {
    return !info.is_tv && !info.is_automotive;
}

bool android_should_stop_stream_on_background(const AndroidDeviceInfo &info) {
    return !info.is_tv && info.is_automotive;
}

bool android_display_is_tablet_sized(const AndroidDeviceInfo &info) {
    if (info.screen_width_px <= 0 || info.screen_height_px <= 0) return false;
    const int short_px = std::min(info.screen_width_px, info.screen_height_px);
    const int long_px = std::max(info.screen_width_px, info.screen_height_px);

    // Physical DPI path: require plausible square-pixel xdpi/ydpi that agree with density_dpi
    // (when reported) so broken OEM HALs reporting bogus 160 dpi on a phone never misclassify.
    const bool dpi_in_range =
        info.xdpi >= 100 && info.xdpi <= 800 && info.ydpi >= 100 && info.ydpi <= 800;
    const bool dpi_square =
        dpi_in_range && std::max(info.xdpi, info.ydpi) * 4 <= std::min(info.xdpi, info.ydpi) * 5;
    const bool dpi_matches_density =
        info.density_dpi <= 0 ||
        (info.xdpi * 100 >= info.density_dpi * 55 && info.xdpi * 100 <= info.density_dpi * 165 &&
         info.ydpi * 100 >= info.density_dpi * 55 && info.ydpi * 100 <= info.density_dpi * 165);
    if (dpi_square && dpi_matches_density) {
        const double phys_w_in =
            static_cast<double>(info.screen_width_px) / static_cast<double>(info.xdpi);
        const double phys_h_in =
            static_cast<double>(info.screen_height_px) / static_cast<double>(info.ydpi);
        const double short_in = std::min(phys_w_in, phys_h_in);
        const double diag_in = std::hypot(phys_w_in, phys_h_in);
        // 7"+ 16:9/16:10 handhelds & compact tablets (e.g. Logitech G Cloud: 3.43" short edge,
        // 7.0" diagonal) use the native 1080p Tablet layout, while tall 20:9 flagship phones
        // (e.g. 6.8" Pixel 9 Pro XL: 2.77" short edge) remain Phone.
        return short_in >= 3.25 && diag_in >= 6.5;
    }

    // Fallback when physical xdpi/ydpi are absent or implausible: 1080p+ 16:9/16:10 handhelds
    // shipping at <=320 dpi report sw540dp+ (1080p phones ship at 400-480 dpi -> sw360-432dp).
    return info.smallest_width_dp >= 540 && short_px >= 1080 &&
           static_cast<int64_t>(long_px) * 100 <= static_cast<int64_t>(short_px) * 185;
}

ports::FormFactor android_form_factor(bool is_tv, bool has_touchscreen, int smallest_width_dp,
                                      bool is_automotive) {
    (void)has_touchscreen;
    if (is_tv) return ports::FormFactor::Tv;
    if (is_automotive) return ports::FormFactor::Tablet;
    // Android WindowSizeClass / Material compact vs medium tablet breakpoint.
    if (smallest_width_dp >= 600) return ports::FormFactor::Tablet;
    return ports::FormFactor::Phone;
}

ports::FormFactor android_form_factor(const AndroidDeviceInfo &info) {
    if (info.is_tv) return ports::FormFactor::Tv;
    if (info.is_automotive) return ports::FormFactor::Tablet;
    if (info.smallest_width_dp >= 600) return ports::FormFactor::Tablet;
    if (android_display_is_tablet_sized(info)) return ports::FormFactor::Tablet;
    return ports::FormFactor::Phone;
}

ports::PlatformCapabilities android_capabilities(const AndroidDeviceInfo &info) {
    ports::PlatformCapabilities caps;
    const bool supported = android_api_supported(info.api_level);
    caps.modern_decoder = supported;
    caps.in_app_bluetooth_pairing = false;
    caps.list_paired_bluetooth = false;
    caps.exclusive_gamepad_hint = false;
    caps.supports_browser_open = supported && !info.is_tv && !info.is_automotive;
    caps.supports_store_update = false;
    caps.supports_full_screenshot = false;
    caps.supports_audio_buffer_query = false;
    caps.supports_remote_exit_menu = true;
    caps.supports_fluid_motion = supported;
    caps.supports_rumble = supported;
    caps.form_factor = android_form_factor(info);
    const bool mobile_sender =
        !info.is_tv && !info.is_automotive &&
        (caps.form_factor == ports::FormFactor::Phone ||
         caps.form_factor == ports::FormFactor::Tablet);
    caps.supports_companion_receiver = supported && caps.form_factor == ports::FormFactor::Tv;
    caps.supports_companion_sender = supported && mobile_sender;
    caps.supports_external_display_settings = supported && mobile_sender;
    caps.supports_google_cast = supported && mobile_sender;
    caps.supports_video_upscaling = supported && info.supports_gles30;
    caps.stop_stream_on_background = android_should_stop_stream_on_background(info);
    caps.has_touchscreen = info.has_touchscreen;
    return caps;
}

std::string format_android_release(const AndroidDeviceInfo &info) {
    const int api = info.api_level > 0 ? info.api_level : kAndroidMinSdk;
    const char *label = info.is_tv ? "Android TV API "
                                   : (info.is_automotive ? "Android Automotive API " : "Android API ");
    return std::string(label) + std::to_string(api);
}

std::vector<AndroidEglAttempt> android_egl_attempts() {
    return {
        {"rgba8888-transparent", 8, 8, 8, 8, 0, 0, 2, 0, true, false},
        {"rgba8888-transparent-fallback", 0, 0, 0, 8, 0, 0, 2, 0, true, true},
        {"rgba8888-opaque", 8, 8, 8, 8, 0, 0, 2, 0, false, false},
        {"rgb888", 8, 8, 8, 0, 0, 0, 2, 0, false, false},
        {"sdl-default", 0, 0, 0, 0, 0, 0, 2, 0, false, true},
    };
}

bool android_egl_attempt_is_opaque(const AndroidEglAttempt &attempt) {
    return !attempt.allow_transparency || attempt.alpha_size == 0;
}

AndroidStartupHints android_startup_hints(int api_level) {
    AndroidStartupHints hints;
    hints.tv_remote_as_joystick = "0";
    hints.accelerometer_as_joystick = "0";
    hints.joystick_hidapi = "0";
    if (api_level >= 30) {
        hints.audio_driver = "android,aaudio,openslES";
    } else {
        hints.audio_driver = "";
    }
    return hints;
}

}  // namespace xs::android
