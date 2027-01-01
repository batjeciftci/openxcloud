// Thread-safe controller input routing. One instance can own the gameplay stream path and a
// separate instance the shell UI path; neither shares its mutex with the other.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "application/controller_input.hpp"

namespace xs {

class ControllerInputRouter {
public:
    using StreamSink = std::function<void(const GamepadState pads[4], uint8_t mask)>;
    using PhysicalPads = std::array<application::ControllerInputState::PhysicalPad, 4>;

    explicit ControllerInputRouter(int layout = 0, int deadzone_percent = 0, int trigger_sensitivity = 0);

    // Installing a sink forces the current effective state to be delivered immediately.
    void set_stream_sink(StreamSink sink);
    void set_layout(int layout);
    void set_deadzone(int deadzone_percent);
    void set_trigger_sensitivity(int mode);
    void set_stream_aggregate_pads(bool aggregate);
    void set_live(bool live);

    application::ControllerInputUpdate update_pad(int index, const GamepadState &raw, bool present,
                                                  const std::string &name, bool playstation,
                                                  bool emit_ui_actions = true);
    void set_remote_buttons(uint16_t buttons);

    // Transfers raw physical pad state between the gameplay and shell paths without generating
    // UI edges. `deliver_current` forces the stream sink to receive the restored live state.
    PhysicalPads physical_pads() const;
    void restore_physical_pads(const PhysicalPads &pads, bool live, bool deliver_current);
    // Atomic mode handoff helpers for the composition root: neutralize the game stream and
    // snapshot physical state, or resume live output from a captured physical snapshot.
    PhysicalPads neutralize_and_snapshot();
    void resume_from_snapshot(const PhysicalPads &pads);

    std::vector<UiAction> take_ui_actions();
    bool has_ui_actions() const { return ui_actions_pending_.load(std::memory_order_acquire); }
    application::ControllerInputState::Snapshot snapshot() const;
    uint8_t pads_mask() const;
    uint8_t pads_mask_fast() const { return pads_mask_.load(std::memory_order_acquire); }
    uint8_t guide_held_mask() const;
    uint8_t guide_held_mask_fast() const { return guide_mask_.load(std::memory_order_acquire); }
    bool live() const { return live_.load(std::memory_order_acquire); }

private:
    void deliver_locked();
    void publish_fast_locked();

    mutable std::mutex mutex_;
    application::ControllerInputState state_;
    StreamSink sink_;
    std::array<GamepadState, 4> delivered_pads_{};
    uint8_t delivered_mask_ = 1;
    bool delivered_valid_ = false;
    std::deque<UiAction> ui_actions_;
    std::atomic<bool> ui_actions_pending_{false};
    std::atomic<bool> live_{false};
    std::atomic<uint8_t> pads_mask_{0};
    std::atomic<uint8_t> guide_mask_{0};
};

}  // namespace xs
