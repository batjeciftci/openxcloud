#include "adapters/remote/remote_input.hpp"

namespace xs::remote {

UiAction classify(const SDL_KeyboardEvent &k) {
    switch (k.keysym.scancode) {
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_SELECT:
            return UiAction::Confirm;
        case SDL_SCANCODE_WEBOS_BACK:  // the remote's Back (SDL-webOS custom scancode)
        case SDL_SCANCODE_AC_BACK:
        case SDL_SCANCODE_ESCAPE:
            return UiAction::Back;
        case SDL_SCANCODE_WEBOS_EXIT:
            return UiAction::Exit;
        case SDL_SCANCODE_UP:
            return UiAction::Up;
        case SDL_SCANCODE_DOWN:
            return UiAction::Down;
        case SDL_SCANCODE_LEFT:
            return UiAction::Left;
        case SDL_SCANCODE_RIGHT:
            return UiAction::Right;
        case SDL_SCANCODE_WEBOS_CH_UP:
            return UiAction::PageUp;
        case SDL_SCANCODE_WEBOS_CH_DOWN:
            return UiAction::PageDown;
        case SDL_SCANCODE_WEBOS_GUIDE:
            return UiAction::Menu;
        default:
            return UiAction::None;
    }
}

// Remote button -> gamepad button while streaming (0 = not a gamepad button).
uint16_t pad_button(SDL_Scancode sc) {
    switch (static_cast<int>(sc)) {
        case SDL_SCANCODE_UP: return GamepadButton::kUp;
        case SDL_SCANCODE_DOWN: return GamepadButton::kDown;
        case SDL_SCANCODE_LEFT: return GamepadButton::kLeft;
        case SDL_SCANCODE_RIGHT: return GamepadButton::kRight;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_WEBOS_GREEN: return GamepadButton::kA;
        case SDL_SCANCODE_WEBOS_BACK:
        case SDL_SCANCODE_AC_BACK:
        case SDL_SCANCODE_ESCAPE:
        case SDL_SCANCODE_WEBOS_RED: return GamepadButton::kB;
        case SDL_SCANCODE_WEBOS_BLUE: return GamepadButton::kX;
        case SDL_SCANCODE_WEBOS_YELLOW: return GamepadButton::kY;
        case SDL_SCANCODE_0:  // the Guide button never reaches apps on webOS 4
        case SDL_SCANCODE_WEBOS_GUIDE: return GamepadButton::kGuide;
        case SDL_SCANCODE_WEBOS_CH_UP: return GamepadButton::kMenu;
        case SDL_SCANCODE_WEBOS_CH_DOWN: return GamepadButton::kView;
        default: return 0;
    }
}


}  // namespace xs::remote
