#include "tizen/adapters/tizen_input_map.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace xs::tizen {

UiAction map_key(int keycode) {
    switch (keycode) {
        case kKeyReturn:
        case kKeyBackspace:
        case kKeyEscape:
            return UiAction::Back;
        case kKeyExit:
            return UiAction::Exit;
        case kKeyEnter:
            return UiAction::Confirm;
        case kKeyUp:
            return UiAction::Up;
        case kKeyDown:
            return UiAction::Down;
        case kKeyLeft:
            return UiAction::Left;
        case kKeyRight:
            return UiAction::Right;
        case kKeyInfo:
            return UiAction::Menu;
        default:
            return UiAction::None;
    }
}

namespace {
UiAction map_scancode_key(int scancode) {
    switch (scancode) {
        case kSdlScancodeUp:
            return UiAction::Up;
        case kSdlScancodeDown:
            return UiAction::Down;
        case kSdlScancodeLeft:
            return UiAction::Left;
        case kSdlScancodeRight:
            return UiAction::Right;
        case kSdlScancodeReturn:
        case kSdlScancodeKPEnter:
            return UiAction::Confirm;
        case kSdlScancodeBackspace:
        case kSdlScancodeEscape:
        case kSdlScancodeACBack:
            return UiAction::Back;
        case kSdlScancodeMenu:
        case kSdlScancodeApplication:
            return UiAction::Menu;
        default:
            return UiAction::None;
    }
}

uint16_t map_scancode_stream_pad_key(int scancode) {
    switch (scancode) {
        case kSdlScancodeUp:
            return GamepadButton::kUp;
        case kSdlScancodeDown:
            return GamepadButton::kDown;
        case kSdlScancodeLeft:
            return GamepadButton::kLeft;
        case kSdlScancodeRight:
            return GamepadButton::kRight;
        case kSdlScancodeReturn:
        case kSdlScancodeKPEnter:
            return GamepadButton::kA;
        case kSdlScancodeBackspace:
        case kSdlScancodeEscape:
        case kSdlScancodeACBack:
            return GamepadButton::kB;
        case kSdlScancodeMenu:
        case kSdlScancodeApplication:
            return GamepadButton::kMenu;
        default:
            return 0;
    }
}
}  // namespace

UiAction map_key_with_scancode(int scancode, int keycode) {
    if (scancode == kSdlScancodeUnknown) return map_key(keycode);
    return map_scancode_key(scancode);
}

uint16_t map_stream_pad_key(int keycode) {
    switch (keycode) {
        case kKeyEnter:
        case kKeyColorF1Green:
            return GamepadButton::kA;
        case kKeyReturn:
        case kKeyBackspace:
        case kKeyEscape:
        case kKeyColorF0Red:
            return GamepadButton::kB;
        case kKeyColorF3Blue:
            return GamepadButton::kX;
        case kKeyColorF2Yellow:
            return GamepadButton::kY;
        case kKeyUp:
            return GamepadButton::kUp;
        case kKeyDown:
            return GamepadButton::kDown;
        case kKeyLeft:
            return GamepadButton::kLeft;
        case kKeyRight:
            return GamepadButton::kRight;
        case kKeyMediaPlayPause:
            return GamepadButton::kMenu;
        default:
            return 0;
    }
}

uint16_t map_stream_pad_key_with_scancode(int scancode, int keycode) {
    if (scancode == kSdlScancodeUnknown) return map_stream_pad_key(keycode);
    return map_scancode_stream_pad_key(scancode);
}

bool is_stream_menu_key(int keycode) { return keycode == kKeyExit || keycode == kKeyInfo; }

bool looks_playstation(const std::string &id) {
    std::string lower;
    lower.reserve(id.size());
    for (const unsigned char c : id) lower.push_back(static_cast<char>(std::tolower(c)));
    static const char *const kHints[] = {"dualshock", "dualsense", "playstation", "sony", "054c", "ps4", "ps5"};
    for (const char *hint : kHints) {
        if (lower.find(hint) != std::string::npos) return true;
    }
    return false;
}

namespace {
int16_t axis_to_raw(float value) {
    if (!std::isfinite(value)) return 0;
    const double scaled = std::clamp(static_cast<double>(value), -1.0, 1.0) * PadAxis::kMax;
    return static_cast<int16_t>(std::lround(scaled));
}

uint16_t trigger_to_raw(float value) {
    if (!std::isfinite(value)) return 0;
    const double scaled = std::clamp(static_cast<double>(value), 0.0, 1.0) * PadAxis::kTriggerMax;
    return static_cast<uint16_t>(std::lround(scaled));
}
}  // namespace

GamepadState map_w3c_gamepad(const W3cGamepad &pad, int deadzone_percent) {
    GamepadState state;
    if (!pad.present || !pad.standard_mapping) return state;

    const auto pressed = [&pad](int index) { return pad.buttons[index] >= 0.5f; };
    uint16_t buttons = 0;
    if (pressed(0)) buttons |= GamepadButton::kA;
    if (pressed(1)) buttons |= GamepadButton::kB;
    if (pressed(2)) buttons |= GamepadButton::kX;
    if (pressed(3)) buttons |= GamepadButton::kY;
    if (pressed(4)) buttons |= GamepadButton::kLB;
    if (pressed(5)) buttons |= GamepadButton::kRB;
    if (pressed(8)) buttons |= GamepadButton::kView;
    if (pressed(9)) buttons |= GamepadButton::kMenu;
    if (pressed(10)) buttons |= GamepadButton::kLS;
    if (pressed(11)) buttons |= GamepadButton::kRS;
    if (pressed(12)) buttons |= GamepadButton::kUp;
    if (pressed(13)) buttons |= GamepadButton::kDown;
    if (pressed(14)) buttons |= GamepadButton::kLeft;
    if (pressed(15)) buttons |= GamepadButton::kRight;
    if (pressed(16)) buttons |= GamepadButton::kGuide;
    state.buttons = buttons;

    state.lx = axis_to_raw(pad.axes[0]);
    state.ly = static_cast<int16_t>(-axis_to_raw(pad.axes[1]));
    state.rx = axis_to_raw(pad.axes[2]);
    state.ry = static_cast<int16_t>(-axis_to_raw(pad.axes[3]));
    state.lt = trigger_to_raw(pad.buttons[6]);
    state.rt = trigger_to_raw(pad.buttons[7]);
    return apply_deadzone(state, deadzone_percent);
}

}  // namespace xs::tizen
