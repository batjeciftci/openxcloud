// Window port: fullscreen surface, event pump and gamepad-exclusive property.
#pragma once

#include <cstdint>
#include <functional>

#include "domain/errors.hpp"

namespace xs::ports {

struct WindowConfig {
    int width = 1920;
    int height = 1080;
    bool fullscreen = true;
};

class WindowPort {
public:
    using CloseCallback = std::function<void()>;
    virtual ~WindowPort() = default;
    virtual Result<void> open(const WindowConfig &config) = 0;
    virtual void close() = 0;
    // gamepad-exclusive: platform property used on webOS 8.3+ only (no-op on legacy).
    virtual void set_gamepad_exclusive(bool enabled) = 0;
    virtual void pump_events() = 0;
    // Desktop Windowed / Fullscreen display mode toggle (unsupported on TVs/mobile by default).
    virtual bool set_fullscreen(bool fullscreen) {
        (void)fullscreen;
        return false;
    }
    virtual bool is_fullscreen() const { return true; }
};

}  // namespace xs::ports
