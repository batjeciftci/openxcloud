// Deterministic host unit tests for DesktopKeyboardPad virtual Xbox controller layout,
// dual-key overlap tracking, diagonal stick normalization, opposing-axis cancel, and release safety.
#include <cstdio>
#include <string>

#include "adapters/desktop_keyboard_pad.hpp"
#include "adapters/desktop_platform_info.hpp"

using namespace xs;
using namespace xs::desktop;

namespace {

int g_checks = 0;
int g_fail = 0;

#define CHECK(cond)                                                                     \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(cond)) {                                                                  \
            ++g_fail;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                               \
    } while (0)

#define CHECK_EQ(a, b)                                                                  \
    do {                                                                                \
        ++g_checks;                                                                     \
        auto _a = (a);                                                                  \
        auto _b = (b);                                                                  \
        if (!(_a == _b)) {                                                              \
            ++g_fail;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                               \
    } while (0)

void test_disabled_by_default_and_toggle() {
    DesktopKeyboardPad pad;
    CHECK(!pad.enabled());
    CHECK(!pad.has_held_keys());
    CHECK_EQ(std::string(DesktopKeyboardPad::kVirtualPadName),
             std::string("Keyboard (Virtual Xbox)"));
    // Keys are never consumed while disabled.
    CHECK(!pad.on_key(kKbdScancodeW, true));
    CHECK(!pad.on_key(kKbdScancodeSpace, true));
    CHECK(gamepad_equal(pad.state(), GamepadState{}));

    CHECK(pad.toggle());
    CHECK(pad.enabled());
    CHECK(pad.on_key(kKbdScancodeSpace, true));
    CHECK_EQ(pad.state().buttons, GamepadButton::kA);

    // Toggling OFF releases all held keys immediately.
    CHECK(!pad.toggle());
    CHECK(!pad.enabled());
    CHECK(!pad.has_held_keys());
    CHECK(gamepad_equal(pad.state(), GamepadState{}));
}

void test_sticks_opposing_and_diagonals() {
    DesktopKeyboardPad pad;
    pad.set_enabled(true);

    // Left stick WASD orthogonal.
    CHECK(pad.on_key(kKbdScancodeW, true));
    CHECK_EQ(pad.state().lx, int16_t(0));
    CHECK_EQ(pad.state().ly, PadAxis::kMax);

    // Opposing W+S cancels cleanly to 0.
    CHECK(pad.on_key(kKbdScancodeS, true));
    CHECK_EQ(pad.state().ly, int16_t(0));
    CHECK(pad.on_key(kKbdScancodeW, false));
    CHECK_EQ(pad.state().ly, static_cast<int16_t>(-PadAxis::kMax));
    CHECK(pad.on_key(kKbdScancodeS, false));
    CHECK_EQ(pad.state().ly, int16_t(0));

    // Diagonal W+D normalizes to unit-circle axis value.
    CHECK(pad.on_key(kKbdScancodeW, true));
    CHECK(pad.on_key(kKbdScancodeD, true));
    CHECK_EQ(pad.state().lx, DesktopKeyboardPad::kDiagonalAxis);
    CHECK_EQ(pad.state().ly, DesktopKeyboardPad::kDiagonalAxis);

    // Right stick IJKL orthogonal & diagonal & cancel.
    CHECK(pad.on_key(kKbdScancodeI, true));
    CHECK_EQ(pad.state().rx, int16_t(0));
    CHECK_EQ(pad.state().ry, PadAxis::kMax);
    CHECK(pad.on_key(kKbdScancodeJ, true));
    CHECK_EQ(pad.state().rx, static_cast<int16_t>(-DesktopKeyboardPad::kDiagonalAxis));
    CHECK_EQ(pad.state().ry, DesktopKeyboardPad::kDiagonalAxis);
    CHECK(pad.on_key(kKbdScancodeL, true));
    CHECK_EQ(pad.state().rx, int16_t(0));
    CHECK_EQ(pad.state().ry, PadAxis::kMax);

    CHECK(pad.release_all());
    CHECK(!pad.release_all());
    CHECK(pad.enabled());
    CHECK(gamepad_equal(pad.state(), GamepadState{}));
}

void test_buttons_triggers_and_dual_key_overlap() {
    DesktopKeyboardPad pad;
    pad.set_enabled(true);

    // Dual-key overlap: holding Space + pressing/releasing Enter keeps A held until Space releases.
    CHECK(pad.on_key(kKbdScancodeSpace, true));
    CHECK(pad.on_key(kKbdScancodeReturn, true));
    CHECK_EQ(pad.state().buttons, GamepadButton::kA);
    CHECK(pad.on_key(kKbdScancodeReturn, false));
    CHECK_EQ(pad.state().buttons, GamepadButton::kA);
    CHECK(pad.on_key(kKbdScancodeSpace, false));
    CHECK_EQ(pad.state().buttons, uint16_t(0));

    // Face buttons, bumpers, View/Menu, L3/R3, D-pad.
    struct Mapping {
        int scancode;
        uint16_t expected_bit;
    };
    const Mapping mappings[] = {
        {kKbdScancodeSpace, GamepadButton::kA},
        {kKbdScancodeReturn, GamepadButton::kA},
        {kKbdScancodeKpEnter, GamepadButton::kA},
        {kKbdScancodeC, GamepadButton::kB},
        {kKbdScancodeBackspace, GamepadButton::kB},
        {kKbdScancodeE, GamepadButton::kX},
        {kKbdScancodeX, GamepadButton::kX},
        {kKbdScancodeR, GamepadButton::kY},
        {kKbdScancodeY, GamepadButton::kY},
        {kKbdScancodeQ, GamepadButton::kLB},
        {kKbdScancodeF, GamepadButton::kRB},
        {kKbdScancode1, GamepadButton::kView},
        {kKbdScancodeZ, GamepadButton::kView},
        {kKbdScancode2, GamepadButton::kMenu},
        {kKbdScancodeM, GamepadButton::kMenu},
        {kKbdScancodeLCtrl, GamepadButton::kLS},
        {kKbdScancodeB, GamepadButton::kRS},
        {kKbdScancodeUp, GamepadButton::kUp},
        {kKbdScancodeDown, GamepadButton::kDown},
        {kKbdScancodeLeft, GamepadButton::kLeft},
        {kKbdScancodeRight, GamepadButton::kRight},
    };
    for (const auto &m : mappings) {
        CHECK(pad.on_key(m.scancode, true));
        CHECK_EQ(pad.state().buttons, m.expected_bit);
        CHECK(pad.on_key(m.scancode, false));
        CHECK_EQ(pad.state().buttons, uint16_t(0));
    }

    // Triggers: Left Shift -> LT; Right Shift / V -> RT (with overlap safety).
    CHECK(pad.on_key(kKbdScancodeLShift, true));
    CHECK_EQ(pad.state().lt, PadAxis::kTriggerMax);
    CHECK_EQ(pad.state().rt, uint16_t(0));
    CHECK(pad.on_key(kKbdScancodeRShift, true));
    CHECK(pad.on_key(kKbdScancodeV, true));
    CHECK_EQ(pad.state().rt, PadAxis::kTriggerMax);
    CHECK(pad.on_key(kKbdScancodeV, false));
    CHECK_EQ(pad.state().rt, PadAxis::kTriggerMax);
    CHECK(pad.on_key(kKbdScancodeRShift, false));
    CHECK_EQ(pad.state().rt, uint16_t(0));
    CHECK(pad.on_key(kKbdScancodeLShift, false));
    CHECK_EQ(pad.state().lt, uint16_t(0));

    // Reserved shell/system shortcuts must never be mapped by DesktopKeyboardPad.
    CHECK(!DesktopKeyboardPad::is_mapped_scancode(kSdlScancodeF1));
    CHECK(!DesktopKeyboardPad::is_mapped_scancode(kSdlScancodeTab));
    CHECK(!DesktopKeyboardPad::is_mapped_scancode(kSdlScancodeF8));
    CHECK(!DesktopKeyboardPad::is_mapped_scancode(kSdlScancodeF11));
    CHECK(!DesktopKeyboardPad::is_mapped_scancode(kSdlScancodeEscape));
    CHECK(!pad.on_key(kSdlScancodeF1, true));
    CHECK(!pad.on_key(kSdlScancodeTab, true));
    CHECK(!pad.on_key(kSdlScancodeF11, true));
}

}  // namespace

int main() {
    test_disabled_by_default_and_toggle();
    test_sticks_opposing_and_diagonals();
    test_buttons_triggers_and_dual_key_overlap();
    if (g_fail != 0) {
        std::fprintf(stderr, "desktop-keyboard-pad: %d/%d checks FAILED\n", g_fail, g_checks);
        return 1;
    }
    std::printf("desktop-keyboard-pad: %d checks passed\n", g_checks);
    return 0;
}
