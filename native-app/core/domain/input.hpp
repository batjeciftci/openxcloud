// Normalised gamepad state and semantic navigation actions.
// Pure C++17: no OS or platform headers.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

namespace xs {

// Wire-ready button bits for the input channel. Guide is neutral (Xbox "Nexus" mapped here).
struct GamepadButton {
    static constexpr uint16_t kGuide = 2, kMenu = 4, kView = 8, kA = 16, kB = 32, kX = 64, kY = 128,
                              kUp = 256, kDown = 512, kLeft = 1024, kRight = 2048, kLB = 4096,
                              kRB = 8192, kLS = 16384, kRS = 32768;
};

struct PadAxis {
    static constexpr int16_t kMin = -32767, kMax = 32767;
    static constexpr uint16_t kTriggerMax = 65535;
    static constexpr int kStickThreshold = 16000;
};

// Sticks are wire-ready: [-32767, 32767] with Y up-positive. Triggers are [0, 65535].
struct GamepadState {
    uint16_t buttons = 0;
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
    uint16_t lt = 0, rt = 0;
};

inline GamepadState gamepad_from_buttons(uint16_t buttons) {
    GamepadState p;
    p.buttons = buttons;
    return p;
}

// Layout profiles: bit0 swaps A<->B, bit1 swaps X<->Y.
inline GamepadState apply_controller_layout(GamepadState p, int layout) {
    uint16_t b = p.buttons;
    bool a = b & GamepadButton::kA, bb = b & GamepadButton::kB, x = b & GamepadButton::kX,
         y = b & GamepadButton::kY;
    if (layout & 1) std::swap(a, bb);
    if (layout & 2) std::swap(x, y);
    b &= ~(GamepadButton::kA | GamepadButton::kB | GamepadButton::kX | GamepadButton::kY);
    if (a) b |= GamepadButton::kA;
    if (bb) b |= GamepadButton::kB;
    if (x) b |= GamepadButton::kX;
    if (y) b |= GamepadButton::kY;
    p.buttons = b;
    return p;
}

inline GamepadState apply_deadzone(GamepadState p, int percent) {
    if (percent <= 0) return p;
    const double dz = percent / 100.0;
    auto apply = [dz](int16_t &x, int16_t &y) {
        const double fx = x / 32767.0, fy = y / 32767.0;
        const double magnitude = std::sqrt(fx * fx + fy * fy);
        if (magnitude <= dz || magnitude <= 0.0) {
            x = 0;
            y = 0;
            return;
        }
        // Radial deadzone with full-range rescale, matching Xbox controller handling.
        const double scale = std::min(1.0, (magnitude - dz) / (1.0 - dz)) / magnitude;
        x = static_cast<int16_t>(std::clamp(std::lround(fx * scale * 32767.0), -32767L, 32767L));
        y = static_cast<int16_t>(std::clamp(std::lround(fy * scale * 32767.0), -32767L, 32767L));
    };
    apply(p.lx, p.ly);
    apply(p.rx, p.ry);
    return p;
}

// UI navigation view: D-pad buttons and the left stick behave identically.
inline uint16_t ui_direction_bits(const GamepadState &p) {
    uint16_t b = p.buttons & (GamepadButton::kUp | GamepadButton::kDown | GamepadButton::kLeft | GamepadButton::kRight);
    if (b) return b;
    int ax = std::abs(static_cast<int>(p.lx));
    int ay = std::abs(static_cast<int>(p.ly));
    if (ax < PadAxis::kStickThreshold && ay < PadAxis::kStickThreshold) return 0;
    if (ax >= ay) b |= p.lx < 0 ? GamepadButton::kLeft : GamepadButton::kRight;
    else b |= p.ly > 0 ? GamepadButton::kUp : GamepadButton::kDown;
    return b;
}

inline bool gamepad_equal(const GamepadState &a, const GamepadState &b) {
    return a.buttons == b.buttons && a.lx == b.lx && a.ly == b.ly && a.rx == b.rx && a.ry == b.ry &&
           a.lt == b.lt && a.rt == b.rt;
}

// True when the state carries any held button, trigger or deflected stick.
inline bool gamepad_has_active_input(const GamepadState &p) {
    return p.buttons || p.lx || p.ly || p.rx || p.ry || p.lt || p.rt;
}

// True when next releases a control that was active in `before`: a button edge released,
// either trigger dropped to rest, or either stick returned to neutral. Used to prioritize
// stop/release frames ahead of continuous motion; ordinary motion returns false.
inline bool gamepad_releases_active_input(const GamepadState &before, const GamepadState &after) {
    if ((before.buttons & ~after.buttons) != 0) return true;
    if (before.lt && !after.lt) return true;
    if (before.rt && !after.rt) return true;
    if ((before.lx || before.ly) && !(after.lx || after.ly)) return true;
    if ((before.rx || before.ry) && !(after.rx || after.ry)) return true;
    return false;
}

enum class UiAction { None, Confirm, Back, Exit, Up, Down, Left, Right, PageUp, PageDown, Menu };

}  // namespace xs
