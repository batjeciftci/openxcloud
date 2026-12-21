// Pure controller-state aggregation for the composition root: physical evdev pads, the TV remote
// virtual pad fallback, user layout/deadzone, live gameplay gating and UI edge extraction.
// No OS, threading or platform headers.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "domain/input.hpp"

namespace xs::application {

struct ControllerInputUpdate {
    bool presence_changed = false;
    bool now_present = false;
    bool stream_changed = false;
    std::array<GamepadState, 4> stream_pads{};
    uint8_t stream_mask = 1;
    std::vector<UiAction> ui_actions;
    std::string name;
};

// V2 input only preserves single-controller sessions; local co-op needs the ordered legacy
// channel for per-controller slots.
inline bool modern_input_allowed_for_pads(uint8_t pads_mask) {
    int count = 0;
    for (int i = 0; i < 4; i++)
        if (pads_mask & (1u << i)) count++;
    return count <= 1;
}

inline uint8_t stream_pad_mask_for_modern_input(bool modern) { return modern ? 0x01 : 0x0f; }

inline bool stream_has_blocked_extra_pads(uint8_t pads_mask, uint8_t stream_pad_mask) {
    return (pads_mask & static_cast<uint8_t>(~stream_pad_mask & 0x0f)) != 0;
}

class ControllerInputState {
public:
    struct Snapshot {
        bool pad_present = false;
        std::string pad_name;
        uint8_t pads_mask = 0;
        std::array<std::string, 4> pad_names;
        std::array<GamepadState, 4> pads;
        std::array<bool, 4> playstation{};
        bool live = false;
    };

    ControllerInputState(int layout = 0, int deadzone_percent = 4) : layout_(layout), deadzone_(deadzone_percent) {}

    bool set_layout(int layout) {
        if (layout_ == layout) return false;
        layout_ = layout;
        renormalize_all();
        return true;
    }

    bool set_deadzone(int deadzone_percent) {
        if (deadzone_ == deadzone_percent) return false;
        deadzone_ = deadzone_percent;
        renormalize_all();
        return true;
    }

    // Limits which physical pad slots may reach the active stream transport; default all four.
    // Local UI actions, diagnostics and snapshots still see every connected pad.
    bool set_stream_pad_mask(uint8_t mask) {
        mask &= 0x0f;
        if (!mask) mask = 0x0f;
        if (stream_pad_mask_ == mask) return false;
        stream_pad_mask_ = mask;
        return true;
    }

    ControllerInputUpdate update_pad(int index, const GamepadState &raw, bool present, const std::string &name,
                                     bool playstation) {
        ControllerInputUpdate out;
        if (index < 0 || index >= 4) return out;
        Pad &pad = pads_[static_cast<size_t>(index)];
        out.presence_changed = pad.present != present;
        out.now_present = present;
        out.name = name;
        std::array<GamepadState, 4> before_pads{};
        uint8_t before_mask = 1;
        build_stream_state(before_pads, before_mask);
        if (present) {
            pad.present = true;
            pad.raw = raw;
            pad.normalized = normalize(raw);
            pad.name = name;
            pad.playstation = playstation;
            if (!live_) {
                const uint16_t ui = ui_buttons_for(pad.normalized);
                const uint16_t pressed = out.presence_changed ? 0 : static_cast<uint16_t>(ui & ~prev_ui_buttons_[static_cast<size_t>(index)]);
                append_ui_actions(pressed, out.ui_actions);
                prev_ui_buttons_[static_cast<size_t>(index)] = ui;
            } else {
                prev_ui_buttons_[static_cast<size_t>(index)] = ui_buttons_for(pad.normalized);
            }
        } else {
            pad = Pad{};
            prev_ui_buttons_[static_cast<size_t>(index)] = 0;
        }
        std::array<GamepadState, 4> after_pads{};
        uint8_t after_mask = 1;
        build_stream_state(after_pads, after_mask);
        out.stream_changed = before_mask != after_mask || !pads_equal(before_pads, after_pads);
        out.stream_pads = after_pads;
        out.stream_mask = after_mask;
        return out;
    }

    ControllerInputUpdate set_remote_buttons(uint16_t buttons) {
        ControllerInputUpdate out;
        if (remote_buttons_ == buttons) {
            build_stream_state(out.stream_pads, out.stream_mask);
            return out;
        }
        std::array<GamepadState, 4> before_pads{};
        uint8_t before_mask = 1;
        build_stream_state(before_pads, before_mask);
        remote_buttons_ = buttons;
        std::array<GamepadState, 4> after_pads{};
        uint8_t after_mask = 1;
        build_stream_state(after_pads, after_mask);
        out.stream_changed = before_mask != after_mask || !pads_equal(before_pads, after_pads);
        out.stream_pads = after_pads;
        out.stream_mask = after_mask;
        return out;
    }

    ControllerInputUpdate set_live(bool live) {
        ControllerInputUpdate out;
        if (live_ == live) {
            build_stream_state(out.stream_pads, out.stream_mask);
            return out;
        }
        std::array<GamepadState, 4> before_pads{};
        uint8_t before_mask = 1;
        build_stream_state(before_pads, before_mask);
        live_ = live;
        std::array<GamepadState, 4> after_pads{};
        uint8_t after_mask = 1;
        build_stream_state(after_pads, after_mask);
        out.stream_changed = before_mask != after_mask || !pads_equal(before_pads, after_pads);
        out.stream_pads = after_pads;
        out.stream_mask = after_mask;
        return out;
    }

    // Layout/deadzone setter above renormalizes every stored physical pad.
    void build_stream_state(std::array<GamepadState, 4> &out, uint8_t &mask) const {
        out = {};
        uint8_t physical_mask = 0;
        for (int i = 0; i < 4; i++)
            if (pads_[static_cast<size_t>(i)].present) physical_mask |= static_cast<uint8_t>(1u << i);
        const uint8_t active_mask = static_cast<uint8_t>(physical_mask & stream_pad_mask_);
        if (active_mask) {
            mask = active_mask;
            if (live_) {
                for (int i = 0; i < 4; i++)
                    if (active_mask & (1u << i)) out[static_cast<size_t>(i)] = pads_[static_cast<size_t>(i)].normalized;
            }
        } else if (physical_mask) {
            // Physical pad(s) exist but are excluded from the stream slot mask (e.g. an extra
            // co-op controller during a V2 session): keep slot 0 neutral instead of routing it.
            mask = 1;
        } else {
            mask = 1;
            if (live_) out[0] = gamepad_from_buttons(remote_buttons_);
        }
    }

    uint8_t pads_mask() const {
        uint8_t mask = 0;
        for (int i = 0; i < 4; i++)
            if (pads_[static_cast<size_t>(i)].present) mask |= static_cast<uint8_t>(1u << i);
        return mask;
    }

    Snapshot snapshot() const {
        Snapshot s;
        s.live = live_;
        int count = 0;
        std::string first;
        for (int i = 0; i < 4; i++) {
            const Pad &p = pads_[static_cast<size_t>(i)];
            if (!p.present) continue;
            s.pads_mask |= static_cast<uint8_t>(1u << i);
            s.pad_names[static_cast<size_t>(i)] = p.name;
            s.pads[static_cast<size_t>(i)] = p.normalized;
            s.playstation[static_cast<size_t>(i)] = p.playstation;
            count++;
            if (first.empty()) first = p.name;
        }
        s.pad_present = count > 0;
        s.pad_name = count == 1 ? first : (count > 1 ? std::to_string(count) + " controllers" : "");
        return s;
    }

    uint8_t guide_held_mask() const {
        uint8_t mask = 0;
        for (int i = 0; i < 4; i++) {
            const Pad &p = pads_[static_cast<size_t>(i)];
            if (p.present && (p.normalized.buttons & GamepadButton::kGuide)) mask |= static_cast<uint8_t>(1u << i);
        }
        return mask;
    }

    bool live() const { return live_; }
    uint16_t remote_buttons() const { return remote_buttons_; }

private:
    struct Pad {
        bool present = false;
        bool playstation = false;
        GamepadState raw;
        GamepadState normalized;
        std::string name;
    };

    GamepadState normalize(const GamepadState &raw) const {
        GamepadState p = apply_controller_layout(raw, layout_);
        return apply_deadzone(p, deadzone_);
    }

    void renormalize_all() {
        for (size_t i = 0; i < pads_.size(); i++) {
            if (!pads_[i].present) continue;
            pads_[i].normalized = normalize(pads_[i].raw);
            prev_ui_buttons_[i] = ui_buttons_for(pads_[i].normalized);
        }
    }

    static bool pads_equal(const std::array<GamepadState, 4> &a, const std::array<GamepadState, 4> &b) {
        for (size_t i = 0; i < a.size(); i++)
            if (!gamepad_equal(a[i], b[i])) return false;
        return true;
    }

    static uint16_t ui_buttons_for(const GamepadState &p) {
        return static_cast<uint16_t>(
            (p.buttons & ~(GamepadButton::kUp | GamepadButton::kDown | GamepadButton::kLeft | GamepadButton::kRight)) |
            ui_direction_bits(p));
    }

    static void append_ui_actions(uint16_t pressed, std::vector<UiAction> &out) {
        if (!pressed) return;
        if (pressed & GamepadButton::kUp) out.push_back(UiAction::Up);
        if (pressed & GamepadButton::kDown) out.push_back(UiAction::Down);
        if (pressed & GamepadButton::kLeft) out.push_back(UiAction::Left);
        if (pressed & GamepadButton::kRight) out.push_back(UiAction::Right);
        if (pressed & GamepadButton::kA) out.push_back(UiAction::Confirm);
        if (pressed & GamepadButton::kB) out.push_back(UiAction::Back);
        if (pressed & GamepadButton::kLB) out.push_back(UiAction::PageUp);
        if (pressed & GamepadButton::kRB) out.push_back(UiAction::PageDown);
        if (pressed & GamepadButton::kGuide) out.push_back(UiAction::Menu);
    }

    std::array<Pad, 4> pads_{};
    std::array<uint16_t, 4> prev_ui_buttons_{};
    uint16_t remote_buttons_ = 0;
    uint8_t stream_pad_mask_ = 0x0f;
    int layout_ = 0;
    int deadzone_ = 4;
    bool live_ = false;
};

}  // namespace xs::application
