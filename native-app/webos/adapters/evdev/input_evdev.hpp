// Raw evdev gamepad adapter (webOS 4.x event-only pads, and OS-paired pads on webOS 5+ which the
// platform exposes through the standard evdev input path). Never opens /dev/input/js0.
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "core/domain/input.hpp"

namespace xs {

class EvdevGamepad {
public:
    // (index, state, present, name): index = controller slot 0..3; present=false on disconnect.
    using Callback = std::function<void(int index, const GamepadState &, bool present, const std::string &name)>;

    EvdevGamepad();
    ~EvdevGamepad();

    EvdevGamepad(const EvdevGamepad &) = delete;
    EvdevGamepad &operator=(const EvdevGamepad &) = delete;

    // Starts the discovery and input threads. Requires /dev/input/event* access (webOS app jail group 505).
    // start/stop must be called from a non-worker thread; destroying the object from its own
    // input/discovery callback is unsupported because the worker cannot join itself.
    void start(Callback cb);
    void stop();
    // Triggers FF_RUMBLE on controller slot index (0..3); silently no-ops when read-only or unsupported.
    void set_rumble(int index, const RumbleState &rumble);

    // Exposed for tests / diagnostics.
    static std::string find_gamepad_event(std::string *name_out = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace xs
