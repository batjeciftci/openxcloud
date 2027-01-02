#include "adapters/android_touch_gamepad.hpp"

#include <algorithm>
#include <cmath>

namespace xs::android {

namespace {

float sanitize_aspect(float aspect) {
    if (!std::isfinite(aspect) || aspect <= 0.1f) return 16.0f / 9.0f;
    return std::clamp(aspect, 1.0f, 3.0f);
}

int16_t axis_from_unit(float v) {
    const float clamped = std::clamp(v, -1.0f, 1.0f);
    return static_cast<int16_t>(
        std::clamp(std::lround(clamped * static_cast<float>(PadAxis::kMax)),
                   static_cast<long>(PadAxis::kMin), static_cast<long>(PadAxis::kMax)));
}

int16_t pick_stronger_axis(int16_t a, int16_t b) {
    return std::abs(static_cast<int>(b)) > std::abs(static_cast<int>(a)) ? b : a;
}

}  // namespace

TouchPixelRect control_to_pixel_rect(const TouchControlSpec &ctrl, int width, int height) {
    const int x0 = static_cast<int>(std::lround((ctrl.cx - ctrl.rx) * static_cast<float>(width)));
    const int y0 = static_cast<int>(std::lround((ctrl.cy - ctrl.ry) * static_cast<float>(height)));
    const int x1 = static_cast<int>(std::lround((ctrl.cx + ctrl.rx) * static_cast<float>(width)));
    const int y1 = static_cast<int>(std::lround((ctrl.cy + ctrl.ry) * static_cast<float>(height)));
    return {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
}

bool map_touch_to_logical(float nx, float ny, int out_w, int out_h, int logical_w, int logical_h,
                          int &lx, int &ly) {
    if (out_w <= 0 || out_h <= 0 || logical_w <= 0 || logical_h <= 0) return false;
    const float px = std::clamp(nx, 0.0f, 1.0f) * static_cast<float>(out_w);
    const float py = std::clamp(ny, 0.0f, 1.0f) * static_cast<float>(out_h);
    const float scale = std::min(static_cast<float>(out_w) / static_cast<float>(logical_w),
                                 static_cast<float>(out_h) / static_cast<float>(logical_h));
    const float vp_w = static_cast<float>(logical_w) * scale;
    const float vp_h = static_cast<float>(logical_h) * scale;
    const float vp_x = (static_cast<float>(out_w) - vp_w) * 0.5f;
    const float vp_y = (static_cast<float>(out_h) - vp_h) * 0.5f;
    const float raw_lx = (px - vp_x) / scale;
    const float raw_ly = (py - vp_y) / scale;
    lx = std::clamp(static_cast<int>(std::lround(raw_lx)), 0, logical_w - 1);
    ly = std::clamp(static_cast<int>(std::lround(raw_ly)), 0, logical_h - 1);
    return true;
}

bool is_physical_gamepad_active(const GamepadState &raw) {
    if (raw.buttons != 0) return true;
    if (raw.lt > AndroidTouchGamepad::kPhysicalTriggerThreshold ||
        raw.rt > AndroidTouchGamepad::kPhysicalTriggerThreshold) {
        return true;
    }
    return std::abs(static_cast<int>(raw.lx)) > AndroidTouchGamepad::kPhysicalStickThreshold ||
           std::abs(static_cast<int>(raw.ly)) > AndroidTouchGamepad::kPhysicalStickThreshold ||
           std::abs(static_cast<int>(raw.rx)) > AndroidTouchGamepad::kPhysicalStickThreshold ||
           std::abs(static_cast<int>(raw.ry)) > AndroidTouchGamepad::kPhysicalStickThreshold;
}

GamepadState merge_gamepad_state(const GamepadState &physical, const GamepadState &touch) {
    GamepadState out;
    out.buttons = static_cast<uint16_t>(physical.buttons | touch.buttons);
    out.lx = pick_stronger_axis(physical.lx, touch.lx);
    out.ly = pick_stronger_axis(physical.ly, touch.ly);
    out.rx = pick_stronger_axis(physical.rx, touch.rx);
    out.ry = pick_stronger_axis(physical.ry, touch.ry);
    out.lt = std::max(physical.lt, touch.lt);
    out.rt = std::max(physical.rt, touch.rt);
    return out;
}

void TouchEventQueue::push(TouchEventKind kind, TouchFingerId finger_id, float x, float y) {
    if (kind == TouchEventKind::Motion) {
        size_t motion_count = 0;
        for (size_t i = events_.size(); i-- > 0;) {
            auto &ev = events_[i];
            if (ev.kind == TouchEventKind::Motion) {
                ++motion_count;
                if (ev.finger_id == finger_id) {
                    ev.x = x;
                    ev.y = y;
                    return;
                }
            } else if (ev.finger_id == finger_id) {
                break;
            }
        }
        // Keep searching older entries only for counting motion events if we broke on Down/Up.
        if (motion_count < kMaxMotionEvents) {
            size_t total_motion = 0;
            for (const auto &ev : events_) {
                if (ev.kind == TouchEventKind::Motion) ++total_motion;
            }
            if (total_motion >= kMaxMotionEvents) return;
            events_.push_back({kind, finger_id, x, y});
        }
        return;
    }
    // Never drop Down or Up events so buttons, sticks and gestures cannot get stuck.
    events_.push_back({kind, finger_id, x, y});
}

std::vector<QueuedTouchEvent> TouchEventQueue::drain() {
    std::vector<QueuedTouchEvent> out;
    out.swap(events_);
    return out;
}

AndroidTouchGamepad::AndroidTouchGamepad(float aspect) : aspect_(sanitize_aspect(aspect)) {
    rebuild_layout();
}

void AndroidTouchGamepad::set_aspect(float aspect) {
    const float next = sanitize_aspect(aspect);
    if (std::fabs(next - aspect_) < 1e-4f) return;
    aspect_ = next;
    rebuild_layout();
    recompute_state();
    if (has_overlay()) bump_revision();
}

void AndroidTouchGamepad::rebuild_layout() {
    const float a = aspect_;
    const float edge_pad = (a > 1.85f) ? 0.032f : 0.0f;

    auto circle = [a](TouchControlId id, float cx, float cy, float ry, uint16_t bit, const char *label) {
        TouchControlSpec c;
        c.id = id;
        c.shape = TouchControlShape::Circle;
        c.cx = cx;
        c.cy = cy;
        c.rx = ry / a;
        c.ry = ry;
        c.button_bit = bit;
        c.label = label;
        return c;
    };
    auto pill = [](TouchControlId id, float cx, float cy, float w, float h, uint16_t bit, const char *label) {
        TouchControlSpec c;
        c.id = id;
        c.shape = TouchControlShape::Pill;
        c.cx = cx;
        c.cy = cy;
        c.rx = w * 0.5f;
        c.ry = h * 0.5f;
        c.button_bit = bit;
        c.label = label;
        return c;
    };

    const float left_x = 0.125f + edge_pad;
    const float right_x = 0.875f - edge_pad;

    // D-Pad anchored cleanly above the left stick.
    const float dpad_cx = 0.130f + edge_pad;
    const float dpad_cy = 0.415f;
    const float dpad_offset_y = 0.062f;
    const float dpad_offset_x = dpad_offset_y / a;
    const float dpad_r = 0.036f;

    // Face button diamond (A/B/X/Y) positioned cleanly above the right stick.
    const float face_cx = 0.865f - edge_pad;
    const float face_cy = 0.410f;
    const float face_offset_y = 0.092f;
    const float face_offset_x = face_offset_y / a;
    const float face_r = 0.048f;

    // Virtual analog thumbsticks (true circles across all aspect ratios).
    const float ls_cx = 0.195f + edge_pad;
    const float ls_cy = 0.755f;
    const float ls_r = 0.135f;

    const float rs_cx = 0.790f - edge_pad;
    const float rs_cy = 0.765f;
    const float rs_r = 0.130f;

    // Narrow tablets (4:3): keep left/right sticks from crowding the center.
    const float stick_rx_scale = (a < 1.5f) ? 0.88f : 1.0f;
    const float ls_r_eff = ls_r * stick_rx_scale;
    const float rs_r_eff = rs_r * stick_rx_scale;

    // Dedicated L3/R3 stick-click buttons placed cleanly inboard of each thumbstick
    // with aspect-scaled horizontal clearance so hit targets never overlap stick neutral zones.
    const float stick_click_r = 0.038f * stick_rx_scale;
    const float stick_click_gap_y = 0.040f;
    const float l3_cx = ls_cx + (ls_r_eff + stick_click_r + stick_click_gap_y) / a;
    const float r3_cx = rs_cx - (rs_r_eff + stick_click_r + stick_click_gap_y) / a;
    const float stick_click_cy = 0.870f;

    controls_ = {{
        // Top-left shoulders
        pill(TouchControlId::LT, left_x, 0.088f, 0.120f, 0.076f, 0, "LT"),
        pill(TouchControlId::LB, left_x, 0.184f, 0.120f, 0.068f, GamepadButton::kLB, "LB"),

        // Top-right shoulders
        pill(TouchControlId::RT, right_x, 0.088f, 0.120f, 0.076f, 0, "RT"),
        pill(TouchControlId::RB, right_x, 0.184f, 0.120f, 0.068f, GamepadButton::kRB, "RB"),

        // Top-center mini bar: QuickMenu, View, Guide, Menu, Hide toggle
        pill(TouchControlId::QuickMenu, 0.292f, 0.072f, 0.062f, 0.056f, 0, "App"),
        pill(TouchControlId::View, 0.390f, 0.072f, 0.072f, 0.062f, GamepadButton::kView, "View"),
        pill(TouchControlId::Guide, 0.500f, 0.072f, 0.094f, 0.070f, GamepadButton::kGuide, "Guide"),
        pill(TouchControlId::Menu, 0.610f, 0.072f, 0.072f, 0.062f, GamepadButton::kMenu, "Menu"),
        pill(TouchControlId::HideToggle, 0.708f, 0.072f, 0.062f, 0.056f, 0, "Hide"),

        // Left D-Pad
        circle(TouchControlId::DpadUp, dpad_cx, dpad_cy - dpad_offset_y, dpad_r, GamepadButton::kUp, "U"),
        circle(TouchControlId::DpadDown, dpad_cx, dpad_cy + dpad_offset_y, dpad_r, GamepadButton::kDown, "D"),
        circle(TouchControlId::DpadLeft, dpad_cx - dpad_offset_x, dpad_cy, dpad_r, GamepadButton::kLeft, "L"),
        circle(TouchControlId::DpadRight, dpad_cx + dpad_offset_x, dpad_cy, dpad_r, GamepadButton::kRight, "R"),

        // Right diamond face buttons (Xbox layout: A bottom, B right, X left, Y top)
        circle(TouchControlId::A, face_cx, face_cy + face_offset_y, face_r, GamepadButton::kA, "A"),
        circle(TouchControlId::B, face_cx + face_offset_x, face_cy, face_r, GamepadButton::kB, "B"),
        circle(TouchControlId::X, face_cx - face_offset_x, face_cy, face_r, GamepadButton::kX, "X"),
        circle(TouchControlId::Y, face_cx, face_cy - face_offset_y, face_r, GamepadButton::kY, "Y"),

        // Dedicated L3 / R3 stick-click buttons
        circle(TouchControlId::LS, l3_cx, stick_click_cy, stick_click_r, GamepadButton::kLS, "L3"),
        circle(TouchControlId::RS, r3_cx, stick_click_cy, stick_click_r, GamepadButton::kRS, "R3"),

        // Virtual analog sticks
        circle(TouchControlId::LeftStick, ls_cx, ls_cy, ls_r_eff, 0, "LS"),
        circle(TouchControlId::RightStick, rs_cx, rs_cy, rs_r_eff, 0, "RS"),
    }};

    // Collapsed top-center mini bar: QuickMenu + ShowHandle centered with clean hit separation.
    collapsed_quick_menu_ = pill(TouchControlId::QuickMenu, 0.429f, 0.052f, 0.062f, 0.052f, 0, "App");
    show_handle_ = pill(TouchControlId::ShowHandle, 0.543f, 0.052f, 0.118f, 0.052f, 0, "Show");

    left_stick_zone_ = {0.01f, 0.54f, 0.36f, 0.99f};
    right_stick_zone_ = {0.62f, 0.55f, 0.99f, 0.99f};

    stick_visuals_[0] = {TouchControlId::LeftStick, ls_cx, ls_cy, ls_r_eff / a,
                         ls_r_eff, ls_cx, ls_cy, false};
    stick_visuals_[1] = {TouchControlId::RightStick, rs_cx, rs_cy, rs_r_eff / a,
                         rs_r_eff, rs_cx, rs_cy, false};
}

bool AndroidTouchGamepad::hit_control(const TouchControlSpec &c, float nx, float ny, float pad_scale) {
    if (c.rx <= 0.0f || c.ry <= 0.0f) return false;
    const float dx = (nx - c.cx) / (c.rx * pad_scale);
    const float dy = (ny - c.cy) / (c.ry * pad_scale);
    if (c.shape == TouchControlShape::Circle) {
        return (dx * dx + dy * dy) <= 1.0f;
    }
    return std::fabs(dx) <= 1.0f && std::fabs(dy) <= 1.0f;
}

TouchControlId AndroidTouchGamepad::hit_test_visible(float nx, float ny) const {
    // 1. Direct hits on all buttons/pills first (excluding sticks so edge taps stay sharp).
    for (const auto &c : controls_) {
        if (c.id == TouchControlId::LeftStick || c.id == TouchControlId::RightStick) continue;
        if (c.id == TouchControlId::HideToggle && !collapse_enabled_) continue;
        if (c.id == TouchControlId::QuickMenu && !quick_menu_enabled_) continue;
        const float pad = (c.shape == TouchControlShape::Circle) ? 1.12f : 1.08f;
        if (hit_control(c, nx, ny, pad)) return c.id;
    }

    // 2. Direct stick ring hits.
    for (const auto &c : controls_) {
        if (c.id != TouchControlId::LeftStick && c.id != TouchControlId::RightStick) continue;
        if (hit_control(c, nx, ny, 1.05f)) return c.id;
    }

    // 3. Generous stick capture zones if the player thumbs slightly outside the ring.
    if (nx >= left_stick_zone_.x_min && nx <= left_stick_zone_.x_max &&
        ny >= left_stick_zone_.y_min && ny <= left_stick_zone_.y_max) {
        return TouchControlId::LeftStick;
    }
    if (nx >= right_stick_zone_.x_min && nx <= right_stick_zone_.x_max &&
        ny >= right_stick_zone_.y_min && ny <= right_stick_zone_.y_max) {
        return TouchControlId::RightStick;
    }

    return TouchControlId::None;
}

AndroidTouchGamepad::ActiveFinger *AndroidTouchGamepad::find_finger(TouchFingerId id) {
    for (auto &f : fingers_) {
        if (f.active && f.id == id) return &f;
    }
    return nullptr;
}

const AndroidTouchGamepad::ActiveFinger *AndroidTouchGamepad::find_finger(TouchFingerId id) const {
    for (const auto &f : fingers_) {
        if (f.active && f.id == id) return &f;
    }
    return nullptr;
}

const TouchControlSpec *AndroidTouchGamepad::find_control_spec(TouchControlId id) const {
    for (const auto &c : controls_) {
        if (c.id == id) return &c;
    }
    return nullptr;
}

bool AndroidTouchGamepad::control_held(TouchControlId id) const {
    for (const auto &f : fingers_) {
        if (f.active && f.control == id) return true;
    }
    return false;
}

void AndroidTouchGamepad::compute_stick_output(const TouchControlSpec &stick, float x, float y,
                                               int16_t &out_x, int16_t &out_y,
                                               float &knob_cx, float &knob_cy) {
    if (stick.rx <= 0.0f || stick.ry <= 0.0f) {
        out_x = 0;
        out_y = 0;
        knob_cx = stick.cx;
        knob_cy = stick.cy;
        return;
    }
    float dx = (x - stick.cx) / stick.rx;
    float dy = (y - stick.cy) / stick.ry;
    const float mag = std::hypot(dx, dy);
    if (mag > 1.0f) {
        dx /= mag;
        dy /= mag;
    }
    // Visual knob tracks the finger smoothly clamped inside the base ring.
    knob_cx = stick.cx + dx * stick.rx * 0.72f;
    knob_cy = stick.cy + dy * stick.ry * 0.72f;

    const float clamped_mag = std::min(mag, 1.0f);
    if (clamped_mag <= kStickDeadzone || mag <= 1e-6f) {
        out_x = 0;
        out_y = 0;
        return;
    }
    const float rescaled = std::min(1.0f, (clamped_mag - kStickDeadzone) / (1.0f - kStickDeadzone));
    const float nx = (dx / clamped_mag) * rescaled;
    const float ny = (dy / clamped_mag) * rescaled;
    // Xbox wire format: Y up-positive (screen Y is down-positive).
    out_x = axis_from_unit(nx);
    out_y = axis_from_unit(-ny);
}

void AndroidTouchGamepad::recompute_state() {
    const GamepadState prev_state = state_;
    const auto prev_visuals = stick_visuals_;

    GamepadState next;
    std::array<TouchStickVisual, 2> next_visuals{};
    const TouchControlSpec *ls = nullptr;
    const TouchControlSpec *rs = nullptr;
    for (const auto &c : controls_) {
        if (c.id == TouchControlId::LeftStick) ls = &c;
        else if (c.id == TouchControlId::RightStick) rs = &c;
    }
    if (ls) {
        next_visuals[0] = {TouchControlId::LeftStick, ls->cx, ls->cy, ls->rx, ls->ry, ls->cx, ls->cy, false};
    }
    if (rs) {
        next_visuals[1] = {TouchControlId::RightStick, rs->cx, rs->cy, rs->rx, rs->ry, rs->cx, rs->cy, false};
    }

    for (const auto &f : fingers_) {
        if (!f.active) continue;
        if (f.control == TouchControlId::LeftStick && ls) {
            next_visuals[0].active = true;
            compute_stick_output(*ls, f.x, f.y, next.lx, next.ly,
                                 next_visuals[0].knob_cx, next_visuals[0].knob_cy);
            continue;
        }
        if (f.control == TouchControlId::RightStick && rs) {
            next_visuals[1].active = true;
            compute_stick_output(*rs, f.x, f.y, next.rx, next.ry,
                                 next_visuals[1].knob_cx, next_visuals[1].knob_cy);
            continue;
        }
        if (f.control == TouchControlId::LT) {
            next.lt = PadAxis::kTriggerMax;
            continue;
        }
        if (f.control == TouchControlId::RT) {
            next.rt = PadAxis::kTriggerMax;
            continue;
        }
        for (const auto &c : controls_) {
            if (c.id == f.control && c.button_bit != 0) {
                next.buttons = static_cast<uint16_t>(next.buttons | c.button_bit);
                break;
            }
        }
    }

    bool visual_changed = false;
    for (size_t i = 0; i < 2; ++i) {
        if (next_visuals[i].active != prev_visuals[i].active ||
            std::fabs(next_visuals[i].knob_cx - prev_visuals[i].knob_cx) > 0.002f ||
            std::fabs(next_visuals[i].knob_cy - prev_visuals[i].knob_cy) > 0.002f) {
            visual_changed = true;
            break;
        }
    }

    state_ = next;
    stick_visuals_ = next_visuals;
    if (!gamepad_equal(prev_state, next) || visual_changed) {
        bump_revision();
    }
}

void AndroidTouchGamepad::finger_down(TouchFingerId id, float nx, float ny) {
    const float x = std::clamp(nx, 0.0f, 1.0f);
    const float y = std::clamp(ny, 0.0f, 1.0f);

    if (visibility_ == TouchVisibility::Hidden) {
        visibility_ = TouchVisibility::Visible;
        bump_revision();
        return;
    } else if (visibility_ == TouchVisibility::Collapsed) {
        if (quick_menu_enabled_ && hit_control(collapsed_quick_menu_, x, y, 1.18f)) {
            if (control_held(TouchControlId::QuickMenu)) return;
            ActiveFinger *slot = find_finger(id);
            if (!slot) {
                for (auto &f : fingers_) {
                    if (!f.active) {
                        slot = &f;
                        break;
                    }
                }
            }
            if (!slot) return;
            slot->active = true;
            slot->id = id;
            slot->control = TouchControlId::QuickMenu;
            slot->x = x;
            slot->y = y;
            bump_revision();
            return;
        }
        if (hit_control(show_handle_, x, y, 1.18f)) {
            reset();
            visibility_ = TouchVisibility::Visible;
            bump_revision();
        }
        return;
    }

    const TouchControlId hit = hit_test_visible(x, y);
    if (hit == TouchControlId::None) return;

    if (hit == TouchControlId::HideToggle) {
        if (!collapse_enabled_) return;
        reset();
        visibility_ = TouchVisibility::Collapsed;
        bump_revision();
        return;
    }

    // Prevent two fingers from fighting over the same analog stick or QuickMenu pill.
    if ((hit == TouchControlId::LeftStick || hit == TouchControlId::RightStick ||
         hit == TouchControlId::QuickMenu) &&
        control_held(hit)) {
        return;
    }

    ActiveFinger *slot = find_finger(id);
    if (!slot) {
        for (auto &f : fingers_) {
            if (!f.active) {
                slot = &f;
                break;
            }
        }
    }
    if (!slot) return;

    slot->active = true;
    slot->id = id;
    slot->control = hit;
    slot->x = x;
    slot->y = y;

    recompute_state();
    if (hit == TouchControlId::QuickMenu) {
        bump_revision();
    }
}

void AndroidTouchGamepad::finger_motion(TouchFingerId id, float nx, float ny) {
    ActiveFinger *slot = find_finger(id);
    if (!slot) return;
    slot->x = std::clamp(nx, 0.0f, 1.0f);
    slot->y = std::clamp(ny, 0.0f, 1.0f);
    if (slot->control == TouchControlId::LeftStick || slot->control == TouchControlId::RightStick) {
        recompute_state();
    }
}

void AndroidTouchGamepad::finger_up(TouchFingerId id, float nx, float ny) {
    const float x = std::clamp(nx, 0.0f, 1.0f);
    const float y = std::clamp(ny, 0.0f, 1.0f);
    ActiveFinger *slot = find_finger(id);
    if (!slot) return;
    const TouchControlId released_control = slot->control;
    *slot = ActiveFinger{};
    if (released_control == TouchControlId::QuickMenu) {
        if (quick_menu_enabled_) {
            const TouchControlSpec *spec = nullptr;
            float pad = 1.08f;
            if (visibility_ == TouchVisibility::Collapsed) {
                spec = &collapsed_quick_menu_;
                pad = 1.18f;
            } else if (visibility_ == TouchVisibility::Visible) {
                spec = find_control_spec(TouchControlId::QuickMenu);
                pad = 1.08f;
            }
            if (spec && hit_control(*spec, x, y, pad)) {
                quick_menu_requested_.store(true, std::memory_order_release);
            }
        }
        recompute_state();
        bump_revision();
        return;
    }
    recompute_state();
}

bool AndroidTouchGamepad::on_physical_gamepad_input(const GamepadState &raw) {
    if (!is_physical_gamepad_active(raw)) return false;
    return on_physical_gamepad_input();
}

bool AndroidTouchGamepad::on_physical_gamepad_input() {
    const bool changed = (visibility_ != TouchVisibility::Hidden);
    reset();
    if (changed) {
        visibility_ = TouchVisibility::Hidden;
        bump_revision();
    }
    return changed;
}

void AndroidTouchGamepad::reset() {
    bool had_active = false;
    for (auto &f : fingers_) {
        if (f.active) had_active = true;
        f = ActiveFinger{};
    }
    quick_menu_requested_.store(false, std::memory_order_release);
    if (had_active || state_.buttons != 0 || state_.lx != 0 || state_.ly != 0 ||
        state_.rx != 0 || state_.ry != 0 || state_.lt != 0 || state_.rt != 0) {
        recompute_state();
        bump_revision();
    }
}

void AndroidTouchGamepad::set_visibility(TouchVisibility v) {
    if (v == TouchVisibility::Collapsed && !collapse_enabled_) return;
    if (visibility_ == v) return;
    if (v != TouchVisibility::Visible) reset();
    visibility_ = v;
    bump_revision();
}

void AndroidTouchGamepad::set_collapse_enabled(bool enabled) {
    if (collapse_enabled_ == enabled) return;
    collapse_enabled_ = enabled;
    if (!collapse_enabled_ && visibility_ == TouchVisibility::Collapsed) {
        visibility_ = TouchVisibility::Visible;
    }
    bump_revision();
}

void AndroidTouchGamepad::set_quick_menu_enabled(bool enabled) {
    if (quick_menu_enabled_ == enabled) return;
    quick_menu_enabled_ = enabled;
    if (!quick_menu_enabled_) {
        quick_menu_requested_.store(false, std::memory_order_release);
        for (auto &f : fingers_) {
            if (f.active && f.control == TouchControlId::QuickMenu) {
                f = ActiveFinger{};
            }
        }
    }
    bump_revision();
}

bool AndroidTouchGamepad::take_quick_menu_requested() {
    return quick_menu_requested_.exchange(false, std::memory_order_acq_rel);
}

bool AndroidTouchGamepad::is_control_pressed(TouchControlId id) const {
    return control_held(id);
}

std::array<TouchStickVisual, 2> AndroidTouchGamepad::stick_visuals() const {
    return stick_visuals_;
}

void ShellTouchGesture::on_down(TouchFingerId id, int lx, int ly) {
    if (active_) return;
    active_ = true;
    finger_id_ = id;
    down_x_ = lx;
    down_y_ = ly;
    last_x_ = lx;
    last_y_ = ly;
    horiz_anchor_x_ = lx;
    mode_ = Mode::Pending;
    moved_past_slop_ = false;
}

ShellGestureEvent ShellTouchGesture::on_motion(TouchFingerId id, int lx, int ly) {
    if (!active_ || id != finger_id_) return {};

    if (mode_ == Mode::VerticalScroll) {
        const float step_dy = static_cast<float>(ly - last_y_);
        last_x_ = lx;
        last_y_ = ly;
        if (step_dy == 0.0f) return {};
        return {ShellGestureKind::ScrollDelta, lx, ly, step_dy};
    }

    if (mode_ == Mode::HorizontalSwipe) {
        const float hdx = static_cast<float>(lx - horiz_anchor_x_);
        last_x_ = lx;
        last_y_ = ly;
        if (std::fabs(hdx) < kSwipeThresholdPx) return {};
        horiz_anchor_x_ = lx;
        return {hdx < 0.0f ? ShellGestureKind::SwipeLeft : ShellGestureKind::SwipeRight, lx, ly, 0.0f};
    }

    const float total_dx = static_cast<float>(lx - down_x_);
    const float total_dy = static_cast<float>(ly - down_y_);
    const float adx = std::fabs(total_dx);
    const float ady = std::fabs(total_dy);
    if (std::hypot(total_dx, total_dy) >= kTapSlopLogical) {
        moved_past_slop_ = true;
    }

    // Enter continuous vertical drag-scroll once vertical travel reaches tap slop and dominates.
    if (ady >= kTapSlopLogical && ady >= adx) {
        mode_ = Mode::VerticalScroll;
        moved_past_slop_ = true;
        const float step_dy = static_cast<float>(ly - last_y_);
        last_x_ = lx;
        last_y_ = ly;
        return {ShellGestureKind::ScrollDelta, lx, ly, step_dy};
    }

    // Horizontal swipe only when horizontal travel dominates and no vertical drag is active.
    if (adx >= kSwipeThresholdPx && adx > ady) {
        mode_ = Mode::HorizontalSwipe;
        moved_past_slop_ = true;
        horiz_anchor_x_ = lx;
        last_x_ = lx;
        last_y_ = ly;
        return {total_dx < 0.0f ? ShellGestureKind::SwipeLeft : ShellGestureKind::SwipeRight, lx, ly, 0.0f};
    }

    return {};
}

ShellGestureEvent ShellTouchGesture::on_up(TouchFingerId id, int lx, int ly) {
    if (!active_ || id != finger_id_) return {};
    const Mode prev_mode = mode_;
    const bool exceeded_slop =
        moved_past_slop_ ||
        std::hypot(static_cast<float>(lx - down_x_), static_cast<float>(ly - down_y_)) >= kTapSlopLogical;
    reset();
    if (prev_mode == Mode::VerticalScroll) {
        return {ShellGestureKind::ScrollEnd, lx, ly, 0.0f};
    }
    if (prev_mode == Mode::HorizontalSwipe || exceeded_slop) {
        return {};
    }
    return {ShellGestureKind::Tap, lx, ly, 0.0f};
}

void ShellTouchGesture::reset() {
    active_ = false;
    finger_id_ = 0;
    down_x_ = 0;
    down_y_ = 0;
    last_x_ = 0;
    last_y_ = 0;
    horiz_anchor_x_ = 0;
    mode_ = Mode::Pending;
    moved_past_slop_ = false;
}

void StreamMenuTouchBarrier::reset() {
    prev_menu_open_ = false;
    barrier_active_ = false;
    slot_used_.fill(false);
    slot_id_.fill(0);
}

void StreamMenuTouchBarrier::begin_batch(bool menu_open) {
    if (menu_open) {
        prev_menu_open_ = true;
        barrier_active_ = false;
        return;
    }
    if (prev_menu_open_) {
        prev_menu_open_ = false;
        barrier_active_ = true;
    }
}

void StreamMenuTouchBarrier::finish_batch(bool menu_open, bool post_close_frame_presented) {
    begin_batch(menu_open);
    if (barrier_active_ && post_close_frame_presented && active_finger_count() == 0) {
        barrier_active_ = false;
    }
}

void StreamMenuTouchBarrier::sync(bool menu_open, bool post_close_frame_presented) {
    finish_batch(menu_open, post_close_frame_presented);
}

bool StreamMenuTouchBarrier::consume_if_blocked(TouchEventKind kind, TouchFingerId id) {
    const bool was_blocked = barrier_active_;
    note_touch(kind, id);
    return was_blocked;
}

void StreamMenuTouchBarrier::note_touch(TouchEventKind kind, TouchFingerId id) {
    if (kind == TouchEventKind::Down) {
        for (size_t i = 0; i < kMaxFingers; ++i) {
            if (slot_used_[i] && slot_id_[i] == id) return;
        }
        for (size_t i = 0; i < kMaxFingers; ++i) {
            if (!slot_used_[i]) {
                slot_used_[i] = true;
                slot_id_[i] = id;
                return;
            }
        }
    } else if (kind == TouchEventKind::Up) {
        for (size_t i = 0; i < kMaxFingers; ++i) {
            if (slot_used_[i] && slot_id_[i] == id) {
                slot_used_[i] = false;
                slot_id_[i] = 0;
                return;
            }
        }
    }
}

int StreamMenuTouchBarrier::active_finger_count() const {
    int count = 0;
    for (bool used : slot_used_) {
        if (used) ++count;
    }
    return count;
}

bool sync_external_display_touch_mode(AndroidTouchGamepad &pad, bool streaming_active,
                                      bool external_display_active,
                                      bool physical_pad_attached,
                                      bool companion_controller_active) {
    const uint64_t rev_before = pad.revision();
    const bool collapse_before = pad.collapse_enabled();
    if (streaming_active && external_display_active) {
        pad.set_collapse_enabled(false);
        if (!physical_pad_attached && pad.visibility() != TouchVisibility::Visible) {
            pad.set_visibility(TouchVisibility::Visible);
        }
    } else if (!companion_controller_active) {
        pad.set_collapse_enabled(true);
    }
    return pad.revision() != rev_before || pad.collapse_enabled() != collapse_before;
}

void sync_google_cast_controller_touch_mode(AndroidTouchGamepad &pad, bool gcast_active,
                                            bool physical_pad_attached,
                                            bool companion_controller_active) {
    if (gcast_active) {
        pad.set_collapse_enabled(false);
        pad.set_quick_menu_enabled(false);
        pad.set_visibility(physical_pad_attached ? TouchVisibility::Hidden
                                                 : TouchVisibility::Visible);
    } else if (!companion_controller_active) {
        pad.set_collapse_enabled(true);
        pad.set_quick_menu_enabled(true);
    }
}

StreamTouchRoute resolve_stream_touch_route(bool menu_open, bool pad_lost_open,
                                            bool idle_warning, bool external_display_active) {
    if (menu_open || pad_lost_open) {
        return {true, false, false};
    }
    return {false, external_display_active && !idle_warning, true};
}

}  // namespace xs::android
