// webOS screenshot service bridge for dev-only full TV composite capture.
// Calls the platform capture service (DISPLAY + source video plane) when available; never
// captures automatically and never sends bytes anywhere except the caller's local socket.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace xs::webos {

// Requests one full-screen composite (UI + hardware video plane when the TV supports it) as PNG.
bool capture_screen_composite(std::vector<uint8_t> &png, std::string &error);

}  // namespace xs::webos
