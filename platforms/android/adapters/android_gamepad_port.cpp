#include "adapters/android_gamepad_port.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include "adapters/android_input_map.hpp"
#include "adapters/android_jni_bridge.hpp"
#include "adapters/android_rumble_policy.hpp"
#include "ports/log_port.hpp"

namespace xs::android {

namespace {

int16_t clamp_axis(int value) {
    return static_cast<int16_t>(std::clamp(value, static_cast<int>(PadAxis::kMin), static_cast<int>(PadAxis::kMax)));
}

uint16_t trigger_from_sdl(Sint16 raw) {
    if (raw <= 0) return 0;
    const int scaled = static_cast<int>(raw) * 2 + (raw >= 32767 ? 1 : 0);
    return static_cast<uint16_t>(std::clamp(scaled, 0, static_cast<int>(PadAxis::kTriggerMax)));
}

uint16_t motor_from_percent(uint8_t pct) {
    const int clamped = std::clamp(static_cast<int>(pct), 0, 100);
    return static_cast<uint16_t>(std::lround((clamped / 100.0) * 65535.0));
}

}  // namespace

void AndroidGamepadPort::start(EventCallback cb) {
    std::vector<PendingEvent> pending;
    EventCallback cb_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback_ = std::move(cb);
        cb_copy = callback_;
        if (!subsystem_init_) {
            if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) == 0) {
                subsystem_init_ = true;
                int added = 0;
                int updated = 0;
                int failed = 0;
                for (const char *mapping : android_controller_mapping_overrides()) {
                    const int rc = SDL_GameControllerAddMapping(mapping);
                    if (rc > 0) {
                        ++added;
                    } else if (rc == 0) {
                        ++updated;
                    } else {
                        ++failed;
                        LOGW("input", "SDL_GameControllerAddMapping failed: %s", SDL_GetError());
                    }
                }
                LOGI("input", "Android SDL controller overrides registered: added=%d updated=%d failed=%d", added,
                     updated, failed);
                SDL_GameControllerEventState(SDL_ENABLE);
            } else {
                LOGW("input", "SDL_INIT_GAMECONTROLLER failed: %s", SDL_GetError());
            }
        }
        started_.store(true, std::memory_order_release);
        uint8_t disconnected_mask = 0;
        sync_devices_locked(pending, disconnected_mask);
    }
    if (!cb_copy) return;
    for (const auto &ev : pending) {
        cb_copy(ev.index, ev.state, ev.present, ev.name, ev.playstation);
    }
}

void AndroidGamepadPort::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        started_.store(false, std::memory_order_release);
        for (int i = 0; i < kMaxPads; ++i) {
            auto &slot = slots_[static_cast<size_t>(i)];
            slot_generations_[static_cast<size_t>(i)].fetch_add(1, std::memory_order_acq_rel);
            if (slot.controller) {
                SDL_GameControllerClose(slot.controller);
                slot.controller = nullptr;
            }
            slot.instance_id = -1;
            slot.present = false;
            slot.name.clear();
            slot.rumble_identity = {};
            slot.playstation = false;
            slot.last_state = {};
        }
        slot0_virtual_present_ = false;
        virtual_pads_mask_.store(0, std::memory_order_release);
        last_merged_slot0_ = {};
        callback_ = nullptr;
        touch_provider_ = nullptr;
        physical_input_cb_ = nullptr;
        if (subsystem_init_) {
            SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK);
            subsystem_init_ = false;
        }
    }
    std::lock_guard<std::mutex> rlock(rumble_jni_mutex_);
    if (fallback_tracker_.take_all_active() != 0) {
        fallback_active_mask_.store(0, std::memory_order_release);
        jni::cancel_all_gamepad_rumble_fallback();
    }
}

void AndroidGamepadPort::cancel_all_rumble_fallback() {
    for (int i = 0; i < kMaxPads; ++i) {
        slot_generations_[static_cast<size_t>(i)].fetch_add(1, std::memory_order_acq_rel);
    }
    std::lock_guard<std::mutex> rlock(rumble_jni_mutex_);
    fallback_tracker_.take_all_active();
    fallback_active_mask_.store(0, std::memory_order_release);
    jni::cancel_all_gamepad_rumble_fallback();
}

void AndroidGamepadPort::set_touch_state_provider(TouchStateProvider provider) {
    std::lock_guard<std::mutex> lock(mutex_);
    touch_provider_ = std::move(provider);
}

void AndroidGamepadPort::set_physical_input_callback(PhysicalInputCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    physical_input_cb_ = std::move(cb);
}

void AndroidGamepadPort::set_deadzone(int percent) {
    deadzone_.store(std::clamp(percent, 0, 30), std::memory_order_release);
}

bool AndroidGamepadPort::is_virtual_pad(int index) const {
    if (index < 0 || index >= kMaxPads) return false;
    const uint8_t bit = static_cast<uint8_t>(1u << index);
    return (virtual_pads_mask_.load(std::memory_order_acquire) & bit) != 0;
}

void AndroidGamepadPort::set_rumble(int index, const RumbleState &rumble) {
    if (index < 0 || index >= kMaxPads) return;
    const AndroidRumbleCommand cmd = normalize_android_rumble(rumble);
    const uint8_t slot_bit = AndroidRumbleFallbackTracker::slot_bit(index);
    bool sdl_succeeded = false;
    bool need_jni_pass = false;
    AndroidRumbleDeviceIdentity identity;
    uint64_t slot_gen = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_.load(std::memory_order_acquire)) return;
        const auto &slot = slots_[static_cast<size_t>(index)];
        SDL_GameController *ctrl = slot.controller;
        if (!ctrl) return;
        const Uint16 low = motor_from_percent(static_cast<uint8_t>(cmd.low_pct));
        const Uint16 high = motor_from_percent(static_cast<uint8_t>(cmd.high_pct));
        const int sdl_rc = SDL_GameControllerRumble(ctrl, low, high, cmd.cancel ? 0u : cmd.duration_ms);
        if (sdl_rc == 0) {
            sdl_succeeded = true;
            const Uint16 lt = motor_from_percent(rumble.left_trigger);
            const Uint16 rt = motor_from_percent(rumble.right_trigger);
            if (lt > 0 || rt > 0) {
                SDL_GameControllerRumbleTriggers(ctrl, lt, rt, clamp_rumble_duration_ms(rumble.duration_ms));
            }
            need_jni_pass = (fallback_active_mask_.load(std::memory_order_acquire) & slot_bit) != 0;
        } else {
            sdl_succeeded = false;
            if (cmd.cancel) {
                need_jni_pass = (fallback_active_mask_.load(std::memory_order_acquire) & slot_bit) != 0;
            } else {
                need_jni_pass = true;
                identity = slot.rumble_identity;
                slot_gen = slot_generations_[static_cast<size_t>(index)].load(std::memory_order_acquire);
            }
        }
    }
    if (!need_jni_pass) return;

    std::lock_guard<std::mutex> rlock(rumble_jni_mutex_);
    const AndroidRumbleFallbackDecision decision =
        fallback_tracker_.plan_sdl_rumble(index, sdl_succeeded, cmd, allow_device_vibrator_);
    if (decision.action == AndroidRumbleFallbackAction::CancelSlot) {
        if (fallback_tracker_.clear_active(index)) {
            fallback_active_mask_.store(fallback_tracker_.active_mask(), std::memory_order_release);
            jni::cancel_gamepad_rumble_fallback(index);
        }
        return;
    }
    if (decision.action != AndroidRumbleFallbackAction::VibrateSlot) return;
    if (!started_.load(std::memory_order_acquire)) return;
    if (slot_generations_[static_cast<size_t>(index)].load(std::memory_order_acquire) != slot_gen) return;

    fallback_tracker_.mark_active(index);
    fallback_active_mask_.store(fallback_tracker_.active_mask(), std::memory_order_release);
    jni::set_gamepad_rumble_fallback(index, identity.name, identity.vendor_id, identity.product_id,
                                     identity.descriptor_crc16, cmd.low_pct, cmd.high_pct,
                                     static_cast<int>(cmd.duration_ms), decision.allow_device_vibrator);
}

void AndroidGamepadPort::poll() {
    std::vector<PendingEvent> updates;
    EventCallback cb_copy;
    TouchStateProvider touch_copy;
    PhysicalInputCallback physical_cb_copy;
    bool physical_active = false;
    GamepadState physical_active_state{};
    bool slot0_phys_present = false;
    GamepadState slot0_phys_state{};
    std::string slot0_phys_name;
    bool slot0_phys_ps = false;
    uint8_t cancel_fallback_slots_mask = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_.load(std::memory_order_acquire)) return;
        cb_copy = callback_;
        touch_copy = touch_provider_;
        physical_cb_copy = physical_input_cb_;
        if (subsystem_init_) {
            SDL_GameControllerUpdate();
            uint8_t disconnected_mask = 0;
            sync_devices_locked(updates, disconnected_mask);

            const int dz = deadzone_.load(std::memory_order_acquire);
            for (int i = 0; i < kMaxPads; ++i) {
                auto &slot = slots_[static_cast<size_t>(i)];
                if (!slot.controller || !slot.present) continue;
                const GamepadState next = read_controller(slot.controller, dz);
                if (is_physical_gamepad_active(next) && !physical_active) {
                    physical_active = true;
                    physical_active_state = next;
                }
                if (!gamepad_equal(next, slot.last_state)) {
                    slot.last_state = next;
                    if (i > 0) {
                        updates.push_back({i, next, true, slot.name, slot.playstation});
                    }
                }
            }
            cancel_fallback_slots_mask =
                disconnected_mask & fallback_active_mask_.load(std::memory_order_acquire);
        }
        const auto &slot0 = slots_[0];
        if (slot0.controller && slot0.present) {
            slot0_phys_present = true;
            slot0_phys_state = slot0.last_state;
            slot0_phys_name = slot0.name;
            slot0_phys_ps = slot0.playstation;
        }
    }

    if (cancel_fallback_slots_mask != 0) {
        std::lock_guard<std::mutex> rlock(rumble_jni_mutex_);
        const uint8_t to_cancel = fallback_tracker_.take_cancel_mask(cancel_fallback_slots_mask);
        fallback_active_mask_.store(fallback_tracker_.active_mask(), std::memory_order_release);
        for (int i = 0; i < kMaxPads; ++i) {
            if ((to_cancel & AndroidRumbleFallbackTracker::slot_bit(i)) != 0) {
                jni::cancel_gamepad_rumble_fallback(i);
            }
        }
    }

    // Notify touch auto-hide outside mutex_ before sampling virtual touch state.
    if (physical_active && physical_cb_copy) {
        physical_cb_copy(physical_active_state);
    }

    const TouchSnapshot touch = touch_copy ? touch_copy() : TouchSnapshot{};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_.load(std::memory_order_acquire)) return;
        if (slot0_phys_present) {
            virtual_pads_mask_.store(0, std::memory_order_release);
            const GamepadState merged = merge_gamepad_state(slot0_phys_state, touch.state);
            if (slot0_virtual_present_ || !gamepad_equal(merged, last_merged_slot0_)) {
                updates.push_back({0, merged, true, slot0_phys_name, slot0_phys_ps});
                last_merged_slot0_ = merged;
                slot0_virtual_present_ = false;
            }
        } else if (touch.visible) {
            virtual_pads_mask_.store(1u, std::memory_order_release);
            if (!slot0_virtual_present_ || !gamepad_equal(touch.state, last_merged_slot0_)) {
                updates.push_back({0, touch.state, true, "Touch Controls", false});
                last_merged_slot0_ = touch.state;
                slot0_virtual_present_ = true;
            }
        } else if (slot0_virtual_present_) {
            virtual_pads_mask_.store(0, std::memory_order_release);
            updates.push_back({0, GamepadState{}, false, "Touch Controls", false});
            last_merged_slot0_ = {};
            slot0_virtual_present_ = false;
        } else {
            virtual_pads_mask_.store(0, std::memory_order_release);
        }
    }

    if (!cb_copy) return;
    for (const auto &u : updates) {
        cb_copy(u.index, u.state, u.present, u.name, u.playstation);
    }
}

void AndroidGamepadPort::sync_devices_locked(std::vector<PendingEvent> &events,
                                             uint8_t &disconnected_slots_mask) {
    // Drop detached controllers first.
    for (int i = 0; i < kMaxPads; ++i) {
        auto &slot = slots_[static_cast<size_t>(i)];
        if (slot.controller && !SDL_GameControllerGetAttached(slot.controller)) {
            LOGI("input", "Android gamepad %d disconnected: %s", i, slot.name.c_str());
            slot_generations_[static_cast<size_t>(i)].fetch_add(1, std::memory_order_acq_rel);
            disconnected_slots_mask |= AndroidRumbleFallbackTracker::slot_bit(i);
            SDL_GameControllerClose(slot.controller);
            slot.controller = nullptr;
            slot.instance_id = -1;
            slot.present = false;
            slot.last_state = {};
            std::string old_name = std::move(slot.name);
            const bool old_ps = slot.playstation;
            slot.name.clear();
            slot.rumble_identity = {};
            slot.playstation = false;
            if (i == 0) {
                last_merged_slot0_ = {};
                slot0_virtual_present_ = false;
            }
            events.push_back({i, GamepadState{}, false, std::move(old_name), old_ps});
        }
    }

    // Attach newly connected controllers into free slots.
    const int num_joysticks = SDL_NumJoysticks();
    for (int j = 0; j < num_joysticks; ++j) {
        if (!SDL_IsGameController(j)) continue;
        const SDL_JoystickID jid = SDL_JoystickGetDeviceInstanceID(j);
        bool already_open = false;
        for (const auto &slot : slots_) {
            if (slot.present && slot.instance_id == jid) {
                already_open = true;
                break;
            }
        }
        if (already_open) continue;

        int free_slot = -1;
        for (int i = 0; i < kMaxPads; ++i) {
            if (!slots_[static_cast<size_t>(i)].present) {
                free_slot = i;
                break;
            }
        }
        if (free_slot < 0) break;

        SDL_GameController *ctrl = SDL_GameControllerOpen(j);
        if (!ctrl) continue;
        auto &slot = slots_[static_cast<size_t>(free_slot)];
        slot_generations_[static_cast<size_t>(free_slot)].fetch_add(1, std::memory_order_acq_rel);
        slot.controller = ctrl;
        slot.instance_id = jid;
        const char *raw_name = SDL_GameControllerName(ctrl);
        slot.name = raw_name && raw_name[0] ? std::string(raw_name) : ("Controller " + std::to_string(free_slot + 1));
        SDL_Joystick *joy = SDL_GameControllerGetJoystick(ctrl);
        const char *joy_name = joy ? SDL_JoystickName(joy) : nullptr;
        Uint16 vid = 0;
        Uint16 pid = 0;
        Uint16 version = 0;
        Uint16 crc16 = 0;
        if (joy) {
            const SDL_JoystickGUID guid = SDL_JoystickGetGUID(joy);
            SDL_GetJoystickGUIDInfo(guid, &vid, &pid, &version, &crc16);
            if (vid == 0) vid = SDL_JoystickGetVendor(joy);
            if (pid == 0) pid = SDL_JoystickGetProduct(joy);
        }
        slot.rumble_identity = make_android_rumble_identity(
            joy_name, raw_name, static_cast<uint16_t>(vid), static_cast<uint16_t>(pid),
            static_cast<uint16_t>(crc16));
        slot.playstation = is_playstation_controller(ctrl, slot.name);
        slot.present = true;
        slot.last_state = read_controller(ctrl, deadzone_.load(std::memory_order_acquire));
        if (free_slot == 0) {
            last_merged_slot0_ = slot.last_state;
            slot0_virtual_present_ = false;
            virtual_pads_mask_.store(0, std::memory_order_release);
        }
        LOGI("input", "Android gamepad %d connected: %s (ps=%s)", free_slot, slot.name.c_str(),
             slot.playstation ? "yes" : "no");
        events.push_back({free_slot, slot.last_state, true, slot.name, slot.playstation});
    }
}

GamepadState AndroidGamepadPort::read_controller(SDL_GameController *ctrl, int deadzone_percent) {
    GamepadState st;
    if (!ctrl) return st;

    uint16_t buttons = 0;
    auto btn = [ctrl](SDL_GameControllerButton b) { return SDL_GameControllerGetButton(ctrl, b) != 0; };
    if (btn(SDL_CONTROLLER_BUTTON_A)) buttons |= GamepadButton::kA;
    if (btn(SDL_CONTROLLER_BUTTON_B)) buttons |= GamepadButton::kB;
    if (btn(SDL_CONTROLLER_BUTTON_X)) buttons |= GamepadButton::kX;
    if (btn(SDL_CONTROLLER_BUTTON_Y)) buttons |= GamepadButton::kY;
    if (btn(SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) buttons |= GamepadButton::kLB;
    if (btn(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) buttons |= GamepadButton::kRB;
    if (btn(SDL_CONTROLLER_BUTTON_BACK)) buttons |= GamepadButton::kView;
    if (btn(SDL_CONTROLLER_BUTTON_START)) buttons |= GamepadButton::kMenu;
    if (btn(SDL_CONTROLLER_BUTTON_GUIDE)) buttons |= GamepadButton::kGuide;
    if (btn(SDL_CONTROLLER_BUTTON_LEFTSTICK)) buttons |= GamepadButton::kLS;
    if (btn(SDL_CONTROLLER_BUTTON_RIGHTSTICK)) buttons |= GamepadButton::kRS;
    if (btn(SDL_CONTROLLER_BUTTON_DPAD_UP)) buttons |= GamepadButton::kUp;
    if (btn(SDL_CONTROLLER_BUTTON_DPAD_DOWN)) buttons |= GamepadButton::kDown;
    if (btn(SDL_CONTROLLER_BUTTON_DPAD_LEFT)) buttons |= GamepadButton::kLeft;
    if (btn(SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) buttons |= GamepadButton::kRight;
    st.buttons = buttons;

    // Xbox wire format uses Y up-positive; SDL uses Y down-positive.
    st.lx = clamp_axis(SDL_GameControllerGetAxis(ctrl, SDL_CONTROLLER_AXIS_LEFTX));
    st.ly = clamp_axis(-static_cast<int>(SDL_GameControllerGetAxis(ctrl, SDL_CONTROLLER_AXIS_LEFTY)));
    st.rx = clamp_axis(SDL_GameControllerGetAxis(ctrl, SDL_CONTROLLER_AXIS_RIGHTX));
    st.ry = clamp_axis(-static_cast<int>(SDL_GameControllerGetAxis(ctrl, SDL_CONTROLLER_AXIS_RIGHTY)));
    st.lt = trigger_from_sdl(SDL_GameControllerGetAxis(ctrl, SDL_CONTROLLER_AXIS_TRIGGERLEFT));
    st.rt = trigger_from_sdl(SDL_GameControllerGetAxis(ctrl, SDL_CONTROLLER_AXIS_TRIGGERRIGHT));
    return apply_deadzone(st, deadzone_percent);
}

bool AndroidGamepadPort::is_playstation_controller(SDL_GameController *ctrl, const std::string &name) {
    if (ctrl) {
        const SDL_GameControllerType type = SDL_GameControllerGetType(ctrl);
        if (type == SDL_CONTROLLER_TYPE_PS3 || type == SDL_CONTROLLER_TYPE_PS4 || type == SDL_CONTROLLER_TYPE_PS5) {
            return true;
        }
        if (type != SDL_CONTROLLER_TYPE_UNKNOWN && type != SDL_CONTROLLER_TYPE_VIRTUAL) {
            return false;
        }
    }
    return looks_playstation(name);
}

}  // namespace xs::android
