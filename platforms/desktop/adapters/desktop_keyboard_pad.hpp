// Pure deterministic Keyboard Virtual Xbox Controller policy for Desktop (Linux/macOS/Windows).
// Toggled via F8 so users without a physical gamepad can pass controller preflight and play
// streams cleanly without hijacking shell/search typing or interfering with F1/Tab/F11/Alt+Enter.
// Pure C++17: zero SDL2 or OS headers; host-testable.
#pragma once

#include <cstdint>

#include "domain/input.hpp"

namespace xs::desktop {

// USB HID / SDL2 scancode constants for the virtual Xbox controller layout.
inline constexpr int kKbdScancodeA = 4;
inline constexpr int kKbdScancodeB = 5;
inline constexpr int kKbdScancodeC = 6;
inline constexpr int kKbdScancodeD = 7;
inline constexpr int kKbdScancodeE = 8;
inline constexpr int kKbdScancodeF = 9;
inline constexpr int kKbdScancodeI = 12;
inline constexpr int kKbdScancodeJ = 13;
inline constexpr int kKbdScancodeK = 14;
inline constexpr int kKbdScancodeL = 15;
inline constexpr int kKbdScancodeM = 16;
inline constexpr int kKbdScancodeQ = 20;
inline constexpr int kKbdScancodeR = 21;
inline constexpr int kKbdScancodeS = 22;
inline constexpr int kKbdScancodeV = 25;
inline constexpr int kKbdScancodeW = 26;
inline constexpr int kKbdScancodeX = 27;
inline constexpr int kKbdScancodeY = 28;
inline constexpr int kKbdScancodeZ = 29;
inline constexpr int kKbdScancode1 = 30;
inline constexpr int kKbdScancode2 = 31;
inline constexpr int kKbdScancodeReturn = 40;
inline constexpr int kKbdScancodeBackspace = 42;
inline constexpr int kKbdScancodeSpace = 44;
inline constexpr int kKbdScancodeRight = 79;
inline constexpr int kKbdScancodeLeft = 80;
inline constexpr int kKbdScancodeDown = 81;
inline constexpr int kKbdScancodeUp = 82;
inline constexpr int kKbdScancodeKpEnter = 88;
inline constexpr int kKbdScancodeLCtrl = 224;
inline constexpr int kKbdScancodeLShift = 225;
inline constexpr int kKbdScancodeRShift = 229;

class DesktopKeyboardPad {
public:
    static constexpr const char *kVirtualPadName = "Keyboard (Virtual Xbox)";
    static constexpr int16_t kDiagonalAxis = 23170;  // round(32767 / sqrt(2))

    enum KeyBit : uint32_t {
        kLeftUp = 1u << 0,      // W
        kLeftDown = 1u << 1,    // S
        kLeftLeft = 1u << 2,    // A
        kLeftRight = 1u << 3,   // D
        kRightUp = 1u << 4,     // I
        kRightDown = 1u << 5,   // K
        kRightLeft = 1u << 6,   // J
        kRightRight = 1u << 7,  // L
        kDpadUp = 1u << 8,      // Up
        kDpadDown = 1u << 9,    // Down
        kDpadLeft = 1u << 10,   // Left
        kDpadRight = 1u << 11,  // Right
        kBtnASpace = 1u << 12,  // Space
        kBtnAEnter = 1u << 13,  // Return
        kBtnAKpEnter = 1u << 14,// Keypad Enter
        kBtnBC = 1u << 15,      // C
        kBtnBBack = 1u << 16,   // Backspace
        kBtnXE = 1u << 17,      // E
        kBtnXX = 1u << 18,      // X
        kBtnYR = 1u << 19,      // R
        kBtnYY = 1u << 20,      // Y
        kBtnLB = 1u << 21,      // Q
        kBtnRB = 1u << 22,      // F
        kTrigLT = 1u << 23,     // Left Shift
        kTrigRTRShift = 1u << 24,  // Right Shift
        kTrigRTV = 1u << 25,       // V
        kBtnView1 = 1u << 26,   // 1
        kBtnViewZ = 1u << 27,   // Z
        kBtnMenu2 = 1u << 28,   // 2
        kBtnMenuM = 1u << 29,   // M
        kBtnL3 = 1u << 30,      // Left Ctrl
        kBtnR3 = 1u << 31,      // B
    };

    static uint32_t key_bit_for_scancode(int scancode) {
        switch (scancode) {
            case kKbdScancodeW: return kLeftUp;
            case kKbdScancodeS: return kLeftDown;
            case kKbdScancodeA: return kLeftLeft;
            case kKbdScancodeD: return kLeftRight;
            case kKbdScancodeI: return kRightUp;
            case kKbdScancodeK: return kRightDown;
            case kKbdScancodeJ: return kRightLeft;
            case kKbdScancodeL: return kRightRight;
            case kKbdScancodeUp: return kDpadUp;
            case kKbdScancodeDown: return kDpadDown;
            case kKbdScancodeLeft: return kDpadLeft;
            case kKbdScancodeRight: return kDpadRight;
            case kKbdScancodeSpace: return kBtnASpace;
            case kKbdScancodeReturn: return kBtnAEnter;
            case kKbdScancodeKpEnter: return kBtnAKpEnter;
            case kKbdScancodeC: return kBtnBC;
            case kKbdScancodeBackspace: return kBtnBBack;
            case kKbdScancodeE: return kBtnXE;
            case kKbdScancodeX: return kBtnXX;
            case kKbdScancodeR: return kBtnYR;
            case kKbdScancodeY: return kBtnYY;
            case kKbdScancodeQ: return kBtnLB;
            case kKbdScancodeF: return kBtnRB;
            case kKbdScancodeLShift: return kTrigLT;
            case kKbdScancodeRShift: return kTrigRTRShift;
            case kKbdScancodeV: return kTrigRTV;
            case kKbdScancode1: return kBtnView1;
            case kKbdScancodeZ: return kBtnViewZ;
            case kKbdScancode2: return kBtnMenu2;
            case kKbdScancodeM: return kBtnMenuM;
            case kKbdScancodeLCtrl: return kBtnL3;
            case kKbdScancodeB: return kBtnR3;
            default: return 0u;
        }
    }

    static bool is_mapped_scancode(int scancode) { return key_bit_for_scancode(scancode) != 0u; }

    bool enabled() const { return enabled_; }

    bool set_enabled(bool enabled) {
        if (enabled_ == enabled) return enabled_;
        enabled_ = enabled;
        if (!enabled_) held_mask_ = 0u;
        return enabled_;
    }

    bool toggle() { return set_enabled(!enabled_); }

    // Returns true when `scancode` belongs to the virtual Xbox controller while enabled.
    bool on_key(int scancode, bool down) {
        if (!enabled_) return false;
        const uint32_t bit = key_bit_for_scancode(scancode);
        if (bit == 0u) return false;
        if (down) held_mask_ |= bit;
        else held_mask_ &= ~bit;
        return true;
    }

    // Releases all held keys (returns true if any key was held).
    bool release_all() {
        const bool had_keys = held_mask_ != 0u;
        held_mask_ = 0u;
        return had_keys;
    }

    bool has_held_keys() const { return held_mask_ != 0u; }

    GamepadState state() const {
        GamepadState st{};
        if (!enabled_ || held_mask_ == 0u) return st;

        auto held = [this](uint32_t mask) { return (held_mask_ & mask) != 0u; };

        uint16_t buttons = 0;
        if (held(kBtnASpace | kBtnAEnter | kBtnAKpEnter)) buttons |= GamepadButton::kA;
        if (held(kBtnBC | kBtnBBack)) buttons |= GamepadButton::kB;
        if (held(kBtnXE | kBtnXX)) buttons |= GamepadButton::kX;
        if (held(kBtnYR | kBtnYY)) buttons |= GamepadButton::kY;
        if (held(kBtnLB)) buttons |= GamepadButton::kLB;
        if (held(kBtnRB)) buttons |= GamepadButton::kRB;
        if (held(kBtnView1 | kBtnViewZ)) buttons |= GamepadButton::kView;
        if (held(kBtnMenu2 | kBtnMenuM)) buttons |= GamepadButton::kMenu;
        if (held(kBtnL3)) buttons |= GamepadButton::kLS;
        if (held(kBtnR3)) buttons |= GamepadButton::kRS;
        if (held(kDpadUp)) buttons |= GamepadButton::kUp;
        if (held(kDpadDown)) buttons |= GamepadButton::kDown;
        if (held(kDpadLeft)) buttons |= GamepadButton::kLeft;
        if (held(kDpadRight)) buttons |= GamepadButton::kRight;
        st.buttons = buttons;

        auto compute_stick = [](bool neg_x, bool pos_x, bool neg_y, bool pos_y,
                                int16_t &out_x, int16_t &out_y) {
            const int dx = (pos_x ? 1 : 0) - (neg_x ? 1 : 0);
            const int dy = (pos_y ? 1 : 0) - (neg_y ? 1 : 0);
            if (dx != 0 && dy != 0) {
                out_x = static_cast<int16_t>(dx * kDiagonalAxis);
                out_y = static_cast<int16_t>(dy * kDiagonalAxis);
            } else {
                out_x = static_cast<int16_t>(dx * PadAxis::kMax);
                out_y = static_cast<int16_t>(dy * PadAxis::kMax);
            }
        };

        compute_stick(held(kLeftLeft), held(kLeftRight), held(kLeftDown), held(kLeftUp),
                      st.lx, st.ly);
        compute_stick(held(kRightLeft), held(kRightRight), held(kRightDown), held(kRightUp),
                      st.rx, st.ry);

        if (held(kTrigLT)) st.lt = PadAxis::kTriggerMax;
        if (held(kTrigRTRShift | kTrigRTV)) st.rt = PadAxis::kTriggerMax;
        return st;
    }

private:
    bool enabled_ = false;
    uint32_t held_mask_ = 0u;
};

}  // namespace xs::desktop
