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

bool looks_like_gamepad(const std::string &name, const std::string &vendor, const std::string &product) {
    auto lower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    std::string n = lower(name), v = lower(vendor), p = lower(product);
    auto hex4 = [](std::string s) {
        if (s.size() > 2 && s[0] == '0' && s[1] == 'x') s = s.substr(2);
        while (s.size() < 4) s = "0" + s;
        return s;
    };
    v = hex4(v);
    p = hex4(p);
    if (v == "054c" && (p == "0ce6" || p == "05c4" || p == "09cc")) return true;
    if (v == "045e" && (p == "02ea" || p == "02fd" || p == "02e3" || p == "0b12" || p == "0b13" || p == "0b20" ||
                        p == "0b22" || p == "0b05" || p == "0b00"))
        return true;
    if (v == "057e" && (p == "2009" || p == "2007" || p == "2006")) return true;
    static const char *const keys[] = {"dualsense", "dualshock", "wireless controller", "xbox", "gamepad",
                                       "8bitdo", "pro controller", "joy-con", "switch controller", "stadia"};
    for (const char *k : keys)
        if (n.find(k) != std::string::npos) return true;
    return false;
}

}  // namespace xs
