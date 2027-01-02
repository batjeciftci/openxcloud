// Linux Desktop GamepadBackendPort using SDL2 SDL_GameController (up to 4 pads, hot-plug safe,
// PlayStation/Xbox glyph detection, deadzone, rumble + trigger rumble).
#pragma once

#include <SDL2/SDL.h>

#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "adapters/desktop_keyboard_pad.hpp"
#include "ports/platform_port.hpp"

namespace xs::desktop {

class DesktopGamepadPort : public ports::GamepadBackendPort {
public:
    static constexpr int kMaxPads = 4;

    DesktopGamepadPort() = default;
    ~DesktopGamepadPort() override { stop(); }

    DesktopGamepadPort(const DesktopGamepadPort &) = delete;
    DesktopGamepadPort &operator=(const DesktopGamepadPort &) = delete;

    void start(EventCallback cb) override;
    void stop() override;
    void set_deadzone(int percent) override;
    void set_rumble(int index, const RumbleState &rumble) override;
    void poll() override;

    void cancel_all_rumble();

    // Virtual Xbox controller driven by keyboard (toggled via F8).
    bool toggle_keyboard_pad();
    bool keyboard_pad_enabled() const;
    bool handle_keyboard_pad_key(int scancode, bool down);
    void release_keyboard_pad_keys();

private:
    struct Slot {
        SDL_GameController *controller = nullptr;
        SDL_JoystickID instance_id = -1;
        std::string name;
        bool playstation = false;
        bool present = false;
        GamepadState last_state{};
    };

    struct PendingEvent {
        int index = 0;
        GamepadState state{};
        bool present = false;
        std::string name;
        bool playstation = false;
    };

    int find_free_slot_for_keyboard_locked() const;
    void sync_devices_locked(std::vector<PendingEvent> &events);
    void sync_keyboard_slot_locked(std::vector<PendingEvent> &events);
    static GamepadState read_controller(SDL_GameController *ctrl, int deadzone_percent);
    static bool is_playstation_controller(SDL_GameController *ctrl, const std::string &name);

    std::mutex mutex_;
    std::array<Slot, kMaxPads> slots_{};
    DesktopKeyboardPad keyboard_pad_;
    int keyboard_slot_ = -1;
    GamepadState keyboard_last_state_{};
    EventCallback callback_;
    std::atomic<int> deadzone_{0};
    std::atomic<bool> started_{false};
    std::atomic<bool> keyboard_enabled_atomic_{false};
    bool subsystem_init_ = false;
};

}  // namespace xs::desktop
