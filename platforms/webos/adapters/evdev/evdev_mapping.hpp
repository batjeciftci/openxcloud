// Pure evdev axis calibration, trigger/stick normalization and axis-layout detection.
// No OS headers: callers supply EVIOCGABS values, host tests exercise the exact production math.
#pragma once

#include <cstdint>

namespace xs::evdev {

struct AxisSpec {
    bool present = false;
    int minimum = 0;
    int maximum = 0;
    int value = 0;
    int rest = 0;
    int flat = 0;  // EVIOCGABS input_absinfo.flat deadband
};

// Captures a range, its kernel flat deadband and initial value. Triggers rest at the low end for
// unipolar axes and at the centre (0) for signed centred axes; a trigger held at open keeps its
// low rest.
AxisSpec make_axis_spec(int minimum, int maximum, int current, int flat = 0);

// Symmetric centered mapping to [-32767, 32767], with both integer samples around an even-span
// center mapping to zero and the kernel flat deadband removed from the remaining range.
int16_t normalize_stick(const AxisSpec &axis, int raw);

// Unipolar trigger mapping from minimum + kernel flat to maximum, clamped to [0, 65535].
uint16_t normalize_trigger(const AxisSpec &axis, int raw);

// Analog trigger axes win over duplicate digital trigger bits some drivers expose.
uint16_t resolve_trigger(uint16_t analog, bool has_axis, bool digital_pressed);

enum class AxisLayout {
    Standard,          // right stick ABS_RX/ABS_RY, triggers ABS_Z/ABS_RZ (hid-playstation, xpad)
    Swapped,           // right stick ABS_Z/ABS_RZ, triggers ABS_RX/ABS_RY (legacy generic PS HID)
    AndroidBluetooth,  // right stick ABS_Z/ABS_RZ, triggers ABS_BRAKE/ABS_GAS (Bluetooth Xbox/Android)
};

enum class ButtonLayout {
    Standard,           // positional Linux gamepad codes (hid-playstation, hid-nintendo)
    XInput,             // xpad label-coded BTN_NORTH/BTN_WEST (BTN_X/BTN_Y)
    SequentialXboxBluetooth,  // sequential evdev buttons for the observed Bluetooth profile
    GenericHid,         // hid-generic sequential HID buttons (A, B, X, Y order)
    LegacyPlayStation,  // webOS 4 uhid sequential PlayStation button order
};

const char *axis_layout_name(AxisLayout layout);

struct AxisRoleSpecs {
    AxisSpec x, y, rx, ry, z, rz, gas, brake;
};

struct AnalogState {
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
    uint16_t lt = 0, rt = 0;
};

inline AxisLayout axis_layout_hint(ButtonLayout buttons) {
    return buttons == ButtonLayout::LegacyPlayStation ? AxisLayout::Swapped : AxisLayout::Standard;
}

// True when static capability/range evidence identifies one layout (Bluetooth/Android
// GAS/BRAKE triggers, signed RX/RY sticks or signed Z/RZ sticks). Never inspects momentary values.
bool axis_layout_evidence(const AxisRoleSpecs &axes, AxisLayout &layout);

// Applies static evidence over `fallback`; all-unipolar controllers keep the device hint
// instead of letting a controller held at open latch a wrong layout.
AxisLayout resolve_axis_layout(const AxisRoleSpecs &axes, AxisLayout fallback);

// One-time neutral-rest calibration for generic hid-input pads whose all-unipolar ranges
// cannot distinguish sticks from triggers. Only initial kernel snapshots may use this;
// callers must never re-evaluate it during gameplay. Returns false unless one axis pair is
// clearly centred and the other clearly at its low rest position.
bool axis_layout_rest_evidence(const AxisRoleSpecs &axes, AxisLayout &layout);

// Maps left stick, right stick and triggers for the resolved layout, including digital trigger
// fallback when no analog trigger axis is present.
AnalogState map_analog_axes(const AxisRoleSpecs &axes, AxisLayout layout, bool lt_digital, bool rt_digital,
                            ButtonLayout buttons = ButtonLayout::Standard);

// Returns true when a signed axis pair identifies sticks rather than triggers.
bool axis_pair_is_signed(const AxisSpec &x, const AxisSpec &y);

// Installs a kernel EVIOCGABS range discovered on a late axis event; false (spec untouched)
// when the range is invalid.
bool apply_runtime_axis_range(AxisSpec &axis, int minimum, int maximum, int current, int flat = 0);

// Raw Linux evdev key state used to map physical buttons to Xbox wire button bits.
struct ButtonBits {
    bool south = false, east = false, c = false, north = false, west = false, z = false;
    bool tl = false, tr = false, tl2 = false, tr2 = false;
    bool select = false, start = false, mode = false, thumbl = false, thumbr = false;
    bool dpad_up = false, dpad_down = false, dpad_left = false, dpad_right = false;
    int hat_x = 0, hat_y = 0;
};

// Selects the button mapping from driver capabilities rather than names: BTN_C marks
// hid-generic sequential pads, while xpad-style pads expose signed sticks without BTN_C or
// digital TL2/TR2 and report label-coded BTN_NORTH/BTN_WEST (BTN_X/BTN_Y) for X/Y.
struct SequentialBluetoothCapabilities {
    bool sequential_buttons = false;
    bool key_menu = false;
    bool conventional_buttons = false;
    bool expected_axes = false;
};
bool is_sequential_xbox_bluetooth(unsigned bus, unsigned vendor, unsigned product, unsigned version,
                                  const SequentialBluetoothCapabilities &caps);
ButtonLayout classify_button_layout(bool has_btn_c, bool playstation, bool has_tl2_tr2, bool signed_sticks);

// Maps Linux evdev button/d-pad states to Xbox wire button bits for positional drivers,
// xpad label-coded pads, hid-generic sequential gamepads and the webOS 4 generic PlayStation HID remap.
uint16_t map_buttons(const ButtonBits &in, ButtonLayout layout);

// errno values that mean the evdev node is gone/broken and must be surfaced as a disconnect.
bool is_fatal_evdev_errno(int err);

}  // namespace xs::evdev
