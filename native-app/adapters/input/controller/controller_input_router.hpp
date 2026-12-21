// Thread-safe controller input routing for the composition root. Evdev callbacks and the SDL
// main thread update it; one canonical effective gamepad report is delivered to the WebRTC
// transport sink whenever it changes (including live/paused/neutral transitions).
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "core/application/controller_input.hpp"

namespace xs {

class ControllerInputRouter {
public:
    using StreamSink = std::function<void(const GamepadState pads[4], uint8_t mask)>;

    explicit ControllerInputRouter(int layout = 0, int deadzone_percent = 4);

    // Installing a sink forces the current effective state to be delivered immediately.
    void set_stream_sink(StreamSink sink);
    void set_layout(int layout);
    void set_deadzone(int deadzone_percent);
    void set_stream_aggregate_pads(bool aggregate);
    void set_live(bool live);

    application::ControllerInputUpdate update_pad(int index, const GamepadState &raw, bool present,
                                                  const std::string &name, bool playstation);
    void set_remote_buttons(uint16_t buttons);

    std::vector<UiAction> take_ui_actions();
    bool has_ui_actions() const;
    application::ControllerInputState::Snapshot snapshot() const;
    uint8_t pads_mask() const;
    uint8_t guide_held_mask() const;
    bool live() const;

private:
    void deliver_locked();

    mutable std::mutex mutex_;
    application::ControllerInputState state_;
    StreamSink sink_;
    std::array<GamepadState, 4> delivered_pads_{};
    uint8_t delivered_mask_ = 1;
    bool delivered_valid_ = false;
    std::deque<UiAction> ui_actions_;
};

}  // namespace xs
