// Tizen gamepad backend over the Emscripten W3C Gamepad API (polled from the main loop).
#pragma once

#if defined(__EMSCRIPTEN__)

#include <array>
#include <atomic>
#include <mutex>
#include <string>

#include "ports/platform_port.hpp"

namespace xs::tizen {

class TizenGamepadPort : public ports::GamepadBackendPort {
public:
    ~TizenGamepadPort() override;
    void start(EventCallback cb) override;
    void stop() override;
    void set_deadzone(int percent) override;
    void set_rumble(int index, const RumbleState &rumble) override;
    void poll() override;

    // Debug/E2E injection: overrides a slot until cancelled with present=false/inactive.
    void inject(int index, const GamepadState &state, bool present, bool playstation,
                const std::string &name = "Debug Pad");
    void clear_injection(int index);

private:
    struct Slot {
        bool present = false;
        bool playstation = false;
        GamepadState state{};
        std::string name;
    };
    struct DebugSlot {
        bool active = false;
        bool present = false;
        bool playstation = false;
        GamepadState state{};
        std::string name;
    };
    struct PendingRumble {
        bool pending = false;
        RumbleState state{};
    };
    static bool same_slot(const Slot &a, const Slot &b);
    void flush_rumble();
    void emit_pending(const std::array<Slot, 4> &previous, const std::array<Slot, 4> &current, EventCallback cb);

    std::mutex mutex_;
    EventCallback callback_;
    std::array<Slot, 4> last_{};
    std::array<std::string, 4> nonstandard_logged_id_{};
    std::array<DebugSlot, 4> debug_{};
    std::array<PendingRumble, 4> pending_rumble_{};
    std::atomic<int> deadzone_{0};
};

}  // namespace xs::tizen

#endif  // defined(__EMSCRIPTEN__)
