// Gamepad identification from evdev/sysfs names and USB IDs; PlayStation layout detection.
#pragma once

#include <string>

namespace xs {

bool is_playstation_gamepad(const std::string &name);
// Accepts DualSense/DualShock, Xbox, Switch and common third-party pads; rejects remotes/pointers.
bool looks_like_gamepad(const std::string &name, const std::string &vendor, const std::string &product);

}  // namespace xs
