// Tizen TV remote key mapping and W3C standard Gamepad API state conversion.
// Pure C++17: host-testable without SDL, Emscripten or webapis headers.
#pragma once

#include <cstdint>
#include <string>

#include "core/domain/input.hpp"

namespace xs::tizen {

// Tizen TV keyCodes delivered by tizen.tvinputdevice and browser KeyboardEvent.keyCode.
inline constexpr int kKeyBackspace = 8;
inline constexpr int kKeyEnter = 13;
inline constexpr int kKeyEscape = 27;
inline constexpr int kKeyLeft = 37;
inline constexpr int kKeyUp = 38;
inline constexpr int kKeyRight = 39;
inline constexpr int kKeyDown = 40;
inline constexpr int kKeyColorF0Red = 403;
inline constexpr int kKeyColorF1Green = 404;
inline constexpr int kKeyColorF2Yellow = 405;
inline constexpr int kKeyColorF3Blue = 406;
inline constexpr int kKeyInfo = 457;
inline constexpr int kKeyReturn = 10009;
inline constexpr int kKeyExit = 10182;
inline constexpr int kKeyMediaPlayPause = 10252;

// Shell navigation action for a Tizen remote key. The TV remote Return key (10009) is Back.
UiAction map_key(int keycode);
// Remote button -> virtual gamepad button bit while streaming (0 = not a gamepad button).
uint16_t map_stream_pad_key(int keycode);
// Stream menu keys: remote Exit (10182) and Info (457).
bool is_stream_menu_key(int keycode);

// W3C standard Gamepad API snapshot (navigator.getGamepads()[index]).
inline constexpr int kW3cButtonCount = 17;
struct W3cGamepad {
    bool present = false;
    bool standard_mapping = true;
    bool playstation_hint = false;
    float axes[4] = {0.0f, 0.0f, 0.0f, 0.0f};  // LX, LY, RX, RY in [-1, 1], Y down-positive
    float buttons[kW3cButtonCount] = {};        // analog values in [0, 1]
};

// Converts a standard W3C Gamepad snapshot to wire-ready GamepadState. Raw axes are preserved
// (deadzone 0, the official client default); optional radial deadzone matches the controller
// setting.
GamepadState map_w3c_gamepad(const W3cGamepad &pad, int deadzone_percent = 0);
// Gamepad.id heuristic for PlayStation controller prompt layout.
bool looks_playstation(const std::string &id);

}  // namespace xs::tizen
