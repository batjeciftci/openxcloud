// Pure merge/dedupe for connected controllers reported by evdev and TV Bluetooth status.
#pragma once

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

// Evdev names come first; Bluetooth names add controllers that evdev cannot see yet and
// duplicates (including differently cased copies) are dropped.
inline std::vector<std::string> merge_connected_controllers(const std::vector<std::string> &evdev_names,
                                                            const std::vector<std::string> &bluetooth_names) {
    std::vector<std::string> out;
    std::vector<std::string> seen;
    auto add = [&](const std::string &name) {
        if (name.empty()) return;
        std::string key = connected_controller_key(name);
        for (const auto &existing : seen)
            if (existing == key) return;
        seen.push_back(std::move(key));
        out.push_back(name);
    };
    for (const auto &name : evdev_names) add(name);
    for (const auto &name : bluetooth_names) add(name);
    return out;
}

}  // namespace xs::application
