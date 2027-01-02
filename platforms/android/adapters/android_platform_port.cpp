#include "adapters/android_platform_port.hpp"

#include <sys/socket.h>
#include <unistd.h>

#include "adapters/android_input_map.hpp"
#include "adapters/android_jni_bridge.hpp"
#include "ports/log_port.hpp"

namespace xs::android {

AndroidPlatformPort::AndroidPlatformPort() {
    device_info_.api_level = jni::get_api_level();
    device_info_.is_tv = jni::is_tv();
    device_info_.is_automotive = jni::is_automotive();
    device_info_.has_touchscreen = jni::has_touchscreen();
    device_info_.smallest_width_dp = jni::get_smallest_screen_width_dp();
    const jni::DisplayMetrics dm = jni::get_display_metrics();
    device_info_.screen_width_px = dm.width_px;
    device_info_.screen_height_px = dm.height_px;
    device_info_.xdpi = dm.xdpi;
    device_info_.ydpi = dm.ydpi;
    device_info_.density_dpi = dm.density_dpi;
    device_info_.supports_gles30 = jni::supports_gles30();
    capabilities_ = android_capabilities(device_info_);
    release_ = format_android_release(device_info_);
}

ports::PlatformCapabilities AndroidPlatformPort::capabilities() const { return capabilities_; }

bool AndroidPlatformPort::is_wifi() const { return jni::is_wifi(); }

bool AndroidPlatformPort::open_url(const std::string &url) { return jni::open_url(url); }

bool AndroidPlatformPort::copy_to_clipboard(const std::string &text) {
    return jni::copy_to_clipboard(text);
}

void AndroidPlatformPort::set_companion_multicast_lock(bool active) {
    if (!capabilities_.supports_companion_receiver) return;
    jni::set_companion_multicast_lock(active);
}

void AndroidPlatformPort::set_cast_discovery_multicast_lock(bool active) {
    if (!capabilities_.supports_google_cast) return;
    jni::set_cast_discovery_multicast_lock(active);
}

void AndroidPlatformPort::set_stream_keep_alive(bool active) {
    if (active && capabilities_.stop_stream_on_background) return;
    jni::set_stream_keep_alive(active);
}

bool AndroidPlatformPort::external_display_active() const {
    return jni::external_display_active();
}

bool AndroidPlatformPort::open_system_cast_settings() {
    if (!capabilities_.supports_external_display_settings) return false;
    return jni::open_system_cast_settings();
}

UiAction AndroidPlatformPort::map_key(int scancode, int keycode) const {
    return android::map_key(scancode, keycode);
}

uint16_t AndroidPlatformPort::map_stream_pad_key(int scancode, int keycode) const {
    return android::map_stream_pad_key(scancode, keycode);
}

bool AndroidPlatformPort::is_stream_menu_key(int scancode, int keycode) const {
    return android::is_stream_menu_key(scancode, keycode);
}

std::string AndroidPlatformPort::system_locale() const {
    const std::string loc = jni::get_locale();
    return loc.empty() ? "en-US" : loc;
}

int AndroidPlatformPort::tz_offset_minutes() const { return jni::get_tz_offset_minutes(); }

LinkHint AndroidPlatformPort::link_hint() const {
    switch (jni::get_link_hint()) {
        case 1:
            return LinkHint::Ethernet;
        case 2:
            return LinkHint::Wifi;
        default:
            return LinkHint::Unknown;
    }
}

int AndroidPlatformPort::receive_buffer_kib() const {
    static const int cached_kib = []() -> int {
        constexpr int kWantBytes = 1024 * 1024;
        int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0) fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) {
            LOGW("net", "Android UDP receive buffer probe: socket() failed");
            return 0;
        }
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &kWantBytes, sizeof(kWantBytes));
        int effective = 0;
        socklen_t len = sizeof(effective);
        int effective_kib = 0;
        if (::getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &effective, &len) == 0 && effective > 0) {
            effective_kib = effective / 1024;
        }
        ::close(fd);
        LOGI("net", "Android UDP receive buffer probe: requested %d KiB, effective %d KiB (raw getsockopt %d bytes)",
             kWantBytes / 1024, effective_kib, effective);
        return effective_kib;
    }();
    return cached_kib;
}

std::string AndroidPlatformPort::device_model() const { return jni::get_device_model(); }

}  // namespace xs::android
