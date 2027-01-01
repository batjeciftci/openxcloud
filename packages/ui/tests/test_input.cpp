// Deterministic host tests for evdev axis/trigger math, controller state routing, negotiated input
// transport encoding/registration/ack/coalescing and legacy fallback behaviour.
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "application/settings.hpp"
#include "composite_gamepad_port.hpp"
#include "controller_input_router.hpp"
#include "adapters/evdev/evdev_frame_policy.hpp"
#include "adapters/evdev/evdev_mapping.hpp"
#include "adapters/evdev/evdev_probe_retry.hpp"
#include "adapters/evdev/evdev_scan_cache.hpp"
#include "adapters/evdev/evdev_slot_table.hpp"
#include "xbox_protocol.hpp"
#include "input_handoff.hpp"
#include "input_transport.hpp"
#include "application/controller_input.hpp"
#include "application/input_queue.hpp"
#include "application/remote_pad.hpp"
#include "ports/input_port.hpp"

using namespace xs;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        g_checks++;                                                              \
        auto _a = (a);                                                           \
        auto _b = (b);                                                           \
        if (!(_a == _b)) {                                                       \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                        \
    } while (0)

static uint16_t rd16(const std::vector<uint8_t> &b, size_t off) {
    return static_cast<uint16_t>(b[off]) | (static_cast<uint16_t>(b[off + 1]) << 8);
}
static uint32_t rd32(const std::vector<uint8_t> &b, size_t off) {
    return static_cast<uint32_t>(b[off]) | (static_cast<uint32_t>(b[off + 1]) << 8) |
           (static_cast<uint32_t>(b[off + 2]) << 16) | (static_cast<uint32_t>(b[off + 3]) << 24);
}

static double rd_double(const std::vector<uint8_t> &b, size_t off) {
    double value = 0;
    memcpy(&value, b.data() + off, sizeof value);
    return value;
}
static GamepadState pad_with_buttons(uint16_t buttons) { return gamepad_from_buttons(buttons); }
static std::vector<uint8_t> to_bytes(const std::string &s) { return std::vector<uint8_t>(s.begin(), s.end()); }

static void test_evdev_axis_mapping() {
    // hid-playstation standard layout: sticks 0..255 centred at 128, triggers Z/RZ at 0.
    evdev::AxisRoleSpecs standard;
    standard.rx = evdev::make_axis_spec(0, 255, 128);
    standard.ry = evdev::make_axis_spec(0, 255, 128);
    standard.z = evdev::make_axis_spec(0, 255, 0);
    standard.rz = evdev::make_axis_spec(0, 255, 0);
    // All-unipolar ranges carry no static evidence; the fallback is never flipped by positions.
    evdev::AxisLayout layout = evdev::AxisLayout::Swapped;
    CHECK(!evdev::axis_layout_evidence(standard, layout));
    CHECK_EQ(layout, evdev::AxisLayout::Swapped);
    CHECK(evdev::resolve_axis_layout(standard, evdev::AxisLayout::Standard) == evdev::AxisLayout::Standard);
    CHECK(evdev::resolve_axis_layout(standard, evdev::AxisLayout::Swapped) == evdev::AxisLayout::Swapped);

    // Regression: a momentary standard layout state with RX=RY=0 and Z=RZ=128 under the Standard
    // fallback must stay Standard instead of latching swapped and producing phantom triggers.
    evdev::AxisRoleSpecs momentary = standard;
    momentary.rx.value = 0;
    momentary.ry.value = 0;
    momentary.z.value = 128;
    momentary.rz.value = 128;
    evdev::AxisLayout unchanged = evdev::AxisLayout::Swapped;
    CHECK(!evdev::axis_layout_evidence(momentary, unchanged));
    CHECK_EQ(unchanged, evdev::AxisLayout::Swapped);
    CHECK(evdev::resolve_axis_layout(momentary, evdev::AxisLayout::Standard) == evdev::AxisLayout::Standard);
    CHECK(evdev::resolve_axis_layout(momentary, evdev::AxisLayout::Swapped) == evdev::AxisLayout::Swapped);

    // Legacy generic PS HID positions alone do not override the device hint.
    evdev::AxisRoleSpecs legacy;
    legacy.rx = evdev::make_axis_spec(0, 255, 0);
    legacy.ry = evdev::make_axis_spec(0, 255, 0);
    legacy.z = evdev::make_axis_spec(0, 255, 128);
    legacy.rz = evdev::make_axis_spec(0, 255, 128);
    CHECK(evdev::resolve_axis_layout(legacy, evdev::AxisLayout::Swapped) == evdev::AxisLayout::Swapped);
    CHECK(evdev::resolve_axis_layout(legacy, evdev::AxisLayout::Standard) == evdev::AxisLayout::Standard);

    // Neutral-rest calibration distinguishes unipolar generic HID layouts at device open.
    // Runtime must call this only for the initial kernel snapshot, never during gameplay.
    evdev::AxisLayout rest_layout = evdev::AxisLayout::Swapped;
    CHECK(evdev::axis_layout_rest_evidence(standard, rest_layout));
    CHECK_EQ(rest_layout, evdev::AxisLayout::Standard);
    evdev::AxisRoleSpecs swapped_rest = standard;
    swapped_rest.rx.value = 0;
    swapped_rest.ry.value = 0;
    swapped_rest.z.value = 128;
    swapped_rest.rz.value = 128;
    rest_layout = evdev::AxisLayout::Standard;
    CHECK(evdev::axis_layout_rest_evidence(swapped_rest, rest_layout));
    CHECK_EQ(rest_layout, evdev::AxisLayout::Swapped);
    evdev::AxisRoleSpecs drifted_rest = swapped_rest;
    drifted_rest.rx.value = 8;
    drifted_rest.ry.value = 12;
    drifted_rest.z.value = 142;
    drifted_rest.rz.value = 117;
    rest_layout = evdev::AxisLayout::Standard;
    CHECK(evdev::axis_layout_rest_evidence(drifted_rest, rest_layout));
    CHECK_EQ(rest_layout, evdev::AxisLayout::Swapped);
    evdev::AxisRoleSpecs ambiguous_rest = standard;
    ambiguous_rest.z.value = 128;
    ambiguous_rest.rz.value = 128;
    rest_layout = evdev::AxisLayout::Swapped;
    CHECK(!evdev::axis_layout_rest_evidence(ambiguous_rest, rest_layout));
    CHECK_EQ(rest_layout, evdev::AxisLayout::Swapped);
    evdev::AxisRoleSpecs all_low = standard;
    all_low.rx.value = all_low.ry.value = 0;
    CHECK(!evdev::axis_layout_rest_evidence(all_low, rest_layout));
    evdev::AxisRoleSpecs missing_pair = standard;
    missing_pair.rz = {};
    CHECK(!evdev::axis_layout_rest_evidence(missing_pair, rest_layout));
    CHECK_EQ(evdev::axis_layout_hint(evdev::ButtonLayout::Standard), evdev::AxisLayout::Standard);
    CHECK_EQ(evdev::axis_layout_hint(evdev::ButtonLayout::XInput), evdev::AxisLayout::Standard);
    CHECK_EQ(evdev::axis_layout_hint(evdev::ButtonLayout::GenericHid), evdev::AxisLayout::Standard);
    CHECK_EQ(evdev::axis_layout_hint(evdev::ButtonLayout::LegacyPlayStation), evdev::AxisLayout::Swapped);

    // Uninitialized kernel axes (all zero) keep the fallback unchanged.
    evdev::AxisRoleSpecs blank;
    blank.rx = evdev::make_axis_spec(0, 255, 0);
    blank.ry = evdev::make_axis_spec(0, 255, 0);
    blank.z = evdev::make_axis_spec(0, 255, 0);
    blank.rz = evdev::make_axis_spec(0, 255, 0);
    evdev::AxisLayout chosen = evdev::AxisLayout::Standard;
    CHECK(!evdev::axis_layout_evidence(blank, chosen));
    CHECK(evdev::resolve_axis_layout(blank, evdev::AxisLayout::Standard) == evdev::AxisLayout::Standard);
    CHECK(evdev::resolve_axis_layout(blank, evdev::AxisLayout::Swapped) == evdev::AxisLayout::Swapped);

    // A deflected right stick plus pressed triggers must not fake swapped evidence.
    evdev::AxisRoleSpecs extreme = standard;
    extreme.rx.value = 0;
    extreme.ry.value = 0;
    extreme.z.value = 255;
    extreme.rz.value = 255;
    evdev::AxisLayout extreme_chosen = evdev::AxisLayout::Standard;
    CHECK(!evdev::axis_layout_evidence(extreme, extreme_chosen));

    // Signed sticks unambiguously identify standard layout, even with the swapped hint.
    evdev::AxisRoleSpecs signed_sticks;
    signed_sticks.rx = evdev::make_axis_spec(-32768, 32767, 0);
    signed_sticks.ry = evdev::make_axis_spec(-32768, 32767, 0);
    signed_sticks.z = evdev::make_axis_spec(0, 255, 0);
    signed_sticks.rz = evdev::make_axis_spec(0, 255, 0);
    CHECK(evdev::resolve_axis_layout(signed_sticks, evdev::AxisLayout::Swapped) == evdev::AxisLayout::Standard);

    // Signed Z/RZ identify swapped layout even without the legacy hint; both signed is ambiguous.
    evdev::AxisRoleSpecs signed_triggers = standard;
    signed_triggers.z = evdev::make_axis_spec(-32768, 32767, 0);
    signed_triggers.rz = evdev::make_axis_spec(-32768, 32767, 0);
    CHECK(evdev::resolve_axis_layout(signed_triggers, evdev::AxisLayout::Standard) == evdev::AxisLayout::Swapped);
    evdev::AxisRoleSpecs both_signed = signed_sticks;
    both_signed.z = evdev::make_axis_spec(-32768, 32767, 0);
    both_signed.rz = evdev::make_axis_spec(-32768, 32767, 0);
    CHECK(evdev::resolve_axis_layout(both_signed, evdev::AxisLayout::Standard) == evdev::AxisLayout::Standard);
    CHECK(evdev::resolve_axis_layout(both_signed, evdev::AxisLayout::Swapped) == evdev::AxisLayout::Swapped);

    // Bluetooth Xbox/Elite layout: right stick ABS_Z/ABS_RZ (0..65535 centred at joydev 32767),
    // triggers ABS_BRAKE/ABS_GAS (0..1023), and no ABS_RX/ABS_RY. Presence must select the
    // Android/Bluetooth layout; centered Z/RZ must not become half-pressed triggers.
    evdev::AxisRoleSpecs bluetooth_xbox;
    bluetooth_xbox.x = evdev::make_axis_spec(0, 65535, 32767);
    bluetooth_xbox.y = evdev::make_axis_spec(0, 65535, 32767);
    bluetooth_xbox.z = evdev::make_axis_spec(0, 65535, 32767);
    bluetooth_xbox.rz = evdev::make_axis_spec(0, 65535, 32767);
    bluetooth_xbox.brake = evdev::make_axis_spec(0, 1023, 0);
    bluetooth_xbox.gas = evdev::make_axis_spec(0, 1023, 0);
    CHECK(evdev::resolve_axis_layout(bluetooth_xbox, evdev::AxisLayout::Standard) ==
          evdev::AxisLayout::AndroidBluetooth);
    CHECK(evdev::resolve_axis_layout(bluetooth_xbox, evdev::AxisLayout::Swapped) ==
          evdev::AxisLayout::AndroidBluetooth);
    evdev::AnalogState xbox_neutral =
        evdev::map_analog_axes(bluetooth_xbox, evdev::AxisLayout::AndroidBluetooth, false, false);
    CHECK_EQ(xbox_neutral.lx, int16_t(0));
    CHECK_EQ(xbox_neutral.ly, int16_t(0));
    CHECK_EQ(xbox_neutral.rx, int16_t(0));
    CHECK_EQ(xbox_neutral.ry, int16_t(0));
    CHECK_EQ(xbox_neutral.lt, uint16_t(0));
    CHECK_EQ(xbox_neutral.rt, uint16_t(0));

    evdev::AxisRoleSpecs xbox_right_stick = bluetooth_xbox;
    xbox_right_stick.z = evdev::make_axis_spec(0, 65535, 65535);
    xbox_right_stick.rz = evdev::make_axis_spec(0, 65535, 0);
    evdev::AnalogState xbox_stick =
        evdev::map_analog_axes(xbox_right_stick, evdev::AxisLayout::AndroidBluetooth, false, false);
    CHECK_EQ(xbox_stick.rx, int16_t(32767));
    CHECK_EQ(xbox_stick.ry, int16_t(32767));
    CHECK_EQ(xbox_stick.lt, uint16_t(0));
    CHECK_EQ(xbox_stick.rt, uint16_t(0));

    evdev::AxisRoleSpecs xbox_triggers = bluetooth_xbox;
    xbox_triggers.brake = evdev::make_axis_spec(0, 1023, 1023);
    xbox_triggers.gas = evdev::make_axis_spec(0, 1023, 1023);
    evdev::AnalogState xbox_pressed =
        evdev::map_analog_axes(xbox_triggers, evdev::AxisLayout::AndroidBluetooth, false, false);
    CHECK_EQ(xbox_pressed.rx, int16_t(0));
    CHECK_EQ(xbox_pressed.ry, int16_t(0));
    CHECK_EQ(xbox_pressed.lt, uint16_t(65535));
    CHECK_EQ(xbox_pressed.rt, uint16_t(65535));

    // USB xpad layout keeps RX/RY as right stick and Z/RZ as triggers; swizzles axes/signs.
    evdev::AxisRoleSpecs usb_xbox;
    usb_xbox.x = evdev::make_axis_spec(-32768, 32767, -32768);
    usb_xbox.y = evdev::make_axis_spec(-32768, 32767, 32767);
    usb_xbox.rx = evdev::make_axis_spec(-32768, 32767, 32767);
    usb_xbox.ry = evdev::make_axis_spec(-32768, 32767, -32768);
    usb_xbox.z = evdev::make_axis_spec(0, 255, 0);
    usb_xbox.rz = evdev::make_axis_spec(0, 255, 255);
    evdev::AnalogState usb_state = evdev::map_analog_axes(usb_xbox, evdev::AxisLayout::Standard, false, false);
    CHECK_EQ(usb_state.lx, int16_t(-32767));
    CHECK_EQ(usb_state.ly, int16_t(-32767));
    CHECK_EQ(usb_state.rx, int16_t(32767));
    CHECK_EQ(usb_state.ry, int16_t(32767));
    CHECK_EQ(usb_state.lt, uint16_t(0));
    CHECK_EQ(usb_state.rt, uint16_t(65535));

    // Legacy generic PS HID: Z/RZ right stick, RX/RY triggers.
    evdev::AxisRoleSpecs generic_ps;
    generic_ps.z = evdev::make_axis_spec(0, 255, 255);
    generic_ps.rz = evdev::make_axis_spec(0, 255, 0);
    generic_ps.rx = evdev::make_axis_spec(0, 255, 255);
    generic_ps.ry = evdev::make_axis_spec(0, 255, 0);
    evdev::AnalogState ps_state = evdev::map_analog_axes(generic_ps, evdev::AxisLayout::Swapped, false, false);
    CHECK_EQ(ps_state.rx, int16_t(32767));
    CHECK_EQ(ps_state.lt, uint16_t(65535));
    CHECK_EQ(ps_state.rt, uint16_t(0));

    // Digital trigger fallback only when no analog trigger axis is present.
    evdev::AxisRoleSpecs digital_only;
    evdev::AnalogState digital_state = evdev::map_analog_axes(digital_only, evdev::AxisLayout::Standard, true, false);
    CHECK_EQ(digital_state.lt, uint16_t(65535));
    CHECK_EQ(digital_state.rt, uint16_t(0));

    // Late uncalibrated axis ranges come from EVIOCGABS; invalid ranges are ignored.
    evdev::AxisSpec late_axis;
    CHECK(evdev::apply_runtime_axis_range(late_axis, -32768, 32767, -30000));
    CHECK(late_axis.present);
    CHECK_EQ(late_axis.minimum, -32768);
    CHECK_EQ(late_axis.maximum, 32767);
    CHECK(evdev::normalize_stick(late_axis, -30000) < -29000);
    evdev::AxisSpec invalid_axis;
    CHECK(!evdev::apply_runtime_axis_range(invalid_axis, 128, 128, 128));
    CHECK(!invalid_axis.present);
    CHECK(!evdev::apply_runtime_axis_range(invalid_axis, 255, 0, 0));
    // Runtime range installation also threads the kernel flat value.
    evdev::AxisSpec late_flat;
    CHECK(evdev::apply_runtime_axis_range(late_flat, 0, 255, 127, 15));
    CHECK_EQ(late_flat.flat, 15);
    for (int raw = 112; raw <= 142; raw++)
        CHECK_EQ(evdev::normalize_stick(late_flat, raw), int16_t(0));

    // DualSense 0..255 center is 127.5, so both adjacent ADC values are exactly neutral.
    const evdev::AxisSpec centred = evdev::make_axis_spec(0, 255, 127);
    CHECK_EQ(evdev::normalize_stick(centred, 127), int16_t(0));
    CHECK_EQ(evdev::normalize_stick(centred, 128), int16_t(0));
    GamepadState returned;
    returned.rx = evdev::normalize_stick(centred, 130);
    returned.ry = evdev::normalize_stick(centred, 125);
    CHECK(!gamepad_equal(returned, GamepadState{}));
    // Default deadzone Off preserves raw axes; the optional radial deadzone still filters noise.
    application::ControllerInputState raw_state;
    raw_state.set_live(true);
    raw_state.update_pad(0, returned, true, "DualSense Wireless Controller", true);
    std::array<GamepadState, 4> default_pads{};
    uint8_t default_mask = 1;
    raw_state.build_stream_state(default_pads, default_mask);
    CHECK_EQ(default_pads[0].rx, returned.rx);
    CHECK_EQ(default_pads[0].ry, returned.ry);
    CHECK(raw_state.set_deadzone(4));
    raw_state.build_stream_state(default_pads, default_mask);
    CHECK_EQ(default_pads[0].rx, int16_t(0));
    CHECK_EQ(default_pads[0].ry, int16_t(0));
    GamepadState filtered = apply_deadzone(returned, 4);
    CHECK_EQ(filtered.rx, int16_t(0));
    CHECK_EQ(filtered.ry, int16_t(0));
    CHECK(gamepad_equal(filtered, GamepadState{}));
    CHECK(evdev::is_fatal_evdev_errno(ENODEV));
    CHECK(evdev::is_fatal_evdev_errno(EBADF));
    CHECK(evdev::is_fatal_evdev_errno(EIO));
    CHECK(evdev::is_fatal_evdev_errno(ENXIO));
    CHECK(!evdev::is_fatal_evdev_errno(EINVAL));
    CHECK(!evdev::is_fatal_evdev_errno(EAGAIN));

    // Stick normalization centers the two middle ADC values and keeps full endpoint range.
    const evdev::AxisSpec unipolar = evdev::make_axis_spec(0, 255, 127);
    CHECK_EQ(evdev::normalize_stick(unipolar, 127), int16_t(0));
    CHECK_EQ(evdev::normalize_stick(unipolar, 128), int16_t(0));
    CHECK(evdev::normalize_stick(unipolar, 129) > 0);
    CHECK_EQ(evdev::normalize_stick(unipolar, 255), int16_t(32767));
    CHECK_EQ(evdev::normalize_stick(unipolar, 0), int16_t(-32767));
    CHECK(evdev::normalize_stick(unipolar, 64) < -16000);
    const evdev::AxisSpec flat_axis = evdev::make_axis_spec(0, 255, 127, 15);
    CHECK_EQ(flat_axis.flat, 15);
    for (int raw = 112; raw <= 142; raw++)
        CHECK_EQ(evdev::normalize_stick(flat_axis, raw), int16_t(0));
    CHECK(evdev::normalize_stick(flat_axis, 111) < 0);
    CHECK(evdev::normalize_stick(flat_axis, 143) > 0);
    CHECK_EQ(evdev::normalize_stick(flat_axis, 0), int16_t(-32767));
    CHECK_EQ(evdev::normalize_stick(flat_axis, 255), int16_t(32767));
    const evdev::AxisSpec signed_axis = evdev::make_axis_spec(-32768, 32767, 0);
    CHECK_EQ(evdev::normalize_stick(signed_axis, 0), int16_t(0));
    CHECK_EQ(evdev::normalize_stick(signed_axis, 32767), int16_t(32767));
    CHECK_EQ(evdev::normalize_stick(signed_axis, -32768), int16_t(-32767));

    // Unipolar triggers rest at minimum, independent of the stick center.
    const evdev::AxisSpec trigger = evdev::make_axis_spec(0, 255, 0);
    CHECK_EQ(evdev::normalize_trigger(trigger, 0), uint16_t(0));
    CHECK_EQ(evdev::normalize_trigger(trigger, 1), uint16_t(257));
    CHECK_EQ(evdev::normalize_trigger(trigger, 2), uint16_t(514));
    CHECK_EQ(evdev::normalize_trigger(trigger, 127), uint16_t(32639));
    CHECK_EQ(evdev::normalize_trigger(trigger, 128), uint16_t(32896));
    CHECK_EQ(evdev::normalize_trigger(trigger, 255), uint16_t(65535));
    const evdev::AxisSpec held_trigger = evdev::make_axis_spec(0, 255, 180);
    CHECK_EQ(held_trigger.rest, 0);
    CHECK_EQ(evdev::normalize_trigger(held_trigger, 180), uint16_t(46260));
    CHECK_EQ(evdev::normalize_trigger(held_trigger, 0), uint16_t(0));
    const evdev::AxisSpec flat_trigger = evdev::make_axis_spec(0, 255, 0, 15);
    CHECK_EQ(evdev::normalize_trigger(flat_trigger, 0), uint16_t(0));
    CHECK_EQ(evdev::normalize_trigger(flat_trigger, 20), uint16_t(1365));
    CHECK_EQ(evdev::normalize_trigger(flat_trigger, 15), uint16_t(0));
    CHECK_EQ(evdev::normalize_trigger(flat_trigger, 112), uint16_t(26487));
    CHECK_EQ(evdev::normalize_trigger(flat_trigger, 254), uint16_t(65261));
    CHECK_EQ(evdev::normalize_trigger(flat_trigger, 255), uint16_t(65535));
    const evdev::AxisSpec signed_trigger = evdev::make_axis_spec(-32768, 32767, 0);
    CHECK_EQ(signed_trigger.rest, 0);
    CHECK_EQ(evdev::normalize_trigger(signed_trigger, 0), uint16_t(0));
    CHECK_EQ(evdev::normalize_trigger(signed_trigger, -200), uint16_t(0));
    CHECK_EQ(evdev::normalize_trigger(signed_trigger, 32767), uint16_t(65535));

    // Raw evdev button/d-pad state maps to the Xbox wire button order for both hid-playstation
    // and the webOS 4 generic PS HID sequential mapping.
    evdev::ButtonBits modern_buttons;
    modern_buttons.south = modern_buttons.east = modern_buttons.north = modern_buttons.west = true;
    modern_buttons.tl = modern_buttons.tr = modern_buttons.tl2 = modern_buttons.tr2 = true;
    modern_buttons.select = modern_buttons.start = modern_buttons.mode = true;
    modern_buttons.thumbl = modern_buttons.thumbr = true;
    modern_buttons.dpad_up = modern_buttons.dpad_down = modern_buttons.dpad_left = modern_buttons.dpad_right = true;
    CHECK_EQ(evdev::map_buttons(modern_buttons, evdev::ButtonLayout::Standard),
             uint16_t(GamepadButton::kA | GamepadButton::kB | GamepadButton::kX | GamepadButton::kY |
                      GamepadButton::kLB | GamepadButton::kRB | GamepadButton::kView | GamepadButton::kMenu |
                      GamepadButton::kGuide | GamepadButton::kLS | GamepadButton::kRS | GamepadButton::kUp |
                      GamepadButton::kDown | GamepadButton::kLeft | GamepadButton::kRight));
    // hid-generic sequential buttons 4/5 are Linux BTN_X/BTN_Y (north/west); unlike positional
    // drivers they map to X/Y, fixing X/Y on generic Bluetooth/Android gamepads.
    evdev::ButtonBits generic_buttons;
    generic_buttons.south = generic_buttons.east = generic_buttons.north = generic_buttons.west = true;
    generic_buttons.tl = generic_buttons.tr = true;
    generic_buttons.select = generic_buttons.start = generic_buttons.mode = true;
    generic_buttons.thumbl = generic_buttons.thumbr = true;
    CHECK_EQ(evdev::map_buttons(generic_buttons, evdev::ButtonLayout::GenericHid),
             uint16_t(GamepadButton::kA | GamepadButton::kB | GamepadButton::kX | GamepadButton::kY |
                      GamepadButton::kLB | GamepadButton::kRB | GamepadButton::kView | GamepadButton::kMenu |
                      GamepadButton::kGuide | GamepadButton::kLS | GamepadButton::kRS));
    // webOS hid-generic sequential Bluetooth profile: individual press/release and Guide.
    const auto sequential = evdev::ButtonLayout::SequentialXboxBluetooth;
    const evdev::SequentialBluetoothCapabilities observed{true, true, false, true};
    const evdev::SequentialBluetoothCapabilities xbox{false, false, true, true};
    const evdev::SequentialBluetoothCapabilities elite{true, false, true, true};
    CHECK(evdev::is_sequential_xbox_bluetooth(5, 0x045e, 0x02e0, 0x0903, observed));
    CHECK(!evdev::is_sequential_xbox_bluetooth(5, 0x045e, 0x02e0, 0x0903, xbox));
    CHECK(!evdev::is_sequential_xbox_bluetooth(5, 0x045e, 0x02e0, 0x0903, elite));
    CHECK(!evdev::is_sequential_xbox_bluetooth(5, 0x045e, 0x02e0, 0x0903, evdev::SequentialBluetoothCapabilities{}));
    CHECK(!evdev::is_sequential_xbox_bluetooth(5, 0x045e, 0x02e0, 0x0904, observed));
    CHECK(!evdev::is_sequential_xbox_bluetooth(3, 0x045e, 0x02e0, 0x0903, observed));
    const std::pair<bool evdev::ButtonBits::*, uint16_t> buttons[] = {
        {&evdev::ButtonBits::south, GamepadButton::kA}, {&evdev::ButtonBits::east, GamepadButton::kB},
        {&evdev::ButtonBits::c, GamepadButton::kX}, {&evdev::ButtonBits::north, GamepadButton::kY},
        {&evdev::ButtonBits::west, GamepadButton::kLB}, {&evdev::ButtonBits::z, GamepadButton::kRB},
        {&evdev::ButtonBits::tl, GamepadButton::kView}, {&evdev::ButtonBits::tr, GamepadButton::kMenu},
        {&evdev::ButtonBits::tl2, GamepadButton::kLS}, {&evdev::ButtonBits::tr2, GamepadButton::kRS},
        {&evdev::ButtonBits::mode, GamepadButton::kGuide},
    };
    for (const auto &button : buttons) {
        evdev::ButtonBits pressed;
        pressed.*button.first = true;
        CHECK_EQ(evdev::map_buttons(pressed, sequential), button.second);
        pressed.*button.first = false;
        CHECK_EQ(evdev::map_buttons(pressed, sequential), uint16_t(0));
    }
    const evdev::AxisRoleSpecs no_axes;
    const auto stick_clicks = evdev::map_analog_axes(no_axes, evdev::AxisLayout::Standard, true, true, sequential);
    CHECK_EQ(stick_clicks.lt, uint16_t(0));
    CHECK_EQ(stick_clicks.rt, uint16_t(0));
    const auto digital_triggers = evdev::map_analog_axes(no_axes, evdev::AxisLayout::Standard, true, true);
    CHECK_EQ(digital_triggers.lt, uint16_t(65535));
    CHECK_EQ(digital_triggers.rt, uint16_t(65535));
    application::ControllerInputState same_name(0, 0);
    same_name.set_live(true);
    GamepadState a_press;
    a_press.buttons = GamepadButton::kA;
    same_name.update_pad(0, a_press, true, "Wireless Controller", false);
    same_name.update_pad(1, a_press, true, "Wireless Controller", false);
    CHECK_EQ(same_name.pads_mask(), uint8_t(3));
    same_name.update_pad(0, GamepadState{}, false, "", false);
    CHECK_EQ(same_name.pads_mask(), uint8_t(2));
    same_name.update_pad(0, GamepadState{}, true, "Wireless Controller", false);
    std::array<GamepadState, 4> reconnected{};
    uint8_t reconnected_mask = 0;
    same_name.build_stream_state(reconnected, reconnected_mask);
    CHECK_EQ(reconnected_mask, uint8_t(3));
    CHECK_EQ(reconnected[0].buttons, uint16_t(0));
    CHECK_EQ(reconnected[1].buttons, uint16_t(GamepadButton::kA));
    evdev::ButtonBits north_west;
    north_west.north = north_west.west = true;
    CHECK_EQ(evdev::map_buttons(north_west, evdev::ButtonLayout::Standard),
             uint16_t(GamepadButton::kY | GamepadButton::kX));
    CHECK_EQ(evdev::map_buttons(north_west, evdev::ButtonLayout::GenericHid),
             uint16_t(GamepadButton::kX | GamepadButton::kY));
    // xpad reports BTN_X/BTN_Y through the aliases BTN_NORTH/BTN_WEST; label order is X/Y, not
    // the positional north=Y/west=X used by hid-playstation/hid-nintendo.
    evdev::ButtonBits north;
    north.north = true;
    evdev::ButtonBits west;
    west.west = true;
    CHECK_EQ(evdev::map_buttons(north, evdev::ButtonLayout::Standard), uint16_t(GamepadButton::kY));
    CHECK_EQ(evdev::map_buttons(west, evdev::ButtonLayout::Standard), uint16_t(GamepadButton::kX));
    CHECK_EQ(evdev::map_buttons(north, evdev::ButtonLayout::XInput), uint16_t(GamepadButton::kX));
    CHECK_EQ(evdev::map_buttons(west, evdev::ButtonLayout::XInput), uint16_t(GamepadButton::kY));
    CHECK(evdev::classify_button_layout(false, false, false, true) == evdev::ButtonLayout::XInput);
    CHECK(evdev::classify_button_layout(false, true, true, false) == evdev::ButtonLayout::Standard);
    CHECK(evdev::classify_button_layout(false, false, true, true) == evdev::ButtonLayout::Standard);
    CHECK(evdev::classify_button_layout(true, false, false, false) == evdev::ButtonLayout::GenericHid);
    CHECK(evdev::classify_button_layout(true, true, false, false) == evdev::ButtonLayout::LegacyPlayStation);
    evdev::ButtonBits legacy_buttons;
    legacy_buttons.south = legacy_buttons.east = legacy_buttons.c = legacy_buttons.north = true;
    legacy_buttons.west = legacy_buttons.z = legacy_buttons.tl2 = legacy_buttons.tr2 = true;
    legacy_buttons.select = legacy_buttons.start = legacy_buttons.mode = true;
    CHECK_EQ(evdev::map_buttons(legacy_buttons, evdev::ButtonLayout::LegacyPlayStation),
             uint16_t(GamepadButton::kX | GamepadButton::kA | GamepadButton::kB | GamepadButton::kY |
                      GamepadButton::kLB | GamepadButton::kRB | GamepadButton::kView | GamepadButton::kMenu |
                      GamepadButton::kLS | GamepadButton::kRS | GamepadButton::kGuide));
    evdev::ButtonBits hat;
    hat.hat_x = -1;
    hat.hat_y = 1;
    CHECK_EQ(evdev::map_buttons(hat, evdev::ButtonLayout::Standard),
             uint16_t(GamepadButton::kLeft | GamepadButton::kDown));

    // Analog axis wins over duplicate digital trigger bits; digital is only a no-axis fallback.
    CHECK_EQ(evdev::resolve_trigger(uint16_t(20000), true, true), uint16_t(20000));
    CHECK_EQ(evdev::resolve_trigger(uint16_t(0), true, true), uint16_t(0));
    CHECK_EQ(evdev::resolve_trigger(uint16_t(0), false, true), uint16_t(65535));
    CHECK_EQ(evdev::resolve_trigger(uint16_t(0), false, false), uint16_t(0));
}

static void test_controller_input_state_and_router() {
    application::ControllerInputState state(0, 4);
    std::array<GamepadState, 4> pads{};
    uint8_t mask = 1;
    state.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(1));
    CHECK(gamepad_equal(pads[0], GamepadState{}));

    // No physical pad: remote virtual pad is pad 0 while live; neutral when not live.
    auto u = state.set_remote_buttons(GamepadButton::kA);
    CHECK(!u.stream_changed);  // still neutral while live=false
    state.build_stream_state(pads, mask);
    CHECK(!(pads[0].buttons & GamepadButton::kA));
    u = state.set_live(true);
    CHECK(u.stream_changed);
    state.build_stream_state(pads, mask);
    CHECK_EQ(pads[0].buttons, uint16_t(GamepadButton::kA));

    // Physical pad suppresses the remote pad and uses layout/deadzone.
    GamepadState raw;
    raw.buttons = GamepadButton::kA | GamepadButton::kB;
    raw.lx = 500;
    raw.rx = 6000;
    auto connected = state.update_pad(0, raw, true, "DualSense Wireless Controller", true);
    CHECK(connected.presence_changed);
    CHECK(connected.now_present);
    CHECK(connected.stream_changed);
    state.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(1));
    CHECK_EQ(pads[0].buttons, uint16_t(GamepadButton::kA | GamepadButton::kB));
    CHECK_EQ(pads[0].lx, int16_t(0));  // inside 4% deadzone
    CHECK(pads[0].rx > 0);
    state.set_deadzone(8);
    GamepadState small = raw;
    small.rx = 1000;
    state.update_pad(0, small, true, "DualSense Wireless Controller", true);
    state.build_stream_state(pads, mask);
    CHECK_EQ(pads[0].rx, int16_t(0));  // ~3% axis is inside 8% radial deadzone

    // Layout swap applies to stored pads and new reports.
    state.update_pad(0, pad_with_buttons(GamepadButton::kA), true, "DualSense Wireless Controller", true);
    state.set_layout(1);
    state.build_stream_state(pads, mask);
    CHECK((pads[0].buttons & GamepadButton::kA) == 0);
    CHECK((pads[0].buttons & GamepadButton::kB) != 0);
    CHECK_EQ(state.snapshot().pad_name, std::string("DualSense Wireless Controller"));
    state.set_layout(0);
    state.build_stream_state(pads, mask);
    CHECK((pads[0].buttons & GamepadButton::kA) != 0);
    CHECK((pads[0].buttons & GamepadButton::kB) == 0);

    // Live gating sends neutral snapshots while UI/menu/PiP owns input, and resumes held state
    // immediately when live returns without waiting for another evdev event.
    auto to_pause = state.set_live(false);
    CHECK(to_pause.stream_changed);
    state.build_stream_state(pads, mask);
    CHECK(gamepad_equal(pads[0], GamepadState{}));
    auto during = state.update_pad(0, pad_with_buttons(GamepadButton::kB), true, "DualSense Wireless Controller", true);
    CHECK(!during.stream_changed);  // still neutral on the wire while retaining the held state
    auto resumed = state.set_live(true);
    CHECK(resumed.stream_changed);
    state.build_stream_state(pads, mask);
    CHECK_EQ(pads[0].buttons, uint16_t(GamepadButton::kB));

    // UI edges are only produced outside live gameplay, on fresh presses.
    GamepadState a_btn = pad_with_buttons(GamepadButton::kA);
    GamepadState release;
    auto ui = state.update_pad(0, a_btn, true, "DualSense Wireless Controller", true);
    CHECK(ui.ui_actions.empty());  // live gameplay suppresses UI transitions
    state.set_live(false);
    state.update_pad(0, release, true, "DualSense Wireless Controller", true);
    auto press = state.update_pad(0, a_btn, true, "DualSense Wireless Controller", true);
    CHECK_EQ(press.ui_actions.size(), 1u);
    CHECK(press.ui_actions[0] == UiAction::Confirm);
    auto no_repeat = state.update_pad(0, a_btn, true, "DualSense Wireless Controller", true);
    CHECK(no_repeat.ui_actions.empty());
    // Changing layout while a button is held renormalizes cached UI edges rather than
    // synthesizing a second press in the new layout.
    state.set_layout(1);
    auto after_layout = state.update_pad(0, a_btn, true, "DualSense Wireless Controller", true);
    CHECK(after_layout.ui_actions.empty());
    auto released_after_layout = state.update_pad(0, release, true, "DualSense Wireless Controller", true);
    CHECK(released_after_layout.ui_actions.empty());
    state.set_layout(0);

    // Multi-pad mask and remote fallback on disconnect.
    state.set_live(true);
    GamepadState pad1 = pad_with_buttons(GamepadButton::kB);
    state.update_pad(1, pad1, true, "Xbox Wireless Controller", false);
    state.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(0x3));
    CHECK_EQ(pads[1].buttons, uint16_t(GamepadButton::kB));
    auto disconnected = state.update_pad(0, GamepadState{}, false, "", false);
    CHECK(disconnected.presence_changed);
    CHECK(!disconnected.now_present);
    state.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(0x2));
    state.update_pad(1, GamepadState{}, false, "", false);
    state.set_remote_buttons(GamepadButton::kX);
    state.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(1));
    CHECK_EQ(pads[0].buttons, uint16_t(GamepadButton::kX));

    // Thread-safe router delivers only changed effective states and preserves UI actions.
    ControllerInputRouter router(0, 4);
    std::vector<uint8_t> masks;
    std::vector<GamepadState> delivered;
    router.set_stream_sink([&](const GamepadState p[4], uint8_t m) {
        masks.push_back(m);
        delivered.push_back(p[0]);
    });
    CHECK_EQ(delivered.size(), 1u);  // current neutral state delivered on attach
    router.set_live(true);
    CHECK_EQ(delivered.size(), 1u);  // remote pad 0 is neutral while no button is held
    router.set_remote_buttons(GamepadButton::kA);
    CHECK_EQ(delivered.size(), 2u);
    CHECK_EQ(delivered.back().buttons, uint16_t(GamepadButton::kA));
    router.set_live(true);
    CHECK_EQ(delivered.size(), 2u);  // idempotent
    router.set_live(false);
    CHECK_EQ(delivered.size(), 3u);
    CHECK_EQ(delivered.back().buttons, uint16_t(0));
    router.set_remote_buttons(GamepadButton::kB);  // hidden while neutral
    CHECK_EQ(delivered.size(), 3u);
    router.set_live(true);
    CHECK_EQ(delivered.size(), 4u);
    CHECK_EQ(delivered.back().buttons, uint16_t(GamepadButton::kB));
    router.update_pad(0, pad_with_buttons(GamepadButton::kX), true, "Pad", false);
    CHECK_EQ(delivered.size(), 5u);
    CHECK_EQ(delivered.back().buttons, uint16_t(GamepadButton::kX));
    router.update_pad(0, pad_with_buttons(GamepadButton::kY), true, "Pad", false);
    CHECK_EQ(delivered.size(), 6u);
    CHECK_EQ(delivered.back().buttons, uint16_t(GamepadButton::kY));
    // Returned ui_actions must remain visible to the caller for event wake-up, and the router's
    // queue itself is capped at 64 actions. Take the existing queued actions first.
    router.take_ui_actions();
    router.set_live(false);
    for (int i = 0; i < 70; i++) {
        router.update_pad(0, GamepadState{}, true, "Pad", false);
        auto down = router.update_pad(0, pad_with_buttons(GamepadButton::kUp), true, "Pad", false);
        CHECK_EQ(down.ui_actions.size(), 1u);
        router.take_ui_actions();  // clear each cycle so only the returned-action contract is tested
    }
    for (int i = 0; i < 70; i++) {
        auto down = router.update_pad(0, GamepadState{}, true, "Pad", false);
        (void)down;
        down = router.update_pad(0, pad_with_buttons(GamepadButton::kUp), true, "Pad", false);
        if (i == 0) CHECK_EQ(down.ui_actions.size(), 1u);
    }
    auto queued = router.take_ui_actions();
    CHECK(queued.size() <= 64u);

    // Quick-menu Xbox Home (remote Guide tap) delivers kGuide while a physical pad is present
    // in both V2 aggregate and legacy per-slot modes, without clobbering held buttons/axes or
    // leaking non-Guide remote keys, and clears cleanly when released.
    for (bool aggregate : {true, false}) {
        application::ControllerInputState guide_state(0, 0);
        guide_state.set_stream_aggregate_pads(aggregate);
        guide_state.set_live(true);
        GamepadState held = pad_with_buttons(GamepadButton::kA | GamepadButton::kRB);
        held.lx = 12345;
        held.ry = -23456;
        guide_state.update_pad(0, held, true, "Pad 0", false);
        // When not live (menu/PiP), remote Guide must not leak into stream state.
        guide_state.set_live(false);
        auto suppressed_guide = guide_state.set_remote_buttons(GamepadButton::kGuide);
        CHECK(!suppressed_guide.stream_changed);
        CHECK_EQ(suppressed_guide.stream_pads[0].buttons, uint16_t(0));
        guide_state.set_remote_buttons(0);
        guide_state.set_live(true);
        auto non_guide = guide_state.set_remote_buttons(GamepadButton::kUp);
        CHECK(!non_guide.stream_changed);
        CHECK_EQ(non_guide.stream_pads[0].buttons, uint16_t(GamepadButton::kA | GamepadButton::kRB));
        auto press_guide = guide_state.set_remote_buttons(GamepadButton::kGuide);
        CHECK(press_guide.stream_changed);
        CHECK_EQ(press_guide.stream_mask, uint8_t(0x1));
        CHECK_EQ(press_guide.stream_pads[0].buttons,
                 uint16_t(GamepadButton::kA | GamepadButton::kRB | GamepadButton::kGuide));
        CHECK_EQ(press_guide.stream_pads[0].lx, int16_t(12345));
        CHECK_EQ(press_guide.stream_pads[0].ry, int16_t(-23456));
        // Synthetic Guide must not trigger physical GuideHoldDetector.
        CHECK_EQ(guide_state.guide_held_mask(), uint8_t(0));
        auto release_guide = guide_state.set_remote_buttons(0);
        CHECK(release_guide.stream_changed);
        CHECK_EQ(release_guide.stream_pads[0].buttons, uint16_t(GamepadButton::kA | GamepadButton::kRB));
        CHECK_EQ(release_guide.stream_pads[0].lx, int16_t(12345));
        CHECK_EQ(release_guide.stream_pads[0].ry, int16_t(-23456));
    }

    // Legacy mode with only slot 1 present delivers remote Guide on slot 1 without spawning slot 0.
    {
        application::ControllerInputState slot1_state(0, 0);
        slot1_state.set_stream_aggregate_pads(false);
        slot1_state.set_live(true);
        GamepadState held = pad_with_buttons(GamepadButton::kX);
        held.rt = 30000;
        slot1_state.update_pad(1, held, true, "Pad 1", false);
        auto press_guide = slot1_state.set_remote_buttons(GamepadButton::kGuide);
        CHECK(press_guide.stream_changed);
        CHECK_EQ(press_guide.stream_mask, uint8_t(0x2));
        CHECK_EQ(press_guide.stream_pads[0].buttons, uint16_t(0));
        CHECK_EQ(press_guide.stream_pads[1].buttons, uint16_t(GamepadButton::kX | GamepadButton::kGuide));
        CHECK_EQ(press_guide.stream_pads[1].rt, uint16_t(30000));
        auto release_guide = slot1_state.set_remote_buttons(0);
        CHECK(release_guide.stream_changed);
        CHECK_EQ(release_guide.stream_mask, uint8_t(0x2));
        CHECK_EQ(release_guide.stream_pads[1].buttons, uint16_t(GamepadButton::kX));
        CHECK_EQ(release_guide.stream_pads[1].rt, uint16_t(30000));
    }

    // Router delivers press and release of remote Guide while a physical pad is attached.
    {
        ControllerInputRouter guide_router(0, 0);
        std::vector<uint16_t> delivered_buttons;
        guide_router.set_stream_sink([&](const GamepadState p[4], uint8_t) {
            delivered_buttons.push_back(p[0].buttons);
        });
        guide_router.set_live(true);
        guide_router.update_pad(0, pad_with_buttons(GamepadButton::kA), true, "Touch", false);
        const size_t before_guide = delivered_buttons.size();
        guide_router.set_remote_buttons(GamepadButton::kGuide);
        CHECK_EQ(delivered_buttons.size(), before_guide + 1u);
        CHECK_EQ(delivered_buttons.back(), uint16_t(GamepadButton::kA | GamepadButton::kGuide));
        guide_router.set_remote_buttons(0);
        CHECK_EQ(delivered_buttons.size(), before_guide + 2u);
        CHECK_EQ(delivered_buttons.back(), uint16_t(GamepadButton::kA));
    }
}

static void test_v2_aggregation_and_local_coop_policy() {
    // Local co-op off prefers service-offered V2 for any pad count; on selects ordered legacy.
    CHECK(application::modern_input_allowed(false));
    CHECK(!application::modern_input_allowed(true));
    CHECK_EQ(application::present_pad_count(0x0), 0);
    CHECK_EQ(application::present_pad_count(0x1), 1);
    CHECK_EQ(application::present_pad_count(0x6), 2);
    CHECK_EQ(application::present_pad_count(0xf), 4);

    // Shared Player 1 notice only applies when V2 won negotiation with 2+ active pads.
    CHECK(!application::v2_pads_share_player_one(true, 0x0));
    CHECK(!application::v2_pads_share_player_one(true, 0x1));
    CHECK(!application::v2_pads_share_player_one(true, 0x2));
    CHECK(application::v2_pads_share_player_one(true, 0x3));
    CHECK(application::v2_pads_share_player_one(true, 0xa));
    CHECK(!application::v2_pads_share_player_one(false, 0x3));
    CHECK(!application::v2_pads_share_player_one(false, 0xf));

    // Setting policy drives the wire offer: Off keeps service V2, On selects legacy; a service
    // without V2 still falls back to legacy for either setting.
    InputOfferConfig offered_v2;
    offered_v2.use_unreliable = true;
    offered_v2.max_version = 10;
    CHECK(resolve_input_offer(offered_v2, application::modern_input_allowed(false)).use_unreliable);
    CHECK(!resolve_input_offer(offered_v2, application::modern_input_allowed(true)).use_unreliable);
    InputOfferConfig legacy_only = offered_v2;
    legacy_only.use_unreliable = false;
    CHECK(!resolve_input_offer(legacy_only, application::modern_input_allowed(false)).use_unreliable);

    // Negotiation effective mode: Local co-op On with a V2-only service (no legacy `input`
    // version in the SDP) is forced to modern V2 shared slot 0; effective co-op is off and the
    // fallback reason is explicit. Legacy-available and Local co-op Off cases stay unchanged.
    const bool coop_requested = !application::modern_input_allowed(true);
    const auto v2_only_coop = select_input_mode(0, 10, 10, application::modern_input_allowed(true));
    CHECK(coop_requested);
    CHECK(v2_only_coop.modern);
    CHECK_EQ(v2_only_coop.version, 10);
    CHECK(application::local_coop_forced_v2_shared(true, v2_only_coop.modern));
    CHECK(!application::effective_local_coop(v2_only_coop.modern));
    CHECK_EQ(std::string(application::input_coop_fallback_reason(true, v2_only_coop.modern)),
             std::string("legacy_input_unavailable"));
    const auto legacy_available_coop = select_input_mode(10, 10, 10, application::modern_input_allowed(true));
    CHECK(!legacy_available_coop.modern);
    CHECK(application::effective_local_coop(legacy_available_coop.modern));
    CHECK_EQ(std::string(application::input_coop_fallback_reason(true, legacy_available_coop.modern)),
             std::string("none"));
    const auto normal_v2_off = select_input_mode(10, 10, 10, application::modern_input_allowed(false));
    CHECK(normal_v2_off.modern);
    CHECK(!application::effective_local_coop(normal_v2_off.modern));
    CHECK_EQ(std::string(application::input_coop_fallback_reason(false, normal_v2_off.modern)),
             std::string("none"));
    const auto legacy_fallback_off = select_input_mode(10, 0, 0, application::modern_input_allowed(false));
    CHECK(!legacy_fallback_off.modern);
    CHECK(application::effective_local_coop(legacy_fallback_off.modern));
    CHECK_EQ(std::string(application::input_coop_fallback_reason(false, legacy_fallback_off.modern)),
             std::string("v2_input_unavailable"));

    // Notice decision: forced V2 co-op notice takes precedence regardless of pad count; normal
    // shared-Player-1 notice needs Local co-op off and 2+ pads; legacy and stopped streams clear.
    using CoopNotice = application::InputCoopNotice;
    CHECK(application::input_coop_notice(true, true, true, 0x0) == CoopNotice::LocalCoopUnavailableV2);
    CHECK(application::input_coop_notice(true, true, true, 0x1) == CoopNotice::LocalCoopUnavailableV2);
    CHECK(application::input_coop_notice(true, true, true, 0x3) == CoopNotice::LocalCoopUnavailableV2);
    CHECK(application::input_coop_notice(true, false, true, 0x1) == CoopNotice::None);
    CHECK(application::input_coop_notice(true, false, true, 0x3) == CoopNotice::SharedPlayerOne);
    CHECK(application::input_coop_notice(true, false, true, 0xf) == CoopNotice::SharedPlayerOne);
    CHECK(application::input_coop_notice(true, false, false, 0x3) == CoopNotice::None);
    CHECK(application::input_coop_notice(true, true, false, 0x3) == CoopNotice::None);
    CHECK(application::input_coop_notice(false, true, true, 0x3) == CoopNotice::None);
    CHECK(application::input_coop_notice(false, false, true, 0x3) == CoopNotice::None);
    CoopNotice active_notice = application::input_coop_notice(true, false, true, 0x3);
    CHECK(active_notice == CoopNotice::SharedPlayerOne);
    active_notice = application::input_coop_notice(true, false, true, 0x1);
    CHECK(active_notice == CoopNotice::None);  // unplug clears normal 2-pad notice
    active_notice = application::input_coop_notice(true, true, true, 0x0);
    CHECK(active_notice == CoopNotice::LocalCoopUnavailableV2);
    active_notice = application::input_coop_notice(false, true, true, 0x0);
    CHECK(active_notice == CoopNotice::None);  // stream stop dismisses forced notice

    // Sole controller at any physical slot is accepted as the single V2 logical pad on wire slot 0;
    // restoring legacy maps it back to its physical slot.
    for (int slot = 0; slot < 4; slot++) {
        const uint8_t bit = static_cast<uint8_t>(1u << slot);
        application::ControllerInputState state(0, 0);
        state.set_live(true);
        CHECK(state.set_stream_aggregate_pads(true));
        CHECK(!state.set_stream_aggregate_pads(true));
        GamepadState selected = pad_with_buttons(GamepadButton::kA | GamepadButton::kLB);
        selected.lx = 1234;
        selected.ly = -2345;
        selected.rx = 3456;
        selected.ry = -4567;
        selected.lt = 800;
        selected.rt = 900;
        state.update_pad(slot, selected, true, "Selected", false);
        std::array<GamepadState, 4> pads{};
        uint8_t mask = 1;
        state.build_stream_state(pads, mask);
        CHECK_EQ(mask, uint8_t(0x1));
        CHECK(gamepad_equal(pads[0], selected));
        CHECK_EQ(pads[1].buttons, uint16_t(0));
        CHECK_EQ(pads[2].buttons, uint16_t(0));
        CHECK_EQ(pads[3].buttons, uint16_t(0));
        CHECK_EQ(state.snapshot().pads_mask, bit);
        CHECK_EQ(state.pads_mask(), bit);
        CHECK(!application::v2_pads_share_player_one(true, state.pads_mask()));
        CHECK(state.set_stream_aggregate_pads(false));
        state.build_stream_state(pads, mask);
        CHECK_EQ(mask, bit);
        CHECK(gamepad_equal(pads[static_cast<size_t>(slot)], selected));
        for (int other = 0; other < 4; other++)
            if (other != slot) CHECK_EQ(pads[static_cast<size_t>(other)].buttons, uint16_t(0));
    }

    // Multiple controllers aggregate deterministically into one wire slot: buttons OR, triggers
    // max, sticks sum clamped, and unplug/release removes their contribution without stuck bits.
    application::ControllerInputState agg(0, 0);
    agg.set_live(true);
    CHECK(agg.set_stream_aggregate_pads(true));
    GamepadState left = pad_with_buttons(GamepadButton::kA);
    left.lx = 20000;
    left.ly = 10000;
    left.rx = -30000;
    left.lt = 12000;
    GamepadState right = pad_with_buttons(GamepadButton::kB | GamepadButton::kUp);
    right.lx = 20000;
    right.ly = -25000;
    right.rx = -30000;
    right.rt = 40000;
    agg.update_pad(0, left, true, "Pad 0", false);
    std::array<GamepadState, 4> pads{};
    uint8_t mask = 1;
    agg.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(0x1));
    CHECK(gamepad_equal(pads[0], left));
    CHECK(!application::v2_pads_share_player_one(true, agg.pads_mask()));
    auto hotplug = agg.update_pad(1, right, true, "Pad 1", false);
    CHECK(hotplug.stream_changed);
    agg.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(0x1));
    CHECK_EQ(pads[0].buttons, uint16_t(GamepadButton::kA | GamepadButton::kB | GamepadButton::kUp));
    CHECK_EQ(pads[0].lt, uint16_t(12000));
    CHECK_EQ(pads[0].rt, uint16_t(40000));
    CHECK_EQ(pads[0].lx, int16_t(PadAxis::kMax));
    CHECK_EQ(pads[0].ly, int16_t(-15000));
    CHECK_EQ(pads[0].rx, int16_t(PadAxis::kMin));
    CHECK_EQ(pads[0].ry, int16_t(0));
    for (int i = 1; i < 4; i++) CHECK_EQ(pads[static_cast<size_t>(i)].buttons, uint16_t(0));
    CHECK_EQ(agg.snapshot().pads_mask, uint8_t(0x3));
    CHECK_EQ(agg.pads_mask(), uint8_t(0x3));
    CHECK(application::v2_pads_share_player_one(true, agg.pads_mask()));
    auto release_pad0 = agg.update_pad(0, GamepadState{}, false, "", false);
    CHECK(release_pad0.stream_changed);
    agg.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(0x1));
    CHECK(gamepad_equal(pads[0], right));  // removed pad's A/axes/trigger no longer contribute
    CHECK(!application::v2_pads_share_player_one(true, agg.pads_mask()));
    auto release_pad1 = agg.update_pad(1, GamepadState{}, false, "", false);
    CHECK(release_pad1.stream_changed);
    agg.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(0x1));
    CHECK(gamepad_equal(pads[0], GamepadState{}));  // no stuck button after last pad unplugs
    CHECK_EQ(agg.pads_mask(), uint8_t(0x0));

    // Remote-only V2 start uses remote on slot 0; the first physical pad at any slot replaces it
    // and disconnecting returns to remote fallback.
    application::ControllerInputState waiting(0, 0);
    waiting.set_live(true);
    CHECK(waiting.set_stream_aggregate_pads(true));
    waiting.set_remote_buttons(GamepadButton::kUp);
    waiting.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(0x1));
    CHECK_EQ(pads[0].buttons, uint16_t(GamepadButton::kUp));
    waiting.update_pad(2, pad_with_buttons(GamepadButton::kX), true, "Pad 2", false);
    waiting.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(0x1));
    CHECK_EQ(pads[0].buttons, uint16_t(GamepadButton::kX));
    waiting.update_pad(2, GamepadState{}, false, "", false);
    waiting.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(0x1));
    CHECK_EQ(pads[0].buttons, uint16_t(GamepadButton::kUp));

    // Router delivers aggregate transitions on slot 0 only; hotplug/release do not duplicate slots.
    ControllerInputRouter router(0, 4);
    std::vector<uint8_t> masks;
    std::vector<uint16_t> primary_buttons;
    std::vector<uint16_t> secondary_buttons;
    router.set_stream_sink([&](const GamepadState p[4], uint8_t m) {
        masks.push_back(m);
        primary_buttons.push_back(p[0].buttons);
        secondary_buttons.push_back(p[1].buttons);
    });
    router.set_live(true);
    router.update_pad(0, pad_with_buttons(GamepadButton::kA), true, "Pad 0", false);
    router.update_pad(1, pad_with_buttons(GamepadButton::kB), true, "Pad 1", false);
    CHECK_EQ(masks.back(), uint8_t(0x3));
    CHECK_EQ(primary_buttons.back(), uint16_t(GamepadButton::kA));
    CHECK_EQ(secondary_buttons.back(), uint16_t(GamepadButton::kB));
    const size_t before_aggregate = masks.size();
    router.set_stream_aggregate_pads(true);
    CHECK_EQ(masks.size(), before_aggregate + 1u);
    CHECK_EQ(masks.back(), uint8_t(0x1));
    CHECK_EQ(primary_buttons.back(), uint16_t(GamepadButton::kA | GamepadButton::kB));
    CHECK_EQ(secondary_buttons.back(), uint16_t(0));
    router.update_pad(1, pad_with_buttons(GamepadButton::kX), true, "Pad 1", false);
    CHECK_EQ(masks.back(), uint8_t(0x1));
    CHECK_EQ(primary_buttons.back(), uint16_t(GamepadButton::kA | GamepadButton::kX));
    CHECK_EQ(secondary_buttons.back(), uint16_t(0));
    router.update_pad(0, GamepadState{}, true, "Pad 0", false);
    CHECK_EQ(masks.back(), uint8_t(0x1));
    CHECK_EQ(primary_buttons.back(), uint16_t(GamepadButton::kX));
    router.update_pad(1, GamepadState{}, false, "", false);
    CHECK_EQ(masks.back(), uint8_t(0x1));
    CHECK_EQ(primary_buttons.back(), uint16_t(0));
    router.set_stream_aggregate_pads(false);
    router.update_pad(1, pad_with_buttons(GamepadButton::kB), true, "Pad 1", false);
    CHECK_EQ(masks.back(), uint8_t(0x3));  // legacy keeps per-controller slots
    CHECK_EQ(primary_buttons.back(), uint16_t(0));
    CHECK_EQ(secondary_buttons.back(), uint16_t(GamepadButton::kB));

    // Sole controller at physical slot 1 (review regression): V2 accepts it on wire slot 0, and a
    // hot-plugged slot 0 pad aggregates into the same slot with no ignored-extra notice.
    ControllerInputRouter sole(0, 4);
    std::vector<uint8_t> sole_masks;
    std::vector<uint16_t> sole_primary;
    std::vector<uint16_t> sole_secondary;
    sole.set_stream_sink([&](const GamepadState p[4], uint8_t m) {
        sole_masks.push_back(m);
        sole_primary.push_back(p[0].buttons);
        sole_secondary.push_back(p[1].buttons);
    });
    sole.set_live(true);
    sole.update_pad(1, pad_with_buttons(GamepadButton::kB), true, "Pad 1", false);
    CHECK_EQ(sole_masks.back(), uint8_t(0x2));
    const size_t before_single = sole_masks.size();
    sole.set_stream_aggregate_pads(true);
    CHECK_EQ(sole_masks.size(), before_single + 1u);
    CHECK_EQ(sole_masks.back(), uint8_t(0x1));
    CHECK_EQ(sole_primary.back(), uint16_t(GamepadButton::kB));
    CHECK_EQ(sole_secondary.back(), uint16_t(0));
    CHECK_EQ(sole.pads_mask(), uint8_t(0x2));
    CHECK(!application::v2_pads_share_player_one(true, sole.pads_mask()));
    const size_t before_second = sole_masks.size();
    sole.update_pad(0, pad_with_buttons(GamepadButton::kA), true, "Pad 0", false);
    CHECK_EQ(sole_masks.size(), before_second + 1u);
    CHECK_EQ(sole_masks.back(), uint8_t(0x1));
    CHECK_EQ(sole_primary.back(), uint16_t(GamepadButton::kA | GamepadButton::kB));
    CHECK_EQ(sole_secondary.back(), uint16_t(0));
    CHECK_EQ(sole.snapshot().pads_mask, uint8_t(0x3));
    CHECK(application::v2_pads_share_player_one(true, sole.pads_mask()));
    sole.set_stream_aggregate_pads(false);
    CHECK_EQ(sole_masks.back(), uint8_t(0x3));
    CHECK_EQ(sole_primary.back(), uint16_t(GamepadButton::kA));
    CHECK_EQ(sole_secondary.back(), uint16_t(GamepadButton::kB));
}

static void test_input_mode_and_legacy_codec() {
    auto modern = select_input_mode(9, 10, 10);
    CHECK(modern.modern);
    CHECK_EQ(modern.version, 10);
    CHECK_EQ(modern.reliable_version, 10);
    auto legacy = select_input_mode(9, 0, 0);
    CHECK(!legacy.modern);
    CHECK_EQ(legacy.version, 9);
    auto fallback = select_input_mode(0, 0, 0);
    CHECK(!fallback.modern);
    CHECK_EQ(fallback.version, 9);
    auto partial = select_input_mode(10, 9, 8);
    CHECK(!partial.modern);
    CHECK_EQ(partial.version, 10);
    auto server_legacy = select_input_mode(10, 10, 10, false);
    CHECK(!server_legacy.modern);
    CHECK_EQ(server_legacy.version, 10);
    auto no_legacy_fallback = select_input_mode(0, 10, 10, false);
    CHECK(no_legacy_fallback.modern);

    GamepadState p = pad_with_buttons(GamepadButton::kA | GamepadButton::kLB);
    p.lx = -100;
    p.lt = 500;
    LegacyGamepadEntry entries[1] = {{2, p}};
    auto report = make_legacy_input_report(10, 7, 1234.5, entries, 1);
    CHECK_EQ(report.size(), 14u + 1u + 23u);
    CHECK_EQ(rd16(report, 0), uint16_t(2));  // gamepadReport flag
    CHECK_EQ(rd32(report, 2), 7u);
    double ts = 0;
    memcpy(&ts, report.data() + 6, sizeof ts);
    CHECK(ts == 1234.5);
    CHECK_EQ(report[14], uint8_t(1));
    CHECK_EQ(report[15], uint8_t(2));
    CHECK_EQ(rd16(report, 16), uint16_t(GamepadButton::kA | GamepadButton::kLB));
    CHECK_EQ(static_cast<int16_t>(rd16(report, 18)), int16_t(-100));
    CHECK_EQ(rd16(report, 26), uint16_t(500));
    const uint32_t expected_phys = (1u << 12) | (1u << 8) | (1u << 16) | (1u << 18) | (1u << 19);
    CHECK_EQ(rd32(report, 30), expected_phys);
    CHECK_EQ(rd32(report, 34), uint32_t(0));

    auto meta10 = make_legacy_input_client_metadata(10, 3, 42.0);
    CHECK_EQ(meta10.size(), 15u);
    CHECK_EQ(rd16(meta10, 0), uint16_t(8));
    CHECK_EQ(rd32(meta10, 2), 3u);
    CHECK_EQ(meta10[14], uint8_t(0));
    CHECK(make_legacy_input_client_metadata(2, 1, 0).empty());

    auto v6 = make_legacy_input_report(6, 4, 99.0, entries, 1);
    CHECK_EQ(v6.size(), 1u + 4u + 1u + 23u);
    CHECK_EQ(v6[0], uint8_t(2));
    CHECK_EQ(rd32(v6, 1), 4u);
    CHECK_EQ(v6[5], uint8_t(1));
    CHECK_EQ(v6[6], uint8_t(2));
    auto v1 = make_legacy_input_report(1, 4, 0.0, entries, 1);
    CHECK_EQ(v1.size(), 1u + 4u + 1u + 15u);
}

struct FakeSend {
    struct Sent {
        InputChannel channel;
        std::vector<uint8_t> bytes;
    };
    std::vector<Sent> sent;
    InputSendDisposition control = InputSendDisposition::Accepted;
    InputSendDisposition input = InputSendDisposition::Accepted;
    InputSendDisposition reliable = InputSendDisposition::Accepted;
    InputSendDisposition unreliable = InputSendDisposition::Accepted;
    // Simulates network loss after a locally accepted send: the message is never delivered.
    int drop_unreliable = 0;
    size_t unreliable_attempts = 0;

    InputSendDisposition operator()(InputChannel channel, const uint8_t *data, size_t size) {
        InputSendDisposition d = InputSendDisposition::Accepted;
        switch (channel) {
            case InputChannel::Control: d = control; break;
            case InputChannel::Input: d = input; break;
            case InputChannel::ReliableInput: d = reliable; break;
            case InputChannel::UnreliableInput:
                unreliable_attempts++;
                d = unreliable;
                if ((d == InputSendDisposition::Accepted || d == InputSendDisposition::Queued) &&
                    drop_unreliable > 0) {
                    drop_unreliable--;
                    return d;
                }
                break;
        }
        if (d == InputSendDisposition::Accepted || d == InputSendDisposition::Queued)
            sent.push_back({channel, std::vector<uint8_t>(data, data + size)});
        return d;
    }
    size_t count(InputChannel ch) const {
        size_t n = 0;
        for (const auto &s : sent)
            if (s.channel == ch) n++;
        return n;
    }
    std::vector<uint8_t> last(InputChannel ch) const {
        for (auto it = sent.rbegin(); it != sent.rend(); ++it)
            if (it->channel == ch) return it->bytes;
        return {};
    }
};

static std::vector<std::vector<uint8_t>> input_reports(const FakeSend &fake) {
    std::vector<std::vector<uint8_t>> out;
    for (const auto &sent : fake.sent)
        if (sent.channel == InputChannel::Input) out.push_back(sent.bytes);
    return out;
}

static InputTransportChannels all_channels() {
    InputTransportChannels c;
    c.control = c.input = c.reliable_input = c.unreliable_input = true;
    return c;
}

static InputTransportChannels channel_set(bool control, bool input, bool reliable, bool unreliable) {
    InputTransportChannels c;
    c.control = control;
    c.input = input;
    c.reliable_input = reliable;
    c.unreliable_input = unreliable;
    return c;
}
static int64_t tick_until_reports(InputTransport &transport, int64_t now_us, uint64_t target) {
    for (int i = 0; i < 128 && transport.stats().reports_sent < target; i++) {
        transport.tick(now_us);
        if (transport.stats().reports_sent >= target) break;
        const int64_t next = transport.next_wake_us(now_us);
        if (next == InputTransport::kNoDeadline) break;
        now_us = next > now_us ? next : now_us + 1;
    }
    return now_us;
}

static int64_t keepalive_wake(int64_t report_at) {
    return report_at + InputTransport::kKeepAliveIntervalUs;
}


static void test_modern_input_transport() {
    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    transport.set_input(pads, 1);
    transport.tick(0);
    CHECK(fake.sent.empty());  // no handshake/channel yet

    transport.set_ready(true, all_channels());
    transport.tick(100000);
    CHECK_EQ(fake.count(InputChannel::Control), 0u);
    CHECK_EQ(fake.count(InputChannel::ReliableInput), 1u);  // client metadata
    const auto meta = fake.last(InputChannel::ReliableInput);
    CHECK_EQ(meta.size(), 15u);
    CHECK_EQ(rd16(meta, 0), uint16_t(8));
    CHECK_EQ(rd32(meta, 2), 1u);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 0u);
    transport.tick(100000 + InputTransport::kMetadataSettleUs);
    CHECK_EQ(fake.count(InputChannel::Control), 1u);  // gamepadChanged add 0
    CHECK(fake.last(InputChannel::Control) == to_bytes(make_gamepad_changed_message(0, true)));
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
    auto frame1 = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd16(frame1, 0), uint16_t(1u << 9));
    CHECK_EQ(rd32(frame1, 2), 2u);
    CHECK_EQ(rd32(frame1, 14), 1u);  // frame id 1
    CHECK_EQ(frame1[18], uint8_t(1));
    CHECK_EQ(frame1[19], uint8_t(0));  // index 0
    CHECK_EQ(rd32(frame1, 48), uint32_t(0));  // physicality neutral

    // Press A: the newly built changed frame sends immediately on this tick.
    GamepadState pressed = pad_with_buttons(GamepadButton::kA);
    pads[0] = pressed;
    transport.set_input(pads, 1);
    transport.tick(1000000);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
    auto frame2 = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(frame2, 14), 2u);
    CHECK_EQ(frame2[19 + 1 + 12], uint8_t(1));  // A transition counter slot 12
    CHECK_EQ(rd32(frame2, 48), uint32_t(1u << 12));
    CHECK(transport.modern_pending_unacked());

    // Retries only after 16 ms until the server acknowledges the latest frame.
    transport.tick(1004000);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
    transport.tick(1010000);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
    transport.tick(1016000);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 3u);
    CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 2u);  // same frame retransmitted
    CHECK_EQ(transport.stats().retransmits, uint64_t(1));
    CHECK(transport.acknowledge(2u, 1019000));
    CHECK_EQ(transport.stats().last_ack_rtt_us, int64_t(19000));  // measured from first send
    CHECK(!transport.modern_pending_unacked());
    CHECK_EQ(transport.stats().reports_acked, uint64_t(1));
    CHECK_EQ(transport.next_wake_us(1016000), keepalive_wake(1016000));
    transport.tick(1025000);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 3u);  // acked frame not retried

    // Release A: next frame carries cumulative counter 2 and neutral physicality.
    pads[0] = GamepadState{};
    transport.set_input(pads, 1);
    transport.tick(2000000);
    auto frame3 = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(frame3, 14), 3u);
    CHECK_EQ(frame3[20 + 12], uint8_t(2));
    CHECK_EQ(rd32(frame3, 48), uint32_t(0));
    CHECK(transport.acknowledge(3u));

    // A changed state 2 ms after the previous frame sends immediately; an old ack must not
    // clear the newer pending frame.
    pads[0] = pad_with_buttons(GamepadButton::kB);
    transport.set_input(pads, 1);
    transport.tick(3000000);
    const auto frame4 = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(frame4, 14), 4u);
    const size_t before = fake.count(InputChannel::UnreliableInput);
    pads[0] = pad_with_buttons(GamepadButton::kB | GamepadButton::kX);
    transport.set_input(pads, 1);
    transport.tick(3002000);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), before);
    tick_until_reports(transport, 3000000 + InputTransport::kEdgeDrainIntervalUs,
                       transport.stats().reports_sent + 1);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), before + 1);
    const auto frame5 = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(frame5, 14), 5u);
    CHECK_EQ(frame5[20 + 13], uint8_t(1));  // B
    CHECK_EQ(frame5[20 + 14], uint8_t(1));  // X
    CHECK(transport.acknowledge(4u));       // older ack retires frame 4, keeps frame 5 pending
    CHECK(transport.stats().last_ack_frame_id == 4u);
    CHECK(transport.modern_pending_unacked());
    CHECK_EQ(transport.next_wake_us(3000000 + InputTransport::kEdgeDrainIntervalUs),
             3000000 + InputTransport::kEdgeDrainIntervalUs + InputTransport::kRetransmitIntervalUs);
    CHECK(transport.acknowledge(5u));
    CHECK(!transport.modern_pending_unacked());
    CHECK_EQ(transport.next_wake_us(3000000 + InputTransport::kEdgeDrainIntervalUs),
             keepalive_wake(3000000 + InputTransport::kEdgeDrainIntervalUs));

    // A closed channel does not mark the frame sent and retries at the closed interval.
    GamepadState pads2[4] = {};
    pads2[0] = pad_with_buttons(GamepadButton::kY);
    transport.set_input(pads2, 1);
    fake.unreliable = InputSendDisposition::Closed;
    transport.tick(4000000);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), before + 1);
    CHECK(!transport.acknowledge(6u));  // built but unsent: stale ack must not settle it
    CHECK(transport.modern_pending_unacked());
    CHECK(transport.next_wake_us(4000000) == 4000000 + InputTransport::kClosedRetryUs);
    fake.unreliable = InputSendDisposition::Accepted;
    const int64_t retry = transport.next_wake_us(4000000);
    transport.tick(retry);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), before + 2);
    CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 6u);
    CHECK(transport.acknowledge(6u));

    // Reliable/unreliable reopen resets metadata and the V2 tracker; frame IDs stay monotonic
    // across channel epochs so a late ack from the old channel cannot match a new frame.
    const size_t before_reopen = fake.count(InputChannel::UnreliableInput);
    transport.set_ready(true, channel_set(true, true, false, false));
    transport.tick(5000000);
    transport.set_ready(true, all_channels());
    transport.tick(5010000);
    CHECK_EQ(fake.count(InputChannel::ReliableInput), 2u);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), before_reopen);
    transport.tick(5010000 + InputTransport::kMetadataSettleUs);
    const auto replayed = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(replayed, 14), 7u);  // tracker reset, ID not reused
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), before_reopen + 1);
    CHECK_EQ(transport.stats().metadata_sent, uint64_t(2));
}

static void test_fast_press_release_transition_counters() {
    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    transport.set_ready(true, all_channels());
    transport.tick(1000);
    CHECK_EQ(fake.count(InputChannel::ReliableInput), 1u);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 0u);
    const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
    transport.tick(t0);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);  // neutral initial frame
    CHECK(transport.acknowledge(1u));

    // A press and release queued before one wake are sent as separated frames.
    pads[0] = pad_with_buttons(GamepadButton::kA);
    transport.set_input(pads, 1);
    pads[0] = GamepadState{};
    transport.set_input(pads, 1);
    int64_t edge_at = tick_until_reports(transport, t0 + 1000, 2);
    auto frame = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
    CHECK_EQ(rd32(frame, 14), 2u);
    CHECK_EQ(frame[20 + 12], uint8_t(1));
    CHECK_EQ(rd32(frame, 48), uint32_t(1u << 12));
    edge_at = tick_until_reports(transport, edge_at + 1, 3);
    frame = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 3u);
    CHECK_EQ(rd32(frame, 14), 3u);
    CHECK_EQ(frame[20 + 12], uint8_t(2));
    CHECK_EQ(rd32(frame, 48), uint32_t(0));

    // Two quick LB taps arriving before one wake retain all four edges.
    CHECK(transport.acknowledge(3u));
    for (int i = 0; i < 2; i++) {
        pads[0] = pad_with_buttons(GamepadButton::kLB);
        transport.set_input(pads, 1);
        pads[0] = GamepadState{};
        transport.set_input(pads, 1);
    }
    edge_at = tick_until_reports(transport, edge_at + 1, 7);
    const auto lb_frame = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 7u);
    CHECK_EQ(rd32(lb_frame, 14), 7u);
    CHECK_EQ(lb_frame[20 + 8], uint8_t(4));
    CHECK_EQ(lb_frame[20 + 12], uint8_t(2));
    CHECK_EQ(rd32(lb_frame, 48), uint32_t(0));
}

static void test_v2_aggregated_transport_frames() {
    application::ControllerInputState state(0, 0);
    state.set_live(true);
    state.set_stream_aggregate_pads(true);
    state.update_pad(0, pad_with_buttons(GamepadButton::kA), true, "Pad 0", false);

    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;
    cfg.aggregate_pads = true;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    std::array<GamepadState, 4> pads{};
    uint8_t mask = 1;
    state.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(0x1));
    GamepadState wire[4] = {pads[0], pads[1], pads[2], pads[3]};
    transport.set_input(wire, mask);
    transport.set_ready(true, all_channels());
    transport.tick(1000);
    transport.tick(1000 + InputTransport::kMetadataSettleUs);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
    auto frame1 = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(frame1[18], uint8_t(1));  // exactly one logical pad slot in the V2 frame
    CHECK_EQ(frame1[19], uint8_t(0));  // wire index 0
    CHECK_EQ(rd32(frame1, 48), uint32_t(1u << 12));
    CHECK_EQ(transport.stats().last_report_pad_count, uint8_t(1));
    CHECK(transport.acknowledge(1u));

    // Hot-plugged pad 1 merges into the same slot 0 frame with both transition counters.
    state.update_pad(1, pad_with_buttons(GamepadButton::kB), true, "Pad 1", false);
    state.build_stream_state(pads, mask);
    CHECK_EQ(mask, uint8_t(0x1));
    CHECK_EQ(pads[0].buttons, uint16_t(GamepadButton::kA | GamepadButton::kB));
    for (int i = 0; i < 4; i++) wire[i] = pads[static_cast<size_t>(i)];
    transport.set_input(wire, mask);
    tick_until_reports(transport, 1000 + InputTransport::kMetadataSettleUs + 1, 2);
    auto frame2 = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(frame2, 14), 2u);
    CHECK_EQ(frame2[18], uint8_t(1));
    CHECK_EQ(frame2[19], uint8_t(0));
    CHECK_EQ(frame2[20 + 12], uint8_t(1));  // A counter
    CHECK_EQ(frame2[20 + 13], uint8_t(1));  // B counter
    CHECK_EQ(rd32(frame2, 48), uint32_t((1u << 12) | (1u << 13)));
    CHECK_EQ(transport.stats().last_report_pad_count, uint8_t(1));
    CHECK(transport.acknowledge(2u));

    // Releasing A on pad 0 keeps B held without stuck or duplicate slots; counters accumulate.
    state.update_pad(0, GamepadState{}, true, "Pad 0", false);
    state.build_stream_state(pads, mask);
    CHECK_EQ(pads[0].buttons, uint16_t(GamepadButton::kB));
    for (int i = 0; i < 4; i++) wire[i] = pads[static_cast<size_t>(i)];
    transport.set_input(wire, mask);
    tick_until_reports(transport, 1000 + InputTransport::kMetadataSettleUs + 1, 3);
    auto frame3 = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(frame3, 14), 3u);
    CHECK_EQ(frame3[18], uint8_t(1));
    CHECK_EQ(frame3[20 + 12], uint8_t(2));
    CHECK_EQ(frame3[20 + 13], uint8_t(1));
    CHECK_EQ(rd32(frame3, 48), uint32_t(1u << 13));
    CHECK(transport.acknowledge(3u));

    // Removing pad 1 releases B and emits neutral physicality on the same single slot.
    state.update_pad(1, GamepadState{}, false, "", false);
    state.build_stream_state(pads, mask);
    CHECK_EQ(pads[0].buttons, uint16_t(0));
    for (int i = 0; i < 4; i++) wire[i] = pads[static_cast<size_t>(i)];
    transport.set_input(wire, mask);
    tick_until_reports(transport, 1000 + InputTransport::kMetadataSettleUs + 1, 4);
    auto frame4 = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(frame4, 14), 4u);
    CHECK_EQ(frame4[18], uint8_t(1));
    CHECK_EQ(frame4[20 + 12], uint8_t(2));
    CHECK_EQ(frame4[20 + 13], uint8_t(2));
    CHECK_EQ(rd32(frame4, 48), uint32_t(0));
    CHECK_EQ(transport.stats().last_report_pad_count, uint8_t(1));
}

static void test_legacy_input_transport() {
    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = false;
    cfg.version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    transport.set_input(pads, 1);
    transport.set_ready(true, channel_set(true, true, false, false));
    transport.tick(100000);
    CHECK_EQ(fake.count(InputChannel::Control), 1u);
    CHECK_EQ(fake.count(InputChannel::Input), 2u);  // metadata + initial full state
    CHECK_EQ(transport.next_wake_us(100000), keepalive_wake(100000));
    const auto meta = fake.sent[0].bytes;
    CHECK_EQ(rd16(meta, 0), uint16_t(8));
    CHECK_EQ(rd32(meta, 2), 1u);
    const auto initial = fake.sent[2].bytes;
    CHECK_EQ(rd16(initial, 0), uint16_t(2));
    CHECK_EQ(rd32(initial, 2), 2u);
    CHECK_EQ(initial.size(), 14u + 1u + 23u);

    // Changed state sends only the changed pad immediately; idle ticks stay quiet until the
    // 2 Hz unchanged-state keepalive is due.
    GamepadState p = pad_with_buttons(GamepadButton::kA);
    p.lx = 5000;  // > 0.1 normalized so the official idle settle does not add a frame here
    pads[0] = p;
    transport.set_input(pads, 1);
    transport.tick(200000);
    CHECK_EQ(fake.count(InputChannel::Input), 3u);
    const auto changed = fake.last(InputChannel::Input);
    CHECK_EQ(rd32(changed, 2), 3u);
    CHECK_EQ(rd16(changed, 16), uint16_t(GamepadButton::kA));
    CHECK_EQ(static_cast<int16_t>(rd16(changed, 18)), int16_t(5000));
    CHECK_EQ(transport.next_wake_us(200000), keepalive_wake(200000));
    transport.tick(210000);
    CHECK_EQ(fake.count(InputChannel::Input), 3u);
    transport.tick(699999);
    CHECK_EQ(fake.count(InputChannel::Input), 3u);

    // Releases and rapid follow-up presses go out in order on the next tick with no dwell.
    GamepadState release;
    pads[0] = release;
    transport.set_input(pads, 1);
    transport.tick(800000);
    CHECK_EQ(fake.count(InputChannel::Input), 4u);
    CHECK_EQ(rd16(fake.last(InputChannel::Input), 16), uint16_t(0));
    GamepadState press_b = pad_with_buttons(GamepadButton::kB);
    pads[0] = press_b;
    transport.set_input(pads, 1);
    transport.tick(800000);
    CHECK_EQ(fake.count(InputChannel::Input), 5u);
    CHECK_EQ(rd16(fake.last(InputChannel::Input), 16), uint16_t(GamepadButton::kB));

    // Multi-pad change includes only the newly attached changed pad; removal clears cache without
    // emitting a bogus report.
    GamepadState pad1 = pad_with_buttons(GamepadButton::kX);
    pads[1] = pad1;
    transport.set_input(pads, 0x3);
    transport.tick(900000);
    CHECK_EQ(fake.count(InputChannel::Input), 6u);
    const auto multi = fake.last(InputChannel::Input);
    CHECK_EQ(multi[14], uint8_t(1));
    CHECK_EQ(multi[15], uint8_t(1));
    transport.set_input(pads, 0x1);
    transport.tick(910000);
    CHECK_EQ(fake.count(InputChannel::Input), 6u);
    CHECK_EQ(transport.next_wake_us(910000), keepalive_wake(900000));

    // A closed channel holds the pending ordered state and retries the same latest change at
    // the closed-channel interval.
    fake.input = InputSendDisposition::Closed;
    GamepadState final_pad = pad_with_buttons(GamepadButton::kY);
    pads[0] = final_pad;
    pads[1] = {};
    transport.set_input(pads, 1);
    transport.tick(1000000);
    CHECK_EQ(fake.count(InputChannel::Input), 6u);
    const int64_t retry = transport.next_wake_us(1000000);
    CHECK_EQ(retry, 1000000 + InputTransport::kClosedRetryUs);
    transport.tick(1000000 + InputTransport::kClosedRetryUs - 1);
    CHECK_EQ(fake.count(InputChannel::Input), 6u);
    fake.input = InputSendDisposition::Accepted;
    transport.tick(retry);
    CHECK_EQ(fake.count(InputChannel::Input), 7u);
    const auto recovered = fake.last(InputChannel::Input);
    CHECK_EQ(rd16(recovered, 16), uint16_t(GamepadButton::kY));
    CHECK_EQ(transport.next_wake_us(retry), keepalive_wake(retry));
}

static void test_registration_and_closed_retry() {
    // A closed control channel gates input reports until gamepadChanged is accepted.
    FakeSend fake;
    fake.control = InputSendDisposition::Closed;
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    transport.set_input(pads, 1);
    transport.set_ready(true, all_channels());
    transport.tick(1000);
    CHECK_EQ(fake.count(InputChannel::Control), 0u);
    CHECK_EQ(fake.count(InputChannel::ReliableInput), 1u);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 0u);
    CHECK(transport.next_wake_us(1000) == 1000 + InputTransport::kMetadataSettleUs);
    transport.tick(1000 + InputTransport::kMetadataSettleUs);
    CHECK_EQ(fake.count(InputChannel::Control), 0u);
    CHECK(transport.next_wake_us(1000 + InputTransport::kMetadataSettleUs) ==
          1000 + InputTransport::kMetadataSettleUs + InputTransport::kClosedRetryUs);
    fake.control = InputSendDisposition::Accepted;
    transport.tick(1000 + InputTransport::kMetadataSettleUs + InputTransport::kClosedRetryUs);
    CHECK_EQ(fake.count(InputChannel::Control), 1u);
    CHECK_EQ(transport.registered_mask(), uint8_t(0x1));
    CHECK_EQ(fake.count(InputChannel::ReliableInput), 1u);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);

    // Pad mask changes send add/remove registration messages.
    pads[1] = pad_with_buttons(GamepadButton::kA);
    transport.set_input(pads, 0x3);
    transport.tick(1000000);
    CHECK_EQ(fake.count(InputChannel::Control), 2u);
    transport.acknowledge(transport.modern_pending_frame_id());
    transport.set_input(pads, 0x1);
    transport.tick(2000000);
    CHECK_EQ(fake.count(InputChannel::Control), 3u);
    CHECK(fake.last(InputChannel::Control) == to_bytes(make_gamepad_changed_message(1, false)));

    // Closed reliable metadata retries at the closed-channel interval without duplicating
    // metadata or sending a report before the metadata settle window.
    FakeSend meta_fake;
    meta_fake.reliable = InputSendDisposition::Closed;
    InputTransport meta_transport(cfg,
                                  [&](InputChannel ch, const uint8_t *d, size_t n) { return meta_fake(ch, d, n); });
    meta_transport.set_input(pads, 1);
    meta_transport.set_ready(true, all_channels());
    meta_transport.tick(1000);
    CHECK_EQ(meta_fake.count(InputChannel::ReliableInput), 0u);
    CHECK_EQ(meta_fake.count(InputChannel::UnreliableInput), 0u);
    meta_fake.reliable = InputSendDisposition::Accepted;
    meta_transport.tick(1000 + InputTransport::kClosedRetryUs);
    CHECK_EQ(meta_fake.count(InputChannel::ReliableInput), 1u);
    CHECK_EQ(meta_fake.count(InputChannel::UnreliableInput), 0u);
    meta_transport.tick(1000 + InputTransport::kClosedRetryUs + InputTransport::kMetadataSettleUs);
    CHECK_EQ(meta_fake.count(InputChannel::UnreliableInput), 1u);
}

static void test_media_ready_and_bootstrap_order() {
    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    pads[0] = pad_with_buttons(GamepadButton::kA);
    transport.set_input(pads, 1);

    // V2 client metadata goes out as soon as reliableinput opens, before handshake/media and
    // before the first unreliable report (matching the xbox.com and Swift references).
    transport.set_ready(false, channel_set(false, false, true, false), false);
    transport.tick(1000);
    CHECK_EQ(fake.count(InputChannel::ReliableInput), 1u);
    CHECK_EQ(fake.count(InputChannel::Control), 0u);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 0u);
    CHECK(transport.metadata_sent());
    CHECK_EQ(transport.next_wake_us(1000), InputTransport::kNoDeadline);

    // Registration and reports still wait until video is flowing; metadata is not resent.
    transport.set_ready(true, all_channels(), false);
    transport.tick(2000);
    CHECK_EQ(fake.count(InputChannel::ReliableInput), 1u);
    CHECK_EQ(fake.count(InputChannel::Control), 0u);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 0u);

    transport.set_ready(true, all_channels(), true);
    transport.tick(3000);
    CHECK_EQ(fake.sent.size(), 1u);  // metadata settled before the first report
    transport.tick(1000 + InputTransport::kMetadataSettleUs);
    CHECK_EQ(fake.sent.size(), 3u);
    CHECK(fake.sent[0].channel == InputChannel::ReliableInput);
    CHECK(fake.sent[1].channel == InputChannel::Control);
    CHECK(fake.sent[2].channel == InputChannel::UnreliableInput);
    const auto first = fake.sent[2].bytes;
    CHECK_EQ(rd32(first, 14), 1u);
    CHECK_EQ(first[20 + 12], uint8_t(1));

    // Metadata only needs the reliable channel; reports wait for unreliableinput too.
    FakeSend partial;
    InputTransport gated(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return partial(ch, d, n); });
    gated.set_input(pads, 1);
    gated.set_ready(true, channel_set(true, false, true, false), true);
    gated.tick(1000);
    CHECK_EQ(partial.count(InputChannel::ReliableInput), 1u);
    CHECK_EQ(partial.count(InputChannel::Control), 0u);
    CHECK_EQ(partial.count(InputChannel::UnreliableInput), 0u);
    gated.set_ready(true, all_channels(), true);
    gated.tick(3000);
    CHECK_EQ(partial.count(InputChannel::ReliableInput), 1u);
    CHECK_EQ(partial.count(InputChannel::Control), 0u);
    CHECK_EQ(partial.count(InputChannel::UnreliableInput), 0u);
    gated.tick(1000 + InputTransport::kMetadataSettleUs);
    CHECK_EQ(partial.count(InputChannel::Control), 1u);
    CHECK_EQ(partial.count(InputChannel::UnreliableInput), 1u);

    // Legacy metadata is sent once the message handshake completes, before video is flowing.
    InputTransportConfig legacy_cfg;
    legacy_cfg.modern = false;
    legacy_cfg.version = 10;
    FakeSend legacy_fake;
    InputTransport legacy(legacy_cfg,
                          [&](InputChannel ch, const uint8_t *d, size_t n) { return legacy_fake(ch, d, n); });
    legacy.set_input(pads, 1);
    legacy.set_ready(true, channel_set(true, true, false, false), false);
    legacy.tick(4000);
    CHECK_EQ(legacy_fake.count(InputChannel::Input), 1u);
    CHECK_EQ(legacy_fake.count(InputChannel::Control), 0u);
    CHECK(legacy.metadata_sent());
    legacy.set_ready(true, channel_set(true, true, false, false), true);
    legacy.tick(5000);
    CHECK_EQ(legacy_fake.count(InputChannel::Control), 1u);
    CHECK_EQ(legacy_fake.count(InputChannel::Input), 2u);
}

static void test_datachannel_send_queued_and_backpressure_semantics() {
    // Queued sends are accepted only when libdatachannel itself queues them (send false with
    // bufferedAmount > 0); an already queued backlog defers new messages without a byte threshold.
    CHECK(datachannel_send_accepted(true, true, false, 0));
    CHECK(datachannel_send_accepted(false, true, false, 64));
    CHECK(!datachannel_send_accepted(false, true, false, 0));
    CHECK(!datachannel_send_accepted(false, true, true, 64));
    CHECK(!datachannel_send_accepted(false, false, false, 64));

    struct FakeChannel {
        bool open = true;
        bool send_result = true;
        bool throw_on_send = false;
        size_t buffered = 0;
        size_t queued_on_send = 0;
        int sends = 0;
        bool isOpen() const { return open; }
        size_t bufferedAmount() const { return buffered; }
        bool send(std::string) { return deliver(); }
        bool send(std::vector<uint8_t>) { return deliver(); }
        bool deliver() {
            sends++;
            if (throw_on_send) throw std::runtime_error("channel closed");
            if (!send_result) buffered += queued_on_send;
            return send_result;
        }
    };
    auto send_to = [](InputChannel channel, FakeChannel &channel_obj, size_t size) {
        std::vector<uint8_t> payload(size, 0x5a);
        return send_input_channel_message(
            channel, channel_obj, payload.data(), payload.size(),
            [](const uint8_t *d, size_t n) { return std::string(reinterpret_cast<const char *>(d), n); },
            [](const uint8_t *d, size_t n) { return std::vector<uint8_t>(d, d + n); });
    };
    const InputChannel all[] = {InputChannel::Control, InputChannel::Input, InputChannel::ReliableInput,
                                InputChannel::UnreliableInput};
    for (InputChannel ch : all) {
        // No byte-size gate: a 2 KiB message is handed directly when the channel has no backlog.
        FakeChannel accepted;
        CHECK(send_to(ch, accepted, 2048) == InputSendDisposition::Accepted);
        CHECK_EQ(accepted.sends, 1);

        // libdatachannel queued this message because SCTP backpressured: accepted as Queued.
        FakeChannel queued;
        queued.send_result = false;
        queued.queued_on_send = 128;
        CHECK(send_to(ch, queued, 64) == InputSendDisposition::Queued);
        CHECK_EQ(queued.sends, 1);
        CHECK_EQ(queued.buffered, size_t(128));

        // Any existing queued backlog, even 1 byte, defers without handing another message.
        FakeChannel backlog_small;
        backlog_small.buffered = 1;
        CHECK(send_to(ch, backlog_small, 64) == InputSendDisposition::Backpressured);
        CHECK_EQ(backlog_small.sends, 0);

        FakeChannel backlog_large;
        backlog_large.buffered = 1024 * 1024;
        CHECK(send_to(ch, backlog_large, 64) == InputSendDisposition::Backpressured);
        CHECK_EQ(backlog_large.sends, 0);

        FakeChannel dropped;
        dropped.send_result = false;
        dropped.queued_on_send = 0;
        CHECK(send_to(ch, dropped, 64) == InputSendDisposition::Closed);
        CHECK_EQ(dropped.sends, 1);

        FakeChannel closed;
        closed.open = false;
        closed.buffered = 1024 * 1024;
        CHECK(send_to(ch, closed, 64) == InputSendDisposition::Closed);
        CHECK_EQ(closed.sends, 0);

        FakeChannel throwing;
        throwing.throw_on_send = true;
        CHECK(send_to(ch, throwing, 64) == InputSendDisposition::Closed);
        CHECK_EQ(throwing.sends, 1);
    }

    // A queued V2 gameplay send enters backpressure: repeated changes stay coalesced while the
    // local queue is non-empty, recovery sends the latest state once, and an ack clears it.
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;
    size_t unreliable_buffered = 0;
    bool stalled = false;
    std::vector<std::vector<uint8_t>> frames;
    auto send = [&](InputChannel ch, const uint8_t *d, size_t n) {
        if (ch != InputChannel::UnreliableInput) return InputSendDisposition::Accepted;
        if (unreliable_buffered > 0) return InputSendDisposition::Backpressured;
        frames.emplace_back(d, d + n);
        if (stalled) {
            unreliable_buffered = n;
            return InputSendDisposition::Queued;
        }
        return InputSendDisposition::Accepted;
    };
    InputTransport transport(cfg, send);
    GamepadState pads[4] = {};
    transport.set_input(pads, 1);
    transport.set_ready(true, all_channels());
    transport.tick(1000);
    const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
    transport.tick(t0);
    CHECK_EQ(frames.size(), 1u);
    CHECK(transport.acknowledge(1u, t0 + 1000));
    CHECK_EQ(transport.stats().queued_sends, uint64_t(0));

    stalled = true;
    pads[0] = pad_with_buttons(GamepadButton::kA);
    pads[0].lx = 1000;
    const int64_t press_at = t0 + 100000;
    transport.set_input(pads, 1, press_at);
    transport.tick(press_at);
    CHECK_EQ(frames.size(), 2u);
    CHECK_EQ(transport.stats().queued_sends, uint64_t(1));
    CHECK_EQ(transport.stats().reports_sent, uint64_t(2));
    CHECK_EQ(transport.next_wake_us(press_at), press_at + InputTransport::kBackpressureRetryUs);

    // Release and further analog motion while the queued channel is stalled: no new frame is
    // handed to the channel, and retry polling does not build stale analog frames.
    pads[0] = GamepadState{};
    pads[0].lx = 2000;
    transport.set_input(pads, 1, press_at + 1000);
    transport.tick(press_at + 1000);
    pads[0].lx = 3000;
    transport.set_input(pads, 1, press_at + 2000);
    CHECK_EQ(frames.size(), 2u);
    CHECK(transport.stats().stale_states_dropped >= 1u);
    const int64_t poll1 = transport.next_wake_us(press_at);
    CHECK_EQ(poll1, press_at + InputTransport::kBackpressureRetryUs);
    transport.tick(poll1);
    CHECK_EQ(frames.size(), 2u);
    CHECK(transport.stats().backpressure_skips >= 1u);
    CHECK_EQ(transport.next_wake_us(poll1), poll1 + InputTransport::kBackpressureRetryUs);

    // A writable notification bypasses the scheduled backpressure retry, then the queued release
    // drains at the edge interval with cumulative transitions and newest analog state.
    stalled = false;
    unreliable_buffered = 0;
    transport.note_channel_writable();
    const int64_t recover = poll1 + 1;
    transport.tick(recover);
    CHECK_EQ(frames.size(), 3u);
    CHECK_EQ(transport.next_wake_us(recover), recover + InputTransport::kEdgeDrainIntervalUs);
    transport.tick(recover + InputTransport::kEdgeDrainIntervalUs);
    CHECK_EQ(frames.size(), 4u);
    const auto recovered = frames.back();
    CHECK_EQ(rd32(recovered, 14), 3u);
    CHECK_EQ(recovered[20 + 12], uint8_t(2));  // A press+release
    CHECK_EQ(static_cast<int16_t>(rd16(recovered, 40)), int16_t(3000));
    CHECK_EQ(rd32(recovered, 48), uint32_t((1u << 18) | (1u << 19)));
    CHECK(transport.acknowledge(3u, recover + InputTransport::kEdgeDrainIntervalUs + 1000));
    CHECK(!transport.modern_pending_unacked());
    const int64_t settle_at = recover + InputTransport::kEdgeDrainIntervalUs + InputTransport::kPhysicalitySettleUs;
    CHECK_EQ(transport.next_wake_us(recover + InputTransport::kEdgeDrainIntervalUs + 1000), settle_at);
    transport.tick(settle_at);
    CHECK_EQ(frames.size(), 5u);
    const auto settled = frames.back();
    CHECK_EQ(rd32(settled, 14), 4u);
    CHECK_EQ(static_cast<int16_t>(rd16(settled, 40)), int16_t(3000));
    CHECK_EQ(rd32(settled, 48), uint32_t(0));
    CHECK(transport.acknowledge(4u, settle_at + 1000));
    CHECK_EQ(transport.next_wake_us(settle_at + 1000), keepalive_wake(settle_at));
    transport.tick(keepalive_wake(settle_at) - 1);
    CHECK_EQ(frames.size(), 5u);  // no stale replay or duplicate before the keepalive
}

static void test_input_latency_metrics_and_send_failures() {
    CHECK(datachannel_send_accepted(true, true, false, 0));
    CHECK(datachannel_send_accepted(false, true, false, 64));
    CHECK(!datachannel_send_accepted(false, true, false, 0));
    CHECK(!datachannel_send_accepted(false, true, true, 64));
    CHECK(!datachannel_send_accepted(false, false, false, 0));

    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;

    // Sample->send delay measures capture wait; ack RTT is measured from the accepted send and
    // spikes are counted at the documented thresholds.
    {
        FakeSend fake;
        InputTransport transport(cfg,
                                 [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(100000);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 0u);
        transport.tick(100000 + InputTransport::kMetadataSettleUs);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
        CHECK_EQ(transport.stats().last_sample_to_send_us, int64_t(-1));
        CHECK(transport.acknowledge(1u, 100000 + InputTransport::kMetadataSettleUs +
                                            InputTransport::kAckRttSpikeThresholdUs));
        CHECK_EQ(transport.stats().last_ack_frame_id, 1u);
        CHECK_EQ(transport.stats().last_ack_rtt_us, InputTransport::kAckRttSpikeThresholdUs);
        CHECK_EQ(transport.stats().max_ack_rtt_us, InputTransport::kAckRttSpikeThresholdUs);
        CHECK_EQ(transport.stats().ack_rtt_spikes, uint64_t(1));

        pads[0] = pad_with_buttons(GamepadButton::kA);
        transport.set_input(pads, 1, 2000000);
        transport.tick(2018000);
        CHECK(transport.modern_pending_unacked());
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
        CHECK_EQ(transport.stats().last_sample_to_send_us, int64_t(18000));
        CHECK_EQ(transport.stats().max_sample_to_send_us, int64_t(18000));
        CHECK_EQ(transport.stats().sample_send_spikes, uint64_t(0));
        CHECK(transport.acknowledge(2u, 2018000 + 5000));
        CHECK_EQ(transport.stats().last_ack_rtt_us, int64_t(5000));
        CHECK_EQ(transport.stats().max_ack_rtt_us, InputTransport::kAckRttSpikeThresholdUs);
        CHECK_EQ(transport.stats().ack_rtt_spikes, uint64_t(1));

        pads[0] = pad_with_buttons(GamepadButton::kB);
        transport.set_input(pads, 1, 3000000);
        transport.tick(3068000);
        CHECK_EQ(transport.stats().last_sample_to_send_us, int64_t(68000));
        CHECK_EQ(transport.stats().max_sample_to_send_us, int64_t(68000));
        CHECK_EQ(transport.stats().sample_send_spikes, uint64_t(1));
    }

    // Closed send results are never treated as accepted and retry at the closed interval.
    {
        FakeSend fake;
        fake.control = InputSendDisposition::Closed;
        InputTransport transport(cfg,
                                 [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        CHECK_EQ(fake.count(InputChannel::Control), 0u);
        CHECK_EQ(fake.count(InputChannel::ReliableInput), 1u);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 0u);
        CHECK_EQ(transport.next_wake_us(1000), 1000 + InputTransport::kMetadataSettleUs);
        transport.tick(1000 + InputTransport::kMetadataSettleUs);
        CHECK_EQ(fake.count(InputChannel::Control), 0u);
        CHECK_EQ(transport.next_wake_us(1000 + InputTransport::kMetadataSettleUs),
                 1000 + InputTransport::kMetadataSettleUs + InputTransport::kClosedRetryUs);
        fake.control = InputSendDisposition::Accepted;
        transport.tick(1000 + InputTransport::kMetadataSettleUs + InputTransport::kClosedRetryUs);
        CHECK_EQ(fake.count(InputChannel::Control), 1u);
        CHECK_EQ(fake.count(InputChannel::ReliableInput), 1u);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
    }
    {
        FakeSend fake;
        fake.reliable = InputSendDisposition::Closed;
        InputTransport transport(cfg,
                                 [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        CHECK_EQ(fake.count(InputChannel::Control), 0u);
        CHECK_EQ(fake.count(InputChannel::ReliableInput), 0u);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 0u);
        CHECK_EQ(transport.next_wake_us(1000), 1000 + InputTransport::kClosedRetryUs);
        fake.reliable = InputSendDisposition::Accepted;
        transport.tick(1000 + InputTransport::kClosedRetryUs);
        CHECK_EQ(fake.count(InputChannel::Control), 0u);
        CHECK_EQ(fake.count(InputChannel::ReliableInput), 1u);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 0u);
        transport.tick(1000 + InputTransport::kClosedRetryUs + InputTransport::kMetadataSettleUs);
        CHECK_EQ(fake.count(InputChannel::Control), 1u);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
    }
    {
        FakeSend fake;
        InputTransport transport(cfg,
                                 [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(100000);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 0u);
        transport.tick(100000 + InputTransport::kMetadataSettleUs);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
        CHECK(transport.acknowledge(1u));
        pads[0] = pad_with_buttons(GamepadButton::kA);
        transport.set_input(pads, 1, 2000000);
        fake.unreliable = InputSendDisposition::Closed;
        transport.tick(2000000);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
        CHECK(transport.modern_pending_unacked());
        CHECK_EQ(transport.stats().reports_sent, uint64_t(1));
        CHECK_EQ(transport.next_wake_us(2000000), 2000000 + InputTransport::kClosedRetryUs);
        fake.unreliable = InputSendDisposition::Accepted;
        transport.tick(2000000 + InputTransport::kClosedRetryUs);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
        CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 2u);
        CHECK_EQ(transport.stats().reports_sent, uint64_t(2));
        CHECK_EQ(transport.stats().retransmits, uint64_t(0));
    }
    {
        InputTransportConfig legacy_cfg;
        legacy_cfg.modern = false;
        legacy_cfg.version = 10;
        FakeSend fake;
        fake.input = InputSendDisposition::Closed;
        InputTransport transport(legacy_cfg,
                                 [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        CHECK_EQ(fake.count(InputChannel::Control), 0u);
        CHECK_EQ(fake.count(InputChannel::Input), 0u);
        CHECK_EQ(transport.next_wake_us(1000), 1000 + InputTransport::kClosedRetryUs);
        fake.input = InputSendDisposition::Accepted;
        transport.tick(1000 + InputTransport::kClosedRetryUs);
        CHECK_EQ(fake.count(InputChannel::Input), 2u);  // metadata + initial report
        pads[0] = pad_with_buttons(GamepadButton::kA);
        transport.set_input(pads, 1, 2000000);
        fake.input = InputSendDisposition::Closed;
        transport.tick(2000000);
        CHECK_EQ(fake.count(InputChannel::Input), 2u);
        CHECK_EQ(transport.next_wake_us(2000000), 2000000 + InputTransport::kClosedRetryUs);
        fake.input = InputSendDisposition::Accepted;
        transport.tick(2000000 + InputTransport::kClosedRetryUs);
        CHECK_EQ(fake.count(InputChannel::Input), 3u);
        CHECK_EQ(rd16(fake.last(InputChannel::Input), 16), uint16_t(GamepadButton::kA));
        CHECK_EQ(transport.stats().last_sample_to_send_us, int64_t(50000));
    }
}

static application::QueuedInputSample queued_sample(uint16_t buttons, uint8_t mask, int16_t lx, int64_t captured_us) {
    application::QueuedInputSample sample;
    sample.mask = mask;
    sample.captured_us = captured_us;
    for (int i = 0; i < 4; i++) {
        if (mask & (1u << i)) sample.pads[i] = pad_with_buttons(buttons);
    }
    sample.pads[0].lx = lx;
    return sample;
}

static void test_queued_input_overflow() {
    using application::enqueue_queued_input_sample;
    using application::InputEnqueueResult;
    using application::merge_adjacent_duplicate_edges;
    using application::same_queued_input_edges;
    using QueuedInputSample = application::QueuedInputSample;

    // Tail coalescing keeps the earliest capture timestamp and the newest analog state.
    std::deque<QueuedInputSample> q;
    CHECK_EQ(enqueue_queued_input_sample(q, queued_sample(GamepadButton::kA, 1, 100, 1000)), InputEnqueueResult::Enqueued);
    CHECK_EQ(enqueue_queued_input_sample(q, queued_sample(GamepadButton::kA, 1, 900, 2000)),
             InputEnqueueResult::ReplacedTail);
    CHECK_EQ(q.size(), 1u);
    CHECK_EQ(q.back().captured_us, int64_t(1000));
    CHECK_EQ(q.back().pads[0].lx, 900);

    // A different button edge or mask is not coalesced into the tail.
    CHECK_EQ(enqueue_queued_input_sample(q, queued_sample(GamepadButton::kA | GamepadButton::kB, 1, 0, 3000)),
             InputEnqueueResult::Enqueued);
    CHECK_EQ(q.size(), 2u);
    CHECK(!same_queued_input_edges(q[0], q[1]));
    CHECK(same_queued_input_edges(q[0], queued_sample(GamepadButton::kA, 1, -123, 9999)));

    // Manual adjacent duplicates merge in place, preserving the earlier timestamp.
    std::deque<QueuedInputSample> manual;
    manual.push_back(queued_sample(GamepadButton::kA, 1, 10, 111));
    manual.push_back(queued_sample(GamepadButton::kA, 1, 20, 222));
    CHECK(merge_adjacent_duplicate_edges(manual));
    CHECK_EQ(manual.size(), 1u);
    CHECK_EQ(manual[0].captured_us, int64_t(111));
    CHECK_EQ(manual[0].pads[0].lx, 20);
    CHECK(!merge_adjacent_duplicate_edges(manual));

    // Under soft cap, distinct edges grow toward the hard cap without dropping transitions.
    q.clear();
    const uint16_t edges[] = {GamepadButton::kA, GamepadButton::kB, GamepadButton::kX, GamepadButton::kY};
    for (size_t i = 0; i < 4; i++) {
        CHECK_EQ(enqueue_queued_input_sample(q, queued_sample(edges[i], 1, 0, 100 + static_cast<int64_t>(i) * 10), 2, 4),
                 InputEnqueueResult::Enqueued);
    }
    CHECK_EQ(q.size(), 4u);
    for (size_t i = 0; i < 4; i++) CHECK_EQ(q[i].pads[0].buttons, edges[i]);

    // At the hard cap, true edges use the documented bounded policy: drop the oldest edge.
    const int64_t before = q.front().captured_us;
    CHECK_EQ(enqueue_queued_input_sample(q, queued_sample(GamepadButton::kUp, 1, 0, 200), 2, 4),
             InputEnqueueResult::DroppedOldestEdge);
    CHECK_EQ(q.size(), 4u);
    CHECK(q.front().captured_us != before);
    CHECK_EQ(q.front().pads[0].buttons, uint16_t(edges[1]));
    CHECK_EQ(q.back().pads[0].buttons, uint16_t(GamepadButton::kUp));

    // When soft == hard, adjacent duplicates are compacted before dropping.
    std::deque<QueuedInputSample> compact;
    compact.push_back(queued_sample(GamepadButton::kA, 1, 1, 1));
    compact.push_back(queued_sample(GamepadButton::kA, 1, 2, 2));
    compact.push_back(queued_sample(GamepadButton::kB, 1, 3, 3));
    CHECK_EQ(compact.size(), 3u);
    CHECK_EQ(enqueue_queued_input_sample(compact, queued_sample(GamepadButton::kUp, 1, 4, 4), 3, 1),
             InputEnqueueResult::Enqueued);
    CHECK_EQ(compact.size(), 3u);
    CHECK_EQ(compact[0].pads[0].buttons, uint16_t(GamepadButton::kA));
    CHECK_EQ(compact[1].pads[0].buttons, uint16_t(GamepadButton::kB));
    CHECK_EQ(compact[2].pads[0].buttons, uint16_t(GamepadButton::kUp));

    // A mask-only transition is a distinct edge and survives overflow.
    std::deque<QueuedInputSample> masks;
    enqueue_queued_input_sample(masks, queued_sample(GamepadButton::kA, 1, 0, 1), 1, 2);
    enqueue_queued_input_sample(masks, queued_sample(GamepadButton::kA, 3, 0, 2), 1, 2);
    CHECK_EQ(masks.size(), 2u);
    CHECK(!same_queued_input_edges(masks[0], masks[1]));

    // Trigger press/release edges survive wake batching, while analog changes while held
    // still coalesce to the newest sample.
    std::deque<QueuedInputSample> triggers;
    auto trigger_down = queued_sample(0, 1, 0, 1);
    trigger_down.pads[0].rt = 30000;
    auto trigger_up = queued_sample(0, 1, 0, 2);
    CHECK_EQ(enqueue_queued_input_sample(triggers, trigger_down, 4, 8), InputEnqueueResult::Enqueued);
    CHECK_EQ(enqueue_queued_input_sample(triggers, trigger_up, 4, 8), InputEnqueueResult::Enqueued);
    CHECK_EQ(triggers.size(), 2u);
    std::deque<QueuedInputSample> held_trigger;
    CHECK_EQ(enqueue_queued_input_sample(held_trigger, trigger_down, 4, 8), InputEnqueueResult::Enqueued);
    trigger_down.pads[0].rt = 12000;
    trigger_down.captured_us = 3;
    CHECK_EQ(enqueue_queued_input_sample(held_trigger, trigger_down, 4, 8), InputEnqueueResult::ReplacedTail);
    CHECK_EQ(held_trigger.size(), 1u);
    CHECK_EQ(held_trigger[0].pads[0].rt, uint16_t(12000));
    CHECK_EQ(held_trigger[0].captured_us, int64_t(1));
}

static void test_legacy_edge_queue() {
    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = false;
    cfg.version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    transport.set_input(pads, 1);
    transport.set_ready(true, channel_set(true, true, false, false));
    transport.tick(100000);
    CHECK_EQ(fake.count(InputChannel::Input), 2u);  // metadata + initial state

    // A quick press and release arriving before the next transport wake both go out in order
    // on that wake instead of collapsing to neutral or waiting on a dwell timer.
    pads[0] = pad_with_buttons(GamepadButton::kA);
    transport.set_input(pads, 1, 110000);
    pads[0] = GamepadState{};
    transport.set_input(pads, 1, 120000);
    transport.tick(200000);
    CHECK_EQ(fake.count(InputChannel::Input), 4u);
    const auto reports = input_reports(fake);
    CHECK_EQ(reports.size(), 4u);
    CHECK_EQ(rd16(reports[2], 16), uint16_t(GamepadButton::kA));
    CHECK_EQ(rd16(reports[3], 16), uint16_t(0));
    CHECK_EQ(transport.next_wake_us(200000), keepalive_wake(200000));

    // Untouched ticks stay quiet; no duplicate reports or heartbeat.
    transport.tick(208000);
    CHECK_EQ(fake.count(InputChannel::Input), 4u);

    // Analog-only updates between wakes still coalesce to the newest snapshot.
    pads[0].lx = 5000;
    transport.set_input(pads, 1, 210000);
    pads[0].lx = 6000;
    transport.set_input(pads, 1, 211000);
    transport.tick(300000);
    CHECK_EQ(fake.count(InputChannel::Input), 5u);
    CHECK_EQ(static_cast<int16_t>(rd16(fake.last(InputChannel::Input), 18)), int16_t(6000));
    CHECK_EQ(transport.next_wake_us(300000), keepalive_wake(300000));
}

static void test_legacy_event_driven_bursts() {
    // 6x press/release burst on one pad queued before a wake: every edge goes out immediately
    // in arrival order with no edge dwell or per-release timer.
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = false;
        cfg.version = 10;
        InputTransport transport(cfg,
                                 [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, channel_set(true, true, false, false));
        transport.tick(100000);
        const size_t base = fake.count(InputChannel::Input);
        CHECK_EQ(base, 2u);
        for (int i = 0; i < 6; i++) {
            pads[0] = pad_with_buttons(GamepadButton::kLB);
            transport.set_input(pads, 1, 100001 + i * 2);
            pads[0] = GamepadState{};
            transport.set_input(pads, 1, 100002 + i * 2);
        }
        transport.tick(100002);
        CHECK_EQ(fake.count(InputChannel::Input), base + 12u);
        const auto reports = input_reports(fake);
        const uint16_t expected[12] = {GamepadButton::kLB, 0, GamepadButton::kLB, 0,
                                       GamepadButton::kLB, 0, GamepadButton::kLB, 0,
                                       GamepadButton::kLB, 0, GamepadButton::kLB, 0};
        for (int i = 0; i < 12; i++)
            CHECK_EQ(rd16(reports[base + i], 16), uint16_t(expected[i]));
        CHECK_EQ(rd32(reports.back(), 2), uint32_t(base + 12u));
        CHECK_EQ(transport.next_wake_us(100002), keepalive_wake(100002));
    }

    // 6x press/release burst on four physical pads: ordered multi-pad snapshots keep every
    // changed slot (up to four) and release edges in arrival order.
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = false;
        cfg.version = 10;
        InputTransport transport(cfg,
                                 [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 0xF);
        transport.set_ready(true, channel_set(true, true, false, false));
        transport.tick(100000);
        const size_t base = fake.count(InputChannel::Input);
        CHECK_EQ(base, 2u);  // metadata + initial four-pad state
        CHECK_EQ(fake.last(InputChannel::Input).size(), 14u + 1u + 4u * 23u);

        const uint16_t buttons[4] = {GamepadButton::kA, GamepadButton::kB, GamepadButton::kX,
                                     GamepadButton::kY};
        for (int tap = 0; tap < 6; tap++) {
            for (int i = 0; i < 4; i++) pads[i] = pad_with_buttons(buttons[i]);
            transport.set_input(pads, 0xF, 100001 + tap * 2);
            for (int i = 0; i < 4; i++) pads[i] = GamepadState{};
            transport.set_input(pads, 0xF, 100002 + tap * 2);
        }
        transport.tick(100002);
        CHECK_EQ(fake.count(InputChannel::Input), base + 12u);
        const auto reports = input_reports(fake);
        for (size_t i = 0; i < 12; i++) {
            const auto &report = reports[base + i];
            CHECK_EQ(report.size(), 14u + 1u + 4u * 23u);
            CHECK_EQ(report[14], uint8_t(4));
            for (int pad = 0; pad < 4; pad++) {
                const size_t off = 15u + static_cast<size_t>(pad) * 23u;
                CHECK_EQ(report[off], static_cast<uint8_t>(pad));
                const uint16_t expect = (i % 2 == 0) ? buttons[pad] : uint16_t(0);
                CHECK_EQ(rd16(report, off + 1), expect);
            }
        }
        CHECK_EQ(transport.next_wake_us(100002), keepalive_wake(100002));
    }

    // Two pads with interleaved edges: each report includes only the changed slot in order.
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = false;
        cfg.version = 10;
        InputTransport transport(cfg,
                                 [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 0x3);
        transport.set_ready(true, channel_set(true, true, false, false));
        transport.tick(100000);
        const size_t base = fake.count(InputChannel::Input);
        pads[0] = pad_with_buttons(GamepadButton::kA);
        transport.set_input(pads, 0x3, 100001);
        pads[1] = pad_with_buttons(GamepadButton::kB);
        transport.set_input(pads, 0x3, 100002);
        pads[0] = GamepadState{};
        transport.set_input(pads, 0x3, 100003);
        pads[1] = GamepadState{};
        transport.set_input(pads, 0x3, 100004);
        transport.tick(100004);
        CHECK_EQ(fake.count(InputChannel::Input), base + 4u);
        const auto reports = input_reports(fake);
        const uint8_t indices[4] = {0, 1, 0, 1};
        const uint16_t expected[4] = {GamepadButton::kA, GamepadButton::kB, 0, 0};
        for (size_t i = 0; i < 4; i++) {
            const auto &report = reports[base + i];
            CHECK_EQ(report[14], uint8_t(1));
            CHECK_EQ(report[15], indices[i]);
            CHECK_EQ(rd16(report, 16), uint16_t(expected[i]));
        }
        CHECK_EQ(transport.next_wake_us(100004), keepalive_wake(100004));
    }
}

static void test_legacy_closed_retry_preserves_ordered_edges() {
    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = false;
    cfg.version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    transport.set_input(pads, 1);
    transport.set_ready(true, channel_set(true, true, false, false));
    transport.tick(100000);
    const size_t base = fake.count(InputChannel::Input);
    CHECK_EQ(base, 2u);
    CHECK_EQ(fake.count(InputChannel::Control), 1u);

    // A closed channel holds the pending ordered snapshots and retries the same front edge.
    fake.input = InputSendDisposition::Closed;
    pads[0] = pad_with_buttons(GamepadButton::kA);
    transport.set_input(pads, 1, 200000);
    transport.tick(200000);
    CHECK_EQ(fake.count(InputChannel::Input), base);
    CHECK_EQ(transport.next_wake_us(200000), 200000 + InputTransport::kClosedRetryUs);

    // Later edges queue behind it in arrival order; same-edge analog updates coalesce to the
    // newest snapshot without reordering discrete edges.
    pads[0] = GamepadState{};
    transport.set_input(pads, 1, 201000);
    pads[0] = pad_with_buttons(GamepadButton::kB);
    transport.set_input(pads, 1, 202000);
    pads[0].lx = 3000;
    transport.set_input(pads, 1, 203000);
    pads[0] = GamepadState{};
    transport.set_input(pads, 1, 204000);

    transport.tick(200000 + InputTransport::kClosedRetryUs);
    CHECK_EQ(fake.count(InputChannel::Input), base);
    CHECK_EQ(transport.next_wake_us(200000 + InputTransport::kClosedRetryUs),
             200000 + 2 * InputTransport::kClosedRetryUs);

    fake.input = InputSendDisposition::Accepted;
    const int64_t retry = transport.next_wake_us(200000 + InputTransport::kClosedRetryUs);
    transport.tick(retry);
    CHECK_EQ(fake.count(InputChannel::Input), base + 4u);
    const auto reports = input_reports(fake);
    CHECK_EQ(rd16(reports[base + 0], 16), uint16_t(GamepadButton::kA));
    CHECK_EQ(rd16(reports[base + 1], 16), uint16_t(0));
    CHECK_EQ(rd16(reports[base + 2], 16), uint16_t(GamepadButton::kB));
    CHECK_EQ(static_cast<int16_t>(rd16(reports[base + 2], 18)), int16_t(3000));
    CHECK_EQ(rd16(reports[base + 3], 16), uint16_t(0));
    CHECK_EQ(transport.next_wake_us(retry), keepalive_wake(retry));
    transport.tick(keepalive_wake(retry) - 1);
    CHECK_EQ(fake.count(InputChannel::Input), base + 4u);  // no stale replay or duplicate
}

static void test_legacy_queue_bound_preserves_latest_edges() {
    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = false;
    cfg.version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    transport.set_input(pads, 1);
    transport.set_ready(true, channel_set(true, true, false, false));
    transport.tick(100000);
    const size_t base = fake.count(InputChannel::Input);
    CHECK_EQ(base, 2u);

    // 80 alternating taps exceed the hard legacy queue cap of 64; the oldest 16 are dropped and
    // the newest 64 edges remain in order, ending at the latest state. Closed-channel retry adds
    // no unbounded history and recovery drains only the bounded ordered queue.
    fake.input = InputSendDisposition::Closed;
    for (int i = 0; i < 80; i++) {
        pads[0] = pad_with_buttons((i % 2 == 0) ? GamepadButton::kDown : 0);
        transport.set_input(pads, 1, 100001 + i);
    }
    transport.tick(100080);
    CHECK_EQ(fake.count(InputChannel::Input), base);
    const int64_t retry = transport.next_wake_us(100080);
    CHECK_EQ(retry, 100080 + InputTransport::kClosedRetryUs);
    fake.input = InputSendDisposition::Accepted;
    transport.tick(retry);
    CHECK_EQ(fake.count(InputChannel::Input), base + 64u);
    const auto reports = input_reports(fake);
    for (size_t k = 0; k < 64; k++) {
        const int i = 16 + static_cast<int>(k);
        const uint16_t expect = (i % 2 == 0) ? GamepadButton::kDown : uint16_t(0);
        CHECK_EQ(rd16(reports[base + k], 16), expect);
    }
    CHECK_EQ(transport.next_wake_us(retry), keepalive_wake(retry));
    transport.tick(keepalive_wake(retry) - 1);
    CHECK_EQ(fake.count(InputChannel::Input), base + 64u);  // history is bounded, no hidden backlog
}

static void test_repeated_dpad_edges_and_remote_pad() {
    // Every supported evdev layout maps hat/digital D-pad releases and presses to the same
    // wire buttons instead of merging repeated presses during edge extraction.
    const evdev::ButtonLayout layouts[] = {evdev::ButtonLayout::Standard, evdev::ButtonLayout::XInput,
                                           evdev::ButtonLayout::GenericHid,
                                           evdev::ButtonLayout::LegacyPlayStation};
    for (evdev::ButtonLayout layout : layouts) {
        evdev::ButtonBits hat_down;
        hat_down.hat_y = 1;
        evdev::ButtonBits hat_up;
        hat_up.hat_y = -1;
        CHECK_EQ(evdev::map_buttons(hat_down, layout), uint16_t(GamepadButton::kDown));
        CHECK_EQ(evdev::map_buttons(hat_up, layout), uint16_t(GamepadButton::kUp));
        evdev::ButtonBits key_down;
        key_down.dpad_down = true;
        evdev::ButtonBits key_up;
        key_up.dpad_up = true;
        CHECK_EQ(evdev::map_buttons(key_down, layout), uint16_t(GamepadButton::kDown));
        CHECK_EQ(evdev::map_buttons(key_up, layout), uint16_t(GamepadButton::kUp));
    }

    application::ControllerInputState state;
    state.update_pad(0, GamepadState{}, true, "Pad", false);
    int down_actions = 0, up_actions = 0;
    for (int i = 0; i < 3; i++) {
        const auto down = state.update_pad(0, pad_with_buttons(GamepadButton::kDown), true, "Pad", false);
        for (UiAction a : down.ui_actions) {
            CHECK(a == UiAction::Down);
            down_actions++;
        }
        const auto release = state.update_pad(0, GamepadState{}, true, "Pad", false);
        CHECK(release.ui_actions.empty());
    }
    for (int i = 0; i < 3; i++) {
        const auto up = state.update_pad(0, pad_with_buttons(GamepadButton::kUp), true, "Pad", false);
        for (UiAction a : up.ui_actions) {
            CHECK(a == UiAction::Up);
            up_actions++;
        }
        const auto release = state.update_pad(0, GamepadState{}, true, "Pad", false);
        CHECK(release.ui_actions.empty());
    }
    CHECK_EQ(down_actions, 3);
    CHECK_EQ(up_actions, 3);

    // Real remote key edges pass through immediately: rapid repeated presses keep their
    // release gaps, and an opposite direction cannot overlap a deferred pending release.
    application::RemotePad remote;
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(remote.key_down(GamepadButton::kDown), uint16_t(GamepadButton::kDown));
        CHECK_EQ(remote.key_up(GamepadButton::kDown), uint16_t(0));
    }
    CHECK_EQ(remote.key_down(GamepadButton::kDown), uint16_t(GamepadButton::kDown));
    CHECK_EQ(remote.key_up(GamepadButton::kDown), uint16_t(0));
    CHECK_EQ(remote.key_down(GamepadButton::kUp), uint16_t(GamepadButton::kUp));
    CHECK_EQ(remote.key_up(GamepadButton::kUp), uint16_t(0));

    // One-shot virtual taps hold briefly, then flush; a new key edge clears any pending tap
    // before pressing so opposite directions never appear together.
    uint16_t buttons = 0;
    const int64_t tap_at = 1000000;
    CHECK_EQ(remote.tap(GamepadButton::kDown, tap_at), uint16_t(GamepadButton::kDown));
    CHECK(remote.pending());
    CHECK(!remote.flush(tap_at + application::RemotePad::kTapHoldUs - 1, buttons));
    CHECK_EQ(remote.key_down(GamepadButton::kUp), uint16_t(GamepadButton::kUp));
    CHECK(!remote.pending());
    CHECK_EQ(remote.buttons(), uint16_t(GamepadButton::kUp));
    CHECK_EQ(remote.key_up(GamepadButton::kUp), uint16_t(0));
    remote.clear();

    CHECK_EQ(remote.tap(GamepadButton::kLeft, tap_at), uint16_t(GamepadButton::kLeft));
    CHECK(remote.pending());
    CHECK_EQ(remote.release_remaining_ms(tap_at), int64_t(150));
    CHECK_EQ(remote.release_remaining_ms(tap_at + 50000), int64_t(100));
    CHECK_EQ(remote.release_remaining_ms(tap_at + 149001), int64_t(1));
    CHECK_EQ(remote.release_remaining_ms(tap_at + 150000), int64_t(0));
    CHECK(remote.flush(tap_at + application::RemotePad::kTapHoldUs, buttons));
    CHECK_EQ(buttons, uint16_t(0));
    CHECK(!remote.pending());
    CHECK_EQ(remote.release_remaining_ms(tap_at + 150000), int64_t(-1));

    // Router preserves every rapid D-pad tap in order for the main thread and reports queued
    // actions so the wait loop can drain them immediately.
    ControllerInputRouter router;
    CHECK(!router.has_ui_actions());
    router.update_pad(0, GamepadState{}, true, "Pad", false);
    CHECK(!router.has_ui_actions());
    router.update_pad(0, pad_with_buttons(GamepadButton::kDown), true, "Pad", false);
    router.update_pad(0, GamepadState{}, true, "Pad", false);
    router.update_pad(0, pad_with_buttons(GamepadButton::kDown), true, "Pad", false);
    router.update_pad(0, GamepadState{}, true, "Pad", false);
    router.update_pad(0, pad_with_buttons(GamepadButton::kDown), true, "Pad", false);
    router.update_pad(0, GamepadState{}, true, "Pad", false);
    CHECK(router.has_ui_actions());
    auto actions = router.take_ui_actions();
    CHECK_EQ(actions.size(), 3u);
    for (UiAction a : actions) CHECK(a == UiAction::Down);
    CHECK(!router.has_ui_actions());
    CHECK(router.take_ui_actions().empty());
    router.update_pad(0, pad_with_buttons(GamepadButton::kUp), true, "Pad", false);
    router.update_pad(0, GamepadState{}, true, "Pad", false);
    actions = router.take_ui_actions();
    CHECK_EQ(actions.size(), 1u);
    CHECK(actions[0] == UiAction::Up);
    CHECK(!router.has_ui_actions());
}

static void test_controller_runtime_input_isolation() {
    ControllerInputRouter game(0, 4);
    ControllerInputRouter shell(0, 4);
    int deliveries = 0;
    GamepadState delivered[4] = {};
    uint8_t delivered_mask = 0;
    game.set_stream_sink([&](const GamepadState pads[4], uint8_t mask) {
        deliveries++;
        delivered_mask = mask;
        for (int i = 0; i < 4; i++) delivered[i] = pads[i];
    });

    // Shell path captures while no session is live.
    shell.update_pad(0, GamepadState{}, true, "DualSense", true);
    CHECK(!shell.has_ui_actions());
    shell.update_pad(0, pad_with_buttons(GamepadButton::kDown), true, "DualSense", true);
    auto shell_actions = shell.take_ui_actions();
    CHECK_EQ(shell_actions.size(), 1u);
    CHECK(shell_actions[0] == UiAction::Down);

    // Releasing input to gameplay resumes the current physical state immediately.
    game.resume_from_snapshot(shell.physical_pads());
    CHECK(game.live());
    CHECK_EQ(deliveries, 2);
    CHECK_EQ(delivered_mask, uint8_t(1));
    CHECK_EQ(delivered[0].buttons & GamepadButton::kDown, uint16_t(GamepadButton::kDown));

    // Pure gameplay pad activity goes straight to the stream sink and never queues shell actions.
    const auto update = game.update_pad(0, pad_with_buttons(GamepadButton::kA), true, "DualSense", true, false);
    CHECK(update.ui_actions.empty());
    CHECK(!game.has_ui_actions());
    CHECK(game.take_ui_actions().empty());
    CHECK_EQ(deliveries, 3);
    CHECK_EQ(delivered[0].buttons & GamepadButton::kA, uint16_t(GamepadButton::kA));
    // Repeated set_live(true) is a no-op and does not re-deliver or rebuild.
    game.set_live(true);
    CHECK_EQ(deliveries, 3);
    application::ControllerInputState state;
    state.update_pad(0, GamepadState{}, true, "Pad", false);
    CHECK(!state.set_live(true).stream_changed);
    const auto noop = state.set_live(true);
    CHECK(!noop.stream_changed);
    CHECK(!noop.presence_changed);
    CHECK(noop.ui_actions.empty());

    // Opening the shell neutralizes the stream exactly once and hands physical state to shell.
    const auto captured = game.neutralize_and_snapshot();
    CHECK_EQ(deliveries, 4);
    CHECK(!game.live());
    CHECK_EQ(delivered[0].buttons & GamepadButton::kA, uint16_t(0));
    game.set_live(false);
    CHECK_EQ(deliveries, 4);  // already neutral: no second snapshot
    shell.restore_physical_pads(captured, false, false);
    const auto shell_update = shell.update_pad(0, pad_with_buttons(GamepadButton::kB), true, "DualSense", true, true);
    CHECK_EQ(shell_update.ui_actions.size(), 1u);
    CHECK(shell_update.ui_actions[0] == UiAction::Back);
    CHECK(shell.has_ui_actions());
    CHECK_EQ(deliveries, 4);  // shell actions never reach the gameplay sink
    // Closing the shell resumes the held physical state without waiting for a new report.
    game.resume_from_snapshot(shell.physical_pads());
    CHECK(game.live());
    CHECK_EQ(deliveries, 5);
    CHECK_EQ(delivered[0].buttons & GamepadButton::kB, uint16_t(GamepadButton::kB));
}

static void test_input_keepalive_and_stream_relative_timestamps() {
    // Legacy ordered input keeps the console's client-connection liveness contract: an unchanged
    // current-state report every 500 ms, with timestamps relative to stream start (not device uptime).
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = false;
        cfg.version = 8;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) {
            return fake(ch, d, n);
        });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, channel_set(true, true, false, false));
        const int64_t start = 5000000;  // arbitrary device uptime
        transport.tick(start);
        CHECK_EQ(fake.count(InputChannel::Input), 2u);  // metadata + initial state
        const auto reports = input_reports(fake);
        CHECK(std::fabs(rd_double(reports[0], 6) - 0.0) < 0.001);
        CHECK(std::fabs(rd_double(reports[1], 6) - 0.0) < 0.001);
        CHECK_EQ(rd16(reports[1], 16), uint16_t(0));
        CHECK_EQ(transport.next_wake_us(start), start + InputTransport::kKeepAliveIntervalUs);
        transport.tick(start + 400000);
        CHECK_EQ(fake.count(InputChannel::Input), 2u);
        transport.tick(start + InputTransport::kKeepAliveIntervalUs - 1);
        CHECK_EQ(fake.count(InputChannel::Input), 2u);
        transport.tick(start + InputTransport::kKeepAliveIntervalUs);
        CHECK_EQ(fake.count(InputChannel::Input), 3u);
        const auto idle = fake.last(InputChannel::Input);
        CHECK_EQ(rd16(idle, 16), uint16_t(0));
        CHECK(std::fabs(rd_double(idle, 6) - 500.0) < 0.001);
        CHECK_EQ(rd32(idle, 2), 3u);

        // A real change sends immediately, then the next keepalive repeats that held state.
        pads[0] = pad_with_buttons(GamepadButton::kA);
        transport.set_input(pads, 1);
        transport.tick(start + 600000);
        CHECK_EQ(fake.count(InputChannel::Input), 4u);
        const auto changed = fake.last(InputChannel::Input);
        CHECK_EQ(rd16(changed, 16), uint16_t(GamepadButton::kA));
        CHECK(std::fabs(rd_double(changed, 6) - 600.0) < 0.001);
        const int64_t next_keepalive = start + 600000 + InputTransport::kKeepAliveIntervalUs;
        CHECK_EQ(transport.next_wake_us(start + 600000), next_keepalive);
        transport.tick(next_keepalive);
        CHECK_EQ(fake.count(InputChannel::Input), 5u);
        const auto held_keepalive = fake.last(InputChannel::Input);
        CHECK_EQ(rd16(held_keepalive, 16), uint16_t(GamepadButton::kA));
        CHECK_EQ(static_cast<int16_t>(rd16(held_keepalive, 18)), int16_t(0));
        CHECK(std::fabs(rd_double(held_keepalive, 6) - 1100.0) < 0.001);
    }

    // V2 sends a fresh current-state frame at the keepalive interval after an ack, and again after
    // the retransmit budget is exhausted without any acknowledgement (never a silent link).
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = true;
        cfg.version = 10;
        cfg.reliable_version = 10;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) {
            return fake(ch, d, n);
        });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        const int64_t start = 2000000;
        transport.tick(start);
        CHECK_EQ(fake.count(InputChannel::ReliableInput), 1u);
        CHECK(std::fabs(rd_double(fake.last(InputChannel::ReliableInput), 6) - 0.0) < 0.001);
        const int64_t t0 = start + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
        CHECK(std::fabs(rd_double(fake.last(InputChannel::UnreliableInput), 6) - 8.0) < 0.001);
        CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 1u);
        CHECK(transport.acknowledge(1u, t0 + 1000));
        CHECK_EQ(transport.next_wake_us(t0 + 1000), keepalive_wake(t0));

        transport.tick(t0 + InputTransport::kKeepAliveIntervalUs - 1);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
        transport.tick(t0 + InputTransport::kKeepAliveIntervalUs);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
        CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 2u);  // fresh frame, not retransmit
        CHECK_EQ(transport.stats().retransmits, uint64_t(0));
        CHECK(std::fabs(rd_double(fake.last(InputChannel::UnreliableInput), 6) - 508.0) < 0.001);

        // No server ack: bounded retries, then a fresh keepalive frame at 2 Hz keeps reporting.
        int64_t retry_at = t0 + InputTransport::kKeepAliveIntervalUs;
        constexpr uint64_t kRetries = InputTransport::kAckStallRepeatLimit;  // an ack was seen
        for (uint64_t i = 0; i < kRetries; i++) {
            retry_at += InputTransport::kRetransmitIntervalUs;
            transport.tick(retry_at);
            CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 2u);
        }
        CHECK_EQ(transport.stats().retransmits, kRetries);
        const int64_t fresh_at = transport.next_wake_us(retry_at);
        CHECK_EQ(fresh_at, retry_at + InputTransport::kKeepAliveIntervalUs);
        transport.tick(fresh_at);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u + kRetries + 1u);
        CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 3u);
        CHECK_EQ(transport.stats().retransmits, kRetries);
        CHECK(std::fabs(rd_double(fake.last(InputChannel::UnreliableInput), 6) -
                        static_cast<double>(fresh_at - start) / 1000.0) < 0.001);
    }
}

static void test_v2_ack_silence_retries_and_edges() {
    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    transport.set_input(pads, 1);
    transport.set_ready(true, all_channels());
    transport.tick(100000);
    const int64_t t0 = 100000 + InputTransport::kMetadataSettleUs;
    transport.tick(t0);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
    CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 1u);

    // With no server acknowledgement, send three redundant copies at 16 ms, then stop.
    int64_t last_send = t0;
    size_t sends = 1;
    for (uint8_t i = 0; i < InputTransport::kUnackedRepeatLimit; i++) {
        const int64_t due = transport.next_wake_us(last_send);
        CHECK_EQ(due, last_send + InputTransport::kRetransmitIntervalUs);
        last_send = due;
        transport.tick(last_send);
        sends++;
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), sends);
        CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 1u);
    }
    CHECK_EQ(transport.stats().retransmits, uint64_t(InputTransport::kUnackedRepeatLimit));
    CHECK_EQ(transport.next_wake_us(last_send), keepalive_wake(last_send));

    // New discrete states still send immediately and each frame gets a fresh repeat budget.
    const int64_t press_at = last_send + 100000;
    pads[0] = pad_with_buttons(GamepadButton::kA);
    transport.set_input(pads, 1, press_at);
    transport.tick(press_at);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), sends + 1);
    const auto press_frame = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(press_frame, 14), 2u);
    CHECK_EQ(press_frame[20 + 12], uint8_t(1));
    CHECK_EQ(rd32(press_frame, 48), uint32_t(1u << 12));

    const int64_t release_at = press_at + 1000;
    pads[0] = GamepadState{};
    transport.set_input(pads, 1, release_at);
    transport.tick(release_at);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), sends + 1);
    const int64_t paced_release_at = press_at + InputTransport::kEdgeDrainIntervalUs;
    transport.tick(paced_release_at);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), sends + 2);
    const auto release_frame = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(release_frame, 14), 3u);
    CHECK_EQ(release_frame[20 + 12], uint8_t(2));
    CHECK_EQ(rd32(release_frame, 48), uint32_t(0));
    sends += 2;

    // The ack retires the latest frame, stops retries and leaves no pending state.
    CHECK(transport.acknowledge(3u, paced_release_at + 235000));
    CHECK(!transport.modern_pending_unacked());
    CHECK_EQ(transport.next_wake_us(paced_release_at + 235000), keepalive_wake(paced_release_at));

    // A known ack RTT does not stretch retry intervals: every lost frame still retries at 16 ms,
    // and a later ack stall is bounded so the idle controller cannot retransmit forever.
    const int64_t adaptive_at = release_at + 300000;
    pads[0] = pad_with_buttons(GamepadButton::kB);
    transport.set_input(pads, 1, adaptive_at);
    transport.tick(adaptive_at);
    CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 4u);
    const uint64_t retransmits_before = transport.stats().retransmits;
    int64_t adaptive_last = adaptive_at;
    for (uint8_t i = 0; i < InputTransport::kAckStallRepeatLimit; i++) {
        const int64_t due = transport.next_wake_us(adaptive_last);
        CHECK_EQ(due, adaptive_last + InputTransport::kRetransmitIntervalUs);
        adaptive_last = due;
        transport.tick(adaptive_last);
        CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 4u);
    }
    CHECK_EQ(transport.stats().retransmits,
             retransmits_before + uint64_t(InputTransport::kAckStallRepeatLimit));
    CHECK_EQ(transport.next_wake_us(adaptive_last), keepalive_wake(adaptive_last));
    CHECK(transport.acknowledge(4u, adaptive_last + 1000));
    CHECK_EQ(transport.next_wake_us(adaptive_last + 1000), keepalive_wake(adaptive_last));

    // Rapid alternating D-pad taps during ack silence coalesce into one cumulative frame sent
    // immediately on the wake and stay bounded instead of producing a duplicate/backlog flood.
    FakeSend burst_fake;
    InputTransport burst(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return burst_fake(ch, d, n); });
    GamepadState burst_pads[4] = {};
    burst.set_ready(true, all_channels());
    burst.set_input(burst_pads, 1);
    burst.tick(1000);
    burst.tick(1000 + InputTransport::kMetadataSettleUs);
    CHECK_EQ(burst_fake.count(InputChannel::UnreliableInput), 1u);
    CHECK(burst.acknowledge(1u));
    const uint16_t taps[12] = {
        GamepadButton::kUp,   0, GamepadButton::kUp,   0, GamepadButton::kUp,   0,
        GamepadButton::kDown, 0, GamepadButton::kDown, 0, GamepadButton::kDown, 0};
    for (uint16_t buttons : taps) {
        burst_pads[0] = pad_with_buttons(buttons);
        burst.set_input(burst_pads, 1, 1000 + InputTransport::kMetadataSettleUs);
    }
    const int64_t burst_send_at = 1000 + InputTransport::kMetadataSettleUs + 1000;
    int64_t burst_t = burst_send_at;
    for (size_t edge = 0; edge < 12; edge++) {
        burst.tick(burst_t);
        CHECK_EQ(burst_fake.count(InputChannel::UnreliableInput), edge + 2);
        if (edge < 11) burst_t = burst.next_wake_us(burst_t);
    }
    const auto burst_frame = burst_fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(burst_frame, 14), 13u);
    CHECK_EQ(burst_frame[20], uint8_t(6));      // 3 Up press+release transitions
    CHECK_EQ(burst_frame[20 + 1], uint8_t(6));  // 3 Down press+release transitions
    CHECK_EQ(rd32(burst_frame, 48), uint32_t(0));
    uint32_t burst_retries = 0;
    for (uint8_t i = 0; i < InputTransport::kAckStallRepeatLimit; i++) {
        const int64_t due = burst.next_wake_us(burst_t);
        CHECK_EQ(due, burst_t + InputTransport::kRetransmitIntervalUs);
        burst_t = due;
        burst.tick(burst_t);
        burst_retries++;
        CHECK_EQ(rd32(burst_fake.last(InputChannel::UnreliableInput), 14), 13u);
    }
    CHECK_EQ(burst_retries, uint32_t(InputTransport::kAckStallRepeatLimit));  // valid ack keeps bounded retries
    CHECK_EQ(burst.next_wake_us(burst_t), keepalive_wake(burst_t));

    // Legacy mode stays event-driven with no dwell or V2 retry state (2 Hz keepalive only).
    InputTransportConfig legacy_cfg;
    legacy_cfg.modern = false;
    legacy_cfg.version = 10;
    FakeSend legacy_fake;
    InputTransport legacy(legacy_cfg, [&](InputChannel ch, const uint8_t *d, size_t n) {
        return legacy_fake(ch, d, n);
    });
    GamepadState legacy_pads[4] = {};
    legacy.set_input(legacy_pads, 1);
    legacy.set_ready(true, channel_set(true, true, false, false));
    legacy.tick(100000);
    CHECK(!legacy.modern());
    const size_t legacy_base = legacy_fake.count(InputChannel::Input);
    for (uint16_t buttons : taps) {
        legacy_pads[0] = pad_with_buttons(buttons);
        legacy.set_input(legacy_pads, 1, 100000);
    }
    legacy.tick(100000);
    CHECK_EQ(legacy_fake.count(InputChannel::Input), legacy_base + 12u);
    CHECK_EQ(legacy.stats().retransmits, uint64_t(0));
    CHECK_EQ(legacy.next_wake_us(100000), keepalive_wake(100000));
}

static void test_v2_injected_loss_recovery() {
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;

    // Dropped press frame with a quick release: the release frame carries both transition
    // counters and recovers the tap without the press frame ever arriving.
    {
        FakeSend fake;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK(transport.acknowledge(1u));
        const size_t delivered = fake.count(InputChannel::UnreliableInput);
        fake.drop_unreliable = 1;
        const int64_t press_at = t0 + 100000;
        pads[0] = pad_with_buttons(GamepadButton::kA);
        transport.set_input(pads, 1, press_at);
        transport.tick(press_at);
        CHECK_EQ(fake.unreliable_attempts, delivered + 1);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered);
        pads[0] = GamepadState{};
        const int64_t release_at = press_at + 2000;
        transport.set_input(pads, 1, release_at);
        tick_until_reports(transport, release_at, transport.stats().reports_sent + 1);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered + 1);
        const auto frame = fake.last(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(frame, 14), 3u);
        CHECK_EQ(frame[20 + 12], uint8_t(2));
        CHECK_EQ(rd32(frame, 48), uint32_t(0));
    }

    // Dropped held press recovers on the next 16 ms retry.
    {
        FakeSend fake;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK(transport.acknowledge(1u));
        const size_t delivered = fake.count(InputChannel::UnreliableInput);
        fake.drop_unreliable = 1;
        const int64_t press_at = t0 + 100000;
        pads[0] = pad_with_buttons(GamepadButton::kA);
        transport.set_input(pads, 1, press_at);
        transport.tick(press_at);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered);
        CHECK_EQ(transport.next_wake_us(press_at), press_at + InputTransport::kRetransmitIntervalUs);
        transport.tick(press_at + InputTransport::kRetransmitIntervalUs);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered + 1);
        const auto frame = fake.last(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(frame, 14), 2u);
        CHECK_EQ(frame[20 + 12], uint8_t(1));
        CHECK_EQ(rd32(frame, 48), uint32_t(1u << 12));
    }

    // Ack-silent release loss: the newest unacked frame retries every 16 ms until one copy gets
    // through.
    {
        FakeSend fake;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK(transport.acknowledge(1u));
        const int64_t press_at = t0 + 100000;
        pads[0] = pad_with_buttons(GamepadButton::kA);
        transport.set_input(pads, 1, press_at);
        transport.tick(press_at);
        const size_t delivered = fake.count(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 2u);

        const int64_t release_at = press_at + 100000;
        pads[0] = GamepadState{};
        fake.drop_unreliable = 4;  // initial release send + 3 retries lost
        transport.set_input(pads, 1, release_at);
        transport.tick(release_at);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered);
        int64_t t = release_at;
        for (int i = 0; i < 3; i++) {
            const int64_t due = transport.next_wake_us(t);
            CHECK_EQ(due, t + InputTransport::kRetransmitIntervalUs);
            t = due;
            transport.tick(t);
            CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered);
        }
        CHECK_EQ(fake.drop_unreliable, 0);
        const int64_t recover_due = transport.next_wake_us(t);
        CHECK_EQ(recover_due, t + InputTransport::kRetransmitIntervalUs);
        CHECK_EQ(recover_due - release_at, 4 * InputTransport::kRetransmitIntervalUs);
        transport.tick(recover_due);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered + 1);
        auto frame = fake.last(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(frame, 14), 3u);
        CHECK_EQ(frame[20 + 12], uint8_t(2));
        CHECK_EQ(rd32(frame, 48), uint32_t(0));

        fake.drop_unreliable = 1;
        const int64_t lost_at = transport.next_wake_us(recover_due);
        CHECK_EQ(lost_at, recover_due + InputTransport::kRetransmitIntervalUs);
        transport.tick(lost_at);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered + 1);
        const int64_t retry_due = transport.next_wake_us(lost_at);
        CHECK_EQ(retry_due, lost_at + InputTransport::kRetransmitIntervalUs);
        transport.tick(retry_due);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered + 2);
        frame = fake.last(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(frame, 14), 3u);
        CHECK_EQ(frame[20 + 12], uint8_t(2));
        CHECK_EQ(rd32(frame, 48), uint32_t(0));
    }

    // A closed channel during a retry does not consume a simulated drop; the following lost retry
    // still recovers with the same state and counters.
    {
        FakeSend fake;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK(transport.acknowledge(1u));
        const int64_t press_at = t0 + 100000;
        pads[0] = pad_with_buttons(GamepadButton::kA);
        transport.set_input(pads, 1, press_at);
        transport.tick(press_at);
        const size_t delivered = fake.count(InputChannel::UnreliableInput);
        const uint64_t retransmits_before = transport.stats().retransmits;

        fake.drop_unreliable = 1;
        fake.unreliable = InputSendDisposition::Closed;
        const int64_t due = transport.next_wake_us(press_at);
        CHECK_EQ(due, press_at + InputTransport::kRetransmitIntervalUs);
        transport.tick(due);
        CHECK_EQ(fake.drop_unreliable, 1);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered);
        CHECK_EQ(transport.stats().retransmits, retransmits_before);
        const int64_t closed_retry = transport.next_wake_us(due);
        CHECK_EQ(closed_retry, due + InputTransport::kClosedRetryUs);
        fake.unreliable = InputSendDisposition::Accepted;
        transport.tick(closed_retry);
        CHECK_EQ(fake.drop_unreliable, 0);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered);
        CHECK_EQ(transport.stats().retransmits, retransmits_before + 1);
        const int64_t retry = transport.next_wake_us(closed_retry);
        CHECK_EQ(retry, closed_retry + InputTransport::kRetransmitIntervalUs);
        transport.tick(retry);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered + 1);
        const auto frame = fake.last(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(frame, 14), 2u);
        CHECK_EQ(frame[20 + 12], uint8_t(1));
        CHECK_EQ(rd32(frame, 48), uint32_t(1u << 12));
    }

    // Alternating taps remain individually spaced even when several reports are lost.
    {
        FakeSend fake;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_ready(true, all_channels());
        transport.set_input(pads, 1);
        transport.tick(1000);
        const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK(transport.acknowledge(1u));
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
        const uint16_t taps[12] = {
            GamepadButton::kUp,   0, GamepadButton::kUp,   0, GamepadButton::kUp,   0,
            GamepadButton::kDown, 0, GamepadButton::kDown, 0, GamepadButton::kDown, 0};
        for (uint16_t buttons : taps) {
            pads[0] = pad_with_buttons(buttons);
            transport.set_input(pads, 1, t0);
        }
        fake.drop_unreliable = 3;
        const int64_t sent_at = tick_until_reports(transport, t0 + 1000, 13);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 10u);
        const auto frame = fake.last(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(frame, 14), 13u);
        CHECK_EQ(frame[20], uint8_t(6));
        CHECK_EQ(frame[20 + 1], uint8_t(6));
        CHECK_EQ(rd32(frame, 48), uint32_t(0));
        CHECK_EQ(transport.next_wake_us(sent_at), sent_at + InputTransport::kRetransmitIntervalUs);
        CHECK_EQ(fake.drop_unreliable, 0);
    }
}

static void test_v2_known_rtt_unconditional_retry() {
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;
    auto run_case = [&](int64_t ack_rtt_us) {
        FakeSend fake;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK(transport.acknowledge(1u, t0 + ack_rtt_us));
        CHECK_EQ(transport.stats().last_ack_rtt_us, ack_rtt_us);
        const int64_t press_at = t0 + ack_rtt_us + 100000;
        pads[0] = pad_with_buttons(GamepadButton::kA);
        transport.set_input(pads, 1, press_at);
        transport.tick(press_at);
        const size_t delivered = fake.count(InputChannel::UnreliableInput);
        CHECK_EQ(delivered, 2u);

        const int64_t release_at = press_at + 100000;
        pads[0] = GamepadState{};
        fake.drop_unreliable = 2;  // release send plus first retry lost
        transport.set_input(pads, 1, release_at);
        transport.tick(release_at);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered);
        const int64_t retry1 = transport.next_wake_us(release_at);
        CHECK_EQ(retry1, release_at + InputTransport::kRetransmitIntervalUs);
        transport.tick(retry1);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered);
        const int64_t retry2 = transport.next_wake_us(retry1);
        CHECK_EQ(retry2, retry1 + InputTransport::kRetransmitIntervalUs);
        transport.tick(retry2);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), delivered + 1);
        const auto frame = fake.last(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(frame, 14), 3u);
        CHECK_EQ(frame[20 + 12], uint8_t(2));
        CHECK_EQ(rd32(frame, 48), uint32_t(0));
        CHECK(transport.acknowledge(3u, retry2 + ack_rtt_us));
        CHECK_EQ(transport.next_wake_us(retry2 + ack_rtt_us), keepalive_wake(retry2));
    };

    // Known ack RTT does not delay retries: they stay at 16 ms.
    run_case(235000);
    run_case(300000);
}

static void test_repeated_dpad_burst_transports() {
    const uint16_t expected[12] = {
        GamepadButton::kDown, 0, GamepadButton::kDown, 0, GamepadButton::kDown, 0,
        GamepadButton::kUp,   0, GamepadButton::kUp,   0, GamepadButton::kUp,   0};
    GamepadState pads[4] = {};

    // Legacy ordered queue: all 12 edges queued before a wake go out immediately in order
    // instead of collapsing same-direction repeated taps or waiting on dwell pacing.
    FakeSend legacy_fake;
    InputTransportConfig legacy_cfg;
    legacy_cfg.modern = false;
    legacy_cfg.version = 10;
    InputTransport legacy(legacy_cfg, [&](InputChannel ch, const uint8_t *d, size_t n) {
        return legacy_fake(ch, d, n);
    });
    legacy.set_input(pads, 1);
    legacy.set_ready(true, channel_set(true, true, false, false));
    legacy.tick(100000);
    const size_t legacy_base = legacy_fake.count(InputChannel::Input);
    CHECK_EQ(legacy_base, 2u);
    for (uint16_t buttons : expected) {
        pads[0] = pad_with_buttons(buttons);
        legacy.set_input(pads, 1, 108000);
    }
    legacy.tick(108000);
    CHECK_EQ(legacy_fake.count(InputChannel::Input), legacy_base + 12u);
    CHECK_EQ(legacy.next_wake_us(108000), keepalive_wake(108000));
    std::vector<uint16_t> wire;
    size_t input_seen = 0;
    for (const auto &sent : legacy_fake.sent) {
        if (sent.channel != InputChannel::Input) continue;
        if (input_seen++ < legacy_base) continue;
        CHECK_EQ(sent.bytes[14], uint8_t(1));
        wire.push_back(rd16(sent.bytes, 16));
    }
    CHECK_EQ(wire.size(), 12u);
    for (size_t i = 0; i < wire.size() && i < 12; i++) CHECK_EQ(wire[i], uint16_t(expected[i]));

    // Modern V2 sends one discrete edge per paced wake, preserving every press/release.
    FakeSend modern_fake;
    InputTransportConfig modern_cfg;
    modern_cfg.modern = true;
    modern_cfg.version = 10;
    modern_cfg.reliable_version = 10;
    InputTransport modern(modern_cfg, [&](InputChannel ch, const uint8_t *d, size_t n) {
        return modern_fake(ch, d, n);
    });
    GamepadState neutral[4] = {};
    modern.set_ready(true, all_channels());
    modern.set_input(neutral, 1);
    modern.tick(1000);
    CHECK_EQ(modern_fake.count(InputChannel::ReliableInput), 1u);
    modern.tick(1000 + InputTransport::kMetadataSettleUs);
    CHECK_EQ(modern_fake.count(InputChannel::UnreliableInput), 1u);
    CHECK(modern.acknowledge(1u, 1000 + InputTransport::kMetadataSettleUs));
    for (uint16_t buttons : expected) {
        pads[0] = pad_with_buttons(buttons);
        modern.set_input(pads, 1, 1000 + InputTransport::kMetadataSettleUs);
    }
    int64_t edge_at = 1000 + InputTransport::kMetadataSettleUs + 1000;
    modern.tick(edge_at);
    CHECK_EQ(modern_fake.count(InputChannel::UnreliableInput), 2u);
    for (size_t edge = 1; edge < 12; edge++) {
        edge_at = modern.next_wake_us(edge_at);
        CHECK_EQ(edge_at, 1000 + InputTransport::kMetadataSettleUs + 1000 +
                              static_cast<int64_t>(edge) * InputTransport::kEdgeDrainIntervalUs);
        modern.tick(edge_at);
        CHECK_EQ(modern_fake.count(InputChannel::UnreliableInput), edge + 2);
    }
    const auto frame = modern_fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(frame, 14), 13u);
    CHECK_EQ(frame[20], uint8_t(6));       // Up press+release transitions
    CHECK_EQ(frame[20 + 1], uint8_t(6));   // Down press+release transitions
    CHECK_EQ(rd32(frame, 48), uint32_t(0));  // final neutral physicality
}


static void test_deadzone_handoff_and_v2_immediate_changes() {
    // DualSense 0..255 center is 127.5; raw 130/125 movement remains raw with deadzone Off.
    const evdev::AxisSpec centred = evdev::make_axis_spec(0, 255, 127);
    CHECK_EQ(evdev::normalize_stick(centred, 127), int16_t(0));
    CHECK_EQ(evdev::normalize_stick(centred, 128), int16_t(0));
    GamepadState neutral;
    GamepadState returned;
    returned.rx = evdev::normalize_stick(centred, 130);
    returned.ry = evdev::normalize_stick(centred, 125);
    CHECK(!gamepad_equal(returned, neutral));
    GamepadState filtered = apply_deadzone(returned, 4);
    CHECK_EQ(filtered.rx, int16_t(0));
    CHECK_EQ(filtered.ry, int16_t(0));
    CHECK(gamepad_equal(filtered, neutral));

    // Minimal-lock handoff coalesces analog tail updates, preserves button edges and swaps the
    // whole queue out in one bounded step.
    InputHandoff handoff;
    application::QueuedInputSample analog;
    analog.captured_us = 10;
    analog.pads[0].rx = 10000;
    CHECK(handoff.push(analog) == application::InputEnqueueResult::Enqueued);
    analog.pads[0].rx = 20000;
    analog.captured_us = 20;
    CHECK(handoff.push(analog) == application::InputEnqueueResult::ReplacedTail);
    CHECK_EQ(handoff.size(), 1u);
    application::QueuedInputSample press;
    press.captured_us = 30;
    press.pads[0].buttons = GamepadButton::kA;
    CHECK(handoff.push(press) == application::InputEnqueueResult::Enqueued);
    CHECK_EQ(handoff.size(), 2u);
    std::deque<application::QueuedInputSample> drained;
    handoff.drain(drained);
    CHECK_EQ(handoff.size(), 0u);
    CHECK_EQ(drained.size(), 2u);
    CHECK_EQ(drained[0].pads[0].rx, int16_t(20000));
    CHECK_EQ(drained[0].captured_us, int64_t(10));
    CHECK_EQ(drained[1].pads[0].buttons, uint16_t(GamepadButton::kA));

    // V2 analog-only changes coalesce to the latest state at 125 Hz; discrete edges bypass it.
    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    transport.set_input(pads, 1);
    transport.set_ready(true, all_channels());
    transport.tick(1000);
    const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
    transport.tick(t0);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
    CHECK(transport.acknowledge(1u, t0 + 1000));

    const int64_t move_at = t0 + 1000;
    pads[0].rx = 26000;
    transport.set_input(pads, 1, move_at);
    transport.tick(move_at);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
    pads[0].rx = 28000;
    transport.set_input(pads, 1, move_at + 1000);
    transport.tick(move_at + 1000);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
    transport.tick(move_at + InputTransport::kAnalogSendIntervalUs);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
    CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 2u);
    CHECK_EQ(rd16(fake.last(InputChannel::UnreliableInput), 44), uint16_t(28000));

    // A discrete button edge bypasses analog pacing immediately.
    pads[0].buttons = GamepadButton::kA;
    transport.set_input(pads, 1, move_at + InputTransport::kAnalogSendIntervalUs + 1000);
    const int64_t press_at = move_at + InputTransport::kAnalogSendIntervalUs + 1000;
    transport.tick(press_at);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 3u);
    CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 3u);
    pads[0] = {};
    transport.set_input(pads, 1, press_at + 1000);
    transport.tick(press_at + 1000);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 3u);
    const int64_t release_at = press_at + InputTransport::kEdgeDrainIntervalUs;
    transport.tick(release_at);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 4u);
    CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 4u);
    CHECK_EQ(rd16(fake.last(InputChannel::UnreliableInput), 44), uint16_t(0));
    CHECK(transport.acknowledge(4u, release_at + 1000));
    CHECK_EQ(transport.next_wake_us(release_at + 1000), keepalive_wake(release_at));
    CHECK_EQ(transport.stats().frames_built, uint64_t(4));
}

static void test_v2_camera_release_transient_loss_reorder() {
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;

    // Camera motion and release send immediately on the healthy path; a locally lost release
    // retries at 16 ms and an ack settles it without extra traffic.
    {
        size_t dropped = 0;
        std::vector<std::vector<uint8_t>> frames;
        auto send = [&](InputChannel ch, const uint8_t *d, size_t n) {
            if (ch != InputChannel::UnreliableInput) return InputSendDisposition::Accepted;
            if (dropped > 0) {  // simulate network loss after local acceptance
                dropped--;
                return InputSendDisposition::Accepted;
            }
            frames.emplace_back(d, d + n);
            return InputSendDisposition::Accepted;
        };
        InputTransport transport(cfg, send);
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK_EQ(frames.size(), 1u);
        CHECK(transport.acknowledge(1u, t0 + 1000));

        const int64_t deflect_at = t0 + 100000;
        pads[0].rx = 32767;
        pads[0].ry = -18000;
        transport.set_input(pads, 1, deflect_at);
        transport.tick(deflect_at);
        CHECK_EQ(frames.size(), 2u);
        CHECK_EQ(rd32(frames.back(), 14), 2u);
        CHECK(rd32(frames.back(), 48) != 0u);
        CHECK(transport.acknowledge(2u, deflect_at + 1000));

        // Analog release inside the interval coalesces until the 8 ms boundary.
        const int64_t release_at = deflect_at + 2000;
        pads[0] = GamepadState{};
        transport.set_input(pads, 1, release_at);
        const int64_t release_sent_at = tick_until_reports(transport, release_at,
                                                            transport.stats().reports_sent + 1);
        CHECK_EQ(frames.size(), 3u);
        const auto release_frame = frames.back();
        CHECK_EQ(rd32(release_frame, 14), 3u);
        CHECK_EQ(rd32(release_frame, 48), uint32_t(0));
        CHECK_EQ(rd16(release_frame, 44), uint16_t(0));
        CHECK_EQ(rd16(release_frame, 46), uint16_t(0));
        CHECK(transport.modern_pending_unacked());

        // The unchanged neutral frame retries after 16 ms; a locally lost attempt is retried
        // again at the same interval until one copy is delivered and acknowledged.
        const int64_t retry_due = transport.next_wake_us(release_sent_at);
        CHECK_EQ(retry_due, release_sent_at + InputTransport::kRetransmitIntervalUs);
        dropped = 1;
        transport.tick(retry_due);
        CHECK_EQ(frames.size(), 3u);
        const int64_t recover_due = transport.next_wake_us(retry_due);
        CHECK_EQ(recover_due, retry_due + InputTransport::kRetransmitIntervalUs);
        transport.tick(recover_due);
        CHECK_EQ(frames.size(), 4u);
        const auto retried = frames.back();
        CHECK_EQ(rd32(retried, 14), 3u);
        CHECK_EQ(rd32(retried, 48), uint32_t(0));
        CHECK_EQ(rd16(retried, 44), uint16_t(0));
        CHECK_EQ(rd16(retried, 46), uint16_t(0));
        CHECK(transport.acknowledge(3u, recover_due + 1000));
        CHECK(!transport.modern_pending_unacked());
        CHECK_EQ(transport.next_wake_us(recover_due + 1000), keepalive_wake(recover_due));
        const size_t settled = frames.size();
        transport.tick(keepalive_wake(recover_due) - 1);
        CHECK_EQ(frames.size(), settled);  // no extra traffic before the keepalive
    }

    // Reordered/older ack does not retire the newer release frame; ack-silent retries stay at
    // the unconditional 16 ms cadence until the release is acknowledged.
    {
        std::vector<std::vector<uint8_t>> frames;
        auto send = [&](InputChannel ch, const uint8_t *d, size_t n) {
            if (ch != InputChannel::UnreliableInput) return InputSendDisposition::Accepted;
            frames.emplace_back(d, d + n);
            return InputSendDisposition::Accepted;
        };
        InputTransport transport(cfg, send);
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK(transport.acknowledge(1u, t0 + 1000));

        const int64_t deflect_at = t0 + 100000;
        pads[0].rx = 25000;
        transport.set_input(pads, 1, deflect_at);
        transport.tick(deflect_at);
        CHECK_EQ(frames.size(), 2u);
        const int64_t release_at = deflect_at + 2000;
        pads[0] = GamepadState{};
        transport.set_input(pads, 1, release_at);
        const int64_t release_sent_at = tick_until_reports(transport, release_at,
                                                            transport.stats().reports_sent + 1);
        CHECK_EQ(frames.size(), 3u);
        const auto release_frame = frames.back();
        CHECK_EQ(rd32(release_frame, 14), 3u);
        CHECK_EQ(rd32(release_frame, 48), uint32_t(0));

        // A late ack for the older motion frame retires only that frame, not the release.
        CHECK(transport.acknowledge(2u, release_sent_at + 1000));
        CHECK(transport.modern_pending_unacked());
        int64_t retry_at = release_sent_at;
        for (int i = 0; i < 4; i++) {
            const int64_t due = transport.next_wake_us(retry_at);
            CHECK_EQ(due, retry_at + InputTransport::kRetransmitIntervalUs);
            retry_at = due;
            transport.tick(retry_at);
            const auto &retried = frames.back();
            CHECK_EQ(rd32(retried, 14), 3u);
            CHECK_EQ(rd32(retried, 48), uint32_t(0));
            CHECK_EQ(rd16(retried, 44), uint16_t(0));
            CHECK_EQ(rd16(retried, 46), uint16_t(0));
        }
        CHECK(transport.acknowledge(3u, retry_at + 1000));
        CHECK(!transport.modern_pending_unacked());
        CHECK_EQ(transport.next_wake_us(retry_at + 1000), keepalive_wake(retry_at));
        const size_t settled = frames.size();
        transport.tick(keepalive_wake(retry_at) - 1);
        CHECK_EQ(frames.size(), settled);  // no extra frames before the keepalive
    }
}

static void test_v2_queued_channel_coalesces_bursts() {
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;

    // Six rapid LB press/release pairs while the datachannel queues the first changed frame:
    // intermediate edges are preserved in order and recovery delivers the cumulative frame.
    {
        size_t buffered = 0;
        bool stalled = false;
        std::vector<std::vector<uint8_t>> frames;
        auto send = [&](InputChannel ch, const uint8_t *d, size_t n) {
            if (ch != InputChannel::UnreliableInput) return InputSendDisposition::Accepted;
            if (buffered > 0) return InputSendDisposition::Backpressured;
            frames.emplace_back(d, d + n);
            if (stalled) {
                buffered += n;
                return InputSendDisposition::Queued;
            }
            return InputSendDisposition::Accepted;
        };
        InputTransport transport(cfg, send);
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK_EQ(frames.size(), 1u);
        CHECK(transport.acknowledge(1u, t0 + 1000));

        stalled = true;
        int64_t t = t0 + 100000;
        pads[0] = pad_with_buttons(GamepadButton::kLB);
        transport.set_input(pads, 1, t);
        transport.tick(t);
        CHECK_EQ(frames.size(), 2u);
        CHECK_EQ(rd32(frames.back(), 14), 2u);
        CHECK_EQ(transport.stats().queued_sends, uint64_t(1));
        const int64_t first_retry = transport.next_wake_us(t);
        CHECK_EQ(first_retry, t + InputTransport::kBackpressureRetryUs);

        // Remaining 11 edges arrive while the queued channel is stalled; no frames are added.
        for (int i = 1; i <= 11; i++) {
            pads[0] = (i % 2 == 1) ? GamepadState{} : pad_with_buttons(GamepadButton::kLB);
            transport.set_input(pads, 1, t + i * 1000);
        }
        transport.tick(t + 8000);
        CHECK_EQ(frames.size(), 2u);
        CHECK(transport.stats().backpressure_skips >= 1u);
        transport.tick(t + 16000);
        CHECK_EQ(frames.size(), 2u);

        stalled = false;
        buffered = 0;
        const int64_t recover = t + 24000;
        CHECK_EQ(transport.next_wake_us(t + 16000), recover);
        tick_until_reports(transport, recover, 14);
        // One retransmitted queued frame plus the 11 preserved edges in order.
        CHECK_EQ(frames.size(), 14u);
        CHECK_EQ(rd32(frames.back(), 14), 13u);
        CHECK_EQ(frames.back()[20 + 8], uint8_t(12));  // six LB press+release transitions
        CHECK_EQ(rd16(frames.back(), 16), uint16_t(0));
        CHECK_EQ(rd32(frames.back(), 48), uint32_t(0));
        CHECK(transport.acknowledge(13u, recover + 1000));
        CHECK(!transport.modern_pending_unacked());
        const int64_t idle_wake = transport.next_wake_us(recover + 1000);
        CHECK(idle_wake > recover + 1000 + InputTransport::kRetransmitIntervalUs);
        transport.tick(idle_wake - 1);
        CHECK_EQ(frames.size(), 14u);
        transport.tick(idle_wake);
        CHECK_EQ(frames.size(), 15u);  // 2 Hz unchanged-state keepalive frame
        CHECK_EQ(rd32(frames.back(), 14), 14u);
        CHECK_EQ(rd16(frames.back(), 44), uint16_t(0));
    }

    // An ack for the queued frame clears backpressure; queued edges drain directly without
    // retransmitting the already-acknowledged frame.
    {
        size_t buffered = 0;
        bool queue_next = false;
        std::vector<std::vector<uint8_t>> frames;
        auto send = [&](InputChannel ch, const uint8_t *d, size_t n) {
            if (ch != InputChannel::UnreliableInput) return InputSendDisposition::Accepted;
            if (buffered > 0) return InputSendDisposition::Backpressured;
            frames.emplace_back(d, d + n);
            if (queue_next) {
                queue_next = false;
                buffered = n;
                return InputSendDisposition::Queued;
            }
            return InputSendDisposition::Accepted;
        };
        InputTransport transport(cfg, send);
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK(transport.acknowledge(1u, t0 + 1000));

        queue_next = true;
        const int64_t deflect_at = t0 + 100000;
        pads[0].rx = 26000;
        transport.set_input(pads, 1, deflect_at);
        transport.tick(deflect_at);
        CHECK_EQ(frames.size(), 2u);
        CHECK_EQ(rd32(frames.back(), 14), 2u);
        const int64_t release_at = deflect_at + 2000;
        pads[0] = GamepadState{};
        transport.set_input(pads, 1, release_at);
        CHECK(transport.acknowledge(2u, release_at + 1000));
        CHECK(!transport.modern_pending_unacked());
        buffered = 0;  // the acknowledged frame drained the local channel queue
        const int64_t drain_at = release_at + InputTransport::kEdgeDrainIntervalUs;
        transport.tick(drain_at);
        CHECK_EQ(frames.size(), 3u);
        CHECK_EQ(rd32(frames.back(), 14), 3u);
        CHECK_EQ(rd16(frames.back(), 44), uint16_t(0));
        CHECK_EQ(rd16(frames.back(), 46), uint16_t(0));
        CHECK_EQ(rd32(frames.back(), 48), uint32_t(0));
        CHECK(transport.acknowledge(3u, drain_at + 1000));
        CHECK_EQ(transport.next_wake_us(drain_at + 1000), keepalive_wake(drain_at));
    }
}

static void test_evdev_frame_and_slot_policy() {
    // One emit per complete frame, and SYN_DROPPED discards data until the report requests resync.
    evdev::FramePolicy frame;
    CHECK(frame.note_report() == evdev::SynAction::None);
    frame.note_data();
    frame.note_data();
    CHECK(frame.note_report() == evdev::SynAction::Emit);
    CHECK(frame.note_report() == evdev::SynAction::None);
    frame.note_dropped();
    CHECK(frame.drops_events());
    frame.note_data();
    CHECK(frame.note_report() == evdev::SynAction::ResyncAndEmit);
    CHECK(!frame.drops_events());
    CHECK(frame.note_report() == evdev::SynAction::None);
    frame.note_data();
    CHECK(frame.note_report() == evdev::SynAction::Emit);
    frame.note_dropped();
    frame.note_dropped();
    CHECK(frame.note_report() == evdev::SynAction::ResyncAndEmit);
    CHECK(frame.note_report() == evdev::SynAction::None);

    // Healthy input polls stay fully blocking; only a pending SYN_DROPPED gets a bounded
    // deadline, capped by the earliest pending slot and optional wake-fallback timeout.
    CHECK_EQ(evdev::input_poll_timeout_ms(false, 0), -1);
    CHECK_EQ(evdev::input_poll_timeout_ms(false, 123), -1);
    CHECK_EQ(evdev::input_poll_timeout_ms(false, 0, evdev::kWakeFallbackPollMs), evdev::kWakeFallbackPollMs);
    CHECK_EQ(evdev::input_poll_timeout_ms(true, evdev::kDroppedReportTimeoutMs), evdev::kDroppedReportTimeoutMs);
    CHECK_EQ(evdev::input_poll_timeout_ms(true, 7), 7);
    CHECK_EQ(evdev::input_poll_timeout_ms(true, 0), 0);
    CHECK_EQ(evdev::input_poll_timeout_ms(true, -5), 0);
    CHECK_EQ(evdev::input_poll_timeout_ms(true, 500), evdev::kDroppedReportTimeoutMs);
    CHECK_EQ(evdev::input_poll_timeout_ms(true, 7, evdev::kWakeFallbackPollMs), 7);
    CHECK_EQ(evdev::input_poll_timeout_ms(true, 100, evdev::kWakeFallbackPollMs), evdev::kDroppedReportTimeoutMs);
    evdev::FramePolicy interrupted;
    interrupted.note_dropped();
    CHECK_EQ(evdev::input_poll_timeout_ms(interrupted.drops_events(), 0), 0);
    CHECK(interrupted.recover_dropped() == evdev::SynAction::ResyncAndEmit);
    CHECK(!interrupted.drops_events());
    CHECK(interrupted.recover_dropped() == evdev::SynAction::None);
    CHECK_EQ(evdev::input_poll_timeout_ms(interrupted.drops_events(), 0), -1);
    interrupted.note_data();
    CHECK(interrupted.recover_dropped() == evdev::SynAction::None);
    CHECK(interrupted.note_report() == evdev::SynAction::Emit);

    // Probe retry delays back off, stop after a bounded number of attempts and reset on
    // periodic/overflow events.
    CHECK_EQ(evdev::ProbeRetryPolicy::delay_ms(0), -1);
    CHECK_EQ(evdev::ProbeRetryPolicy::delay_ms(1), 100);
    CHECK_EQ(evdev::ProbeRetryPolicy::delay_ms(2), 200);
    CHECK_EQ(evdev::ProbeRetryPolicy::delay_ms(3), 400);
    CHECK_EQ(evdev::ProbeRetryPolicy::delay_ms(4), 800);
    CHECK_EQ(evdev::ProbeRetryPolicy::delay_ms(5), 1000);
    CHECK_EQ(evdev::ProbeRetryPolicy::delay_ms(evdev::ProbeRetryPolicy::kMaxAttempts), -1);
    evdev::ProbeRetryState retry;
    CHECK(!retry.pending());
    CHECK(!retry.exhausted());
    retry.note_failure(1000);
    CHECK(retry.pending());
    CHECK_EQ(retry.due_ms(), 1100);
    CHECK(!retry.due(1099));
    CHECK(retry.due(1100));
    retry.note_failure(1100);
    CHECK_EQ(retry.due_ms(), 1300);
    retry.note_failure(1300);
    CHECK_EQ(retry.due_ms(), 1700);
    retry.note_failure(1700);
    CHECK_EQ(retry.due_ms(), 2500);
    retry.note_failure(2500);
    CHECK_EQ(retry.due_ms(), 3500);
    retry.note_failure(3500);
    CHECK(retry.exhausted());
    CHECK(!retry.pending());
    CHECK(!retry.due(100000));
    CHECK(retry.reset_if_exhausted());
    CHECK(!retry.exhausted());
    CHECK(!retry.pending());
    CHECK(!retry.reset_if_exhausted());
    retry.note_failure(100);
    CHECK(retry.pending());
    CHECK_EQ(retry.due_ms(), 200);
    retry.reset();
    CHECK(!retry.pending());

    evdev::DeviceNodeIdentity retry_node0;
    retry_node0.rdev = 13;
    retry_node0.inode = 100;
    retry_node0.ctime_sec = 1700000000;
    retry_node0.ctime_nsec = 1;
    retry_node0.valid = true;
    evdev::DeviceNodeIdentity retry_node1 = retry_node0;
    retry_node1.inode = 101;
    evdev::DeviceNodeIdentity retry_node2 = retry_node0;
    retry_node2.inode = 102;

    evdev::ProbeRetryTable retry_table;
    CHECK_EQ(retry_table.earliest_pending_due_ms(), evdev::ProbeRetryTable::kNoDeadline);
    retry_table.note_failure("/dev/input/event0", retry_node0, 1000);
    CHECK_EQ(retry_table.earliest_pending_due_ms(), 1100);
    CHECK(retry_table.should_skip("/dev/input/event0", retry_node0, 1050));
    CHECK(!retry_table.should_skip("/dev/input/event0", retry_node0, 1100));
    retry_table.note_failure("/dev/input/event0", retry_node0, 1100);  // due 1300
    retry_table.note_failure("/dev/input/event1", retry_node1, 2000);  // due 2100
    CHECK_EQ(retry_table.earliest_pending_due_ms(), 1300);
    // A disappeared path drops its pending retry so the stale expired deadline cannot keep
    // discovery polling with timeout 0.
    CHECK_EQ(retry_table.prune_and_earliest_pending_due_ms({"/dev/input/event1"}), 2100);
    CHECK_EQ(retry_table.prune_and_earliest_pending_due_ms({}), evdev::ProbeRetryTable::kNoDeadline);
    CHECK_EQ(retry_table.size(), size_t(0));
    // A new arrival gets fresh attempts; an identity change resets the old retry state.
    retry_table.note_failure("/dev/input/event2", retry_node2, 4000);
    CHECK_EQ(retry_table.earliest_pending_due_ms(), 4100);
    retry_table.note_failure("/dev/input/event2", retry_node2, 4100);
    CHECK_EQ(retry_table.earliest_pending_due_ms(), 4300);
    evdev::DeviceNodeIdentity recreated_node2 = retry_node2;
    recreated_node2.inode = 999;
    CHECK(!retry_table.should_skip("/dev/input/event2", recreated_node2, 4150));
    CHECK_EQ(retry_table.earliest_pending_due_ms(), evdev::ProbeRetryTable::kNoDeadline);
    retry_table.note_failure("/dev/input/event2", recreated_node2, 4150);
    CHECK_EQ(retry_table.earliest_pending_due_ms(), 4250);
    // Reconcile drops entries whose path vanished or whose identity changed.
    CHECK(!retry_table.reconcile({"/dev/input/event2"}, [&](const std::string &) { return recreated_node2; }));
    CHECK_EQ(retry_table.earliest_pending_due_ms(), 4250);
    evdev::DeviceNodeIdentity changed_node2 = recreated_node2;
    changed_node2.inode = 1000;
    CHECK(retry_table.reconcile({"/dev/input/event2"}, [&](const std::string &) { return changed_node2; }));
    CHECK_EQ(retry_table.earliest_pending_due_ms(), evdev::ProbeRetryTable::kNoDeadline);
    // Exhausted retries reset to a fresh attempt for periodic/overflow fallback.
    evdev::ProbeRetryTable exhausted_table;
    for (int i = 0; i < evdev::ProbeRetryPolicy::kMaxAttempts; i++)
        exhausted_table.note_failure("/dev/input/event3", retry_node0, i * 2000);
    CHECK(exhausted_table.should_skip("/dev/input/event3", retry_node0, 99999));
    CHECK_EQ(exhausted_table.earliest_pending_due_ms(), evdev::ProbeRetryTable::kNoDeadline);
    exhausted_table.reset_exhausted();
    CHECK(!exhausted_table.should_skip("/dev/input/event3", retry_node0, 99999));
    exhausted_table.note_failure("/dev/input/event3", retry_node0, 5000);
    CHECK_EQ(exhausted_table.earliest_pending_due_ms(), 5100);

    // Fallback reconciliation removes vanished claims and recreated node identities once;
    // unchanged claims and new arrivals are left for normal scanning.
    std::map<std::string, evdev::DeviceNodeIdentity> claims;
    claims["/dev/input/event0"] = retry_node0;
    claims["/dev/input/event1"] = retry_node1;
    claims["/dev/input/event2"] = retry_node2;
    evdev::DeviceNodeIdentity changed_claim2 = retry_node2;
    changed_claim2.inode = 999;
    const std::set<std::string> present_paths{"/dev/input/event1", "/dev/input/event2",
                                              "/dev/input/event3"};
    const auto stale = evdev::stale_claim_paths(
        claims, present_paths, [&](const std::string &path) -> evdev::DeviceNodeIdentity {
            if (path == "/dev/input/event1") return retry_node1;
            if (path == "/dev/input/event2") return changed_claim2;
            return retry_node0;
        });
    CHECK_EQ(stale.size(), 2u);
    CHECK(std::find(stale.begin(), stale.end(), "/dev/input/event0") != stale.end());
    CHECK(std::find(stale.begin(), stale.end(), "/dev/input/event2") != stale.end());
    CHECK(std::find(stale.begin(), stale.end(), "/dev/input/event1") == stale.end());
    for (const auto &path : stale) claims.erase(path);
    CHECK(evdev::stale_claim_paths(claims, present_paths, [&](const std::string &) { return retry_node1; })
              .empty());
    CHECK_EQ(evdev::stale_claim_paths(claims, {}, [&](const std::string &) { return retry_node1; }).size(), 1u);

    // Pads are assigned the lowest free slot 0..3; duplicates and a fifth pad are rejected;
    // releasing any slot makes the lowest freed index available again.
    evdev::DeviceSlotTable table;
    CHECK_EQ(table.count(), 0);
    CHECK_EQ(table.find("/dev/input/event0"), -1);
    CHECK(!table.occupied(0));
    CHECK(!table.release(0));
    CHECK_EQ(table.admit("/dev/input/event0"), 0);
    CHECK_EQ(table.admit("/dev/input/event1"), 1);
    CHECK_EQ(table.admit("/dev/input/event0"), -1);
    CHECK_EQ(table.count(), 2);
    CHECK_EQ(table.admit("/dev/input/event2"), 2);
    CHECK_EQ(table.admit("/dev/input/event3"), 3);
    CHECK_EQ(table.admit("/dev/input/event4"), -1);
    CHECK_EQ(table.count(), 4);
    CHECK(table.occupied(0));
    CHECK(table.occupied(3));
    CHECK(table.release(1));
    CHECK(!table.release(1));
    CHECK_EQ(table.find("/dev/input/event1"), -1);
    CHECK_EQ(table.admit("/dev/input/event4"), 1);
    CHECK_EQ(table.admit("/dev/input/event5"), -1);
    CHECK(table.release(0));
    CHECK(table.release(3));
    CHECK_EQ(table.admit("/dev/input/event5"), 0);
    CHECK_EQ(table.find("/dev/input/event5"), 0);
    CHECK_EQ(table.count(), 3);
}

static void test_evdev_scan_cache_and_input_port_sink() {
    // Rejected non-gamepad event nodes are skipped only while the same node identity remains
    // and the bounded revalidation TTL has not expired.
    std::vector<evdev::RejectedNode> rejected;
    evdev::DeviceNodeIdentity remote_node;
    remote_node.rdev = 13;
    remote_node.inode = 100;
    remote_node.ctime_sec = 1700000000;
    remote_node.ctime_nsec = 12345;
    remote_node.valid = true;
    const int64_t rejected_at = 10000;
    evdev::remember_rejected_node(rejected, "/dev/input/event9", remote_node, rejected_at);
    CHECK(evdev::rejected_node_matches(rejected, "/dev/input/event9", remote_node, rejected_at));
    CHECK(evdev::rejected_node_matches(rejected, "/dev/input/event9", remote_node,
                                       rejected_at + evdev::kRejectedNodeRevalidateMs - 1));
    CHECK(!evdev::rejected_node_matches(rejected, "/dev/input/event9", remote_node,
                                        rejected_at + evdev::kRejectedNodeRevalidateMs));
    CHECK_EQ(rejected.size(), 1u);
    // Expired rejected entries are pruned so a pre-created node can be revalidated.
    evdev::prune_rejected_nodes(rejected, rejected_at + evdev::kRejectedNodeRevalidateMs);
    CHECK(rejected.empty());
    evdev::remember_rejected_node(rejected, "/dev/input/event9", remote_node, rejected_at);

    // Same path and rdev with a recreated node (new inode or ctime) is rescanned, so a
    // gamepad that reuses the node path and device number is never skipped permanently.
    evdev::DeviceNodeIdentity recreated_inode = remote_node;
    recreated_inode.inode = 101;
    CHECK(!evdev::rejected_node_matches(rejected, "/dev/input/event9", recreated_inode, rejected_at));
    evdev::DeviceNodeIdentity recreated_ctime = remote_node;
    recreated_ctime.ctime_nsec = 12346;
    CHECK(!evdev::rejected_node_matches(rejected, "/dev/input/event9", recreated_ctime, rejected_at));
    evdev::DeviceNodeIdentity recreated_sec = remote_node;
    recreated_sec.ctime_sec = 1700000001;
    CHECK(!evdev::rejected_node_matches(rejected, "/dev/input/event9", recreated_sec, rejected_at));
    CHECK(!evdev::rejected_node_matches(rejected, "/dev/input/event10", remote_node, rejected_at));

    // A different device number at the same path is also rescanned, and recording the new node
    // replaces the old entry for that path instead of growing stale entries.
    evdev::DeviceNodeIdentity replaced = remote_node;
    replaced.rdev = 14;
    CHECK(!evdev::rejected_node_matches(rejected, "/dev/input/event9", replaced, rejected_at));
    evdev::remember_rejected_node(rejected, "/dev/input/event9", replaced, rejected_at + 100);
    CHECK_EQ(rejected.size(), 1u);
    CHECK(evdev::rejected_node_matches(rejected, "/dev/input/event9", replaced, rejected_at + 100));
    CHECK(!evdev::rejected_node_matches(rejected, "/dev/input/event9", remote_node, rejected_at + 100));

    // Invalid identity never proves the node unchanged and is not recorded; the cache is bounded.
    evdev::DeviceNodeIdentity invalid;
    CHECK(!evdev::rejected_node_matches(rejected, "/dev/input/event9", invalid, rejected_at + 100));
    evdev::remember_rejected_node(rejected, "/dev/input/event9", invalid, rejected_at + 100);
    CHECK_EQ(rejected.size(), 1u);
    // Node removal forgets only that path's rejection entry.
    evdev::DeviceNodeIdentity other_node = remote_node;
    other_node.rdev = 15;
    evdev::remember_rejected_node(rejected, "/dev/input/event10", other_node, rejected_at + 100);
    evdev::forget_rejected_node(rejected, "/dev/input/event9");
    CHECK_EQ(rejected.size(), 1u);
    CHECK(evdev::rejected_node_matches(rejected, "/dev/input/event10", other_node, rejected_at + 100));
    evdev::forget_rejected_node(rejected, "/dev/input/event10");
    CHECK(rejected.empty());
    std::vector<evdev::RejectedNode> bounded;
    for (int i = 0; i < 70; i++) {
        evdev::DeviceNodeIdentity id = remote_node;
        id.rdev = static_cast<uint64_t>(100 + i);
        evdev::remember_rejected_node(bounded, "/dev/input/event" + std::to_string(i), id, i, 64);
    }
    CHECK_EQ(bounded.size(), 64u);

    // Router stream sink reaches gameplay through the GamepadInputPort boundary without shell
    // UI actions or concrete transport coupling.
    struct RecordingPort : ports::GamepadInputPort {
        GamepadState pads[4] = {};
        uint8_t mask = 0;
        int calls = 0;
        void set_input_state(const GamepadState p[4], uint8_t m) override {
            calls++;
            mask = m;
            for (int i = 0; i < 4; i++) pads[i] = p[i];
        }
    } port;
    ControllerInputRouter router(0, 4);
    ports::GamepadInputPort *sink = &port;
    router.set_stream_sink([sink](const GamepadState pads[4], uint8_t mask) {
        sink->set_input_state(pads, mask);
    });
    CHECK_EQ(port.calls, 1);  // initial neutral snapshot
    router.set_live(true);
    const auto update = router.update_pad(0, pad_with_buttons(GamepadButton::kA), true, "DualSense", true, false);
    CHECK(update.ui_actions.empty());
    CHECK(!router.has_ui_actions());
    CHECK_EQ(port.calls, 2);
    CHECK_EQ(port.mask, uint8_t(1));
    CHECK_EQ(port.pads[0].buttons, uint16_t(GamepadButton::kA));
}

static void test_evdev_hotplug_revalidation_and_backstop() {
    const std::string path = "/dev/input/event9";
    evdev::DeviceNodeIdentity node;
    node.rdev = 13;
    node.inode = 334;
    node.ctime_sec = 1797941835;
    node.ctime_nsec = 0;
    node.valid = true;

    enum class Backing { Absent, Gamepad, Keyboard, Remote };
    // Mirrors discovery candidate gating for a pre-created event node whose stat identity never
    // changes across absent/gamepad transitions.
    auto probe = [&](Backing backing, evdev::ProbeRetryTable &retries,
                     std::vector<evdev::RejectedNode> &rejected, int64_t now_ms) {
        if (evdev::rejected_node_matches(rejected, path, node, now_ms)) return false;
        if (retries.should_skip(path, node, now_ms)) return false;
        if (backing == Backing::Absent) {
            retries.note_failure(path, node, now_ms);
            return false;
        }
        if (backing == Backing::Keyboard || backing == Backing::Remote) {
            evdev::remember_rejected_node(rejected, path, node, now_ms);
            retries.reset(path);
            return false;
        }
        retries.reset(path);
        evdev::forget_rejected_node(rejected, path);
        return true;
    };
    auto drive_until_exhausted = [&](evdev::ProbeRetryTable &retries,
                                     std::vector<evdev::RejectedNode> &rejected, Backing backing,
                                     int64_t &now_ms) {
        for (int i = 0; i < evdev::ProbeRetryPolicy::kMaxAttempts; i++) {
            CHECK(!probe(backing, retries, rejected, now_ms));
            const int64_t due = retries.earliest_pending_due_ms();
            if (due != evdev::ProbeRetryTable::kNoDeadline) now_ms = due;
        }
        CHECK(retries.should_skip(path, node, now_ms + 100000));
    };

    // Absent pre-created node: retries exhaust with no inotify event, then the discovery
    // backstop resets the round and discovers a pad attached at the same path/identity.
    evdev::ProbeRetryTable retries;
    std::vector<evdev::RejectedNode> rejected;
    evdev::DiscoveryBackstop backstop;
    int64_t now = 0;
    drive_until_exhausted(retries, rejected, Backing::Absent, now);
    CHECK_EQ(backstop.schedule(true, now), now + evdev::ProbeRetryPolicy::kBackstopIntervalMs);
    const int64_t attach_tick = now + evdev::ProbeRetryPolicy::kBackstopIntervalMs;
    CHECK(!backstop.due(attach_tick - 1));
    CHECK(backstop.due(attach_tick));
    retries.reset_exhausted();
    backstop.advance(attach_tick);
    CHECK(!retries.should_skip(path, node, attach_tick));
    CHECK(probe(Backing::Gamepad, retries, rejected, attach_tick));

    // Detach then reattach with the same stat identity: backstop recovers the exhausted round
    // again without relying on inotify create/attrib events.
    retries.reset(path);
    backstop.reset();
    now = attach_tick + 100;
    drive_until_exhausted(retries, rejected, Backing::Absent, now);
    CHECK_EQ(backstop.schedule(true, now), now + evdev::ProbeRetryPolicy::kBackstopIntervalMs);
    const int64_t reattach_tick = now + evdev::ProbeRetryPolicy::kBackstopIntervalMs;
    CHECK(backstop.due(reattach_tick));
    retries.reset_exhausted();
    backstop.advance(reattach_tick);
    CHECK(probe(Backing::Gamepad, retries, rejected, reattach_tick));

    // A rejected non-gamepad node stays skipped for genuinely stable nodes, but revalidates
    // after the bounded TTL when the backing device becomes a gamepad at the same identity.
    int64_t t = reattach_tick + 10000;
    CHECK(!probe(Backing::Keyboard, retries, rejected, t));
    CHECK(evdev::rejected_node_matches(rejected, path, node, t + 1000));
    CHECK(!probe(Backing::Gamepad, retries, rejected, t + 1000));
    const int64_t revalidate_at = t + evdev::kRejectedNodeRevalidateMs;
    CHECK(!evdev::rejected_node_matches(rejected, path, node, revalidate_at));
    CHECK(probe(Backing::Gamepad, retries, rejected, revalidate_at));
    CHECK(rejected.empty());

    // Remote exclusion also revalidates at the same path/identity.
    t = revalidate_at + 10000;
    CHECK(!probe(Backing::Remote, retries, rejected, t));
    CHECK(evdev::rejected_node_matches(rejected, path, node, t + 1000));
    CHECK(!probe(Backing::Gamepad, retries, rejected, t + 1000));
    CHECK(probe(Backing::Gamepad, retries, rejected, t + evdev::kRejectedNodeRevalidateMs));
    CHECK(rejected.empty());

    // Backstop stays armed while any slot is free and disarms when all four are claimed.
    evdev::DeviceSlotTable slots;
    evdev::DiscoveryBackstop slot_backstop;
    for (int i = 0; i < evdev::DeviceSlotTable::kMaxSlots; i++) {
        CHECK_EQ(slots.admit("/dev/input/event" + std::to_string(i)), i);
        const bool available = slots.count() < evdev::DeviceSlotTable::kMaxSlots;
        const int64_t due = slot_backstop.schedule(available, 1000);
        if (available) {
            CHECK_EQ(due, 1000 + evdev::ProbeRetryPolicy::kBackstopIntervalMs);
        } else {
            CHECK_EQ(due, evdev::DiscoveryBackstop::kNoDeadline);
            CHECK(!slot_backstop.armed());
            CHECK(!slot_backstop.due(100000));
        }
    }
    CHECK_EQ(slots.count(), 4);
    CHECK(slots.release(2));
    CHECK_EQ(slots.count(), 3);
    CHECK_EQ(slot_backstop.schedule(slots.count() < evdev::DeviceSlotTable::kMaxSlots, 5000),
             5000 + evdev::ProbeRetryPolicy::kBackstopIntervalMs);
    evdev::DiscoveryBackstop fallback_backstop;
    CHECK_EQ(fallback_backstop.schedule(true, 500, 1000), 1500);
    CHECK_EQ(fallback_backstop.advance(1500, 1000), 2500);
}

static void test_v2_ack_floor_retires_through_frame() {
    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    transport.set_ready(true, all_channels());
    transport.tick(1000);
    transport.tick(1000 + InputTransport::kMetadataSettleUs);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
    CHECK(transport.acknowledge(1u));

    pads[0] = pad_with_buttons(GamepadButton::kA);
    transport.set_input(pads, 1);
    tick_until_reports(transport, 2000000, 2);
    pads[0] = pad_with_buttons(GamepadButton::kA | GamepadButton::kB);
    transport.set_input(pads, 1);
    tick_until_reports(transport, 2000001, 3);
    pads[0] = pad_with_buttons(GamepadButton::kA | GamepadButton::kB | GamepadButton::kX);
    transport.set_input(pads, 1);
    tick_until_reports(transport, 2000002, 4);
    pads[0] = pad_with_buttons(GamepadButton::kA | GamepadButton::kB | GamepadButton::kX | GamepadButton::kY);
    transport.set_input(pads, 1);
    tick_until_reports(transport, 2000003, 5);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 5u);
    CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 14), 5u);

    // Official ackFrame floor: acking frame 3 retires frames 2 and 3, leaves 4 and 5 pending;
    // late, duplicate and lower ids are ignored. An ack beyond the newest pending frame retires
    // the whole queue and records the highest retired frame id.
    CHECK(transport.acknowledge(3u));
    CHECK(!transport.acknowledge(2u));
    CHECK(!transport.acknowledge(3u));
    CHECK(transport.modern_pending_unacked());
    CHECK_EQ(transport.modern_pending_frame_id(), 5u);
    CHECK(transport.acknowledge(99u));
    CHECK(!transport.modern_pending_unacked());
    CHECK_EQ(transport.stats().last_ack_frame_id, 5u);
    CHECK(!transport.acknowledge(4u));  // at/below acknowledged floor
    CHECK(!transport.acknowledge(5u));
    CHECK_EQ(transport.stats().reports_acked, uint64_t(3));
}

static void test_physicality_idle_settle_v2_and_legacy() {
    const uint32_t left_bits = (1u << 18) | (1u << 19);
    const uint32_t right_bits = (1u << 20) | (1u << 21);
    const uint32_t a_bit = 1u << 12;

    // V2: a small stick sample sets both axis bits on the fresh frame; after the idle settle
    // deadline one frame clears them while axes and transition counters stay unchanged.
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = true;
        cfg.version = 10;
        cfg.reliable_version = 10;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        transport.tick(1000 + InputTransport::kMetadataSettleUs);
        CHECK(transport.acknowledge(1u));

        GamepadState small;
        small.rx = 1000;  // ~0.031 normalized: fresh physicality sets bits, settle threshold clears
        pads[0] = small;
        transport.set_input(pads, 1);
        const int64_t t = 2000000;
        transport.tick(t);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
        const auto fresh = fake.last(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(fresh, 14), 2u);
        CHECK_EQ(rd32(fresh, 48), right_bits);
        CHECK_EQ(static_cast<int16_t>(rd16(fresh, 44)), int16_t(1000));
        CHECK(transport.acknowledge(2u));
        CHECK_EQ(transport.next_wake_us(t), t + InputTransport::kPhysicalitySettleUs);

        transport.tick(t + InputTransport::kPhysicalitySettleUs - 1);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
        transport.tick(t + InputTransport::kPhysicalitySettleUs);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 3u);
        const auto settled = fake.last(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(settled, 14), 3u);
        CHECK_EQ(rd32(settled, 48), uint32_t(0));
        CHECK_EQ(static_cast<int16_t>(rd16(settled, 44)), int16_t(1000));
        for (int c = 0; c < 16; c++) CHECK_EQ(settled[20 + c], uint8_t(0));
        CHECK(transport.acknowledge(3u));
        CHECK_EQ(transport.next_wake_us(t + InputTransport::kPhysicalitySettleUs),
                 keepalive_wake(t + InputTransport::kPhysicalitySettleUs));

        // Large stick magnitude > 0.1: settled physicality matches fresh, so no extra frame.
        GamepadState large;
        large.lx = 10000;
        pads[0] = large;
        transport.set_input(pads, 1);
        const int64_t t2 = 3000000;
        transport.tick(t2);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 4u);
        CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 48), left_bits);
        CHECK(transport.acknowledge(4u));
        CHECK_EQ(transport.next_wake_us(t2), keepalive_wake(t2));
        transport.tick(t2 + InputTransport::kPhysicalitySettleUs);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 4u);

        // Held button + small stick: settle clears only the stick bits, keeps button physicality.
        GamepadState held;
        held.buttons = GamepadButton::kA;
        held.rx = 1000;
        pads[0] = held;
        transport.set_input(pads, 1);
        const int64_t t3 = 4000000;
        transport.tick(t3);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 5u);
        CHECK_EQ(rd32(fake.last(InputChannel::UnreliableInput), 48), a_bit | right_bits);
        CHECK(transport.acknowledge(5u));
        CHECK_EQ(transport.next_wake_us(t3), t3 + InputTransport::kPhysicalitySettleUs);
        transport.tick(t3 + InputTransport::kPhysicalitySettleUs);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 6u);
        const auto held_settled = fake.last(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(held_settled, 14), 6u);
        CHECK_EQ(rd32(held_settled, 48), a_bit);
        CHECK_EQ(held_settled[20 + 12], uint8_t(1));  // A transition counter unchanged
        CHECK(transport.acknowledge(6u));
    }

    // Legacy: same settle emits one ordered snapshot with cleared physicality, axes retained.
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = false;
        cfg.version = 10;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_ready(true, channel_set(true, true, false, false));
        transport.tick(100000);
        CHECK_EQ(fake.count(InputChannel::Input), 2u);  // metadata + initial full state

        GamepadState small;
        small.rx = 1000;
        pads[0] = small;
        transport.set_input(pads, 1);
        const int64_t t = 200000;
        transport.tick(t);
        CHECK_EQ(fake.count(InputChannel::Input), 3u);
        const auto fresh = fake.last(InputChannel::Input);
        CHECK_EQ(static_cast<int16_t>(rd16(fresh, 22)), int16_t(1000));
        CHECK_EQ(rd32(fresh, 30), right_bits);
        CHECK_EQ(transport.next_wake_us(t), t + InputTransport::kPhysicalitySettleUs);

        transport.tick(t + InputTransport::kPhysicalitySettleUs - 1);
        CHECK_EQ(fake.count(InputChannel::Input), 3u);
        transport.tick(t + InputTransport::kPhysicalitySettleUs);
        CHECK_EQ(fake.count(InputChannel::Input), 4u);
        const auto settled = fake.last(InputChannel::Input);
        CHECK_EQ(static_cast<int16_t>(rd16(settled, 22)), int16_t(1000));
        CHECK_EQ(rd32(settled, 30), uint32_t(0));
        CHECK_EQ(transport.next_wake_us(t + InputTransport::kPhysicalitySettleUs),
                 keepalive_wake(t + InputTransport::kPhysicalitySettleUs));

        // Keepalive repeats the last sent physicality; it must not re-derive stick bits from
        // the still-deflected small stick and oscillate right_bits/0 every 500 ms.
        const int64_t keepalive_at = keepalive_wake(t + InputTransport::kPhysicalitySettleUs);
        transport.tick(keepalive_at - 1);
        CHECK_EQ(fake.count(InputChannel::Input), 4u);
        transport.tick(keepalive_at);
        CHECK_EQ(fake.count(InputChannel::Input), 5u);
        const auto keepalive = fake.last(InputChannel::Input);
        CHECK_EQ(static_cast<int16_t>(rd16(keepalive, 22)), int16_t(1000));
        CHECK_EQ(rd32(keepalive, 30), uint32_t(0));
    }

    // Legacy v1 reports have no physicality field: no idle-settle scheduling or duplicate report.
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = false;
        cfg.version = 1;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_ready(true, channel_set(true, true, false, false));
        transport.tick(100000);
        CHECK_EQ(fake.count(InputChannel::Input), 1u);  // initial full state, no metadata on v1
        CHECK_EQ(fake.last(InputChannel::Input).size(), 1u + 4u + 1u + 15u);

        GamepadState small;
        small.rx = 1000;
        pads[0] = small;
        transport.set_input(pads, 1);
        const int64_t t = 200000;
        transport.tick(t);
        CHECK_EQ(fake.count(InputChannel::Input), 2u);
        const auto fresh = fake.last(InputChannel::Input);
        CHECK_EQ(static_cast<int16_t>(rd16(fresh, 13)), int16_t(1000));  // v1: header 5 + count + index + buttons + lx/ly = rx offset 13
        CHECK_EQ(transport.next_wake_us(t), keepalive_wake(t));
        transport.tick(t + InputTransport::kPhysicalitySettleUs);
        transport.tick(t + 2 * InputTransport::kPhysicalitySettleUs);
        CHECK_EQ(fake.count(InputChannel::Input), 2u);  // no physicality-only duplicate
    }
}

static void test_v2_backpressure_coalesces_stale_analog_keeps_edges() {
    FakeSend fake;
    InputTransportConfig cfg;
    cfg.modern = true;
    cfg.version = 10;
    cfg.reliable_version = 10;
    InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
    GamepadState pads[4] = {};
    transport.set_input(pads, 1);
    transport.set_ready(true, all_channels());
    transport.tick(1000);
    const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
    transport.tick(t0);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
    CHECK(transport.acknowledge(1u, t0 + 1000));

    // First changed frame queues in libdatachannel; subsequent changes coalesce in the V2 edge
    // backlog instead of being handed to the queued channel.
    fake.unreliable = InputSendDisposition::Queued;
    const int64_t t = t0 + 1000000;
    pads[0] = pad_with_buttons(GamepadButton::kA);
    pads[0].lt = 30000;
    pads[0].lx = 1000;
    pads[1] = pad_with_buttons(GamepadButton::kB);
    pads[1].rt = 20000;
    pads[1].rx = 2000;
    transport.set_input(pads, 0x3, t);
    transport.tick(t);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
    CHECK_EQ(transport.stats().queued_sends, uint64_t(1));
    const auto queued = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(queued[18], uint8_t(2));  // two logical pad slots
    CHECK_EQ(queued[19], uint8_t(0));
    CHECK_EQ(queued[20 + 12], uint8_t(1));  // A press
    CHECK_EQ(queued[56], uint8_t(1));       // pad 1 index
    CHECK_EQ(queued[57 + 13], uint8_t(1));  // B press on pad 1

    fake.unreliable = InputSendDisposition::Backpressured;

    // A release + trigger release on pad 0 (mask keeps pad 1), then X press + pad 1 mask
    // removal, then analog-only stick motion (coalesced), then a right-trigger press+release.
    pads[0] = GamepadState{};
    pads[0].lx = 2000;
    transport.set_input(pads, 0x3, t + 1000);
    pads[0] = pad_with_buttons(GamepadButton::kX);
    pads[0].lx = 3000;
    transport.set_input(pads, 0x1, t + 2000);
    pads[0].lx = 4000;
    transport.set_input(pads, 0x1, t + 3000);
    pads[0].lx = 5000;
    transport.set_input(pads, 0x1, t + 3500);
    pads[0].rt = 25000;
    pads[0].lx = 6000;
    transport.set_input(pads, 0x1, t + 4000);
    pads[0].rt = 0;
    pads[0].lx = 7000;
    transport.set_input(pads, 0x1, t + 5000);
    pads[0].lx = 8000;
    transport.set_input(pads, 0x1, t + 5500);
    pads[0].lx = 9000;
    transport.set_input(pads, 0x1, t + 6000);

    // Retry polling while stalled never hands another frame to the queued channel.
    transport.tick(t + InputTransport::kBackpressureRetryUs);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
    CHECK(transport.stats().backpressure_skips >= 1u);
    transport.tick(t + 2 * InputTransport::kBackpressureRetryUs);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
    CHECK(transport.stats().stale_states_dropped >= 4u);  // lx 4000/5000/8000/9000 coalesced

    // Recovery: one retransmitted queued frame, then the preserved edge states in order; only
    // the latest stick state per edge is sent, never the stale intermediate analog history.
    fake.unreliable = InputSendDisposition::Accepted;
    const int64_t recover = t + 3 * InputTransport::kBackpressureRetryUs;
    CHECK_EQ(transport.next_wake_us(t + 2 * InputTransport::kBackpressureRetryUs), recover);
    tick_until_reports(transport, recover, 7);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 7u);
    std::vector<std::vector<uint8_t>> sent;
    for (const auto &entry : fake.sent)
        if (entry.channel == InputChannel::UnreliableInput) sent.push_back(entry.bytes);
    CHECK_EQ(sent.size(), 7u);
    CHECK_EQ(rd32(sent[2], 14), 2u);  // retransmitted queued frame
    CHECK_EQ(rd32(sent[3], 14), 3u);  // A/lt release with pad 1 still attached
    CHECK_EQ(sent[3][18], uint8_t(2));
    CHECK_EQ(sent[3][20 + 12], uint8_t(2));  // A press+release
    CHECK_EQ(sent[3][57 + 13], uint8_t(1));  // pad 1 B still held
    CHECK_EQ(static_cast<int16_t>(rd16(sent[3], 40)), int16_t(2000));
    CHECK_EQ(rd32(sent[4], 14), 4u);  // X press + pad 1 mask removal, coalesced lx=5000
    CHECK_EQ(sent[4][18], uint8_t(1));
    CHECK_EQ(sent[4][20 + 12], uint8_t(2));
    CHECK_EQ(sent[4][20 + 14], uint8_t(1));
    CHECK_EQ(static_cast<int16_t>(rd16(sent[4], 40)), int16_t(5000));
    CHECK_EQ(rd32(sent[5], 14), 5u);  // right trigger press edge, lx=6000
    CHECK_EQ(sent[5][20 + 14], uint8_t(1));
    CHECK_EQ(rd16(sent[5], 38), uint16_t(25000));
    CHECK_EQ(static_cast<int16_t>(rd16(sent[5], 40)), int16_t(6000));
    CHECK_EQ(rd32(sent[6], 14), 6u);  // trigger release, latest coalesced lx=9000
    CHECK_EQ(sent[6][18], uint8_t(1));
    CHECK_EQ(sent[6][20 + 12], uint8_t(2));
    CHECK_EQ(sent[6][20 + 14], uint8_t(1));
    CHECK_EQ(rd16(sent[6], 36), uint16_t(0));
    CHECK_EQ(rd16(sent[6], 38), uint16_t(0));
    CHECK_EQ(static_cast<int16_t>(rd16(sent[6], 40)), int16_t(9000));

    CHECK(transport.acknowledge(6u, recover + 1000));
    CHECK(!transport.modern_pending_unacked());
    const int64_t idle_wake = transport.next_wake_us(recover + 1000);
    CHECK(idle_wake > recover + 1000 + InputTransport::kRetransmitIntervalUs);
    transport.tick(idle_wake - 1);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 7u);
    transport.tick(idle_wake);
    CHECK_EQ(fake.count(InputChannel::UnreliableInput), 8u);  // keepalive current state
    const auto keepalive = fake.last(InputChannel::UnreliableInput);
    CHECK_EQ(rd32(keepalive, 14), 7u);
    CHECK_EQ(static_cast<int16_t>(rd16(keepalive, 40)), int16_t(9000));
    CHECK_EQ(rd32(keepalive, 48), uint32_t((1u << 14) | (1u << 18) | (1u << 19)));
}

static void test_legacy_stall_trim_preserves_recent_edges() {
    // Sustained backpressure trims stale legacy history but preserves recent edges and the
    // newest state; a short backpressure episode keeps every queued edge.
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = false;
        cfg.version = 10;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, channel_set(true, true, false, false));
        transport.tick(100000);
        const size_t base = fake.count(InputChannel::Input);
        CHECK_EQ(base, 2u);  // metadata + initial state
        CHECK_EQ(fake.count(InputChannel::Control), 1u);

        fake.input = InputSendDisposition::Backpressured;
        const int64_t t = 1000000;
        pads[0] = pad_with_buttons(GamepadButton::kA);
        pads[0].lx = 1000;
        transport.set_input(pads, 1, t);
        transport.tick(t);
        CHECK_EQ(fake.count(InputChannel::Input), base);
        CHECK(transport.stats().backpressure_skips >= 1u);

        // Stale history (older than kLegacyStallRecentUs at recovery).
        pads[0] = GamepadState{};
        pads[0].lx = 2000;
        transport.set_input(pads, 1, t + 10000);
        pads[0] = pad_with_buttons(GamepadButton::kX);
        pads[0].lx = 3000;
        transport.set_input(pads, 1, t + 20000);

        // Recent edges and newest state inside the recent window.
        pads[0] = pad_with_buttons(GamepadButton::kB);
        pads[0].lx = 4000;
        transport.set_input(pads, 1, t + 120000);
        pads[0] = GamepadState{};
        pads[0].lx = 5000;
        transport.set_input(pads, 1, t + 130000);
        pads[0] = pad_with_buttons(GamepadButton::kX);
        pads[0].lx = 6000;
        transport.set_input(pads, 1, t + 140000);
        pads[0].lx = 7000;  // analog-only update coalesces into the X press edge
        transport.set_input(pads, 1, t + 150000);
        pads[0].rt = 25000;
        transport.set_input(pads, 1, t + 160000);
        pads[0].rt = 0;
        transport.set_input(pads, 1, t + 170000);
        pads[1] = pad_with_buttons(GamepadButton::kY);
        transport.set_input(pads, 0x3, t + 180000);

        fake.input = InputSendDisposition::Accepted;
        const int64_t recover = t + 200000;
        transport.tick(recover);
        CHECK_EQ(transport.stats().stale_states_dropped, uint64_t(3));
        CHECK_EQ(fake.count(InputChannel::Input), base + 6u);
        const auto reports = input_reports(fake);
        CHECK_EQ(reports.size(), base + 6u);
        CHECK_EQ(rd16(reports[base + 0], 16), uint16_t(GamepadButton::kB));
        CHECK_EQ(static_cast<int16_t>(rd16(reports[base + 0], 18)), int16_t(4000));
        CHECK_EQ(rd16(reports[base + 1], 16), uint16_t(0));
        CHECK_EQ(static_cast<int16_t>(rd16(reports[base + 1], 18)), int16_t(5000));
        CHECK_EQ(rd16(reports[base + 2], 16), uint16_t(GamepadButton::kX));
        CHECK_EQ(static_cast<int16_t>(rd16(reports[base + 2], 18)), int16_t(7000));
        CHECK_EQ(rd16(reports[base + 3], 28), uint16_t(25000));
        CHECK_EQ(rd16(reports[base + 4], 28), uint16_t(0));
        CHECK_EQ(reports[base + 5][14], uint8_t(1));  // only newly attached pad 1 changed
        CHECK_EQ(reports[base + 5][15], uint8_t(1));
        CHECK_EQ(rd16(reports[base + 5], 16), uint16_t(GamepadButton::kY));
        for (size_t i = 0; i < 6; i++) {
            CHECK(rd16(reports[base + i], 16) != uint16_t(GamepadButton::kA));
            CHECK(static_cast<int16_t>(rd16(reports[base + i], 18)) != int16_t(1000));
            CHECK(static_cast<int16_t>(rd16(reports[base + i], 18)) != int16_t(2000));
            CHECK(static_cast<int16_t>(rd16(reports[base + i], 18)) != int16_t(3000));
        }
        CHECK_EQ(transport.next_wake_us(recover), keepalive_wake(recover));
        transport.tick(keepalive_wake(recover) - 1);
        CHECK_EQ(fake.count(InputChannel::Input), base + 6u);
    }

    // Short backpressure (< kLegacyStallTrimUs) preserves every rapid tap edge in order.
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = false;
        cfg.version = 10;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, channel_set(true, true, false, false));
        transport.tick(100000);
        const size_t base = fake.count(InputChannel::Input);
        CHECK_EQ(base, 2u);
        fake.input = InputSendDisposition::Backpressured;
        const int64_t t = 2000000;
        pads[0] = pad_with_buttons(GamepadButton::kDown);
        transport.set_input(pads, 1, t);
        transport.tick(t);
        pads[0] = GamepadState{};
        transport.set_input(pads, 1, t + 1000);
        pads[0] = pad_with_buttons(GamepadButton::kDown);
        transport.set_input(pads, 1, t + 2000);
        pads[0] = GamepadState{};
        transport.set_input(pads, 1, t + 3000);
        fake.input = InputSendDisposition::Accepted;
        transport.tick(t + 50000);
        CHECK_EQ(transport.stats().stale_states_dropped, uint64_t(0));
        CHECK_EQ(fake.count(InputChannel::Input), base + 4u);
        const auto reports = input_reports(fake);
        CHECK_EQ(rd16(reports[base + 0], 16), uint16_t(GamepadButton::kDown));
        CHECK_EQ(rd16(reports[base + 1], 16), uint16_t(0));
        CHECK_EQ(rd16(reports[base + 2], 16), uint16_t(GamepadButton::kDown));
        CHECK_EQ(rd16(reports[base + 3], 16), uint16_t(0));
        CHECK_EQ(transport.next_wake_us(t + 50000), keepalive_wake(t + 50000));
    }

    // A queued legacy send still drains the next changed snapshot at the backpressure retry.
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = false;
        cfg.version = 10;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, channel_set(true, true, false, false));
        transport.tick(100000);
        const size_t base = fake.count(InputChannel::Input);
        CHECK_EQ(base, 2u);
        fake.input = InputSendDisposition::Queued;
        pads[0] = pad_with_buttons(GamepadButton::kA);
        pads[0].lx = 5000;
        const int64_t t = 3000000;
        transport.set_input(pads, 1, t);
        transport.tick(t);
        CHECK_EQ(fake.count(InputChannel::Input), base + 1u);
        CHECK_EQ(transport.stats().queued_sends, uint64_t(1));
        fake.input = InputSendDisposition::Accepted;
        pads[0].lx = 6000;
        transport.set_input(pads, 1, t + 1000);
        transport.tick(t + 1000);
        CHECK_EQ(fake.count(InputChannel::Input), base + 1u);  // gated until retry
        const int64_t retry = transport.next_wake_us(t + 1000);
        CHECK_EQ(retry, t + InputTransport::kBackpressureRetryUs);
        transport.tick(retry);
        CHECK_EQ(fake.count(InputChannel::Input), base + 2u);
        CHECK_EQ(static_cast<int16_t>(rd16(fake.last(InputChannel::Input), 18)), int16_t(6000));
        CHECK_EQ(transport.next_wake_us(retry), keepalive_wake(retry));
    }
}

static void test_backpressure_reset_clears_stale_state() {
    // V2 reconnect clears queued stale edges and pending frames, then sends the current state.
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = true;
        cfg.version = 10;
        cfg.reliable_version = 10;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, all_channels());
        transport.tick(1000);
        const int64_t t0 = 1000 + InputTransport::kMetadataSettleUs;
        transport.tick(t0);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
        CHECK(transport.acknowledge(1u, t0 + 1000));

        fake.unreliable = InputSendDisposition::Backpressured;
        const int64_t t = t0 + 100000;
        pads[0] = pad_with_buttons(GamepadButton::kA);
        pads[0].lx = 1000;
        transport.set_input(pads, 1, t);
        transport.tick(t);
        pads[0] = GamepadState{};
        pads[0].lx = 2000;
        transport.set_input(pads, 1, t + 1000);
        pads[0] = pad_with_buttons(GamepadButton::kB);
        transport.set_input(pads, 1, t + 2000);
        transport.tick(t + InputTransport::kBackpressureRetryUs);
        CHECK(transport.stats().backpressure_skips >= 1u);

        transport.set_ready(true, channel_set(true, true, false, false));  // reliable/unreliable close
        fake.unreliable = InputSendDisposition::Accepted;
        transport.set_ready(true, all_channels());  // reopen
        const int64_t reopen = t + 50000;
        transport.tick(reopen);
        CHECK_EQ(fake.count(InputChannel::ReliableInput), 2u);  // metadata resent
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 1u);
        transport.tick(reopen + InputTransport::kMetadataSettleUs);
        CHECK_EQ(fake.count(InputChannel::UnreliableInput), 2u);
        const auto frame = fake.last(InputChannel::UnreliableInput);
        CHECK_EQ(rd32(frame, 14), 3u);  // monotonic frame id; old unsent frame 2 never sent
        CHECK_EQ(frame[20 + 12], uint8_t(0));  // stale A edge dropped
        CHECK_EQ(frame[20 + 13], uint8_t(1));  // current B state
        CHECK_EQ(rd32(frame, 48), uint32_t(1u << 13));
        CHECK(transport.acknowledge(3u, reopen + InputTransport::kMetadataSettleUs + 1000));
    }

    // Legacy reconnect clears stale queued history and sends metadata + the current state only.
    {
        FakeSend fake;
        InputTransportConfig cfg;
        cfg.modern = false;
        cfg.version = 10;
        InputTransport transport(cfg, [&](InputChannel ch, const uint8_t *d, size_t n) { return fake(ch, d, n); });
        GamepadState pads[4] = {};
        transport.set_input(pads, 1);
        transport.set_ready(true, channel_set(true, true, false, false));
        transport.tick(100000);
        const size_t base = fake.count(InputChannel::Input);
        CHECK_EQ(base, 2u);

        fake.input = InputSendDisposition::Backpressured;
        const int64_t t = 1000000;
        pads[0] = pad_with_buttons(GamepadButton::kA);
        pads[0].lx = 1000;
        transport.set_input(pads, 1, t);
        transport.tick(t);
        pads[0] = GamepadState{};
        pads[0].lx = 2000;
        transport.set_input(pads, 1, t + 1000);
        pads[0] = pad_with_buttons(GamepadButton::kB);
        transport.set_input(pads, 1, t + 2000);

        transport.set_ready(true, channel_set(true, false, false, false));  // input close
        fake.input = InputSendDisposition::Accepted;
        transport.set_ready(true, channel_set(true, true, false, false));  // reopen
        const int64_t reopen = t + 50000;
        transport.tick(reopen);
        CHECK_EQ(fake.count(InputChannel::Input), base + 2u);  // metadata + current full state
        const auto report = fake.last(InputChannel::Input);
        CHECK_EQ(rd16(report, 16), uint16_t(GamepadButton::kB));
        CHECK_EQ(static_cast<int16_t>(rd16(report, 18)), int16_t(0));
        CHECK_EQ(transport.next_wake_us(reopen), keepalive_wake(reopen));
    }
}

static void test_composite_gamepad_port() {
    struct FakePrimaryGamepad : public ports::GamepadBackendPort {
        std::mutex rumble_mu;
        EventCallback cb;
        int deadzone = -1;
        int poll_count = 0;
        int rumble_calls = 0;
        int last_rumble_slot = -1;
        RumbleState last_rumble{};
        bool virtual_slot[4] = {false, false, false, false};

        void start(EventCallback c) override { cb = std::move(c); }
        void stop() override { cb = {}; }
        void set_deadzone(int percent) override { deadzone = percent; }
        void set_rumble(int index, const RumbleState &r) override {
            std::lock_guard<std::mutex> lock(rumble_mu);
            ++rumble_calls;
            last_rumble_slot = index;
            last_rumble = r;
        }
        void poll() override { ++poll_count; }
        bool is_virtual_pad(int index) const override {
            return (index >= 0 && index < 4) ? virtual_slot[index] : false;
        }
        void emit(int idx, const GamepadState &s, bool present, const std::string &name,
                  bool ps = false) {
            if (cb) cb(idx, s, present, name, ps);
        }
    };

    struct RecordedEvent {
        int slot;
        GamepadState state;
        bool present;
        std::string name;
        bool ps;
        bool is_virtual;
    };

    FakePrimaryGamepad primary;
    CompositeGamepadPort comp(primary);
    std::vector<RecordedEvent> events;

    // Callback re-enters is_virtual_pad() and has_free_companion_slot() (verifies zero deadlock!).
    comp.start([&](int idx, const GamepadState &s, bool present, const std::string &name, bool ps) {
        const bool virt = comp.is_virtual_pad(idx);
        (void)comp.has_free_companion_slot();
        events.push_back({idx, s, present, name, ps, virt});
    });

    // 1. Deadzone and poll forward cleanly to primary.
    comp.set_deadzone(8);
    comp.poll();
    CHECK_EQ(primary.deadzone, 8);
    CHECK_EQ(primary.poll_count, 1);

    // 2. No physical pad: companion binds to slot 0 with is_virtual_pad == false.
    GamepadState phone_s = pad_with_buttons(GamepadButton::kA);
    phone_s.lx = 12000;
    comp.on_companion_input(phone_s, true, "Pixel Phone");
    CHECK_EQ(comp.companion_slot(), 0);
    CHECK(!comp.is_virtual_pad(0));
    CHECK(comp.has_free_companion_slot());
    CHECK_EQ(events.size(), size_t{1});
    CHECK_EQ(events.back().slot, 0);
    CHECK(events.back().present);
    CHECK(!events.back().is_virtual);
    CHECK_EQ(events.back().state.buttons, GamepadButton::kA);

    // Rumble on companion slot 0 is a no-op (never sent to physical primary!).
    RumbleState rumble{};
    rumble.left_motor = 80;
    comp.set_rumble(0, rumble);
    CHECK_EQ(primary.rumble_calls, 0);

    // 3. Physical Xbox pad hotplugs on slot 0: takes slot 0 immediately AND shifts companion to slot 1!
    GamepadState xbox_s = pad_with_buttons(GamepadButton::kX);
    primary.emit(0, xbox_s, true, "Xbox Wireless Controller", false);
    CHECK_EQ(comp.companion_slot(), 1);
    CHECK(!comp.is_virtual_pad(0));
    CHECK(!comp.is_virtual_pad(1));
    CHECK_EQ(events.size(), size_t{3});
    CHECK_EQ(events[1].slot, 0);
    CHECK_EQ(events[1].name, std::string("Xbox Wireless Controller"));
    CHECK_EQ(events[1].state.buttons, GamepadButton::kX);
    CHECK_EQ(events[2].slot, 1);
    CHECK_EQ(events[2].name, std::string("Pixel Phone"));
    CHECK_EQ(events[2].state.buttons, GamepadButton::kA);
    CHECK_EQ(events[2].state.lx, int16_t{12000});

    // Rumble on physical slot 0 forwards to primary; companion slot 1 stays no-op!
    comp.set_rumble(0, rumble);
    CHECK_EQ(primary.rumble_calls, 1);
    CHECK_EQ(primary.last_rumble_slot, 0);
    comp.set_rumble(1, rumble);
    CHECK_EQ(primary.rumble_calls, 1);

    // 4. Physical pad disconnects on slot 0: companion stays on slot 1 (no mid-game slot churn).
    primary.emit(0, GamepadState{}, false, "Xbox Wireless Controller", false);
    CHECK_EQ(comp.companion_slot(), 1);
    GamepadState phone_s2 = pad_with_buttons(GamepadButton::kB);
    comp.on_companion_input(phone_s2, true, "Pixel Phone");
    CHECK_EQ(events.back().slot, 1);
    CHECK_EQ(events.back().state.buttons, GamepadButton::kB);

    // 5. Companion disconnects cleanly.
    comp.on_companion_input(GamepadState{}, false, "Pixel Phone");
    CHECK_EQ(comp.companion_slot(), -1);
    CHECK_EQ(events.back().slot, 1);
    CHECK(!events.back().present);

    // 6. All 4 slots occupied by physical pads -> companion connect rejected, physical untouched.
    for (int i = 0; i < 4; ++i) {
        primary.emit(i, pad_with_buttons(GamepadButton::kY), true, "Physical Pad", false);
    }
    CHECK(!comp.has_free_companion_slot());
    const size_t before_full = events.size();
    comp.on_companion_input(pad_with_buttons(GamepadButton::kA), true, "Phone");
    CHECK_EQ(comp.companion_slot(), -1);
    CHECK_EQ(events.size(), before_full);

    // 7. 3 physical pads (0,1,2) + companion on slot 3 -> 4th physical hotplug releases companion.
    primary.emit(3, GamepadState{}, false, "Physical Pad", false);
    CHECK(comp.has_free_companion_slot());
    comp.on_companion_input(pad_with_buttons(GamepadButton::kA), true, "Phone");
    CHECK_EQ(comp.companion_slot(), 3);
    primary.emit(3, pad_with_buttons(GamepadButton::kMenu), true, "Pad 4", false);
    CHECK_EQ(comp.companion_slot(), -1);
    CHECK(!comp.has_free_companion_slot());
    CHECK_EQ(events.back().slot, 3);
    CHECK_EQ(events.back().name, std::string("Pad 4"));

    comp.stop();

    // 8. Spurious idempotent primary disconnect on companion-owned slot 0 must NOT kill live companion.
    {
        FakePrimaryGamepad spur_primary;
        CompositeGamepadPort spur_comp(spur_primary);
        std::vector<RecordedEvent> spur_events;
        spur_comp.start([&](int idx, const GamepadState &s, bool present, const std::string &name,
                            bool ps) {
            spur_events.push_back({idx, s, present, name, ps, spur_comp.is_virtual_pad(idx)});
        });
        spur_comp.on_companion_input(pad_with_buttons(GamepadButton::kA), true, "Phone");
        CHECK_EQ(spur_comp.companion_slot(), 0);
        const size_t before_spur = spur_events.size();
        spur_primary.emit(0, GamepadState{}, false, "");
        CHECK_EQ(spur_events.size(), before_spur);
        CHECK_EQ(spur_comp.companion_slot(), 0);
        spur_comp.stop();
    }

    // 9. Falsifying Blocker 1 regression: slot-0 physical Xbox takeover cannot be clobbered by a
    //    delayed companion callback on slot 0 (emit_mutex_ serializes state + delivery in FIFO order).
    {
        FakePrimaryGamepad race_primary;
        CompositeGamepadPort race_comp(race_primary);
        std::mutex ev_mu;
        std::vector<RecordedEvent> race_events;
        std::atomic<bool> block_next_cb{false};
        std::atomic<bool> entered_cb{false};
        std::atomic<bool> release_cb{false};

        race_comp.start([&](int idx, const GamepadState &s, bool present, const std::string &name,
                            bool ps) {
            if (block_next_cb.exchange(false, std::memory_order_acq_rel)) {
                entered_cb.store(true, std::memory_order_release);
                while (!release_cb.load(std::memory_order_acquire)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            const bool virt = race_comp.is_virtual_pad(idx);
            (void)race_comp.has_free_companion_slot();
            std::lock_guard<std::mutex> lock(ev_mu);
            race_events.push_back({idx, s, present, name, ps, virt});
        });

        // Companion claims slot 0, then a second companion update enters callback and pauses.
        race_comp.on_companion_input(pad_with_buttons(GamepadButton::kA), true, "Phone");
        CHECK_EQ(race_comp.companion_slot(), 0);
        block_next_cb.store(true, std::memory_order_release);

        std::thread t_comp([&] {
            race_comp.on_companion_input(GamepadState{}, false, "Phone");
        });
        while (!entered_cb.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        // Physical Xbox attaches on slot 0 while companion disconnect callback is still running.
        std::thread t_phys([&] {
            race_primary.emit(0, pad_with_buttons(GamepadButton::kX), true, "Xbox", false);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        release_cb.store(true, std::memory_order_release);
        t_comp.join();
        t_phys.join();

        // Final delivery on slot 0 MUST be Xbox present=true (never clobbered to present=false!).
        CHECK_EQ(race_events.size(), size_t{3});
        CHECK_EQ(race_events[1].slot, 0);
        CHECK(!race_events[1].present);
        CHECK_EQ(race_events[1].name, std::string("Phone"));
        CHECK_EQ(race_events[2].slot, 0);
        CHECK(race_events[2].present);
        CHECK_EQ(race_events[2].name, std::string("Xbox"));
        CHECK_EQ(race_events[2].state.buttons, GamepadButton::kX);
        race_comp.stop();
    }

    // 10. Concurrent multithreaded stress (TSan check: primary + companion + rumble + stop).
    {
        FakePrimaryGamepad stress_primary;
        CompositeGamepadPort stress_comp(stress_primary);
        std::atomic<int> cb_count{0};
        stress_comp.start([&](int idx, const GamepadState &, bool, const std::string &, bool) {
            (void)stress_comp.is_virtual_pad(idx);
            cb_count.fetch_add(1, std::memory_order_relaxed);
        });
        std::thread t_phys([&] {
            for (int i = 0; i < 100; ++i) {
                stress_primary.emit(0, pad_with_buttons(GamepadButton::kA), (i & 1) == 0, "Xbox");
                stress_comp.set_rumble(0, rumble);
            }
        });
        std::thread t_comp([&] {
            for (int i = 0; i < 100; ++i) {
                stress_comp.on_companion_input(pad_with_buttons(GamepadButton::kB), (i % 10) != 9,
                                               "Phone");
                stress_comp.set_rumble(1, rumble);
            }
        });
        t_phys.join();
        t_comp.join();
        stress_comp.stop();
        CHECK(cb_count.load() > 0);
    }
}

static void test_trigger_sensitivity_and_rumble_scaling_router() {
    // 1. ControllerInputRouter applies trigger sensitivity immediately and renormalizes active pads.
    ControllerInputRouter router(0, 0, 0);
    GamepadState delivered{};
    int deliveries = 0;
    router.set_stream_sink([&](const GamepadState pads[4], uint8_t mask) {
        if (mask & 1u) delivered = pads[0];
        ++deliveries;
    });
    router.set_live(true);

    GamepadState raw{};
    raw.lt = 2000;   // below hair-trigger noise floor
    raw.rt = 16384;  // hair-trigger saturation threshold
    router.update_pad(0, raw, true, "Xbox Wireless Controller", false, false);
    CHECK_EQ(delivered.lt, uint16_t(2000));
    CHECK_EQ(delivered.rt, uint16_t(16384));

    // Switching to Hair trigger renormalizes the held pad immediately without waiting for next event.
    const int before = deliveries;
    router.set_trigger_sensitivity(1);
    CHECK(deliveries > before);
    CHECK_EQ(delivered.lt, uint16_t(0));
    CHECK_EQ(delivered.rt, PadAxis::kTriggerMax);

    // Switching back to Standard restores raw analog travel.
    router.set_trigger_sensitivity(0);
    CHECK_EQ(delivered.lt, uint16_t(2000));
    CHECK_EQ(delivered.rt, uint16_t(16384));

    // 2. Rumble scaling helper produces expected intensities for all 4 Settings levels.
    RumbleState rumble{};
    rumble.left_motor = 80;
    rumble.right_motor = 60;
    rumble.left_trigger = 40;
    rumble.right_trigger = 20;
    rumble.duration_ms = 500;
    const RumbleState low = scale_rumble(rumble, SettingsState::kRumblePct[1]);
    CHECK_EQ(low.left_motor, uint8_t(32));
    CHECK_EQ(low.right_motor, uint8_t(24));
    CHECK_EQ(low.left_trigger, uint8_t(16));
    CHECK_EQ(low.right_trigger, uint8_t(8));
    CHECK_EQ(low.duration_ms, uint16_t(500));

    const RumbleState med = scale_rumble(rumble, SettingsState::kRumblePct[2]);
    CHECK_EQ(med.left_motor, uint8_t(56));
    CHECK_EQ(med.right_motor, uint8_t(42));
    CHECK_EQ(med.left_trigger, uint8_t(28));
    CHECK_EQ(med.right_trigger, uint8_t(14));
}

int main() {
    test_evdev_axis_mapping();
    test_controller_input_state_and_router();
    test_v2_aggregation_and_local_coop_policy();
    test_input_mode_and_legacy_codec();
    test_modern_input_transport();
    test_v2_ack_floor_retires_through_frame();
    test_physicality_idle_settle_v2_and_legacy();
    test_fast_press_release_transition_counters();
    test_v2_aggregated_transport_frames();
    test_legacy_input_transport();
    test_legacy_edge_queue();
    test_legacy_event_driven_bursts();
    test_legacy_closed_retry_preserves_ordered_edges();
    test_legacy_queue_bound_preserves_latest_edges();
    test_repeated_dpad_edges_and_remote_pad();
    test_controller_runtime_input_isolation();
    test_v2_ack_silence_retries_and_edges();
    test_input_keepalive_and_stream_relative_timestamps();
    test_v2_injected_loss_recovery();
    test_v2_known_rtt_unconditional_retry();
    test_repeated_dpad_burst_transports();
    test_registration_and_closed_retry();
    test_media_ready_and_bootstrap_order();
    test_datachannel_send_queued_and_backpressure_semantics();
    test_input_latency_metrics_and_send_failures();
    test_queued_input_overflow();
    test_deadzone_handoff_and_v2_immediate_changes();
    test_v2_camera_release_transient_loss_reorder();
    test_v2_queued_channel_coalesces_bursts();
    test_v2_backpressure_coalesces_stale_analog_keeps_edges();
    test_legacy_stall_trim_preserves_recent_edges();
    test_backpressure_reset_clears_stale_state();
    test_evdev_frame_and_slot_policy();
    test_evdev_scan_cache_and_input_port_sink();
    test_evdev_hotplug_revalidation_and_backstop();
    test_composite_gamepad_port();
    test_trigger_sensitivity_and_rumble_scaling_router();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
