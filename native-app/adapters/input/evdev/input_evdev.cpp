#include "adapters/input/evdev/input_evdev.hpp"
#include "adapters/input/evdev/evdev_frame_policy.hpp"
#include "adapters/input/evdev/evdev_mapping.hpp"
#include "adapters/input/evdev/evdev_scan_cache.hpp"
#include "adapters/input/evdev/evdev_slot_table.hpp"
#include "adapters/input/evdev/gamepad_discovery.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <linux/input.h>

// Older webOS 4 buildroot kernel headers predate some gamepad BTN_* constants; use the standard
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
#ifndef ABS_GAS
#define ABS_GAS 0x09
#endif
#ifndef ABS_BRAKE
#define ABS_BRAKE 0x0a
#endif
#ifndef SYN_DROPPED
#define SYN_DROPPED 3
#endif

#include "core/ports/log_port.hpp"

namespace xs {
namespace {

struct Slot {
    int index = 0;
    int fd = -1;
    std::string path, name;
    evdev::ButtonLayout buttons = evdev::ButtonLayout::Standard;
    evdev::AxisSpec axes[ABS_MAX + 1];
    bool axis_range_rejected[ABS_MAX + 1] = {};
    bool keys[KEY_MAX + 1] = {};
    evdev::AxisLayout layout = evdev::AxisLayout::Standard;
    bool layout_resolved = false;
    evdev::FramePolicy frame;
    GamepadState last;
    bool have_last = false;
    std::chrono::steady_clock::time_point last_spike_log{};

    Slot() = default;
    ~Slot() {
        if (fd >= 0) close(fd);
    }
    Slot(const Slot &) = delete;
    Slot &operator=(const Slot &) = delete;
};

struct DiscoveryUpdate {
    enum class Kind { Add, Remove };
    Kind kind = Kind::Remove;
    std::string path;
    std::unique_ptr<Slot> slot;
};

bool evdev_gamepad_caps(int fd, const std::string &name, evdev::ButtonLayout *layout = nullptr) {
    uint8_t keys[(KEY_MAX / 8) + 1] = {};
    uint8_t axes[(ABS_MAX / 8) + 1] = {};
    bool ok_key = ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) >= 0;
    bool ok_abs = ioctl(fd, EVIOCGBIT(EV_ABS, sizeof axes), axes) >= 0;
    if (!ok_key || !ok_abs) return false;
    auto bit = [](const uint8_t *map, int n) { return (map[n / 8] >> (n % 8)) & 1; };
    // Capabilities, not names or USB IDs, identify a pad; XInput dongles often expose only
    // "Microsoft X-Box 360 pad" (045e:028e) and generic Bluetooth pads use arbitrary names.
    bool gamepad = bit(keys, BTN_SOUTH) && (bit(axes, ABS_X) || bit(axes, ABS_Y));
    // hid-generic maps HID gamepad buttons sequentially onto BTN_SOUTH..BTN_C..; positional
    // drivers (hid-playstation, hid-nintendo) do not expose BTN_C and use digital TL2/TR2.
    // xpad has no BTN_C/TL2/TR2 and signed sticks, and reports BTN_NORTH/BTN_WEST for X/Y.
    if (layout) {
        const bool btn_c = gamepad && bit(keys, BTN_C);
        const bool playstation = is_playstation_gamepad(name);
        const bool tl2_tr2 = bit(keys, BTN_TL2) || bit(keys, BTN_TR2);
        bool signed_sticks = false;
        if (gamepad && !btn_c && !playstation && !tl2_tr2) {
            auto signed_axis = [&](int code) {
                input_absinfo ai{};
                return ioctl(fd, EVIOCGABS(code), &ai) >= 0 && ai.minimum < 0;
            };
            signed_sticks = signed_axis(ABS_X) || signed_axis(ABS_Y);
        }
        *layout = evdev::classify_button_layout(btn_c, playstation, tl2_tr2, signed_sticks);
    }
    return gamepad;
}

bool known_gamepad_axis(int code) {
    switch (code) {
        case ABS_X:
        case ABS_Y:
        case ABS_Z:
        case ABS_RX:
        case ABS_RY:
        case ABS_RZ:
        case ABS_HAT0X:
        case ABS_HAT0Y:
        case ABS_GAS:
        case ABS_BRAKE:
            return true;
        default:
            return false;
    }
}

int ioctl_retry(int fd, unsigned long request, void *arg) {
    for (;;) {
        const int result = ioctl(fd, request, arg);
        if (result >= 0 || errno != EINTR) return result;
    }
}

bool read_keys(int fd, bool keys[KEY_MAX + 1]) {
    uint8_t bits[KEY_MAX / 8 + 1] = {};
    if (ioctl_retry(fd, EVIOCGKEY(sizeof bits), bits) < 0) return false;
    for (int c = 0; c <= KEY_MAX; c++) keys[c] = ((bits[c / 8] >> (c % 8)) & 1) != 0;
    return true;
}

bool read_axes(int fd, evdev::AxisSpec axes[ABS_MAX + 1]) {
    for (int code = 0; code <= ABS_MAX; code++) {
        if (!known_gamepad_axis(code)) continue;
        input_absinfo ai{};
        const int result = ioctl_retry(fd, EVIOCGABS(code), &ai);
        if (result >= 0) {
            if (ai.maximum > ai.minimum)
                axes[code] = evdev::make_axis_spec(ai.minimum, ai.maximum, ai.value, ai.flat);
            continue;
        }
        if (evdev::is_fatal_evdev_errno(errno)) return false;
    }
    return true;
}

bool resync_slot(Slot &s) {
    for (int code = 0; code <= ABS_MAX; code++) {
        if (!s.axes[code].present) continue;
        input_absinfo ai{};
        if (ioctl_retry(s.fd, EVIOCGABS(code), &ai) < 0) return false;
        s.axes[code].value = std::clamp(ai.value, s.axes[code].minimum, s.axes[code].maximum);
        s.axes[code].flat = ai.flat > 0 ? static_cast<int>(ai.flat) : 0;
    }
    if (!read_keys(s.fd, s.keys)) return false;
    return true;
}

void update_axis_layout(Slot &s, bool log_change, bool allow_rest) {
    if (s.layout_resolved) return;
    evdev::AxisRoleSpecs specs;
    specs.x = s.axes[ABS_X];
    specs.y = s.axes[ABS_Y];
    specs.rx = s.axes[ABS_RX];
    specs.ry = s.axes[ABS_RY];
    specs.z = s.axes[ABS_Z];
    specs.rz = s.axes[ABS_RZ];
    specs.gas = s.axes[ABS_GAS];
    specs.brake = s.axes[ABS_BRAKE];
    evdev::AxisLayout chosen = s.layout;
    bool resolved = evdev::axis_layout_evidence(specs, chosen);
    if (!resolved && allow_rest && s.buttons == evdev::ButtonLayout::GenericHid)
        resolved = evdev::axis_layout_rest_evidence(specs, chosen);
    if (!resolved) {
        s.layout = evdev::axis_layout_hint(s.buttons);
        return;
    }
    const bool changed = chosen != s.layout;
    s.layout = chosen;
    s.layout_resolved = true;
    if (changed && log_change) {
        LOGI("input", "Gamepad %d axis layout: %s", s.index, evdev::axis_layout_name(s.layout));
    }
}

GamepadState rebuild(Slot &s) {
    update_axis_layout(s, true, false);
    auto keybit = [&](int code) { return code >= 0 && code <= KEY_MAX && s.keys[code]; };
    auto has_axis = [&](int code) { return code >= 0 && code <= ABS_MAX && s.axes[code].present; };
    GamepadState p;
    evdev::ButtonBits bits;
    bits.south = keybit(BTN_SOUTH);
    bits.east = keybit(BTN_EAST);
    bits.c = keybit(BTN_C);
    bits.north = keybit(BTN_NORTH);
    bits.west = keybit(BTN_WEST);
    bits.z = keybit(BTN_Z);
    bits.tl = keybit(BTN_TL);
    bits.tr = keybit(BTN_TR);
    bits.tl2 = keybit(BTN_TL2);
    bits.tr2 = keybit(BTN_TR2);
    bits.select = keybit(BTN_SELECT);
    bits.start = keybit(BTN_START);
    bits.mode = keybit(BTN_MODE);
    bits.thumbl = keybit(BTN_THUMBL);
    bits.thumbr = keybit(BTN_THUMBR);
    bits.dpad_up = keybit(BTN_DPAD_UP);
    bits.dpad_down = keybit(BTN_DPAD_DOWN);
    bits.dpad_left = keybit(BTN_DPAD_LEFT);
    bits.dpad_right = keybit(BTN_DPAD_RIGHT);
    bits.hat_x = has_axis(ABS_HAT0X) ? s.axes[ABS_HAT0X].value : 0;
    bits.hat_y = has_axis(ABS_HAT0Y) ? s.axes[ABS_HAT0Y].value : 0;
    p.buttons = evdev::map_buttons(bits, s.buttons);

    evdev::AxisRoleSpecs axes;
    axes.x = s.axes[ABS_X];
    axes.y = s.axes[ABS_Y];
    axes.rx = s.axes[ABS_RX];
    axes.ry = s.axes[ABS_RY];
    axes.z = s.axes[ABS_Z];
    axes.rz = s.axes[ABS_RZ];
    axes.gas = s.axes[ABS_GAS];
    axes.brake = s.axes[ABS_BRAKE];
    const bool legacy_ps = s.buttons == evdev::ButtonLayout::LegacyPlayStation;
    const int lt_btn = legacy_ps ? BTN_TL : BTN_TL2;
    const int rt_btn = legacy_ps ? BTN_TR : BTN_TR2;
    const evdev::AnalogState analog =
        evdev::map_analog_axes(axes, s.layout, keybit(lt_btn), keybit(rt_btn));
    p.lx = analog.lx;
    p.ly = analog.ly;
    p.rx = analog.rx;
    p.ry = analog.ry;
    p.lt = analog.lt;
    p.rt = analog.rt;
    return p;
}

bool init_slot(Slot &s) {
    for (int code = 0; code <= ABS_MAX; code++) {
        s.axes[code] = {};
        s.axis_range_rejected[code] = false;
    }
    memset(s.keys, 0, sizeof s.keys);
    if (!read_axes(s.fd, s.axes)) return false;
    if (!read_keys(s.fd, s.keys)) return false;
    s.layout = evdev::axis_layout_hint(s.buttons);
    s.layout_resolved = false;
    update_axis_layout(s, false, true);
    return true;
}

std::vector<std::string> list_event_nodes() {
    std::vector<std::string> paths;
    // Enumerate /dev/input directly: Developer Mode jails do not always expose /sys/class/input.
    DIR *d = opendir("/dev/input");
    if (!d) return paths;
    while (dirent *e = readdir(d)) {
        if (std::strncmp(e->d_name, "event", 5) != 0) continue;
        paths.emplace_back(std::string("/dev/input/") + e->d_name);
    }
    closedir(d);
    std::sort(paths.begin(), paths.end());
    return paths;
}

std::string read_device_name(int fd) {
    char name_buf[256] = {};
    if (ioctl(fd, EVIOCGNAME(sizeof name_buf - 1), name_buf) < 0) name_buf[0] = '\0';
    return std::string(name_buf);
}

evdev::DeviceNodeIdentity node_identity(const std::string &path) {
    evdev::DeviceNodeIdentity identity;
    struct stat st {};
    if (stat(path.c_str(), &st) != 0) return identity;
    identity.rdev = static_cast<uint64_t>(st.st_rdev);
    identity.inode = static_cast<uint64_t>(st.st_ino);
    identity.ctime_sec = static_cast<int64_t>(st.st_ctim.tv_sec);
    identity.ctime_nsec = static_cast<int64_t>(st.st_ctim.tv_nsec);
    identity.valid = true;
    return identity;
}

bool is_event_node_name(const char *name) { return name && std::strncmp(name, "event", 5) == 0; }

void signal_wake(int fd) {
    if (fd < 0) return;
    const uint64_t one = 1;
    for (;;) {
        if (write(fd, &one, sizeof one) >= 0 || errno != EINTR) return;
    }
}

void drain_wake(int fd) {
    if (fd < 0) return;
    for (;;) {
        uint64_t value = 0;
        const ssize_t n = read(fd, &value, sizeof value);
        if (n >= 0) continue;
        if (errno == EINTR) continue;
        return;
    }
}

}  // namespace

struct EvdevGamepad::Impl {
    EvdevGamepad::Callback cb_;
    std::atomic<bool> running{false};
    int input_wake_fd = -1;
    int discovery_wake_fd = -1;
    std::mutex updates_mutex;
    std::deque<DiscoveryUpdate> updates;
    std::vector<std::string> released_paths;
    std::thread discovery_thread;
    std::thread input_thread;

    void queue_update(DiscoveryUpdate update);
    void note_released(const std::string &path);
    void discovery_loop();
    void input_loop();
};

void EvdevGamepad::Impl::queue_update(DiscoveryUpdate update) {
    {
        std::lock_guard<std::mutex> lock(updates_mutex);
        updates.push_back(std::move(update));
    }
    signal_wake(input_wake_fd);
}

void EvdevGamepad::Impl::note_released(const std::string &path) {
    {
        std::lock_guard<std::mutex> lock(updates_mutex);
        released_paths.push_back(path);
    }
    signal_wake(discovery_wake_fd);
}

void EvdevGamepad::Impl::discovery_loop() {
    using namespace std::chrono_literals;
    std::set<std::string> claimed;
    std::vector<evdev::RejectedNode> rejected;

    int inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    int setup_err = 0;
    if (inotify_fd >= 0) {
        if (inotify_add_watch(inotify_fd, "/dev/input",
                              IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_MOVED_FROM | IN_ATTRIB) < 0) {
            setup_err = errno;
            close(inotify_fd);
            inotify_fd = -1;
        }
    } else {
        setup_err = errno;
    }

    bool periodic = inotify_fd < 0;
    bool fallback_logged = false;
    auto next_scan_at = std::chrono::steady_clock::now();
    auto enter_fallback = [&](int err) {
        if (inotify_fd >= 0) {
            close(inotify_fd);
            inotify_fd = -1;
        }
        periodic = true;
        next_scan_at = std::chrono::steady_clock::now();
        if (!fallback_logged) {
            fallback_logged = true;
            if (err != 0)
                LOGW("input", "inotify unavailable for /dev/input (%s); falling back to periodic discovery",
                     strerror(err));
            else
                LOGW("input", "inotify watch for /dev/input ended; falling back to periodic discovery");
        }
    };
    if (periodic) enter_fallback(setup_err);

    auto schedule_scan = [&](std::chrono::steady_clock::time_point due) {
        if (due < next_scan_at) next_scan_at = due;
    };

    auto scan_devices = [&]() {
        if (claimed.size() >= 4) return;
        const auto paths = list_event_nodes();
        for (const auto &path : paths) {
            if (!running.load() || claimed.size() >= 4) break;
            if (claimed.find(path) != claimed.end()) continue;
            const auto identity = node_identity(path);
            if (evdev::rejected_node_matches(rejected, path, identity)) continue;
            const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) continue;
            const std::string device_name = read_device_name(fd);
            evdev::ButtonLayout buttons = evdev::ButtonLayout::Standard;
            const bool gamepad = !is_remote_input_name(device_name) && evdev_gamepad_caps(fd, device_name, &buttons);
            if (!gamepad) {
                close(fd);
                evdev::remember_rejected_node(rejected, path, identity);
                continue;
            }
            auto slot = std::make_unique<Slot>();
            slot->fd = fd;
            slot->path = path;
            slot->name = device_name;
            slot->buttons = buttons;
            if (!init_slot(*slot)) continue;  // Slot destructor closes the fd
            claimed.insert(path);
            DiscoveryUpdate update;
            update.kind = DiscoveryUpdate::Kind::Add;
            update.path = path;
            update.slot = std::move(slot);
            queue_update(std::move(update));
        }
    };

    while (running.load()) {
        {
            std::vector<std::string> released;
            {
                std::lock_guard<std::mutex> lock(updates_mutex);
                released.swap(released_paths);
            }
            if (!released.empty()) {
                bool freed_claimed = false;
                for (const auto &path : released)
                    if (claimed.erase(path) > 0) freed_claimed = true;
                if (freed_claimed && claimed.size() < 4)
                    schedule_scan(std::chrono::steady_clock::now() + 250ms);
            }
        }

        const auto now = std::chrono::steady_clock::now();
        if (now >= next_scan_at) {
            scan_devices();
            next_scan_at = periodic ? std::chrono::steady_clock::now() + 1s
                                    : std::chrono::steady_clock::time_point::max();
        }
        if (!running.load()) break;

        int timeout_ms = -1;
        if (next_scan_at != std::chrono::steady_clock::time_point::max()) {
            const auto left = next_scan_at - std::chrono::steady_clock::now();
            if (left <= std::chrono::steady_clock::duration::zero())
                timeout_ms = 0;
            else {
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(left).count();
                timeout_ms = ms >= 1000 ? 1000 : static_cast<int>(ms) + 1;
            }
        }

        pollfd pfds[2];
        nfds_t nfds = 0;
        int inotify_idx = -1;
        if (inotify_fd >= 0) {
            inotify_idx = static_cast<int>(nfds);
            pfds[nfds++] = {inotify_fd, POLLIN, 0};
        }
        const int wake_idx = static_cast<int>(nfds);
        pfds[nfds++] = {discovery_wake_fd, POLLIN, 0};

        const int pr = poll(pfds, nfds, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            LOGW("input", "Gamepad discovery poll failed: %s", strerror(err));
            if (inotify_fd >= 0) enter_fallback(err);
            next_scan_at = std::chrono::steady_clock::now() + 1s;
            continue;
        }
        if (pr == 0) continue;
        if (pfds[wake_idx].revents & POLLIN) drain_wake(discovery_wake_fd);
        if (inotify_idx < 0) continue;
        if (pfds[inotify_idx].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            enter_fallback(0);
            continue;
        }
        if (!(pfds[inotify_idx].revents & POLLIN)) continue;

        bool watch_lost = false;
        alignas(inotify_event) char buf[4096];
        for (;;) {
            const ssize_t len = read(inotify_fd, buf, sizeof buf);
            if (len > 0) {
                size_t offset = 0;
                while (offset + sizeof(inotify_event) <= static_cast<size_t>(len)) {
                    const auto *event = reinterpret_cast<const inotify_event *>(buf + offset);
                    const size_t event_bytes = sizeof(inotify_event) + event->len;
                    if (offset + event_bytes > static_cast<size_t>(len)) break;
                    offset += event_bytes;
                    if (event->mask & IN_Q_OVERFLOW) {
                        rejected.clear();
                        next_scan_at = std::min(next_scan_at, std::chrono::steady_clock::now());
                        continue;
                    }
                    if (event->mask & IN_IGNORED) {
                        watch_lost = true;
                        continue;
                    }
                    if (event->len == 0 || !is_event_node_name(event->name)) continue;
                    const std::string path = std::string("/dev/input/") + event->name;
                    if (event->mask & (IN_DELETE | IN_MOVED_FROM)) {
                        evdev::forget_rejected_node(rejected, path);
                        if (claimed.erase(path) > 0) {
                            DiscoveryUpdate update;
                            update.kind = DiscoveryUpdate::Kind::Remove;
                            update.path = path;
                            queue_update(std::move(update));
                            schedule_scan(std::chrono::steady_clock::now() + 250ms);
                        }
                    }
                    if (event->mask & (IN_CREATE | IN_MOVED_TO | IN_ATTRIB)) {
                        next_scan_at = std::min(next_scan_at, std::chrono::steady_clock::now());
                    }
                }
            } else if (len == 0) {
                break;
            } else {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                const int err = errno;
                enter_fallback(err);
                break;
            }
        }
        if (watch_lost && !periodic) enter_fallback(0);
    }
    if (inotify_fd >= 0) close(inotify_fd);
}

void EvdevGamepad::Impl::input_loop() {
    std::array<std::unique_ptr<Slot>, evdev::DeviceSlotTable::kMaxSlots> slots;
    evdev::DeviceSlotTable table;

    auto emit_slot = [&](Slot &s) {
        GamepadState st = rebuild(s);
        if (!s.have_last || !gamepad_equal(st, s.last)) {
            const bool had_last = s.have_last;
            const int old_mag = std::max(std::abs(static_cast<int>(s.last.rx)), std::abs(static_cast<int>(s.last.ry)));
            const int new_mag = std::max(std::abs(static_cast<int>(st.rx)), std::abs(static_cast<int>(st.ry)));
            const bool right_stick_spike =
                new_mag >= 28000 &&
                (!had_last || old_mag < 11000 || std::abs(static_cast<int>(st.rx) - static_cast<int>(s.last.rx)) >= 30000 ||
                 std::abs(static_cast<int>(st.ry) - static_cast<int>(s.last.ry)) >= 30000);
            const auto now = std::chrono::steady_clock::now();
            if (right_stick_spike &&
                (s.last_spike_log.time_since_epoch().count() == 0 || now - s.last_spike_log >= std::chrono::seconds(2))) {
                s.last_spike_log = now;
                auto raw = [&](int code) {
                    return code >= 0 && code <= ABS_MAX && s.axes[code].present ? s.axes[code].value : 0;
                };
                LOGI("input",
                     "Gamepad %d right stick extreme transition rx %d->%d ry %d->%d (layout=%s raw RX=%d RY=%d "
                     "Z=%d RZ=%d BRAKE=%d GAS=%d)",
                     s.index, static_cast<int>(s.last.rx), static_cast<int>(st.rx),
                     static_cast<int>(s.last.ry), static_cast<int>(st.ry), evdev::axis_layout_name(s.layout),
                     raw(ABS_RX), raw(ABS_RY), raw(ABS_Z), raw(ABS_RZ), raw(ABS_BRAKE), raw(ABS_GAS));
            }
            s.last = st;
            s.have_last = true;
            if (cb_) cb_(s.index, st, true, s.name);
        }
    };

    auto disconnect_slot = [&](int slot_index, bool notify_discovery) {
        if (slot_index < 0 || slot_index >= evdev::DeviceSlotTable::kMaxSlots || !slots[slot_index]) return;
        const int idx = slots[slot_index]->index;
        const std::string path = slots[slot_index]->path;
        slots[slot_index].reset();
        table.release(idx);
        if (notify_discovery && running.load()) note_released(path);
        if (cb_) cb_(idx, GamepadState{}, false, "");
        LOGI("input", "Gamepad %d disconnected: %s", idx, path.c_str());
    };

    auto add_prepared = [&](std::unique_ptr<Slot> prepared) {
        if (!prepared) return;
        if (table.find(prepared->path) >= 0) return;
        const int idx = table.admit(prepared->path);
        if (idx < 0) {
            const std::string path = prepared->path;
            prepared.reset();
            if (running.load()) note_released(path);
            return;
        }
        prepared->index = idx;
        Slot *slot = prepared.get();
        slot->last = rebuild(*slot);
        slot->have_last = true;
        const char *remap = slot->buttons == evdev::ButtonLayout::LegacyPlayStation ? ", legacy PS HID remap"
                            : slot->buttons == evdev::ButtonLayout::GenericHid ? ", generic HID remap"
                            : slot->buttons == evdev::ButtonLayout::XInput ? ", xinput label remap"
                                                                           : "";
        LOGI("input", "Gamepad %d opened: %s (%s%s, layout=%s)", slot->index, slot->path.c_str(),
             slot->name.c_str(), remap, evdev::axis_layout_name(slot->layout));
        slots[static_cast<size_t>(idx)] = std::move(prepared);
        if (cb_) cb_(idx, slot->last, true, slot->name);
    };

    auto drain_updates = [&]() {
        std::deque<DiscoveryUpdate> batch;
        {
            std::lock_guard<std::mutex> lock(updates_mutex);
            batch.swap(updates);
        }
        for (auto &update : batch) {
            if (!running.load()) {
                if (update.kind == DiscoveryUpdate::Kind::Add) update.slot.reset();
                continue;
            }
            if (update.kind == DiscoveryUpdate::Kind::Remove) {
                const int idx = table.find(update.path);
                if (idx >= 0) disconnect_slot(idx, false);
            } else {
                add_prepared(std::move(update.slot));
            }
        }
    };

    std::array<int, evdev::DeviceSlotTable::kMaxSlots + 1> poll_slot{};
    std::array<int, evdev::DeviceSlotTable::kMaxSlots + 1> poll_fd{};
    while (running.load()) {
        pollfd pfds[evdev::DeviceSlotTable::kMaxSlots + 1];
        int count = 0;
        pfds[count] = {input_wake_fd, POLLIN, 0};
        poll_slot[count] = -1;
        poll_fd[count] = input_wake_fd;
        count++;
        for (int i = 0; i < evdev::DeviceSlotTable::kMaxSlots; i++) {
            if (!slots[i]) continue;
            pfds[count] = {slots[i]->fd, POLLIN, 0};
            poll_slot[count] = i;
            poll_fd[count] = slots[i]->fd;
            count++;
        }

        const int pr = poll(pfds, static_cast<nfds_t>(count), -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            LOGW("input", "Gamepad poll failed: %s", strerror(errno));
            running.store(false);
            signal_wake(discovery_wake_fd);
            break;
        }
        if (pr == 0) continue;
        if (!running.load()) break;
        if (pfds[0].revents & POLLIN) {
            drain_wake(input_wake_fd);
            drain_updates();
        }

        for (int p = 1; p < count; p++) {
            if (pfds[p].revents == 0) continue;
            const int slot_index = poll_slot[p];
            const int polled_fd = poll_fd[p];
            if (!slots[slot_index] || slots[slot_index]->fd != polled_fd) continue;
            Slot &s = *slots[slot_index];
            bool disconnect = (pfds[p].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0;
            if (!disconnect && (pfds[p].revents & POLLIN)) {
                for (;;) {
                    input_event ev{};
                    const ssize_t n = read(s.fd, &ev, sizeof ev);
                    if (n == static_cast<ssize_t>(sizeof ev)) {
                        if (ev.type == EV_SYN) {
                            if (ev.code == SYN_DROPPED) {
                                s.frame.note_dropped();
                            } else if (ev.code == SYN_REPORT) {
                                const evdev::SynAction action = s.frame.note_report();
                                if (action == evdev::SynAction::ResyncAndEmit) {
                                    if (!resync_slot(s)) {
                                        disconnect = true;
                                        break;
                                    }
                                    emit_slot(s);
                                } else if (action == evdev::SynAction::Emit) {
                                    emit_slot(s);
                                }
                            }
                        } else if (!s.frame.drops_events()) {
                            if (ev.type == EV_KEY) {
                                if (ev.code <= KEY_MAX) {
                                    s.keys[ev.code] = ev.value != 0;
                                    s.frame.note_data();
                                }
                            } else if (ev.type == EV_ABS) {
                                if (ev.code <= ABS_MAX) {
                                    evdev::AxisSpec &axis = s.axes[ev.code];
                                    if (!axis.present && known_gamepad_axis(ev.code) &&
                                        !s.axis_range_rejected[ev.code]) {
                                        input_absinfo ai{};
                                        const int result = ioctl_retry(s.fd, EVIOCGABS(ev.code), &ai);
                                        if (result >= 0 &&
                                            evdev::apply_runtime_axis_range(axis, ai.minimum, ai.maximum, ev.value,
                                                                            ai.flat)) {
                                            // Calibrated from the kernel; never guess a signed range from 0..255.
                                        } else if (result < 0 && evdev::is_fatal_evdev_errno(errno)) {
                                            disconnect = true;
                                            break;
                                        } else {
                                            s.axis_range_rejected[ev.code] = true;
                                            LOGW("input", "Gamepad %d ignoring axis %d with no valid kernel range",
                                                 s.index, ev.code);
                                        }
                                    }
                                    if (axis.present) {
                                        axis.value = std::clamp(ev.value, axis.minimum, axis.maximum);
                                        s.frame.note_data();
                                    }
                                }
                            }
                        }
                    } else if (n < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        if (errno == EINTR) continue;
                        disconnect = true;
                        break;
                    } else {
                        disconnect = true;
                        break;
                    }
                }
            }
            if (disconnect) disconnect_slot(slot_index, true);
        }
    }

    for (int i = 0; i < evdev::DeviceSlotTable::kMaxSlots; i++) {
        if (!slots[i]) continue;
        const int idx = slots[i]->index;
        slots[i].reset();
        table.release(idx);
        if (cb_) cb_(idx, GamepadState{}, false, "");
    }
}

EvdevGamepad::EvdevGamepad() : impl_(std::make_unique<Impl>()) {}

std::string EvdevGamepad::find_gamepad_event(std::string *name_out) {
    const auto paths = list_event_nodes();
    for (const auto &path : paths) {
        const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        const std::string device_name = read_device_name(fd);
        evdev::ButtonLayout buttons = evdev::ButtonLayout::Standard;
        const bool gamepad = !is_remote_input_name(device_name) && evdev_gamepad_caps(fd, device_name, &buttons);
        close(fd);
        if (!gamepad) continue;
        if (name_out) *name_out = device_name;
        return path;
    }
    return "";
}

void EvdevGamepad::start(Callback cb) {
    if (impl_->running.exchange(true)) return;
    impl_->cb_ = std::move(cb);
    const int input_wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    const int discovery_wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (input_wake < 0 || discovery_wake < 0) {
        const int err = errno;
        if (input_wake >= 0) close(input_wake);
        if (discovery_wake >= 0) close(discovery_wake);
        impl_->running.store(false);
        LOGW("input", "Gamepad wake fd creation failed: %s", strerror(err));
        return;
    }
    impl_->input_wake_fd = input_wake;
    impl_->discovery_wake_fd = discovery_wake;
    Impl *impl = impl_.get();
    impl->discovery_thread = std::thread([impl] { impl->discovery_loop(); });
    impl->input_thread = std::thread([impl] { impl->input_loop(); });
}

void EvdevGamepad::stop() {
    impl_->running.store(false);
    signal_wake(impl_->input_wake_fd);
    signal_wake(impl_->discovery_wake_fd);
    if (impl_->discovery_thread.joinable()) impl_->discovery_thread.join();
    if (impl_->input_thread.joinable()) impl_->input_thread.join();
    {
        std::deque<DiscoveryUpdate> leftover;
        std::vector<std::string> releases;
        {
            std::lock_guard<std::mutex> lock(impl_->updates_mutex);
            leftover.swap(impl_->updates);
            releases.swap(impl_->released_paths);
        }
    }
    if (impl_->input_wake_fd >= 0) {
        close(impl_->input_wake_fd);
        impl_->input_wake_fd = -1;
    }
    if (impl_->discovery_wake_fd >= 0) {
        close(impl_->discovery_wake_fd);
        impl_->discovery_wake_fd = -1;
    }
}

EvdevGamepad::~EvdevGamepad() { stop(); }

}  // namespace xs
