// Raw evdev gamepad adapter (webOS 4.x event-only pads, and OS-paired pads on webOS 5+ which the
// platform exposes through the standard evdev input path). Never opens /dev/input/js0.
#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <thread>

#include "core/domain/input.hpp"

namespace xs {

class EvdevGamepad {
public:
    // (index, state, present, name): index = controller slot 0..3; present=false on disconnect.
    using Callback = std::function<void(int index, const GamepadState &, bool present, const std::string &name)>;

    EvdevGamepad() = default;
    ~EvdevGamepad();

    EvdevGamepad(const EvdevGamepad &) = delete;
    EvdevGamepad &operator=(const EvdevGamepad &) = delete;

    // Starts the discovery/read thread. Requires /dev/input/event* access (webOS app jail group 505).
    void start(Callback cb);
    void stop();

    // Exposed for tests / diagnostics.
    static std::string find_gamepad_event(std::string *name_out = nullptr);

private:
    void loop();
    Callback cb_;
    std::atomic<bool> running_{false};
    std::thread thread_;
};

}  // namespace xs
