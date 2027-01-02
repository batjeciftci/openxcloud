// Android API-level, form-factor, EGL fallback and startup hint rules for the shared TV shell.
// Pure C++17: host-testable without JNI, NDK or SDL headers.
#pragma once

#include <string>
#include <vector>

#include "ports/platform_port.hpp"

namespace xs::android {

inline constexpr int kAndroidMinSdk = 21;  // Android 5.0 Lollipop

struct AndroidDeviceInfo {
    int api_level = kAndroidMinSdk;
    bool is_tv = false;
    bool has_touchscreen = false;
    int smallest_width_dp = 0;
    // Full physical display metrics from Android DisplayMetrics (0 when unavailable).
    int screen_width_px = 0;
    int screen_height_px = 0;
    int xdpi = 0;
    int ydpi = 0;
    int density_dpi = 0;
    bool is_automotive = false;
    bool supports_gles30 = false;
};

struct AndroidEglAttempt {
    const char *label = "";
    int red_size = 8;
    int green_size = 8;
    int blue_size = 8;
    int alpha_size = 8;
    int depth_size = 0;
    int stencil_size = 0;
    int gles_major = 2;
    int gles_minor = 0;
    bool allow_transparency = true;
    bool reset_attributes = false;
};

struct AndroidStartupHints {
    const char *tv_remote_as_joystick = "0";
    const char *accelerometer_as_joystick = "0";
    const char *joystick_hidapi = "0";
    // Empty keeps SDL's default order; API >= 30 prefers AudioTrack ("android") ahead of AAudio/OpenSL ES.
    const char *audio_driver = "";
};

bool android_api_supported(int api_level);
bool android_is_tv_mode(const AndroidDeviceInfo &info);
bool android_is_automotive_mode(const AndroidDeviceInfo &info);
bool android_is_touch_mode(const AndroidDeviceInfo &info);
bool android_should_lock_streaming_orientation(const AndroidDeviceInfo &info);
bool android_should_stop_stream_on_background(const AndroidDeviceInfo &info);
bool android_display_is_tablet_sized(const AndroidDeviceInfo &info);
ports::FormFactor android_form_factor(bool is_tv, bool has_touchscreen, int smallest_width_dp,
                                      bool is_automotive = false);
ports::FormFactor android_form_factor(const AndroidDeviceInfo &info);
ports::PlatformCapabilities android_capabilities(const AndroidDeviceInfo &info);
std::string format_android_release(const AndroidDeviceInfo &info);

// Ordered GLES2 EGL fallback ladder for AndroidWindow::open().
std::vector<AndroidEglAttempt> android_egl_attempts();
bool android_egl_attempt_is_opaque(const AndroidEglAttempt &attempt);

// Pure SDL startup hint policy for the given Android API level.
AndroidStartupHints android_startup_hints(int api_level);

}  // namespace xs::android
