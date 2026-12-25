// Remote / Magic Remote / keyboard scancodes -> semantic UiAction and gamepad button bits.
#pragma once

#include <cstdint>

#include <SDL2/SDL.h>

#include "core/domain/input.hpp"

namespace xs::remote {

UiAction classify(const SDL_KeyboardEvent &key);
// Remote button -> gamepad button bit while streaming (0 = not a gamepad button).
uint16_t pad_button(SDL_Scancode scancode);

}  // namespace xs::remote
