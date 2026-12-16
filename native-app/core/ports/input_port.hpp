// Input source port: normalised gamepad / remote events.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "domain/input.hpp"

namespace xs::ports {

struct InputEvent {
    enum class Kind { GamepadButton, Axis, RemoteAction, Hotplug };
    Kind kind = Kind::RemoteAction;
    int index = 0;
    uint16_t button = 0;
    int16_t axis_x = 0, axis_y = 0;
    UiAction action = UiAction::None;
    bool present = false;
    std::string name;
};

class InputSourcePort {
public:
    using Callback = std::function<void(const InputEvent &)>;
    virtual ~InputSourcePort() = default;
    virtual void start(Callback callback) = 0;
    virtual void stop() = 0;
    virtual std::vector<InputEvent> poll() = 0;
};

}  // namespace xs::ports
