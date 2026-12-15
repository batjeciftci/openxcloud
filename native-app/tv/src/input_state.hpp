// Normalised Xbox gamepad state (wire format before encoding) and controller-name detection.
// Pure C++17: no OS headers, shared by the evdev adapter and the input-channel encoder.
#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>

namespace xs {

// Gamepad button bits for the xCloud input channel (PROTOCOL.md §4.2).
namespace pad {
constexpr uint16_t kNexus = 2, kMenu = 4, kView = 8, kA = 16, kB = 32, kX = 64, kY = 128, kUp = 256, kDown = 512,
                   kLeft = 1024, kRight = 2048, kLB = 4096, kRB = 8192, kLS = 16384, kRS = 32768;
}  // namespace pad

// Sticks are wire-ready: [-32767, 32767] with Y up-positive (PROTOCOL.md §4.2 negates Linux Y).
// Triggers are [0, 65535].
struct PadState {
    uint16_t buttons = 0;
    int16_t lx = 0, ly = 0, rx = 0, ry = 0;
    uint16_t lt = 0, rt = 0;
};

inline PadState pad_from_buttons(uint16_t buttons) {
    PadState p;
    p.buttons = buttons;
    return p;
}

// Controller layout profiles: bit0 swaps A<->B, bit1 swaps X<->Y. PS4/PS5 evdev buttons already map
// to Xbox semantics (Cross=A, Circle=B, Square=X, Triangle=Y); these profiles let users remap.
inline PadState apply_controller_layout(PadState p, int layout) {
    uint16_t b = p.buttons;
    bool a = b & pad::kA, bb = b & pad::kB, x = b & pad::kX, y = b & pad::kY;
    if (layout & 1) std::swap(a, bb);
    if (layout & 2) std::swap(x, y);
    b &= ~(pad::kA | pad::kB | pad::kX | pad::kY);
    if (a) b |= pad::kA;
    if (bb) b |= pad::kB;
    if (x) b |= pad::kX;
    if (y) b |= pad::kY;
    p.buttons = b;
    return p;
}

inline PadState apply_deadzone(PadState p, int percent) {
    if (percent <= 0) return p;
    int th = 32767 * percent / 100;
    auto dz = [th](int16_t &x, int16_t &y) {
        if (std::abs(static_cast<int>(x)) < th && std::abs(static_cast<int>(y)) < th) {
            x = 0;
            y = 0;
        }
    };
    dz(p.lx, p.ly);
    dz(p.rx, p.ry);
    return p;
}

// UI navigation view of a pad: D-pad buttons and the left stick behave identically. The dominant
// stick axis (with a 48% deadzone and hysteresis provided by apply_deadzone) maps to a D-pad bit
// when no physical D-pad button is held, so menus/menus/overlays navigate the same either way.
inline uint16_t ui_direction_bits(const PadState &p) {
    uint16_t b = p.buttons & (pad::kUp | pad::kDown | pad::kLeft | pad::kRight);
    if (b) return b;
    constexpr int kThreshold = 16000;
    int ax = std::abs(static_cast<int>(p.lx));
    int ay = std::abs(static_cast<int>(p.ly));
    if (ax < kThreshold && ay < kThreshold) return 0;
    if (ax >= ay) b |= p.lx < 0 ? pad::kLeft : pad::kRight;
    else b |= p.ly > 0 ? pad::kUp : pad::kDown;
    return b;
}

inline bool pad_equal(const PadState &a, const PadState &b) {
    return a.buttons == b.buttons && a.lx == b.lx && a.ly == b.ly && a.rx == b.rx && a.ry == b.ry &&
           a.lt == b.lt && a.rt == b.rt;
}

// PlayStation/DualSense/DualShock detection by evdev name (used for PlayStation button prompts in menus).
inline bool is_playstation_gamepad(const std::string &name) {
    std::string n(name);
    std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (n.find("xbox") != std::string::npos) return false;
    static const char *const keys[] = {"dualsense", "dualshock", "playstation", "sony", "ps4", "ps5",
                                       "wireless controller"};
    for (const char *k : keys)
        if (n.find(k) != std::string::npos) return true;
    return false;
}

// Controller discovery by sysfs name/VID-PID (event-only pads on webOS 4; OS-paired pads on 5+).
// Accepts DualSense (054c:0ce6), DualShock 4, Xbox pads and common third-party gamepads; rejects
// TV remotes, keyboards and pointer devices that also live under /sys/class/input.
inline bool looks_like_gamepad(const std::string &name, const std::string &vendor, const std::string &product) {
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
    if (v == "054c" && (p == "0ce6" || p == "05c4" || p == "09cc" || p == "0ce6")) return true;  // Sony DS4/DualSense
    if (v == "045e" && (p == "02ea" || p == "02fd" || p == "02e3" || p == "0b12" || p == "0b13" || p == "0b20" ||
                        p == "0b22" || p == "0b05" || p == "0b00"))
        return true;  // Microsoft Xbox controllers
    if (v == "057e" && (p == "2009" || p == "2007" || p == "2006")) return true;  // Nintendo Pro/Joy-Con/SNES
    static const char *const keys[] = {"dualsense", "dualshock", "wireless controller", "xbox", "gamepad",
                                       "8bitdo", "pro controller", "joy-con", "switch controller", "stadia"};
    for (const char *k : keys)
        if (n.find(k) != std::string::npos) return true;
    return false;
}

}  // namespace xs
