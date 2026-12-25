// Gamepad classification from evdev names; PlayStation layout detection.
#pragma once

#include <string>

namespace xs {

bool is_playstation_gamepad(const std::string &name);
// Remotes expose navigation keys and pointer axes but are not gamepads.
bool is_remote_input_name(const std::string &name);

}  // namespace xs
