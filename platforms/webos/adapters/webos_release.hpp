// Parser for /etc/starfish-release and release-gated platform capabilities.
#pragma once

#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace xs {

// Extracts the version after "release", e.g. "Rockhopper release 3.9.3-6280413 (...)" -> "3.9.3".
inline std::string parse_starfish_release(std::string_view text) {
    size_t pos = text.find("release");
    if (pos == std::string_view::npos) return {};
    pos += 7;
    while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) pos++;
    size_t end = pos;
    while (end < text.size() &&
           (std::isdigit(static_cast<unsigned char>(text[end])) || text[end] == '.'))
        end++;
    if (end == pos || !std::isdigit(static_cast<unsigned char>(text[pos]))) return {};
    std::string out(text.substr(pos, end - pos));
    while (!out.empty() && out.back() == '.') out.pop_back();
    return out;
}

// In-app Bluetooth2 pairing is the webOS 4.x legacy path: webOS 3.x ships only the older
// bluetooth service, and webOS 5+ pair controllers in the TV's Bluetooth settings.
inline bool webos_bluetooth2_pairing_supported(const std::vector<int> &version) {
    return !version.empty() && version[0] == 4;
}

// Smooth UI motion/animations follow the modern decoder tier (webOS 5+); legacy 3.5-4.x disable it.
inline bool webos_fluid_motion_supported(const std::vector<int> &version) {
    return !version.empty() && version[0] >= 5;
}

}  // namespace xs
