#include "adapters/desktop_gamepad_port.hpp"

#include <algorithm>
#include <cmath>

#include "adapters/desktop_platform_info.hpp"
#include "ports/log_port.hpp"

namespace xs::desktop {

static_assert(kKbdScancodeW == SDL_SCANCODE_W && kKbdScancodeA == SDL_SCANCODE_A &&
                  kKbdScancodeS == SDL_SCANCODE_S && kKbdScancodeD == SDL_SCANCODE_D &&
                  kKbdScancodeI == SDL_SCANCODE_I && kKbdScancodeJ == SDL_SCANCODE_J &&
                  kKbdScancodeK == SDL_SCANCODE_K && kKbdScancodeL == SDL_SCANCODE_L &&
                  kKbdScancodeSpace == SDL_SCANCODE_SPACE &&
                  kKbdScancodeReturn == SDL_SCANCODE_RETURN &&
                  kKbdScancodeBackspace == SDL_SCANCODE_BACKSPACE &&
                  kKbdScancodeLShift == SDL_SCANCODE_LSHIFT &&
                  kKbdScancodeRShift == SDL_SCANCODE_RSHIFT &&
                  kKbdScancodeLCtrl == SDL_SCANCODE_LCTRL &&
                  kKbdScancode1 == SDL_SCANCODE_1 && kKbdScancode2 == SDL_SCANCODE_2 &&
                  kSdlScancodeF8 == SDL_SCANCODE_F8,
              "Desktop keyboard virtual pad scancode constants must match SDL2");

namespace {

int16_t clamp_axis(int value) {
    return static_cast<int16_t>(
        std::clamp(value, static_cast<int>(PadAxis::kMin), static_cast<int>(PadAxis::kMax)));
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

Uint32 clamp_rumble_duration_ms(uint16_t duration_ms) {
    if (duration_ms == 0) return 0u;
    return static_cast<Uint32>(std::clamp<int>(duration_ms, 20, 5000));
}

}  // namespace

void DesktopGamepadPort::start(EventCallback cb) {
    std::vector<PendingEvent> pending;
    EventCallback cb_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback_ = std::move(cb);
        cb_copy = callback_;
        if (!subsystem_init_) {
            if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK) == 0) {
                subsystem_init_ = true;
                SDL_GameControllerEventState(SDL_ENABLE);
            } else {
                LOGW("input", "Desktop SDL_INIT_GAMECONTROLLER failed: %s", SDL_GetError());
            }
        }
        started_.store(true, std::memory_order_release);
        sync_devices_locked(pending);
        sync_keyboard_slot_locked(pending);
    }
    if (!cb_copy) return;
    for (const auto &ev : pending) {
        cb_copy(ev.index, ev.state, ev.present, ev.name, ev.playstation);
    }
}

void DesktopGamepadPort::stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    started_.store(false, std::memory_order_release);
    for (auto &slot : slots_) {
        if (slot.controller) {
            SDL_GameControllerRumble(slot.controller, 0, 0, 0);
            SDL_GameControllerRumbleTriggers(slot.controller, 0, 0, 0);
            SDL_GameControllerClose(slot.controller);
            slot.controller = nullptr;
        }
        slot.instance_id = -1;
        slot.present = false;
        slot.name.clear();
        slot.playstation = false;
        slot.last_state = {};
    }
    keyboard_pad_.release_all();
    keyboard_slot_ = -1;
    keyboard_last_state_ = {};
    callback_ = nullptr;
    if (subsystem_init_) {
        SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK);
        subsystem_init_ = false;
    }
}

void DesktopGamepadPort::set_deadzone(int percent) {
    deadzone_.store(std::clamp(percent, 0, 30), std::memory_order_release);
}

void DesktopGamepadPort::set_rumble(int index, const RumbleState &rumble) {
    if (index < 0 || index >= kMaxPads) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!started_.load(std::memory_order_acquire)) return;
    SDL_GameController *ctrl = slots_[static_cast<size_t>(index)].controller;
    if (!ctrl) return;
    const bool stop_all = (rumble.duration_ms == 0 ||
                           (rumble.left_motor == 0 && rumble.right_motor == 0 &&
                            rumble.left_trigger == 0 && rumble.right_trigger == 0));
    const Uint32 dur = stop_all ? 0u : clamp_rumble_duration_ms(rumble.duration_ms);
    const Uint16 low = stop_all ? 0u : motor_from_percent(rumble.left_motor);
    const Uint16 high = stop_all ? 0u : motor_from_percent(rumble.right_motor);
    SDL_GameControllerRumble(ctrl, low, high, dur);
    const Uint16 lt = stop_all ? 0u : motor_from_percent(rumble.left_trigger);
    const Uint16 rt = stop_all ? 0u : motor_from_percent(rumble.right_trigger);
    SDL_GameControllerRumbleTriggers(ctrl, lt, rt, dur);
}

void DesktopGamepadPort::cancel_all_rumble() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto &slot : slots_) {
        if (!slot.controller) continue;
        SDL_GameControllerRumble(slot.controller, 0, 0, 0);
        SDL_GameControllerRumbleTriggers(slot.controller, 0, 0, 0);
    }
}

bool DesktopGamepadPort::keyboard_pad_enabled() const {
    return keyboard_enabled_atomic_.load(std::memory_order_acquire);
}

int DesktopGamepadPort::find_free_slot_for_keyboard_locked() const {
    for (int i = 0; i < kMaxPads; ++i) {
        if (!slots_[static_cast<size_t>(i)].present) return i;
    }
    return -1;
}

void DesktopGamepadPort::sync_keyboard_slot_locked(std::vector<PendingEvent> &events) {
    if (!keyboard_pad_.enabled()) {
        if (keyboard_slot_ >= 0) {
            const int old_slot = keyboard_slot_;
            keyboard_slot_ = -1;
            keyboard_last_state_ = {};
            if (!slots_[static_cast<size_t>(old_slot)].present) {
                events.push_back(
                    {old_slot, GamepadState{}, false, DesktopKeyboardPad::kVirtualPadName, false});
            }
        }
        return;
    }

    if (keyboard_slot_ >= 0 && slots_[static_cast<size_t>(keyboard_slot_)].present) {
        // A physical controller claimed our slot; relocate to another free slot if available.
        keyboard_slot_ = -1;
    }
    if (keyboard_slot_ < 0) {
        const int free_slot = find_free_slot_for_keyboard_locked();
        if (free_slot >= 0) {
            keyboard_slot_ = free_slot;
            keyboard_last_state_ = keyboard_pad_.state();
            LOGI("input", "Desktop virtual keyboard pad attached to slot %d", keyboard_slot_);
            events.push_back({keyboard_slot_, keyboard_last_state_, true,
                              DesktopKeyboardPad::kVirtualPadName, false});
        }
    }
}

bool DesktopGamepadPort::toggle_keyboard_pad() {
    std::vector<PendingEvent> events;
    EventCallback cb_copy;
    bool now_enabled = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        now_enabled = keyboard_pad_.toggle();
        keyboard_enabled_atomic_.store(now_enabled, std::memory_order_release);
        LOGI("input", "Virtual keyboard Xbox controller %s (F8)", now_enabled ? "enabled" : "disabled");
        if (started_.load(std::memory_order_acquire)) {
            cb_copy = callback_;
            sync_keyboard_slot_locked(events);
        }
    }
    if (cb_copy) {
        for (const auto &ev : events) {
            cb_copy(ev.index, ev.state, ev.present, ev.name, ev.playstation);
        }
    }
    return now_enabled;
}

bool DesktopGamepadPort::handle_keyboard_pad_key(int scancode, bool down) {
    PendingEvent ev{};
    bool emit = false;
    bool consumed = false;
    EventCallback cb_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!keyboard_pad_.enabled()) return false;
        consumed = keyboard_pad_.on_key(scancode, down);
        if (!consumed) return false;
        if (started_.load(std::memory_order_acquire) && keyboard_slot_ >= 0) {
            const GamepadState next = keyboard_pad_.state();
            if (!gamepad_equal(next, keyboard_last_state_)) {
                keyboard_last_state_ = next;
                ev = {keyboard_slot_, next, true, DesktopKeyboardPad::kVirtualPadName, false};
                emit = true;
                cb_copy = callback_;
            }
        }
    }
    if (emit && cb_copy) {
        cb_copy(ev.index, ev.state, ev.present, ev.name, ev.playstation);
    }
    return consumed;
}

void DesktopGamepadPort::release_keyboard_pad_keys() {
    PendingEvent ev{};
    bool emit = false;
    EventCallback cb_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!keyboard_pad_.release_all()) return;
        if (started_.load(std::memory_order_acquire) && keyboard_slot_ >= 0) {
            const GamepadState neutral{};
            if (!gamepad_equal(neutral, keyboard_last_state_)) {
                keyboard_last_state_ = neutral;
                ev = {keyboard_slot_, neutral, true, DesktopKeyboardPad::kVirtualPadName, false};
                emit = true;
                cb_copy = callback_;
            }
        }
    }
    if (emit && cb_copy) {
        cb_copy(ev.index, ev.state, ev.present, ev.name, ev.playstation);
    }
}

void DesktopGamepadPort::poll() {
    std::vector<PendingEvent> updates;
    EventCallback cb_copy;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_.load(std::memory_order_acquire)) return;
        cb_copy = callback_;
        if (subsystem_init_) {
            SDL_GameControllerUpdate();
            sync_devices_locked(updates);
            sync_keyboard_slot_locked(updates);
            const int dz = deadzone_.load(std::memory_order_acquire);
            for (int i = 0; i < kMaxPads; ++i) {
                auto &slot = slots_[static_cast<size_t>(i)];
                if (!slot.controller || !slot.present) continue;
                const GamepadState next = read_controller(slot.controller, dz);
                if (!gamepad_equal(next, slot.last_state)) {
                    slot.last_state = next;
                    updates.push_back({i, next, true, slot.name, slot.playstation});
                }
            }
        }
    }
    if (!cb_copy) return;
    for (const auto &u : updates) {
        cb_copy(u.index, u.state, u.present, u.name, u.playstation);
    }
}

void DesktopGamepadPort::sync_devices_locked(std::vector<PendingEvent> &events) {
    for (int i = 0; i < kMaxPads; ++i) {
        auto &slot = slots_[static_cast<size_t>(i)];
        if (slot.controller && !SDL_GameControllerGetAttached(slot.controller)) {
            LOGI("input", "Desktop gamepad %d disconnected: %s", i, slot.name.c_str());
            SDL_GameControllerRumble(slot.controller, 0, 0, 0);
            SDL_GameControllerRumbleTriggers(slot.controller, 0, 0, 0);
            SDL_GameControllerClose(slot.controller);
            slot.controller = nullptr;
            slot.instance_id = -1;
            slot.present = false;
            slot.last_state = {};
            std::string old_name = std::move(slot.name);
            const bool old_ps = slot.playstation;
            slot.name.clear();
            slot.playstation = false;
            events.push_back({i, GamepadState{}, false, std::move(old_name), old_ps});
        }
    }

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
        slot.controller = ctrl;
        slot.instance_id = jid;
        const char *raw_name = SDL_GameControllerName(ctrl);
        slot.name = raw_name && raw_name[0]
                        ? std::string(raw_name)
                        : ("Controller " + std::to_string(free_slot + 1));
        slot.playstation = is_playstation_controller(ctrl, slot.name);
        slot.present = true;
        slot.last_state = read_controller(ctrl, deadzone_.load(std::memory_order_acquire));
        LOGI("input", "Desktop gamepad %d connected: %s (ps=%s)", free_slot, slot.name.c_str(),
             slot.playstation ? "yes" : "no");
        events.push_back({free_slot, slot.last_state, true, slot.name, slot.playstation});
    }
}

GamepadState DesktopGamepadPort::read_controller(SDL_GameController *ctrl, int deadzone_percent) {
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

bool DesktopGamepadPort::is_playstation_controller(SDL_GameController *ctrl,
                                                   const std::string &name) {
    if (ctrl) {
        const SDL_GameControllerType type = SDL_GameControllerGetType(ctrl);
        if (type == SDL_CONTROLLER_TYPE_PS3 || type == SDL_CONTROLLER_TYPE_PS4 ||
            type == SDL_CONTROLLER_TYPE_PS5) {
            return true;
        }
        if (type != SDL_CONTROLLER_TYPE_UNKNOWN && type != SDL_CONTROLLER_TYPE_VIRTUAL) {
            return false;
        }
    }
    return looks_playstation_desktop(name);
}

}  // namespace xs::desktop
