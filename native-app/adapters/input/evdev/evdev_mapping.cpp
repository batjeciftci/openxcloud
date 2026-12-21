#include "adapters/input/evdev/evdev_mapping.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>

#include "core/domain/input.hpp"

namespace xs::evdev {
namespace {

int clamp_int(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int64_t arithmetic_shift_right_14(int64_t v) {
    return v >= 0 ? v >> 14 : -(((-v) + ((int64_t{1} << 14) - 1)) >> 14);
}

}  // namespace

AxisSpec make_axis_spec(int minimum, int maximum, int current, int flat) {
    AxisSpec out;
    out.present = maximum > minimum;
    out.minimum = minimum;
    out.maximum = maximum;
    out.value = clamp_int(current, minimum, maximum);
    out.rest = minimum;
    out.flat = flat > 0 ? flat : 0;
    if (!out.present) return out;
    if (minimum < 0) {
        const int center = (minimum < 0 && maximum > 0) ? 0 : (minimum + maximum) / 2;
        const int span = maximum - minimum;
        const int tolerance = std::max(1, span / 8);
        if (std::abs(out.value - center) <= tolerance) out.rest = center;
        else if (std::abs(out.value - minimum) <= tolerance) out.rest = minimum;
        else out.rest = minimum;  // trigger held at open still rests at the low end
    }
    return out;
}

int16_t normalize_stick(const AxisSpec &axis, int raw) {
    if (!axis.present || axis.maximum <= axis.minimum) return 0;
    const int v = clamp_int(raw, axis.minimum, axis.maximum);
    const int center = (axis.minimum + axis.maximum) / 2;  // C++ integer truncation matches joydev
    const int flat = axis.flat > 0 ? axis.flat : 0;
    const int lower = center - flat;
    const int upper = center + flat;
    if (v >= lower && v <= upper) return 0;
    const int t = (axis.maximum - axis.minimum) / 2 - 2 * flat;
    if (t <= 0) return 0;  // kernel leaves coef at 0 when flat consumes the range
    const int64_t coef = (int64_t{1} << 29) / t;
    const int base = v < lower ? lower : upper;
    const int64_t scaled = arithmetic_shift_right_14(coef * (static_cast<int64_t>(v) - base));
    return static_cast<int16_t>(std::clamp<int64_t>(scaled, -32767, 32767));
}

uint16_t normalize_trigger(const AxisSpec &axis, int raw) {
    if (!axis.present || axis.maximum <= axis.minimum) return 0;
    int rest = axis.rest;
    if (rest < axis.minimum || rest >= axis.maximum) rest = axis.minimum;
    const int span = axis.maximum - rest;
    if (span <= 0) return 0;
    const int v = clamp_int(raw, rest, axis.maximum);
    if (v <= rest) return 0;
    // Equivalent to Chromium AxisToButton((axis + 1) / 2) * 65535 for a rest..maximum trigger:
    // linear, truncating, no release deadzone.
    int64_t scaled = static_cast<int64_t>(v - rest) * 65535 / span;
    return static_cast<uint16_t>(std::clamp<int64_t>(scaled, 0, 65535));
}

uint16_t resolve_trigger(uint16_t analog, bool has_axis, bool digital_pressed) {
    if (has_axis) return analog;
    return digital_pressed ? 65535 : 0;
}

const char *axis_layout_name(AxisLayout layout) {
    switch (layout) {
        case AxisLayout::Standard: return "standard";
        case AxisLayout::Swapped: return "swapped";
        case AxisLayout::AndroidBluetooth: return "android bluetooth";
    }
    return "unknown";
}

bool axis_pair_is_signed(const AxisSpec &x, const AxisSpec &y) {
    return (x.present && x.minimum < 0) || (y.present && y.minimum < 0);
}

bool axis_layout_evidence(const AxisRoleSpecs &axes, AxisLayout &layout) {
    // Bluetooth Xbox/Elite and Android pads expose the right stick on Z/RZ and triggers on
    // BRAKE/GAS, without RX/RY. Capability presence is static evidence; stick values are not.
    const bool has_pedal_triggers = axes.gas.present || axes.brake.present;
    const bool has_rx_ry = axes.rx.present || axes.ry.present;
    const bool has_z_rz = axes.z.present || axes.rz.present;
    if (has_pedal_triggers && !has_rx_ry && has_z_rz) {
        layout = AxisLayout::AndroidBluetooth;
        return true;
    }
    // Otherwise static range signs identify the remaining layouts. Momentary positions are
    // unsafe: a held trigger plus a centred right stick can mimic the opposite layout and
    // manufacture phantom triggers.
    const bool standard_signed = axis_pair_is_signed(axes.rx, axes.ry);
    const bool swapped_signed = axis_pair_is_signed(axes.z, axes.rz);
    if (standard_signed && !swapped_signed) {
        layout = AxisLayout::Standard;
        return true;
    }
    if (swapped_signed && !standard_signed) {
        layout = AxisLayout::Swapped;
        return true;
    }
    return false;
}

AxisLayout resolve_axis_layout(const AxisRoleSpecs &axes, AxisLayout fallback) {
    AxisLayout chosen = fallback;
    if (axis_layout_evidence(axes, chosen)) return chosen;
    return fallback;
}

bool axis_layout_rest_evidence(const AxisRoleSpecs &axes, AxisLayout &layout) {
    if (!axes.rx.present || !axes.ry.present || !axes.z.present || !axes.rz.present) return false;
    auto centered = [](const AxisSpec &axis) {
        if (axis.maximum <= axis.minimum) return false;
        const int center = axis.minimum + (axis.maximum - axis.minimum + 1) / 2;
        const int tolerance = std::max(1, (axis.maximum - axis.minimum) / 8);
        return std::abs(axis.value - center) <= tolerance;
    };
    auto at_low_rest = [](const AxisSpec &axis) {
        if (axis.maximum <= axis.minimum) return false;
        const int tolerance = std::max(1, (axis.maximum - axis.minimum) / 8);
        return std::abs(axis.value - axis.minimum) <= tolerance;
    };
    const bool rx_centered = centered(axes.rx) && centered(axes.ry);
    const bool ry_centered = centered(axes.z) && centered(axes.rz);
    const bool rx_low = at_low_rest(axes.rx) && at_low_rest(axes.ry);
    const bool ry_low = at_low_rest(axes.z) && at_low_rest(axes.rz);
    if (rx_centered && ry_low) {
        layout = AxisLayout::Standard;
        return true;
    }
    if (ry_centered && rx_low) {
        layout = AxisLayout::Swapped;
        return true;
    }
    return false;
}

AnalogState map_analog_axes(const AxisRoleSpecs &axes, AxisLayout layout, bool lt_digital, bool rt_digital) {
    AnalogState out;
    out.lx = normalize_stick(axes.x, axes.x.value);
    out.ly = static_cast<int16_t>(-normalize_stick(axes.y, axes.y.value));

    const bool swapped_sticks = layout != AxisLayout::Standard;
    const AxisSpec &rx_axis = swapped_sticks ? axes.z : axes.rx;
    const AxisSpec &ry_axis = swapped_sticks ? axes.rz : axes.ry;
    out.rx = normalize_stick(rx_axis, rx_axis.value);
    out.ry = static_cast<int16_t>(-normalize_stick(ry_axis, ry_axis.value));

    const AxisSpec *lt_axis = nullptr;
    const AxisSpec *rt_axis = nullptr;
    switch (layout) {
        case AxisLayout::Standard:
            lt_axis = &axes.z;
            rt_axis = &axes.rz;
            break;
        case AxisLayout::Swapped:
            lt_axis = &axes.rx;
            rt_axis = &axes.ry;
            break;
        case AxisLayout::AndroidBluetooth:
            lt_axis = &axes.brake;
            rt_axis = &axes.gas;
            break;
    }
    if ((!lt_axis || !lt_axis->present) && axes.brake.present) lt_axis = &axes.brake;
    if ((!rt_axis || !rt_axis->present) && axes.gas.present) rt_axis = &axes.gas;
    const bool has_lt = lt_axis && lt_axis->present;
    const bool has_rt = rt_axis && rt_axis->present;
    out.lt = resolve_trigger(has_lt ? normalize_trigger(*lt_axis, lt_axis->value) : 0, has_lt, lt_digital);
    out.rt = resolve_trigger(has_rt ? normalize_trigger(*rt_axis, rt_axis->value) : 0, has_rt, rt_digital);
    return out;
}

bool apply_runtime_axis_range(AxisSpec &axis, int minimum, int maximum, int current, int flat) {
    if (maximum <= minimum) return false;
    axis = make_axis_spec(minimum, maximum, current, flat);
    return axis.present;
}

ButtonLayout classify_button_layout(bool has_btn_c, bool playstation, bool has_tl2_tr2, bool signed_sticks) {
    if (has_btn_c) return playstation ? ButtonLayout::LegacyPlayStation : ButtonLayout::GenericHid;
    if (!playstation && !has_tl2_tr2 && signed_sticks) return ButtonLayout::XInput;
    return ButtonLayout::Standard;
}

uint16_t map_buttons(const ButtonBits &in, ButtonLayout layout) {
    uint16_t buttons = 0;
    if (layout == ButtonLayout::LegacyPlayStation) {
        if (in.south) buttons |= GamepadButton::kX;
        if (in.east) buttons |= GamepadButton::kA;
        if (in.c) buttons |= GamepadButton::kB;
        if (in.north) buttons |= GamepadButton::kY;
        if (in.west) buttons |= GamepadButton::kLB;
        if (in.z) buttons |= GamepadButton::kRB;
        if (in.tl2) buttons |= GamepadButton::kView;
        if (in.tr2) buttons |= GamepadButton::kMenu;
        if (in.select) buttons |= GamepadButton::kLS;
        if (in.start) buttons |= GamepadButton::kRS;
        if (in.mode) buttons |= GamepadButton::kGuide;
    } else {
        if (in.south) buttons |= GamepadButton::kA;
        if (in.east) buttons |= GamepadButton::kB;
        if (in.north) buttons |= layout == ButtonLayout::Standard ? GamepadButton::kY : GamepadButton::kX;
        if (in.west) buttons |= layout == ButtonLayout::Standard ? GamepadButton::kX : GamepadButton::kY;
        if (in.tl) buttons |= GamepadButton::kLB;
        if (in.tr) buttons |= GamepadButton::kRB;
        if (in.select) buttons |= GamepadButton::kView;
        if (in.start) buttons |= GamepadButton::kMenu;
        if (in.mode) buttons |= GamepadButton::kGuide;
        if (in.thumbl) buttons |= GamepadButton::kLS;
        if (in.thumbr) buttons |= GamepadButton::kRS;
    }
    if (in.dpad_up) buttons |= GamepadButton::kUp;
    if (in.dpad_down) buttons |= GamepadButton::kDown;
    if (in.dpad_left) buttons |= GamepadButton::kLeft;
    if (in.dpad_right) buttons |= GamepadButton::kRight;
    if (in.hat_x < 0) buttons |= GamepadButton::kLeft;
    else if (in.hat_x > 0) buttons |= GamepadButton::kRight;
    if (in.hat_y < 0) buttons |= GamepadButton::kUp;
    else if (in.hat_y > 0) buttons |= GamepadButton::kDown;
    return buttons;
}

bool is_fatal_evdev_errno(int err) {
    return err == ENODEV || err == EBADF || err == EIO || err == ENXIO;
}

}  // namespace xs::evdev
