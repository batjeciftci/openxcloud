// Pure merge/dedupe for connected controllers reported by evdev and TV Bluetooth status.
#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace xs::application {

inline std::string connected_controller_key(std::string_view name) {
    std::string key;
    key.reserve(name.size());
    for (char ch : name) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c - 'A' + 'a');
        key.push_back(static_cast<char>(c));
    }
    return key;
}

// Evdev names come first, in slot order and one per open controller, so identical models stay
// separate rows. Bluetooth only adds names evdev cannot see yet: paired devices are matched to
// evdev by name, so a second paired controller of the same model reads as connected even while it
// is switched off.
inline std::vector<std::string> merge_connected_controllers(const std::vector<std::string> &evdev_names,
                                                            const std::vector<std::string> &bluetooth_names) {
    std::vector<std::string> out;
    std::vector<std::string> seen;
    for (const auto &name : evdev_names) {
        if (name.empty()) continue;
        seen.push_back(connected_controller_key(name));
        out.push_back(name);
    }
    for (const auto &name : bluetooth_names) {
        std::string key = connected_controller_key(name);
        if (key.empty() || std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
        seen.push_back(std::move(key));
        out.push_back(name);
    }
    return out;
}

}  // namespace xs::application
