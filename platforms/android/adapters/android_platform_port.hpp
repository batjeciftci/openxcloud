// Android PlatformPort implementation backed by OpenXCloudActivity JNI helpers.
#pragma once

#include <string>

#include "adapters/android_platform_info.hpp"
#include "ports/platform_port.hpp"

namespace xs::android {

class AndroidPlatformPort : public ports::PlatformPort {
public:
    AndroidPlatformPort();

    const char *platform_id() const override { return "android"; }
    ports::PlatformCapabilities capabilities() const override;
    bool is_wifi() const override;
    bool open_url(const std::string &url) override;
    bool copy_to_clipboard(const std::string &text) override;
    void set_companion_multicast_lock(bool active) override;
    void set_cast_discovery_multicast_lock(bool active) override;
    void set_stream_keep_alive(bool active) override;
    bool external_display_active() const override;
    bool open_system_cast_settings() override;
    UiAction map_key(int scancode, int keycode) const override;
    uint16_t map_stream_pad_key(int scancode, int keycode) const override;
    bool is_stream_menu_key(int scancode, int keycode) const override;
    std::string system_locale() const override;
    int tz_offset_minutes() const override;
    LinkHint link_hint() const override;
    int receive_buffer_kib() const override;
    std::string device_model() const override;

    const AndroidDeviceInfo &device_info() const { return device_info_; }
    const std::string &release() const { return release_; }

private:
    AndroidDeviceInfo device_info_;
    ports::PlatformCapabilities capabilities_;
    std::string release_;
};

}  // namespace xs::android
