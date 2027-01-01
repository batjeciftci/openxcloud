// Android GamepadBackendPort using SDL2 SDL_GameController (multi-pad, rumble, PS/Xbox glyphs).
#pragma once

#include <SDL2/SDL.h>

#include <array>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "adapters/android_rumble_policy.hpp"
#include "adapters/android_touch_gamepad.hpp"
#include "ports/platform_port.hpp"

namespace xs::android {

class AndroidGamepadPort : public ports::GamepadBackendPort {
public:
    static constexpr int kMaxPads = kAndroidRumbleMaxSlots;

    using TouchStateProvider = std::function<TouchSnapshot()>;
    using PhysicalInputCallback = std::function<void(const GamepadState &raw)>;

    explicit AndroidGamepadPort(bool allow_device_vibrator = false)
        : allow_device_vibrator_(allow_device_vibrator) {}
    ~AndroidGamepadPort() override { stop(); }

    AndroidGamepadPort(const AndroidGamepadPort &) = delete;
    AndroidGamepadPort &operator=(const AndroidGamepadPort &) = delete;

    void start(EventCallback cb) override;
    void stop() override;
    void set_deadzone(int percent) override;
    void set_rumble(int index, const RumbleState &rumble) override;
    // Synchronizes full JNI fallback rumble cancellation under rumble_jni_mutex_ (e.g. on stream exit).
    void cancel_all_rumble_fallback();
    void poll() override;
    bool is_virtual_pad(int index) const override;

    // Optional virtual touch gamepad source merged cleanly into slot 0 while active.
    void set_touch_state_provider(TouchStateProvider provider);
    // Called outside internal locks whenever a physical controller reports real input.
    void set_physical_input_callback(PhysicalInputCallback cb);

private:
    struct Slot {
        SDL_GameController *controller = nullptr;
        SDL_JoystickID instance_id = -1;
        std::string name;
        AndroidRumbleDeviceIdentity rumble_identity{};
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

    void sync_devices_locked(std::vector<PendingEvent> &events, uint8_t &disconnected_slots_mask);
    static GamepadState read_controller(SDL_GameController *ctrl, int deadzone_percent);
    static bool is_playstation_controller(SDL_GameController *ctrl, const std::string &name);

    std::mutex mutex_;
    // Serializes JNI fallback rumble start/cancel outside mutex_ so poll() never blocks on Binder IPC
    // and stop() cannot race with an in-flight stream-thread rumble call.
    std::mutex rumble_jni_mutex_;
    AndroidRumbleFallbackTracker fallback_tracker_;
    std::array<Slot, kMaxPads> slots_{};
    std::array<std::atomic<uint64_t>, kMaxPads> slot_generations_{};
    EventCallback callback_;
    TouchStateProvider touch_provider_;
    PhysicalInputCallback physical_input_cb_;
    GamepadState last_merged_slot0_{};
    bool slot0_virtual_present_ = false;
    std::atomic<uint8_t> virtual_pads_mask_{0};
    std::atomic<uint8_t> fallback_active_mask_{0};
    std::atomic<int> deadzone_{0};
    bool allow_device_vibrator_ = false;
    std::atomic<bool> started_{false};
    bool subsystem_init_ = false;
};

}  // namespace xs::android
