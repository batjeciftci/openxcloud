// webOS raw evdev gamepad backend implementing ports::GamepadBackendPort.
#pragma once

#include <string>
#include <utility>

#include "core/ports/platform_port.hpp"
#include "webos/adapters/evdev/gamepad_discovery.hpp"
#include "webos/adapters/evdev/input_evdev.hpp"

namespace xs::webos {

class EvdevGamepadPort : public ports::GamepadBackendPort {
public:
    void start(EventCallback cb) override {
        pad_.start([cb = std::move(cb)](int index, const GamepadState &raw, bool present, const std::string &name) {
            if (cb) cb(index, raw, present, name, present && is_playstation_gamepad(name));
        });
    }
    void stop() override { pad_.stop(); }
    void set_rumble(int index, const RumbleState &rumble) override { pad_.set_rumble(index, rumble); }

private:
    EvdevGamepad pad_;
};

}  // namespace xs::webos
