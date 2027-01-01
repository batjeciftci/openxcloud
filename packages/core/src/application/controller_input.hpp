// Pure controller-state aggregation for the composition root: physical evdev pads, the TV remote
// virtual pad fallback, user layout/deadzone, live gameplay gating and UI edge extraction.
// No OS, threading or platform headers.
#pragma once

#include <algorithm>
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

inline int present_pad_count(uint8_t pads_mask) {
    int count = 0;
    for (int i = 0; i < 4; i++)
        if (pads_mask & (1u << i)) count++;
    return count;
}

// Local co-op off (default) prefers service-offered V2 for every pad count and aggregates all
// active physical pads into wire slot 0; local co-op on selects ordered legacy per-controller slots.
inline bool modern_input_allowed(bool local_coop_enabled) { return !local_coop_enabled; }

// Whether the V2 shared Player 1 notice applies: only when V2 won negotiation with 2+ pads.
inline bool v2_pads_share_player_one(bool modern_input, uint8_t pads_mask) {
    return modern_input && present_pad_count(pads_mask) >= 2;
}

// Effective local co-op mode is what the negotiated channel can actually deliver: legacy maps
// per-controller slots (true); V2 folds every controller into shared wire slot 0 (false).
inline bool effective_local_coop(bool modern_input) { return !modern_input; }

inline bool local_coop_forced_v2_shared(bool local_coop_requested, bool modern_input) {
    return local_coop_requested && modern_input;
}

inline const char *input_coop_fallback_reason(bool local_coop_requested, bool modern_input) {
    if (local_coop_requested && modern_input) return "legacy_input_unavailable";
    if (!local_coop_requested && !modern_input) return "v2_input_unavailable";
    return "none";
}

enum class InputCoopNotice : uint8_t { None, SharedPlayerOne, LocalCoopUnavailableV2 };

// Single decision point for the V2 notice to show: forced V2 sharing under a Local co-op request
// takes precedence even with 0/1 pads; normal shared-Player-1 needs 2+ pads and Local co-op off.
inline InputCoopNotice input_coop_notice(bool stream_active, bool local_coop_requested, bool modern_input,
                                         uint8_t pads_mask) {
    if (!stream_active) return InputCoopNotice::None;
    if (local_coop_forced_v2_shared(local_coop_requested, modern_input))
        return InputCoopNotice::LocalCoopUnavailableV2;
    if (!local_coop_requested && v2_pads_share_player_one(modern_input, pads_mask))
        return InputCoopNotice::SharedPlayerOne;
    return InputCoopNotice::None;
}

// Deterministic single logical pad for V2 slot 0: buttons OR, triggers max, sticks sum clamped.
// Releases fall out naturally because the aggregate is rebuilt from only present controllers.
inline GamepadState aggregate_gamepads(const std::array<GamepadState, 4> &pads, uint8_t mask) {
    GamepadState out;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;
    for (int i = 0; i < 4; i++) {
        if (!(mask & (1u << i))) continue;
        const GamepadState &p = pads[static_cast<size_t>(i)];
        out.buttons |= p.buttons;
        out.lt = std::max(out.lt, p.lt);
        out.rt = std::max(out.rt, p.rt);
        lx += p.lx;
        ly += p.ly;
        rx += p.rx;
        ry += p.ry;
    }
    out.lx = static_cast<int16_t>(std::clamp(lx, int(PadAxis::kMin), int(PadAxis::kMax)));
    out.ly = static_cast<int16_t>(std::clamp(ly, int(PadAxis::kMin), int(PadAxis::kMax)));
    out.rx = static_cast<int16_t>(std::clamp(rx, int(PadAxis::kMin), int(PadAxis::kMax)));
    out.ry = static_cast<int16_t>(std::clamp(ry, int(PadAxis::kMin), int(PadAxis::kMax)));
    return out;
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

    ControllerInputState(int layout = 0, int deadzone_percent = 0, int trigger_sensitivity = 0)
        : layout_(layout),
          deadzone_(deadzone_percent),
          trigger_sensitivity_(trigger_sensitivity > 0 ? 1 : 0) {}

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

    bool set_trigger_sensitivity(int mode) {
        const int clamped = mode > 0 ? 1 : 0;
        if (trigger_sensitivity_ == clamped) return false;
        trigger_sensitivity_ = clamped;
        renormalize_all();
        return true;
    }

    // V2 mode aggregates every active physical pad into wire slot 0 as one logical player;
    // legacy mode maps physical slots 1:1. Local UI, diagnostics and snapshots always see every pad.
    bool set_stream_aggregate_pads(bool aggregate) {
        if (stream_aggregate_ == aggregate) return false;
        stream_aggregate_ = aggregate;
        return true;
    }

    ControllerInputUpdate update_pad(int index, const GamepadState &raw, bool present, const std::string &name,
                                     bool playstation, bool emit_ui_actions = true) {
        ControllerInputUpdate out;
        if (index < 0 || index >= 4) return out;
        Pad &pad = pads_[static_cast<size_t>(index)];
        out.presence_changed = pad.present != present;
        out.now_present = present;
        if (out.presence_changed) out.name = name;
        std::array<GamepadState, 4> before_pads{};
        uint8_t before_mask = 1;
        build_stream_state(before_pads, before_mask);
        if (present) {
            pad.present = true;
            pad.raw = raw;
            pad.normalized = normalize(raw);
            if (out.presence_changed || pad.name != name) pad.name = name;
            pad.playstation = playstation;
            if (!live_) {
                const uint16_t ui = ui_buttons_for(pad.normalized);
                const uint16_t pressed = (out.presence_changed || !emit_ui_actions)
                                             ? 0
                                             : static_cast<uint16_t>(ui & ~prev_ui_buttons_[static_cast<size_t>(index)]);
                if (emit_ui_actions) append_ui_actions(pressed, out.ui_actions);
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
        if (live_ == live) return out;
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

    struct PhysicalPad {
        bool present = false;
        bool playstation = false;
        GamepadState raw;
        std::string name;
    };

    std::array<PhysicalPad, 4> physical_pads() const {
        std::array<PhysicalPad, 4> out;
        for (size_t i = 0; i < pads_.size(); i++) {
            out[i].present = pads_[i].present;
            out[i].playstation = pads_[i].playstation;
            out[i].raw = pads_[i].raw;
            out[i].name = pads_[i].name;
        }
        return out;
    }

    // Restores raw physical state across an input-mode handoff without synthesizing UI edges.
    void restore_physical_pads(const std::array<PhysicalPad, 4> &in) {
        for (size_t i = 0; i < pads_.size(); i++) {
            const PhysicalPad &src = in[i];
            Pad &dst = pads_[i];
            dst.present = src.present;
            dst.playstation = src.present && src.playstation;
            dst.raw = src.present ? src.raw : GamepadState{};
            dst.name = src.present ? src.name : std::string{};
            dst.normalized = src.present ? normalize(src.raw) : GamepadState{};
            prev_ui_buttons_[i] = src.present ? ui_buttons_for(dst.normalized) : 0;
        }
    }

    // Layout/deadzone setter above renormalizes every stored physical pad.
    void build_stream_state(std::array<GamepadState, 4> &out, uint8_t &mask) const {
        out = {};
        uint8_t physical_mask = 0;
        for (int i = 0; i < 4; i++)
            if (pads_[static_cast<size_t>(i)].present) physical_mask |= static_cast<uint8_t>(1u << i);
        if (physical_mask) {
            const uint16_t remote_guide = static_cast<uint16_t>(remote_buttons_ & GamepadButton::kGuide);
            if (stream_aggregate_) {
                mask = 1;
                if (live_) {
                    std::array<GamepadState, 4> normalized{};
                    for (int i = 0; i < 4; i++)
                        if (physical_mask & (1u << i)) normalized[static_cast<size_t>(i)] = pads_[static_cast<size_t>(i)].normalized;
                    out[0] = aggregate_gamepads(normalized, physical_mask);
                    out[0].buttons |= remote_guide;
                }
            } else {
                mask = physical_mask;
                if (live_) {
                    int guide_slot = -1;
                    for (int i = 0; i < 4; i++) {
                        if (!(physical_mask & (1u << i))) continue;
                        out[static_cast<size_t>(i)] = pads_[static_cast<size_t>(i)].normalized;
                        if (guide_slot < 0) guide_slot = i;
                    }
                    // Route synthetic Guide taps (quick menu Xbox Home) without leaking non-Guide remote keys.
                    if (remote_guide && guide_slot >= 0) out[static_cast<size_t>(guide_slot)].buttons |= remote_guide;
                }
            }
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
        p = apply_deadzone(p, deadzone_);
        return apply_trigger_sensitivity(p, trigger_sensitivity_);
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
    bool stream_aggregate_ = false;
    int layout_ = 0;
    int deadzone_ = 0;
    int trigger_sensitivity_ = 0;
    bool live_ = false;
};

// Pure long-press detector for Home/Guide. Only a hold crossing the threshold fires once per
// pad hold; short presses and releases never fire. The host timer calls update at the deadline
// returned by next_deadline_ms(), so the shell loop does not poll per frame.
class GuideHoldDetector {
public:
    static constexpr int64_t kHoldMs = 650;

    bool update(uint8_t guide_held_mask, int64_t now_ms) {
        bool triggered = false;
        for (int i = 0; i < 4; i++) {
            const bool held = (guide_held_mask & (1u << i)) != 0;
            if (!held) {
                active_[static_cast<size_t>(i)] = false;
                fired_[static_cast<size_t>(i)] = false;
                continue;
            }
            if (!active_[static_cast<size_t>(i)]) {
                active_[static_cast<size_t>(i)] = true;
                fired_[static_cast<size_t>(i)] = false;
                start_ms_[static_cast<size_t>(i)] = now_ms;
                continue;
            }
            if (!fired_[static_cast<size_t>(i)] &&
                now_ms - start_ms_[static_cast<size_t>(i)] >= kHoldMs) {
                fired_[static_cast<size_t>(i)] = true;
                triggered = true;
            }
        }
        return triggered;
    }

    // Earliest absolute deadline at which update() can trigger, -1 when no hold is pending.
    int64_t next_deadline_ms() const {
        int64_t best = -1;
        for (int i = 0; i < 4; i++) {
            const size_t idx = static_cast<size_t>(i);
            if (!active_[idx] || fired_[idx]) continue;
            const int64_t due = start_ms_[idx] + kHoldMs;
            if (best < 0 || due < best) best = due;
        }
        return best;
    }

    void reset() {
        active_.fill(false);
        fired_.fill(false);
        start_ms_.fill(0);
    }

private:
    std::array<bool, 4> active_{};
    std::array<bool, 4> fired_{};
    std::array<int64_t, 4> start_ms_{};
};

}  // namespace xs::application
