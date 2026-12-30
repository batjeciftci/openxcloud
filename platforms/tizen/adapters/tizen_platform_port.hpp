// Tizen platform services implementing ports::PlatformPort from webapis/productinfo and keys.
#pragma once

#if defined(__EMSCRIPTEN__)

#include <atomic>
#include <string>

#include "ports/platform_port.hpp"
#include "adapters/tizen_platform_info.hpp"

namespace xs::tizen {

class TizenPlatformPort : public ports::PlatformPort {
public:
    TizenPlatformPort();

    const std::string &release() const { return release_; }
    const TizenVersion &version() const { return version_; }
    bool supports_1440p_emss() const { return tizen_supports_1440p_emss(version_); }
    const char *platform_id() const override { return "tizen"; }
    ports::PlatformCapabilities capabilities() const override { return caps_; }
    bool is_wifi() const override { return link_hint() == LinkHint::Wifi; }
    bool open_url(const std::string &url) override;
    UiAction map_key(int scancode, int keycode) const override;
    uint16_t map_stream_pad_key(int scancode, int keycode) const override;
    bool is_stream_menu_key(int scancode, int keycode) const override;
    std::string system_locale() const override;
    int tz_offset_minutes() const override;
    LinkHint link_hint() const override;
    int receive_buffer_kib() const override { return 0; }

private:
    std::string release_;
    TizenVersion version_{5, 5};
    ports::PlatformCapabilities caps_;
    std::string system_locale_;
    int tz_offset_minutes_ = 0;
    mutable std::atomic<int> link_hint_{0};
};

}  // namespace xs::tizen

#endif  // defined(__EMSCRIPTEN__)
