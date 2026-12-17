#include "adapters/input/evdev/gamepad_discovery.hpp"

#include <algorithm>
#include <cctype>

namespace xs {

bool is_playstation_gamepad(const std::string &name) {
    std::string n(name);
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (n.find("xbox") != std::string::npos) return false;
    static const char *const keys[] = {"dualsense", "dualshock", "playstation", "sony", "ps4", "ps5",
                                       "wireless controller"};
    for (const char *k : keys)
        if (n.find(k) != std::string::npos) return true;
    return false;
}

bool is_remote_input_name(const std::string &name) {
    std::string n(name);
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    static const char *const keys[] = {"remote", "rcu", "lge network input"};
    for (const char *k : keys)
        if (n.find(k) != std::string::npos) return true;
    return false;
}

}  // namespace xs
