#include "composite_gamepad_port.hpp"

#include <utility>

namespace xs {

CompositeGamepadPort::CompositeGamepadPort(ports::GamepadBackendPort &primary)
    : primary_(primary) {}

CompositeGamepadPort::~CompositeGamepadPort() { stop(); }

int CompositeGamepadPort::find_first_free_slot_locked() const {
    for (int i = 0; i < 4; ++i) {
        if (!phys_present_[static_cast<size_t>(i)]) return i;
    }
    return -1;
}

void CompositeGamepadPort::emit_batch_locked(const EventCallback &cb,
                                             const std::array<PendingEmit, 2> &batch,
                                             size_t count) {
    if (!cb || count == 0) return;
    for (size_t i = 0; i < count; ++i) {
        try {
            cb(batch[i].slot, batch[i].state, batch[i].present, batch[i].name,
               batch[i].playstation);
        } catch (...) {
        }
    }
}

void CompositeGamepadPort::start(EventCallback cb) {
    {
        std::lock_guard<std::mutex> emit_lock(emit_mutex_);
        std::lock_guard<std::mutex> lock(mutex_);
        cb_ = std::move(cb);
        started_ = true;
        phys_present_.fill(false);
        companion_slot_ = -1;
        companion_slot_atomic_.store(-1, std::memory_order_release);
    }

    primary_.start([this](int index, const GamepadState &raw, bool present, const std::string &name,
                          bool playstation) {
        on_primary_event(index, raw, present, name, playstation);
    });

    std::lock_guard<std::mutex> emit_lock(emit_mutex_);
    EventCallback cb_copy;
    std::array<PendingEmit, 2> batch{};
    size_t count = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (started_ && cb_ && companion_present_ && companion_slot_ < 0) {
            const int slot = find_first_free_slot_locked();
            if (slot >= 0) {
                companion_slot_ = slot;
                companion_slot_atomic_.store(slot, std::memory_order_release);
                batch[count++] = {slot, companion_state_, true, companion_name_, false};
                cb_copy = cb_;
            } else {
                companion_present_ = false;
            }
        }
    }
    if (count > 0) {
        emit_batch_locked(cb_copy, batch, count);
    }
}

void CompositeGamepadPort::stop() {
    primary_.stop();
    std::lock_guard<std::mutex> emit_lock(emit_mutex_);
    std::lock_guard<std::mutex> lock(mutex_);
    started_ = false;
    cb_ = {};
    phys_present_.fill(false);
    companion_present_ = false;
    companion_slot_ = -1;
    companion_state_ = GamepadState{};
    companion_name_.clear();
    companion_slot_atomic_.store(-1, std::memory_order_release);
}

void CompositeGamepadPort::set_deadzone(int percent) { primary_.set_deadzone(percent); }

void CompositeGamepadPort::set_rumble(int index, const RumbleState &rumble) {
    if (index < 0 || index >= 4) return;
    if (companion_slot_atomic_.load(std::memory_order_acquire) == index) {
        // Phase 1: companion wireless controller rumble is a no-op; Phase 2 hook point.
        return;
    }
    primary_.set_rumble(index, rumble);
}

void CompositeGamepadPort::poll() { primary_.poll(); }

bool CompositeGamepadPort::is_virtual_pad(int index) const {
    if (index >= 0 && index < 4 &&
        companion_slot_atomic_.load(std::memory_order_acquire) == index) {
        // Paired wireless companion controller counts as a real remote controller on the TV.
        return false;
    }
    return primary_.is_virtual_pad(index);
}

bool CompositeGamepadPort::has_free_companion_slot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return find_first_free_slot_locked() >= 0;
}

void CompositeGamepadPort::on_primary_event(int index, const GamepadState &raw, bool present,
                                            const std::string &name, bool playstation) {
    if (index < 0 || index >= 4) return;
    std::lock_guard<std::mutex> emit_lock(emit_mutex_);
    EventCallback cb_copy;
    std::array<PendingEmit, 2> batch{};
    size_t count = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool was_phys = phys_present_[static_cast<size_t>(index)];
        phys_present_[static_cast<size_t>(index)] = present;
        if (!started_ || !cb_) return;
        // Ignore spurious idempotent disconnects on a slot owned by the companion controller.
        if (!present && !was_phys && companion_present_ && companion_slot_ == index) {
            return;
        }

        // Physical hardware controllers always keep their native slot 0..3 immediately.
        batch[count++] = {index, raw, present, name, playstation};

        if (present && companion_present_ && companion_slot_ == index) {
            const int next_slot = find_first_free_slot_locked();
            if (next_slot >= 0) {
                companion_slot_ = next_slot;
                companion_slot_atomic_.store(next_slot, std::memory_order_release);
                batch[count++] = {next_slot, companion_state_, true, companion_name_, false};
            } else {
                // All 4 slots are now occupied by physical pads; release companion cleanly.
                companion_slot_ = -1;
                companion_present_ = false;
                companion_state_ = GamepadState{};
                companion_slot_atomic_.store(-1, std::memory_order_release);
            }
        }
        cb_copy = cb_;
    }
    emit_batch_locked(cb_copy, batch, count);
}

void CompositeGamepadPort::on_companion_input(const GamepadState &state, bool present,
                                              const std::string &name) {
    std::lock_guard<std::mutex> emit_lock(emit_mutex_);
    EventCallback cb_copy;
    std::array<PendingEmit, 2> batch{};
    size_t count = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!present) {
            const int old_slot = companion_slot_;
            companion_present_ = false;
            companion_slot_ = -1;
            companion_state_ = GamepadState{};
            companion_slot_atomic_.store(-1, std::memory_order_release);
            if (!started_ || !cb_ || old_slot < 0) {
                companion_name_.clear();
                return;
            }
            const std::string emit_name = !name.empty() ? name : companion_name_;
            companion_name_.clear();
            batch[count++] = {old_slot, GamepadState{}, false, emit_name, false};
            cb_copy = cb_;
        } else {
            companion_state_ = state;
            if (!name.empty()) companion_name_ = name;
            if (!started_ || !cb_) {
                companion_present_ = true;
                return;
            }
            if (companion_slot_ < 0) {
                const int slot = find_first_free_slot_locked();
                if (slot < 0) {
                    companion_present_ = false;
                    return;
                }
                companion_slot_ = slot;
                companion_slot_atomic_.store(slot, std::memory_order_release);
            }
            companion_present_ = true;
            batch[count++] = {companion_slot_, companion_state_, true, companion_name_, false};
            cb_copy = cb_;
        }
    }
    if (count > 0) {
        emit_batch_locked(cb_copy, batch, count);
    }
}

}  // namespace xs
