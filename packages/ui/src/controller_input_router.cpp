#include "controller_input_router.hpp"

namespace xs {

ControllerInputRouter::ControllerInputRouter(int layout, int deadzone_percent, int trigger_sensitivity)
    : state_(layout, deadzone_percent, trigger_sensitivity) {}

void ControllerInputRouter::set_stream_sink(StreamSink sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    sink_ = std::move(sink);
    delivered_valid_ = false;
    deliver_locked();
}

void ControllerInputRouter::set_layout(int layout) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.set_layout(layout)) {
        publish_fast_locked();
        deliver_locked();
    }
}

void ControllerInputRouter::set_deadzone(int deadzone_percent) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.set_deadzone(deadzone_percent)) {
        publish_fast_locked();
        deliver_locked();
    }
}

void ControllerInputRouter::set_trigger_sensitivity(int mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.set_trigger_sensitivity(mode)) {
        publish_fast_locked();
        deliver_locked();
    }
}

void ControllerInputRouter::set_stream_aggregate_pads(bool aggregate) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.set_stream_aggregate_pads(aggregate)) deliver_locked();
}

void ControllerInputRouter::set_live(bool live) {
    if (live_.load(std::memory_order_acquire) == live) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (live_.load(std::memory_order_relaxed) == live) return;
    const auto update = state_.set_live(live);
    live_.store(live, std::memory_order_release);
    if (update.stream_changed) deliver_locked();
}

application::ControllerInputUpdate ControllerInputRouter::update_pad(int index, const GamepadState &raw,
                                                                     bool present, const std::string &name,
                                                                     bool playstation, bool emit_ui_actions) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto update = state_.update_pad(index, raw, present, name, playstation, emit_ui_actions);
    if (!update.ui_actions.empty()) {
        for (auto action : update.ui_actions) ui_actions_.push_back(action);
        while (ui_actions_.size() > 64) ui_actions_.pop_front();
        ui_actions_pending_.store(true, std::memory_order_release);
    }
    if (update.stream_changed) deliver_locked();
    publish_fast_locked();
    return update;
}

void ControllerInputRouter::set_remote_buttons(uint16_t buttons) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto update = state_.set_remote_buttons(buttons);
    if (update.stream_changed) deliver_locked();
}

ControllerInputRouter::PhysicalPads ControllerInputRouter::physical_pads() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_.physical_pads();
}

void ControllerInputRouter::restore_physical_pads(const PhysicalPads &pads, bool live, bool deliver_current) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.restore_physical_pads(pads);
    state_.set_live(live);
    live_.store(live, std::memory_order_release);
    publish_fast_locked();
    if (deliver_current) {
        delivered_valid_ = false;
        deliver_locked();
    }
}

ControllerInputRouter::PhysicalPads ControllerInputRouter::neutralize_and_snapshot() {
    std::lock_guard<std::mutex> lock(mutex_);
    PhysicalPads pads = state_.physical_pads();
    state_.set_live(false);
    live_.store(false, std::memory_order_release);
    publish_fast_locked();
    deliver_locked();  // deliver the single neutral capture snapshot if it changed
    return pads;
}

void ControllerInputRouter::resume_from_snapshot(const PhysicalPads &pads) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.restore_physical_pads(pads);
    state_.set_live(true);
    live_.store(true, std::memory_order_release);
    publish_fast_locked();
    delivered_valid_ = false;
    deliver_locked();  // resume with current physical state immediately
}

std::vector<UiAction> ControllerInputRouter::take_ui_actions() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<UiAction> out(ui_actions_.begin(), ui_actions_.end());
    ui_actions_.clear();
    ui_actions_pending_.store(false, std::memory_order_release);
    return out;
}

application::ControllerInputState::Snapshot ControllerInputRouter::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_.snapshot();
}

uint8_t ControllerInputRouter::pads_mask() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_.pads_mask();
}

uint8_t ControllerInputRouter::guide_held_mask() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_.guide_held_mask();
}

void ControllerInputRouter::deliver_locked() {
    std::array<GamepadState, 4> pads{};
    uint8_t mask = 1;
    state_.build_stream_state(pads, mask);
    bool changed = !delivered_valid_ || mask != delivered_mask_;
    if (!changed) {
        for (size_t i = 0; i < pads.size(); i++) {
            if (!gamepad_equal(pads[i], delivered_pads_[i])) {
                changed = true;
                break;
            }
        }
    }
    if (!changed) return;
    delivered_pads_ = pads;
    delivered_mask_ = mask;
    delivered_valid_ = true;
    if (sink_) sink_(pads.data(), mask);
}

void ControllerInputRouter::publish_fast_locked() {
    pads_mask_.store(state_.pads_mask(), std::memory_order_release);
    guide_mask_.store(state_.guide_held_mask(), std::memory_order_release);
}

}  // namespace xs
