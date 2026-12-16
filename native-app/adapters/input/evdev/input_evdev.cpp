#include "adapters/input/evdev/input_evdev.hpp"
#include "adapters/input/evdev/gamepad_discovery.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <linux/input.h>

// Older webOS 4 buildroot kernel headers predate the gamepad BTN_* constants; use the standard
// Linux input-event-codes values (PROTOCOL.md §6).
#ifndef BTN_SOUTH
#define BTN_SOUTH 0x130
#endif
#ifndef BTN_EAST
#define BTN_EAST 0x131
#endif
#ifndef BTN_NORTH
#define BTN_NORTH 0x133
#endif
#ifndef BTN_C
#define BTN_C 0x132
#endif
#ifndef BTN_WEST
#define BTN_WEST 0x134
#endif
#ifndef BTN_Z
#define BTN_Z 0x135
#endif
#ifndef BTN_DPAD_UP
#define BTN_DPAD_UP 0x220
#endif
#ifndef BTN_DPAD_DOWN
#define BTN_DPAD_DOWN 0x221
#endif
#ifndef BTN_DPAD_LEFT
#define BTN_DPAD_LEFT 0x222
#endif
#ifndef BTN_DPAD_RIGHT
#define BTN_DPAD_RIGHT 0x223
#endif

#include "core/ports/log_port.hpp"

namespace xs {
namespace {

std::string read_sysfs_line(const std::string &path) {
    std::ifstream f(path);
    if (!f) return "";
    std::string s;
    std::getline(f, s);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

struct AxisRange {
    int min = 0, max = 0, value = 0;
    bool valid = false;
};

int clamp_int(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

int16_t norm_stick(const AxisRange &a, int raw) {
    if (!a.valid || a.max <= a.min) return 0;
    int v = clamp_int(raw, a.min, a.max);
    long long scaled;
    if (a.min < 0) {
        scaled = v >= 0 ? static_cast<long long>(v) * 32767 / a.max
                        : static_cast<long long>(v) * 32767 / (-a.min);
    } else {
        int center = (a.min + a.max) / 2;
        int half = std::max(1, (a.max - a.min) / 2);
        scaled = static_cast<long long>(v - center) * 32767 / half;
    }
    if (scaled > 32767) scaled = 32767;
    if (scaled < -32767) scaled = -32767;
    return static_cast<int16_t>(scaled);
}

uint16_t norm_trigger(const AxisRange &a, int raw) {
    if (!a.valid || a.max <= a.min) return 0;
    int v = clamp_int(raw, a.min, a.max);
    return static_cast<uint16_t>(static_cast<long long>(v - a.min) * 65535 / (a.max - a.min));
}

struct DeviceInfo {
    std::string path, name;
    bool legacy_ps_hid = false;  // webOS 4 generic HID mapping for PS4/PS5 pads (BTN_C/BTN_Z present)
};

bool evdev_has_gamepad_caps(const std::string &path, const std::string &name, bool *legacy_ps_hid = nullptr) {
    int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    uint8_t keys[(KEY_MAX / 8) + 1] = {};
    uint8_t axes[(ABS_MAX / 8) + 1] = {};
    bool ok_key = ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) >= 0;
    bool ok_abs = ioctl(fd, EVIOCGBIT(EV_ABS, sizeof axes), axes) >= 0;
    close(fd);
    auto bit = [](const uint8_t *map, int n) { return (map[n / 8] >> (n % 8)) & 1; };
    if (!ok_key || !ok_abs) return false;
    // Rejects companion nodes of a controller (DualSense touchpad / motion sensors) and remotes.
    bool gamepad = bit(keys, BTN_SOUTH) && (bit(axes, ABS_X) || bit(axes, ABS_Y));
    if (legacy_ps_hid)
        *legacy_ps_hid = gamepad && is_playstation_gamepad(name) && bit(keys, BTN_C);
    return gamepad;
}

std::vector<DeviceInfo> scan_gamepads() {
    std::vector<DeviceInfo> out;
    DIR *d = opendir("/sys/class/input");
    if (!d) return out;
    std::vector<std::string> events;
    while (dirent *e = readdir(d)) {
        std::string n = e->d_name;
        if (n.rfind("event", 0) == 0) events.push_back(n);
    }
    closedir(d);
    std::sort(events.begin(), events.end());
    for (const auto &ev : events) {
        std::string base = "/sys/class/input/" + ev + "/device/";
        std::string name = read_sysfs_line(base + "name");
        std::string vendor = read_sysfs_line(base + "id/vendor");
        std::string product = read_sysfs_line(base + "id/product");
        if (!looks_like_gamepad(name, vendor, product)) continue;
        std::string path = "/dev/input/" + ev;
        bool legacy_ps = false;
        if (!evdev_has_gamepad_caps(path, name, &legacy_ps)) continue;
        out.push_back({path, name, legacy_ps});
    }
    return out;
}

}  // namespace

std::string EvdevGamepad::find_gamepad_event(std::string *name_out) {
    auto devs = scan_gamepads();
    if (devs.empty()) return "";
    if (name_out) *name_out = devs[0].name;
    return devs[0].path;
}

void EvdevGamepad::start(Callback cb) {
    if (running_.exchange(true)) return;
    cb_ = std::move(cb);
    thread_ = std::thread([this] { loop(); });
}

void EvdevGamepad::stop() {
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) thread_.join();
}

EvdevGamepad::~EvdevGamepad() { stop(); }

void EvdevGamepad::loop() {
    using namespace std::chrono_literals;
    struct Slot {
        int index = 0;
        int fd = -1;
        std::string path, name;
        bool legacy_ps_hid = false;
        AxisRange ax[ABS_MAX + 1];
        bool keys[KEY_MAX + 1] = {};
        GamepadState last;
        bool have_last = false;
    };
    std::vector<Slot> slots;

    auto init_slot = [&](Slot &s) -> bool {
        for (int code = 0; code <= ABS_MAX; code++) {
            input_absinfo ai{};
            if (ioctl(s.fd, EVIOCGABS(code), &ai) == 0 && ai.maximum > ai.minimum) {
                s.ax[code].valid = true;
                s.ax[code].min = ai.minimum;
                s.ax[code].max = ai.maximum;
                s.ax[code].value = ai.value;
            }
        }
        uint8_t bits[KEY_MAX / 8 + 1] = {};
        if (ioctl(s.fd, EVIOCGKEY(sizeof bits), bits) >= 0)
            for (int c = 0; c <= KEY_MAX; c++) s.keys[c] = ((bits[c / 8] >> (c % 8)) & 1) != 0;
        return true;
    };
    auto rebuild = [&](const Slot &s) -> GamepadState {
        auto keybit = [&](int code) { return code >= 0 && code <= KEY_MAX && s.keys[code]; };
        auto has_axis = [&](int code) { return code >= 0 && code <= ABS_MAX && s.ax[code].valid; };
        GamepadState p;
        if (s.legacy_ps_hid) {
            // webOS 4's kernel 4.4 has no hid-playstation: hid-input maps DualSense/DS4 HID usages
            // sequentially to BTN_SOUTH.. so usage 1=Square, 2=Cross, 3=Circle, 4=Triangle, 5=L1,
            // 6=R1, 7=L2, 8=R2, 9=Create, 10=Options, 11=L3, 12=R3, 13=PS.
            if (keybit(BTN_SOUTH)) p.buttons |= GamepadButton::kX;     // Square
            if (keybit(BTN_EAST)) p.buttons |= GamepadButton::kA;      // Cross
            if (keybit(BTN_C)) p.buttons |= GamepadButton::kB;         // Circle
            if (keybit(BTN_NORTH)) p.buttons |= GamepadButton::kY;     // Triangle
            if (keybit(BTN_WEST)) p.buttons |= GamepadButton::kLB;     // L1
            if (keybit(BTN_Z)) p.buttons |= GamepadButton::kRB;        // R1
            if (keybit(BTN_TL2)) p.buttons |= GamepadButton::kView;    // Create
            if (keybit(BTN_TR2)) p.buttons |= GamepadButton::kMenu;    // Options
            if (keybit(BTN_SELECT)) p.buttons |= GamepadButton::kLS;   // L3
            if (keybit(BTN_START)) p.buttons |= GamepadButton::kRS;    // R3
            if (keybit(BTN_MODE)) p.buttons |= GamepadButton::kGuide;  // PS
        } else {
            if (keybit(BTN_SOUTH)) p.buttons |= GamepadButton::kA;
            if (keybit(BTN_EAST)) p.buttons |= GamepadButton::kB;
            if (keybit(BTN_NORTH)) p.buttons |= GamepadButton::kY;
            if (keybit(BTN_WEST)) p.buttons |= GamepadButton::kX;
            if (keybit(BTN_TL)) p.buttons |= GamepadButton::kLB;
            if (keybit(BTN_TR)) p.buttons |= GamepadButton::kRB;
            if (keybit(BTN_SELECT)) p.buttons |= GamepadButton::kView;
            if (keybit(BTN_START)) p.buttons |= GamepadButton::kMenu;
            if (keybit(BTN_MODE)) p.buttons |= GamepadButton::kGuide;
            if (keybit(BTN_THUMBL)) p.buttons |= GamepadButton::kLS;
            if (keybit(BTN_THUMBR)) p.buttons |= GamepadButton::kRS;
        }
        if (keybit(BTN_DPAD_UP)) p.buttons |= GamepadButton::kUp;
        if (keybit(BTN_DPAD_DOWN)) p.buttons |= GamepadButton::kDown;
        if (keybit(BTN_DPAD_LEFT)) p.buttons |= GamepadButton::kLeft;
        if (keybit(BTN_DPAD_RIGHT)) p.buttons |= GamepadButton::kRight;
        int hx = has_axis(ABS_HAT0X) ? s.ax[ABS_HAT0X].value : 0;
        int hy = has_axis(ABS_HAT0Y) ? s.ax[ABS_HAT0Y].value : 0;
        if (hx < 0) p.buttons |= GamepadButton::kLeft;
        else if (hx > 0) p.buttons |= GamepadButton::kRight;
        if (hy < 0) p.buttons |= GamepadButton::kUp;
        else if (hy > 0) p.buttons |= GamepadButton::kDown;
        if (has_axis(ABS_X)) p.lx = norm_stick(s.ax[ABS_X], s.ax[ABS_X].value);
        if (has_axis(ABS_Y)) p.ly = static_cast<int16_t>(-norm_stick(s.ax[ABS_Y], s.ax[ABS_Y].value));
        // Generic HID maps DualSense Z/Rz (right stick) and Rx/Ry (triggers) instead of Xbox's
        // RX/RY right stick + Z/RZ triggers.
        int right_x_axis = s.legacy_ps_hid ? ABS_Z : ABS_RX;
        int right_y_axis = s.legacy_ps_hid ? ABS_RZ : ABS_RY;
        int lt_axis = s.legacy_ps_hid ? ABS_RX : ABS_Z;
        int rt_axis = s.legacy_ps_hid ? ABS_RY : ABS_RZ;
        int lt_btn = s.legacy_ps_hid ? BTN_TL : BTN_TL2;
        int rt_btn = s.legacy_ps_hid ? BTN_TR : BTN_TR2;
        if (has_axis(right_x_axis)) p.rx = norm_stick(s.ax[right_x_axis], s.ax[right_x_axis].value);
        if (has_axis(right_y_axis)) p.ry = static_cast<int16_t>(-norm_stick(s.ax[right_y_axis], s.ax[right_y_axis].value));
        if (has_axis(lt_axis)) p.lt = norm_trigger(s.ax[lt_axis], s.ax[lt_axis].value);
        if (has_axis(rt_axis)) p.rt = norm_trigger(s.ax[rt_axis], s.ax[rt_axis].value);
        if (!has_axis(lt_axis) && keybit(lt_btn)) p.lt = 65535;
        if (!has_axis(rt_axis) && keybit(rt_btn)) p.rt = 65535;
        return p;
    };

    auto discover = [&]() {
        if (slots.size() >= 4) return;
        auto devs = scan_gamepads();
        for (const auto &d : devs) {
            if (slots.size() >= 4) break;
            bool known = false;
            for (const auto &s : slots)
                if (s.path == d.path) known = true;
            if (known) continue;
            int fd = open(d.path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) continue;
            bool used[4] = {false, false, false, false};
            for (const auto &s : slots) used[s.index] = true;
            int idx = 0;
            while (idx < 4 && used[idx]) idx++;
            if (idx >= 4) {
                close(fd);
                break;
            }
            Slot slot;
            slot.index = idx;
            slot.fd = fd;
            slot.path = d.path;
            slot.name = d.name;
            slot.legacy_ps_hid = d.legacy_ps_hid;
            init_slot(slot);
            slot.last = rebuild(slot);
            slot.have_last = true;
            LOGI("input", "Gamepad %d opened: %s (%s%s)", slot.index, slot.path.c_str(), slot.name.c_str(),
                 slot.legacy_ps_hid ? ", legacy PS HID remap" : "");
            if (cb_) cb_(slot.index, slot.last, true, slot.name);
            slots.push_back(std::move(slot));
        }
    };

    auto next_scan = std::chrono::steady_clock::now();
    while (running_) {
        auto now = std::chrono::steady_clock::now();
        if (now >= next_scan || slots.empty()) {
            discover();
            next_scan = now + 1s;
        }
        if (slots.empty()) {
            for (int i = 0; i < 10 && running_; i++) std::this_thread::sleep_for(100ms);
            continue;
        }
        std::vector<pollfd> pfds;
        pfds.reserve(slots.size());
        for (const auto &s : slots) pfds.push_back({s.fd, POLLIN, 0});
        int pr = poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            std::this_thread::sleep_for(100ms);
            continue;
        }
        bool removed = false;
        for (size_t i = 0; i < slots.size();) {
            bool disconnect = false, changed = false, syn = false;
            if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) disconnect = true;
            if (!disconnect && (pfds[i].revents & POLLIN)) {
                for (;;) {
                    input_event ev{};
                    ssize_t n = read(slots[i].fd, &ev, sizeof ev);
                    if (n == static_cast<ssize_t>(sizeof ev)) {
                        if (ev.type == EV_KEY) {
                            if (ev.code <= KEY_MAX) slots[i].keys[ev.code] = ev.value != 0;
                            changed = true;
                        } else if (ev.type == EV_ABS) {
                            if (ev.code <= ABS_MAX) {
                                if (!slots[i].ax[ev.code].valid) {
                                    if (ev.code == ABS_HAT0X || ev.code == ABS_HAT0Y) {
                                        slots[i].ax[ev.code].min = -1;
                                        slots[i].ax[ev.code].max = 1;
                                    } else {
                                        slots[i].ax[ev.code].min = 0;
                                        slots[i].ax[ev.code].max = 255;
                                    }
                                    slots[i].ax[ev.code].valid = true;
                                }
                                slots[i].ax[ev.code].value = ev.value;
                            }
                            changed = true;
                        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                            syn = true;
                        }
                    } else if (n < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        disconnect = true;
                        break;
                    } else {
                        disconnect = true;
                        break;
                    }
                }
            }
            if (disconnect) {
                int idx = slots[i].index;
                std::string name = slots[i].name, path = slots[i].path;
                close(slots[i].fd);
                slots.erase(slots.begin() + static_cast<long>(i));
                pfds.erase(pfds.begin() + static_cast<long>(i));
                if (cb_) cb_(idx, GamepadState{}, false, "");
                LOGI("input", "Gamepad %d disconnected: %s", idx, path.c_str());
                removed = true;
                next_scan = std::chrono::steady_clock::now();
                continue;
            }
            if (changed || syn) {
                GamepadState st = rebuild(slots[i]);
                if (!gamepad_equal(st, slots[i].last)) {
                    slots[i].last = st;
                    if (cb_) cb_(slots[i].index, st, true, slots[i].name);
                }
            }
            ++i;
        }
        if (removed) continue;
    }
    for (auto &s : slots) {
        close(s.fd);
        if (cb_) cb_(s.index, GamepadState{}, false, "");
    }
}

}  // namespace xs
