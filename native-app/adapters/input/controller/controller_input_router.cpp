#include "adapters/input/controller/controller_input_router.hpp"

namespace xs {

ControllerInputRouter::ControllerInputRouter(int layout, int deadzone_percent)
    : state_(layout, deadzone_percent) {}

void ControllerInputRouter::set_stream_sink(StreamSink sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    sink_ = std::move(sink);
    delivered_valid_ = false;
    deliver_locked();
}

void ControllerInputRouter::set_layout(int layout) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.set_layout(layout)) deliver_locked();
}

void ControllerInputRouter::set_deadzone(int deadzone_percent) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.set_deadzone(deadzone_percent)) deliver_locked();
}

void ControllerInputRouter::set_stream_aggregate_pads(bool aggregate) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_.set_stream_aggregate_pads(aggregate)) deliver_locked();
}

void ControllerInputRouter::set_live(bool live) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto update = state_.set_live(live);
    if (update.stream_changed) deliver_locked();
}

application::ControllerInputUpdate ControllerInputRouter::update_pad(int index, const GamepadState &raw, bool present,
                                                                     const std::string &name, bool playstation) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto update = state_.update_pad(index, raw, present, name, playstation);
    for (auto action : update.ui_actions) ui_actions_.push_back(action);
    while (ui_actions_.size() > 64) ui_actions_.pop_front();
    if (update.stream_changed) deliver_locked();
    return update;
}

void ControllerInputRouter::set_remote_buttons(uint16_t buttons) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto update = state_.set_remote_buttons(buttons);
    if (update.stream_changed) deliver_locked();
}

std::vector<UiAction> ControllerInputRouter::take_ui_actions() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<UiAction> out(ui_actions_.begin(), ui_actions_.end());
    ui_actions_.clear();
    return out;
}

bool ControllerInputRouter::has_ui_actions() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !ui_actions_.empty();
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

bool ControllerInputRouter::live() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_.live();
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

}  // namespace xs
