// Linux Desktop & Steam Deck PlatformPort implementation.
#pragma once

#include <string>
#include <vector>

#include "ports/platform_port.hpp"

namespace xs::desktop {

class DesktopPlatformPort : public ports::PlatformPort {
public:
    DesktopPlatformPort();

    const char *platform_id() const override { return "desktop"; }
    ports::PlatformCapabilities capabilities() const override { return caps_; }
    bool is_wifi() const override;
    bool open_url(const std::string &url) override;
    bool copy_to_clipboard(const std::string &text) override;

    UiAction map_key(int scancode, int keycode) const override;
    uint16_t map_stream_pad_key(int scancode, int keycode) const override;
    bool is_stream_menu_key(int scancode, int keycode) const override;

    std::string system_locale() const override;
    int tz_offset_minutes() const override;
    LinkHint link_hint() const override;
    int receive_buffer_kib() const override;
    std::string device_model() const override { return device_model_; }

    const std::string &release() const { return release_; }
    void set_active_renderer_name(std::string name) { active_renderer_name_ = std::move(name); }
    const std::string &active_renderer_name() const { return active_renderer_name_; }
    bool video_upscaling_requires_restart(int target_mode) const;

private:
    ports::PlatformCapabilities caps_;
    std::string device_model_;
    std::string release_;
    std::string active_renderer_name_;
};

// Post-teardown Desktop self-restart (call strictly after App/window/SDL/log teardown).
// Returns false on failure; does not return on successful POSIX exec.
bool execute_desktop_self_restart(const std::vector<std::string> &orig_argv);

}  // namespace xs::desktop
