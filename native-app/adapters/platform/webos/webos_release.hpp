// Parser for /etc/starfish-release, the webOS 3.x/4.x release file used when the
// /var/run/nyx/os_info.json runtime file is absent.
#pragma once

#include <cctype>
#include <string>
#include <string_view>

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

}  // namespace xs
