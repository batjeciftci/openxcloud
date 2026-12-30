#if defined(__EMSCRIPTEN__)

#include "adapters/tizen_gamepad_port.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include <emscripten.h>
#include <emscripten/html5.h>

#include "ports/log_port.hpp"
#include "adapters/tizen_input_map.hpp"

namespace xs::tizen {

namespace {
EM_BOOL on_gamepad_event(int event_type, const EmscriptenGamepadEvent *ev, void *user_data) {
    (void)user_data;
    if (!ev) return EM_FALSE;
    const bool connected = event_type == EMSCRIPTEN_EVENT_GAMEPADCONNECTED;
    LOGI("input", "Gamepad %s slot=%ld id=%s mapping=%s buttons=%d axes=%d",
         connected ? "connected" : "disconnected", ev->index, ev->id, ev->mapping,
         ev->numButtons, ev->numAxes);
    return EM_FALSE;
}
}  // namespace

TizenGamepadPort::~TizenGamepadPort() { stop(); }

bool TizenGamepadPort::same_slot(const Slot &a, const Slot &b) {
    if (a.present != b.present) return false;
    if (!a.present) return true;
    return a.playstation == b.playstation && a.name == b.name && gamepad_equal(a.state, b.state);
}

void TizenGamepadPort::start(EventCallback cb) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback_ = std::move(cb);
        for (auto &slot : last_) slot = Slot{};
        for (auto &id : nonstandard_logged_id_) id.clear();
    }
    const EMSCRIPTEN_RESULT conn_rc =
        emscripten_set_gamepadconnected_callback(this, EM_FALSE, on_gamepad_event);
    if (conn_rc != EMSCRIPTEN_RESULT_SUCCESS) {
        LOGW("input", "Failed to register gamepadconnected callback (rc=%d)", static_cast<int>(conn_rc));
    }
    const EMSCRIPTEN_RESULT disc_rc =
        emscripten_set_gamepaddisconnected_callback(this, EM_FALSE, on_gamepad_event);
    if (disc_rc != EMSCRIPTEN_RESULT_SUCCESS) {
        LOGW("input", "Failed to register gamepaddisconnected callback (rc=%d)", static_cast<int>(disc_rc));
    }
    emscripten_sample_gamepad_data();
}

void TizenGamepadPort::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback_ = nullptr;
        pending_rumble_ = {};
        for (auto &id : nonstandard_logged_id_) id.clear();
    }
    emscripten_set_gamepadconnected_callback(nullptr, EM_FALSE, nullptr);
    emscripten_set_gamepaddisconnected_callback(nullptr, EM_FALSE, nullptr);
}

void TizenGamepadPort::set_deadzone(int percent) { deadzone_.store(std::clamp(percent, 0, 100)); }

void TizenGamepadPort::set_rumble(int index, const RumbleState &rumble) {
    if (index < 0 || index >= 4) return;
    // Queue only; WebRTC/input threads must not invoke EM_ASM off the browser main thread.
    std::lock_guard<std::mutex> lock(mutex_);
    if (!callback_) return;
    pending_rumble_[static_cast<size_t>(index)] = {true, rumble};
}

void TizenGamepadPort::flush_rumble() {
    std::array<PendingRumble, 4> queued{};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!callback_) {
            pending_rumble_ = {};
            return;
        }
        queued = pending_rumble_;
        pending_rumble_ = {};
    }
    for (int index = 0; index < 4; index++) {
        const PendingRumble &item = queued[static_cast<size_t>(index)];
        if (!item.pending) continue;
        const RumbleState &rumble = item.state;
        const double strong = static_cast<double>(std::min<uint8_t>(rumble.left_motor, 100)) / 100.0;
        const double weak = static_cast<double>(std::min<uint8_t>(rumble.right_motor, 100)) / 100.0;
        const int duration = static_cast<int>(rumble.duration_ms);
        const int delay = static_cast<int>(rumble.delay_ms);
        EM_ASM({
            try {
                var pads = navigator.getGamepads ? navigator.getGamepads() : null;
                var pad = pads ? pads[$0] : null;
                if (!pad || !pad.vibrationActuator) return;
                if ($1 <= 0 && $2 <= 0) {
                    if (typeof pad.vibrationActuator.reset === 'function') {
                        var r = pad.vibrationActuator.reset();
                        if (r && typeof r.catch === 'function') r.catch(function() {});
                    }
                    return;
                }
                if (typeof pad.vibrationActuator.playEffect !== 'function') return;
                var p = pad.vibrationActuator.playEffect('dual-rumble', {
                    startDelay: $4,
                    duration: $3,
                    weakMagnitude: $2,
                    strongMagnitude: $1
                });
                if (p && typeof p.catch === 'function') p.catch(function() {});
            } catch (e) {}
        }, index, strong, weak, duration, delay);
    }
}

void TizenGamepadPort::emit_pending(const std::array<Slot, 4> &previous,
                                    const std::array<Slot, 4> &current, EventCallback cb) {
    if (!cb) return;
    for (int i = 0; i < 4; i++) {
        if (same_slot(previous[static_cast<size_t>(i)], current[static_cast<size_t>(i)])) continue;
        const Slot &slot = current[static_cast<size_t>(i)];
        cb(i, slot.state, slot.present, slot.name, slot.present && slot.playstation);
    }
}

void TizenGamepadPort::poll() {
    EventCallback cb;
    std::array<Slot, 4> previous;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = callback_;
        previous = last_;
    }
    if (!cb) return;
    flush_rumble();

    int count = 0;
    if (emscripten_sample_gamepad_data() == EMSCRIPTEN_RESULT_SUCCESS) {
        count = emscripten_get_num_gamepads();
    }
    const int deadzone = deadzone_.load();
    std::array<Slot, 4> current;
    for (int i = 0; i < 4; i++) {
        Slot slot;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const DebugSlot &injected = debug_[static_cast<size_t>(i)];
            if (injected.active) {
                if (injected.present) {
                    slot.present = true;
                    slot.playstation = injected.playstation;
                    slot.state = injected.state;
                    slot.name = injected.name;
                }
                current[static_cast<size_t>(i)] = std::move(slot);
                continue;
            }
        }
        if (i >= count) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                nonstandard_logged_id_[static_cast<size_t>(i)].clear();
            }
            current[static_cast<size_t>(i)] = std::move(slot);
            continue;
        }
        EmscriptenGamepadEvent ev{};
        if (emscripten_get_gamepad_status(i, &ev) != EMSCRIPTEN_RESULT_SUCCESS || !ev.connected) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                nonstandard_logged_id_[static_cast<size_t>(i)].clear();
            }
            current[static_cast<size_t>(i)] = std::move(slot);
            continue;
        }
        W3cGamepad pad;
        pad.present = true;
        pad.standard_mapping = std::strcmp(ev.mapping, "standard") == 0;
        pad.playstation_hint = looks_playstation(ev.id);
        const int axes = std::min(ev.numAxes, 4);
        for (int a = 0; a < axes; a++) pad.axes[a] = static_cast<float>(ev.axis[a]);
        const int buttons = std::min(ev.numButtons, kW3cButtonCount);
        for (int b = 0; b < buttons; b++) {
            double value = ev.analogButton[b];
            if (!(value > 0.0) && ev.digitalButton[b]) value = 1.0;
            if (!std::isfinite(value)) value = 0.0;
            pad.buttons[b] = static_cast<float>(std::clamp(value, 0.0, 1.0));
        }
        if (!pad.standard_mapping) {
            bool log_once = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                std::string &logged = nonstandard_logged_id_[static_cast<size_t>(i)];
                if (logged != ev.id) {
                    logged = ev.id;
                    log_once = true;
                }
            }
            if (log_once) {
                LOGW("input", "Ignoring non-standard gamepad slot=%d id=%s mapping=%s buttons=%d axes=%d",
                     i, ev.id, ev.mapping, ev.numButtons, ev.numAxes);
            }
            current[static_cast<size_t>(i)] = std::move(slot);
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            nonstandard_logged_id_[static_cast<size_t>(i)].clear();
        }
        slot.present = true;
        slot.playstation = pad.playstation_hint;
        slot.state = map_w3c_gamepad(pad, deadzone);
        slot.name = ev.id;
        current[static_cast<size_t>(i)] = std::move(slot);
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!callback_) return;
        last_ = current;
    }
    emit_pending(previous, current, std::move(cb));
}

void TizenGamepadPort::inject(int index, const GamepadState &state, bool present, bool playstation,
                              const std::string &name) {
    if (index < 0 || index >= 4) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        DebugSlot &slot = debug_[static_cast<size_t>(index)];
        slot.active = true;
        slot.present = present;
        slot.playstation = playstation;
        slot.state = present ? state : GamepadState{};
        slot.name = present ? (name.empty() ? std::string("Debug Pad") : name) : std::string();
    }
    poll();
}

void TizenGamepadPort::clear_injection(int index) {
    if (index < 0 || index >= 4) return;
    std::lock_guard<std::mutex> lock(mutex_);
    debug_[static_cast<size_t>(index)] = DebugSlot{};
}

}  // namespace xs::tizen

#endif  // defined(__EMSCRIPTEN__)
