// Thread-safe JNI bridge to OpenXCloudActivity and video ANativeWindow lifecycle.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#if defined(__ANDROID__)
#include <android/native_window.h>
#endif

namespace xs::android::jni {

// Initializes the cached JavaVM and OpenXCloudActivity class reference on the SDL main thread.
bool init();

#if defined(__ANDROID__)
// Returns an acquired ANativeWindow* (caller must call ANativeWindow_release), or nullptr.
// When non-null, generation_out receives the monotonic surface generation token.
ANativeWindow *acquire_video_window(uint64_t *generation_out = nullptr);
#endif

struct SafeInsetsPx {
    int top = 0;
    int right = 0;
    int bottom = 0;
    int left = 0;
};

struct ExternalDisplaySize {
    int width = 0;
    int height = 0;
};

void set_video_surface_callback(std::function<void(bool ready, uint64_t generation)> cb);
void set_video_visible(bool visible);
void set_video_rect(int x, int y, int w, int h);
void set_video_canvas_size(int w, int h);
void set_video_aspect_mode(int mode);
void set_video_upscaling(int mode, int sharpness_pct);
void set_video_source_size(int width, int height);
bool supports_gles30();
void set_streaming_orientation(bool streaming);
void set_streaming_wifi_lock(bool active);
void set_stream_keep_alive(bool active);
void set_companion_multicast_lock(bool active);
void set_cast_discovery_multicast_lock(bool active);
void set_gamepad_rumble_fallback(int slot, const std::string &device_name, uint16_t vendor_id,
                                 uint16_t product_id, uint16_t descriptor_crc16, int low_pct,
                                 int high_pct, int duration_ms, bool allow_device_vibrator);
void cancel_gamepad_rumble_fallback(int slot);
void cancel_all_gamepad_rumble_fallback();
bool external_display_active();
ExternalDisplaySize external_display_size();
uint32_t external_display_generation();
bool open_system_cast_settings();
SafeInsetsPx get_safe_insets_px();
uint64_t safe_insets_generation();
void report_startup_failure(const std::string &reason);

std::string get_files_dir();
bool is_wifi();
int get_link_hint();  // 0=Unknown, 1=Wired, 2=Wifi
std::string get_locale();
int get_tz_offset_minutes();
bool open_url(const std::string &url);
bool copy_to_clipboard(const std::string &text);
bool is_tv();
bool is_automotive();
bool has_touchscreen();
struct DisplayMetrics {
    int width_px = 0;
    int height_px = 0;
    int xdpi = 0;
    int ydpi = 0;
    int density_dpi = 0;
};

int get_smallest_screen_width_dp();
DisplayMetrics get_display_metrics();
int get_api_level();
std::string get_device_model();
bool is_debug_build();
bool is_debug_diagnostics_requested();

}  // namespace xs::android::jni
