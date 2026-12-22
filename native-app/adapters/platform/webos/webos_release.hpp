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

// The TV remote Guide key reaches the app when it requests the Guide access policy on
// releases whose key filters honor it: webOS 4.5 (starfish 4.10) and later. webOS 4.0
// (starfish 4.4) and 3.x keep the TV's own Guide action.
inline bool webos_remote_guide_key_supported(const std::vector<int> &version) {
    const int major = version.size() > 0 ? version[0] : 0;
    const int minor = version.size() > 1 ? version[1] : 0;
    return major >= 5 || (major == 4 && minor >= 10);
}

}  // namespace xs
