// Input source port: normalised gamepad / remote / pointer events.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "domain/input.hpp"

namespace xs::ports {

struct InputEvent {
    enum class Kind {
        GamepadButton,
        Axis,
        RemoteAction,
        Hotplug,
        PointerMove,
        PointerClick,
        SemanticClick,  // click a drawn semantic hit target by stable hit id (dev automation)
    };
    Kind kind = Kind::RemoteAction;
    int index = 0;
    uint16_t button = 0;
    int16_t axis_x = 0, axis_y = 0;
    UiAction action = UiAction::None;
    bool present = false;
    std::string name;
    int x = 0, y = 0;       // logical canvas coordinates for pointer events
    int hit_id = 0;         // target id for SemanticClick
};

class InputSourcePort {
public:
    using Callback = std::function<void(const InputEvent &)>;
    virtual ~InputSourcePort() = default;
    virtual void start(Callback callback) = 0;
    virtual void stop() = 0;
    virtual std::vector<InputEvent> poll() = 0;
};

// Normalized gameplay state sink between the controller router and the streaming transport.
// Implemented by Stream::set_input_state; keeps shell/UI code from depending on Stream internals.
class GamepadInputPort {
public:
    virtual ~GamepadInputPort() = default;
    virtual void set_input_state(const GamepadState pads[4], uint8_t mask) = 0;
};

}  // namespace xs::ports
