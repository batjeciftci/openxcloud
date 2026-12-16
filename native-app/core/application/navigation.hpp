// Pure focus navigation over a list/grid: semantic UiActions -> next focus index, plus gamepad
// report gating between UI navigation and active streaming.
#pragma once

#include "domain/input.hpp"

namespace xs::application {

// Physical pads stay registered for the whole session: keep `mask` unchanged while UI owns input,
// but report neutral states so menus/PiP never leak held inputs to the console.
inline uint8_t gamepad_stream_report(const GamepadState pads[4], uint8_t mask, bool live, GamepadState out[4]) {
    for (int i = 0; i < 4; i++) out[i] = live ? pads[i] : GamepadState{};
    return mask;
}

// Returns focus in [0, count) or -1 when count <= 0. `columns` > 1 enables 2D grid movement.
inline int navigate_focus(int focus, int count, UiAction action, int columns = 1) {
    if (count <= 0) return -1;
    if (focus < 0 || focus >= count) focus = 0;
    const int cols = columns > 0 ? columns : 1;
    switch (action) {
        case UiAction::Left:
        case UiAction::Back: return focus > 0 ? focus - 1 : 0;
        case UiAction::Right:
        case UiAction::Confirm: return focus + 1 < count ? focus + 1 : focus;
        case UiAction::Up: return focus - cols >= 0 ? focus - cols : focus;
        case UiAction::Down: return focus + cols < count ? focus + cols : focus;
        case UiAction::PageUp: return focus - cols >= 0 ? focus - cols : 0;
        case UiAction::PageDown: return focus + cols < count ? focus + cols : count - 1;
        default: return focus;
    }
}

}  // namespace xs::application
