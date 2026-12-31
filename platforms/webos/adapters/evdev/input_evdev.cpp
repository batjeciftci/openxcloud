#include "adapters/evdev/input_evdev.hpp"
#include "adapters/evdev/evdev_frame_policy.hpp"
#include "adapters/evdev/evdev_mapping.hpp"
#include "adapters/evdev/evdev_probe_retry.hpp"
#include "adapters/evdev/evdev_scan_cache.hpp"
#include "adapters/evdev/evdev_slot_table.hpp"
#include "adapters/evdev/gamepad_discovery.hpp"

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
#include <map>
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

#include "ports/log_port.hpp"

namespace xs {
namespace {

struct Slot {
    int index = 0;
    int fd = -1;
    bool writable = false;
    bool ff_rumble = false;
    int ff_effect_id = -1;
    std::string path, name;
    evdev::ButtonLayout buttons = evdev::ButtonLayout::Standard;
    evdev::AxisSpec axes[ABS_MAX + 1];
    bool axis_range_rejected[ABS_MAX + 1] = {};
    bool keys[KEY_MAX + 1] = {};
    evdev::AxisLayout layout = evdev::AxisLayout::Standard;
    bool layout_resolved = false;
    evdev::FramePolicy frame;
    std::chrono::steady_clock::time_point dropped_deadline{};
    GamepadState last;
    bool have_last = false;

    Slot() = default;
    ~Slot() {
        if (fd >= 0) {
            if (ff_effect_id >= 0) {
                input_event stop{};
                stop.type = EV_FF;
                stop.code = static_cast<uint16_t>(ff_effect_id);
                stop.value = 0;
                const ssize_t ignored = write(fd, &stop, sizeof stop);
                (void)ignored;
                ioctl(fd, EVIOCRMFF, ff_effect_id);
                ff_effect_id = -1;
            }
            close(fd);
        }
    }
    Slot(const Slot &) = delete;
    Slot &operator=(const Slot &) = delete;
};

struct PendingRumble {
    bool pending = false;
    RumbleState state;
};

struct DiscoveryUpdate {
    enum class Kind { Add, Remove };
    Kind kind = Kind::Remove;
    std::string path;
    std::unique_ptr<Slot> slot;
};

struct WakeChannel {
    int read_fd = -1;
    int write_fd = -1;

    WakeChannel() = default;
    ~WakeChannel() { close(); }
    WakeChannel(const WakeChannel &) = delete;
    WakeChannel &operator=(const WakeChannel &) = delete;

    bool open() {
        close();
        const int efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (efd >= 0) {
            read_fd = write_fd = efd;
            return true;
        }
        int fds[2] = {-1, -1};
        if (pipe(fds) != 0) return false;
        if (!configure_pipe_fd(fds[0]) || !configure_pipe_fd(fds[1])) {
            close_fd(fds[0]);
            close_fd(fds[1]);
            return false;
        }
        read_fd = fds[0];
        write_fd = fds[1];
        return true;
    }

    void close() {
        if (read_fd >= 0) ::close(read_fd);
        if (write_fd >= 0 && write_fd != read_fd) ::close(write_fd);
        read_fd = write_fd = -1;
    }

    void signal() const {
        if (write_fd < 0) return;
        const uint64_t one = 1;
        for (;;) {
            const ssize_t n = write(write_fd, &one, sizeof one);
            if (n >= 0 || errno != EINTR) return;
        }
    }

    void drain() const {
        if (read_fd < 0) return;
        for (;;) {
            uint64_t value = 0;
            const ssize_t n = read(read_fd, &value, sizeof value);
            if (n > 0) continue;
            if (n == 0) return;
            if (errno == EINTR) continue;
            return;
        }
    }

private:
    static void close_fd(int &fd) {
        if (fd >= 0) ::close(fd);
        fd = -1;
    }

    static bool configure_pipe_fd(int fd) {
        const int flags = fcntl(fd, F_GETFL, 0);
        if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return false;
        const int fdflags = fcntl(fd, F_GETFD, 0);
        if (fdflags < 0 || fcntl(fd, F_SETFD, fdflags | FD_CLOEXEC) < 0) return false;
        return true;
    }
};

thread_local const void *tls_evdev_worker = nullptr;

struct WorkerTlsGuard {
    explicit WorkerTlsGuard(const void *owner) : previous_(tls_evdev_worker) { tls_evdev_worker = owner; }
    ~WorkerTlsGuard() { tls_evdev_worker = previous_; }
    const void *previous_;
};

enum class GamepadProbe { Gamepad, NotGamepad, Error };

int ioctl_retry(int fd, unsigned long request, void *arg) {
    for (;;) {
        const int result = ioctl(fd, request, arg);
        if (result >= 0 || errno != EINTR) return result;
    }
}

GamepadProbe probe_gamepad_caps(int fd, const std::string &name, evdev::ButtonLayout *layout = nullptr) {
    uint8_t keys[(KEY_MAX / 8) + 1] = {};
    uint8_t axes[(ABS_MAX / 8) + 1] = {};
    if (ioctl_retry(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys) < 0) return GamepadProbe::Error;
    if (ioctl_retry(fd, EVIOCGBIT(EV_ABS, sizeof axes), axes) < 0) return GamepadProbe::Error;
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
            auto signed_axis = [&](int code) -> int {
                input_absinfo ai{};
                const int result = ioctl_retry(fd, EVIOCGABS(code), &ai);
                if (result >= 0) return ai.minimum < 0 ? 1 : 0;
                return errno == EINVAL ? 0 : -1;
            };
            const int x_signed = signed_axis(ABS_X);
            const int y_signed = x_signed < 0 ? -1 : signed_axis(ABS_Y);
            if (x_signed < 0 || y_signed < 0) return GamepadProbe::Error;
            signed_sticks = x_signed > 0 || y_signed > 0;
        }
        *layout = evdev::classify_button_layout(btn_c, playstation, tl2_tr2, signed_sticks);
        input_id id{};
        evdev::SequentialBluetoothCapabilities caps;
        caps.sequential_buttons = gamepad;
        caps.key_menu = bit(keys, KEY_MENU);
        caps.conventional_buttons = bit(keys, BTN_SELECT) || bit(keys, BTN_START) || bit(keys, BTN_MODE);
        caps.expected_axes = true;
        for (int code = BTN_SOUTH; code <= BTN_TR2; ++code)
            caps.sequential_buttons = caps.sequential_buttons && bit(keys, code);
        for (int code : {ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_HAT0X, ABS_HAT0Y})
            caps.expected_axes = caps.expected_axes && bit(axes, code);
        if (ioctl_retry(fd, EVIOCGID, &id) >= 0 &&
            evdev::is_sequential_xbox_bluetooth(id.bustype, id.vendor, id.product, id.version, caps))
            *layout = evdev::ButtonLayout::SequentialXboxBluetooth;
    }
    return gamepad ? GamepadProbe::Gamepad : GamepadProbe::NotGamepad;
}

bool probe_ff_rumble(int fd) {
    uint8_t ev_bits[(EV_MAX / 8) + 1] = {};
    if (ioctl_retry(fd, EVIOCGBIT(0, sizeof ev_bits), ev_bits) < 0) return false;
    if (!((ev_bits[EV_FF / 8] >> (EV_FF % 8)) & 1)) return false;
    uint8_t ff_bits[(FF_MAX / 8) + 1] = {};
    if (ioctl_retry(fd, EVIOCGBIT(EV_FF, sizeof ff_bits), ff_bits) < 0) return false;
    return ((ff_bits[FF_RUMBLE / 8] >> (FF_RUMBLE % 8)) & 1) != 0;
}

void clear_ff_effect(Slot &s) {
    if (s.fd < 0 || s.ff_effect_id < 0) return;
    input_event stop{};
    stop.type = EV_FF;
    stop.code = static_cast<uint16_t>(s.ff_effect_id);
    stop.value = 0;
    const ssize_t ignored = write(s.fd, &stop, sizeof stop);
    (void)ignored;
    ioctl(s.fd, EVIOCRMFF, s.ff_effect_id);
    s.ff_effect_id = -1;
}

void apply_rumble(Slot &s, const RumbleState &rumble) {
    if (s.fd < 0 || !s.writable || !s.ff_rumble) return;
    const uint16_t strong =
        static_cast<uint16_t>((static_cast<uint32_t>(std::min<uint8_t>(rumble.left_motor, 100)) * 65535u) / 100u);
    const uint16_t weak =
        static_cast<uint16_t>((static_cast<uint32_t>(std::min<uint8_t>(rumble.right_motor, 100)) * 65535u) / 100u);
    if (strong == 0 && weak == 0) {
        clear_ff_effect(s);
        return;
    }
    ff_effect effect{};
    effect.type = FF_RUMBLE;
    effect.id = static_cast<int16_t>(s.ff_effect_id);
    effect.replay.length = rumble.duration_ms;
    effect.replay.delay = rumble.delay_ms;
    effect.u.rumble.strong_magnitude = strong;
    effect.u.rumble.weak_magnitude = weak;
    if (ioctl_retry(s.fd, EVIOCSFF, &effect) < 0) return;
    s.ff_effect_id = effect.id;
    input_event play{};
    play.type = EV_FF;
    play.code = static_cast<uint16_t>(effect.id);
    play.value = std::min<int32_t>(static_cast<int32_t>(rumble.repeat) + 1, 255);
    const ssize_t ignored = write(s.fd, &play, sizeof play);
    (void)ignored;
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
    if (!resolved && allow_rest && (s.buttons == evdev::ButtonLayout::GenericHid ||
                                    s.buttons == evdev::ButtonLayout::SequentialXboxBluetooth))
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
    bits.mode = keybit(BTN_MODE) ||
                (s.buttons == evdev::ButtonLayout::SequentialXboxBluetooth && keybit(KEY_MENU));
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
        evdev::map_analog_axes(axes, s.layout, keybit(lt_btn), keybit(rt_btn), s.buttons);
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
    if (ioctl_retry(fd, EVIOCGNAME(sizeof name_buf - 1), name_buf) < 0) name_buf[0] = '\0';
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

}  // namespace

struct EvdevGamepad::Impl {
    EvdevGamepad::Callback cb_;
    std::atomic<bool> running{false};
    bool wake_fallback = false;
    WakeChannel input_wake;
    WakeChannel discovery_wake;
    std::mutex updates_mutex;
    std::deque<DiscoveryUpdate> updates;
    std::vector<std::string> released_paths;
    std::array<PendingRumble, evdev::DeviceSlotTable::kMaxSlots> pending_rumbles{};
    std::thread discovery_thread;
    std::thread input_thread;

    void queue_update(DiscoveryUpdate update);
    void queue_rumble(int index, const RumbleState &rumble);
    void note_released(const std::string &path);
    void shutdown_threads();
    void discovery_loop();
    void input_loop();
};

void EvdevGamepad::Impl::queue_update(DiscoveryUpdate update) {
    {
        std::lock_guard<std::mutex> lock(updates_mutex);
        updates.push_back(std::move(update));
    }
    input_wake.signal();
}

void EvdevGamepad::Impl::queue_rumble(int index, const RumbleState &rumble) {
    if (index < 0 || index >= evdev::DeviceSlotTable::kMaxSlots) return;
    if (!running.load()) return;
    {
        std::lock_guard<std::mutex> lock(updates_mutex);
        pending_rumbles[static_cast<size_t>(index)] = {true, rumble};
    }
    input_wake.signal();
}

void EvdevGamepad::Impl::note_released(const std::string &path) {
    {
        std::lock_guard<std::mutex> lock(updates_mutex);
        released_paths.push_back(path);
    }
    discovery_wake.signal();
}

void EvdevGamepad::Impl::shutdown_threads() {
    running.store(false);
    input_wake.signal();
    discovery_wake.signal();
    if (tls_evdev_worker == this) {
        LOGW("input", "Gamepad stop requested from its own worker thread; deferring join and cleanup");
        return;
    }
    if (discovery_thread.joinable()) discovery_thread.join();
    if (input_thread.joinable()) input_thread.join();
    {
        std::deque<DiscoveryUpdate> leftover;
        std::vector<std::string> releases;
        {
            std::lock_guard<std::mutex> lock(updates_mutex);
            leftover.swap(updates);
            releases.swap(released_paths);
            for (auto &pr : pending_rumbles) pr = {};
        }
    }
    input_wake.close();
    discovery_wake.close();
    wake_fallback = false;
}

void EvdevGamepad::Impl::discovery_loop() {
    using namespace std::chrono_literals;
    std::map<std::string, evdev::DeviceNodeIdentity> claimed;
    evdev::ProbeRetryTable retries;
    std::vector<evdev::RejectedNode> rejected;

    auto reconcile_claimed_nodes = [&]() {
        const auto paths = list_event_nodes();
        const std::set<std::string> current(paths.begin(), paths.end());
        const auto stale = evdev::stale_claim_paths(
            claimed, current, [](const std::string &path) { return node_identity(path); });
        for (const auto &path : stale) {
            retries.reset(path);
            claimed.erase(path);
            DiscoveryUpdate update;
            update.kind = DiscoveryUpdate::Kind::Remove;
            update.path = path;
            queue_update(std::move(update));
        }
        retries.reconcile(current, [](const std::string &path) { return node_identity(path); });
    };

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
    evdev::DiscoveryBackstop backstop;
    auto enter_fallback = [&](int err) {
        if (inotify_fd >= 0) {
            close(inotify_fd);
            inotify_fd = -1;
        }
        periodic = true;
        retries.reset_exhausted();
        backstop.reset();
        reconcile_claimed_nodes();
        const auto now = std::chrono::steady_clock::now();
        next_scan_at = now;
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

    auto steady_now_ms = [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };

    auto time_from_ms = [](int64_t ms) {
        return std::chrono::steady_clock::time_point(
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(ms)));
    };

    std::set<std::string> current_nodes;

    auto reschedule_after_scan = [&]() {
        const int64_t due_ms = retries.prune_and_earliest_pending_due_ms(current_nodes);
        auto next = std::chrono::steady_clock::time_point::max();
        const bool slots_available = claimed.size() < evdev::DeviceSlotTable::kMaxSlots;
        if (slots_available && due_ms != evdev::ProbeRetryTable::kNoDeadline) next = time_from_ms(due_ms);
        const int64_t backstop_ms =
            backstop.schedule(slots_available || periodic, steady_now_ms(), periodic ? 1000 : 20000);
        if (backstop_ms != evdev::DiscoveryBackstop::kNoDeadline) {
            const auto backstop_at = time_from_ms(backstop_ms);
            if (backstop_at < next) next = backstop_at;
        }
        next_scan_at = next;
    };

    auto scan_devices = [&]() {
        const int64_t now_ms = steady_now_ms();
        const auto paths = list_event_nodes();
        current_nodes = std::set<std::string>(paths.begin(), paths.end());
        if (claimed.size() >= 4) return;
        for (const auto &path : paths) {
            if (!running.load() || claimed.size() >= 4) break;
            if (claimed.find(path) != claimed.end()) continue;
            const auto identity = node_identity(path);
            if (evdev::rejected_node_matches(rejected, path, identity, now_ms)) continue;
            if (retries.should_skip(path, identity, now_ms)) continue;
            bool writable = true;
            int fd = open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0 && errno != ENOENT && errno != ENODEV) {
                writable = false;
                fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            }
            if (fd < 0) {
                retries.note_failure(path, identity, now_ms);
                continue;
            }
            const std::string device_name = read_device_name(fd);
            if (device_name.empty()) {
                close(fd);
                retries.note_failure(path, identity, now_ms);
                continue;
            }
            if (is_remote_input_name(device_name)) {
                close(fd);
                evdev::remember_rejected_node(rejected, path, identity, now_ms);
                retries.reset(path);
                continue;
            }
            evdev::ButtonLayout buttons = evdev::ButtonLayout::Standard;
            const GamepadProbe probe = probe_gamepad_caps(fd, device_name, &buttons);
            if (probe == GamepadProbe::Error) {
                close(fd);
                retries.note_failure(path, identity, now_ms);
                continue;
            }
            if (probe == GamepadProbe::NotGamepad) {
                close(fd);
                evdev::remember_rejected_node(rejected, path, identity, now_ms);
                retries.reset(path);
                continue;
            }
            auto slot = std::make_unique<Slot>();
            slot->fd = fd;
            slot->writable = writable;
            slot->ff_rumble = writable && probe_ff_rumble(fd);
            slot->path = path;
            slot->name = device_name;
            slot->buttons = buttons;
            if (!init_slot(*slot)) {
                retries.note_failure(path, identity, now_ms);
                continue;  // Slot destructor closes the fd
            }
            retries.reset(path);
            evdev::forget_rejected_node(rejected, path);
            claimed.emplace(path, node_identity(path));
            DiscoveryUpdate update;
            update.kind = DiscoveryUpdate::Kind::Add;
            update.path = path;
            update.slot = std::move(slot);
            queue_update(std::move(update));
        }
    };

    bool reconcile_claimed = false;

    while (running.load()) {
        {
            std::vector<std::string> released;
            {
                std::lock_guard<std::mutex> lock(updates_mutex);
                released.swap(released_paths);
            }
            if (!released.empty()) {
                bool freed_claimed = false;
                for (const auto &path : released) {
                    retries.reset(path);
                    if (claimed.erase(path) > 0) freed_claimed = true;
                }
                if (freed_claimed && claimed.size() < 4) {
                    // Let a just-released node settle briefly before reopening it; new inotify
                    // create/attrib events still scan immediately for replacement pads.
                    schedule_scan(std::chrono::steady_clock::now() + 50ms);
                }
            }
        }

        if (reconcile_claimed) {
            reconcile_claimed = false;
            reconcile_claimed_nodes();
        }

        const auto now = std::chrono::steady_clock::now();
        const int64_t now_ms = steady_now_ms();
        if (backstop.due(now_ms)) {
            // Pre-created event nodes can change backing device without inotify; retry exhausted
            // probes, expire rejected cache entries and reconcile claims on the discovery thread.
            retries.reset_exhausted();
            evdev::prune_rejected_nodes(rejected, now_ms);
            reconcile_claimed_nodes();
            backstop.advance(now_ms, periodic ? 1000 : 20000);
            schedule_scan(now);
        }
        if (now >= next_scan_at) {
            next_scan_at = std::chrono::steady_clock::time_point::max();
            scan_devices();
            reschedule_after_scan();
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
        if (wake_fallback && (timeout_ms < 0 || timeout_ms > evdev::kWakeFallbackPollMs))
            timeout_ms = evdev::kWakeFallbackPollMs;

        pollfd pfds[2];
        nfds_t nfds = 0;
        int inotify_idx = -1;
        if (inotify_fd >= 0) {
            inotify_idx = static_cast<int>(nfds);
            pfds[nfds++] = {inotify_fd, POLLIN, 0};
        }
        const int wake_idx = static_cast<int>(nfds);
        pfds[nfds++] = {wake_fallback ? -1 : discovery_wake.read_fd, POLLIN, 0};

        const int pr = poll(pfds, nfds, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            LOGW("input", "Gamepad discovery poll failed: %s", strerror(err));
            if (inotify_fd >= 0) enter_fallback(err);
            schedule_scan(std::chrono::steady_clock::now() + 1s);
            continue;
        }
        if (pr == 0) continue;
        if (pfds[wake_idx].revents & POLLIN) discovery_wake.drain();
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
                        // The queue lost events; retry every node with a fresh bounded round.
                        retries.reset_all();
                        reconcile_claimed = true;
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
                        retries.reset(path);
                        if (claimed.erase(path) > 0) {
                            DiscoveryUpdate update;
                            update.kind = DiscoveryUpdate::Kind::Remove;
                            update.path = path;
                            queue_update(std::move(update));
                            next_scan_at = std::min(next_scan_at, std::chrono::steady_clock::now());
                        }
                    }
                    if (event->mask & (IN_CREATE | IN_MOVED_TO | IN_ATTRIB)) {
                        evdev::forget_rejected_node(rejected, path);
                        retries.reset(path);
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

    auto recover_expired_dropped = [&]() {
        const auto now = std::chrono::steady_clock::now();
        for (int i = 0; i < evdev::DeviceSlotTable::kMaxSlots; i++) {
            if (!slots[i] || !slots[i]->frame.drops_events()) continue;
            if (slots[i]->dropped_deadline > now) continue;
            Slot &s = *slots[i];
            if (s.frame.recover_dropped() != evdev::SynAction::ResyncAndEmit) continue;
            s.dropped_deadline = {};
            if (!resync_slot(s)) {
                disconnect_slot(i, true);
                continue;
            }
            emit_slot(s);
        }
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
        std::array<PendingRumble, evdev::DeviceSlotTable::kMaxSlots> rumbles{};
        {
            std::lock_guard<std::mutex> lock(updates_mutex);
            batch.swap(updates);
            rumbles = pending_rumbles;
            for (auto &pr : pending_rumbles) pr = {};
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
        if (running.load()) {
            for (int i = 0; i < evdev::DeviceSlotTable::kMaxSlots; i++) {
                if (!rumbles[static_cast<size_t>(i)].pending || !slots[static_cast<size_t>(i)]) continue;
                apply_rumble(*slots[static_cast<size_t>(i)], rumbles[static_cast<size_t>(i)].state);
            }
        }
    };

    std::array<int, evdev::DeviceSlotTable::kMaxSlots + 1> poll_slot{};
    std::array<int, evdev::DeviceSlotTable::kMaxSlots + 1> poll_fd{};
    const int wake_fd = wake_fallback ? -1 : input_wake.read_fd;
    const int wake_fallback_ms = wake_fallback ? evdev::kWakeFallbackPollMs : -1;
    while (running.load()) {
        pollfd pfds[evdev::DeviceSlotTable::kMaxSlots + 1];
        int count = 0;
        pfds[count] = {wake_fd, POLLIN, 0};
        poll_slot[count] = -1;
        poll_fd[count] = wake_fd;
        count++;
        bool has_deadline = false;
        auto earliest_deadline = std::chrono::steady_clock::time_point::max();
        for (int i = 0; i < evdev::DeviceSlotTable::kMaxSlots; i++) {
            if (!slots[i]) continue;
            if (slots[i]->frame.drops_events()) {
                has_deadline = true;
                if (slots[i]->dropped_deadline < earliest_deadline) earliest_deadline = slots[i]->dropped_deadline;
            }
            pfds[count] = {slots[i]->fd, POLLIN, 0};
            poll_slot[count] = i;
            poll_fd[count] = slots[i]->fd;
            count++;
        }

        long long remaining_ms = 0;
        if (has_deadline) {
            const auto left = earliest_deadline - std::chrono::steady_clock::now();
            remaining_ms = std::chrono::ceil<std::chrono::milliseconds>(left).count();
        }
        const int pr = poll(pfds, static_cast<nfds_t>(count),
                            evdev::input_poll_timeout_ms(has_deadline, remaining_ms, wake_fallback_ms));
        if (pr < 0) {
            if (errno == EINTR) continue;
            LOGW("input", "Gamepad poll failed: %s", strerror(errno));
            running.store(false);
            discovery_wake.signal();
            break;
        }
        if (!running.load()) break;
        if (pr == 0) {
            if (wake_fallback) drain_updates();
            recover_expired_dropped();
            continue;
        }
        if (wake_fallback) {
            drain_updates();
        } else if (pfds[0].revents & POLLIN) {
            input_wake.drain();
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
                                if (!s.frame.drops_events())
                                    s.dropped_deadline = std::chrono::steady_clock::now() +
                                                         std::chrono::milliseconds(evdev::kDroppedReportTimeoutMs);
                                s.frame.note_dropped();
                            } else if (ev.code == SYN_REPORT) {
                                const evdev::SynAction action = s.frame.note_report();
                                s.dropped_deadline = {};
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
        recover_expired_dropped();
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
        if (is_remote_input_name(device_name)) {
            close(fd);
            continue;
        }
        evdev::ButtonLayout buttons = evdev::ButtonLayout::Standard;
        const GamepadProbe probe = probe_gamepad_caps(fd, device_name, &buttons);
        close(fd);
        if (probe != GamepadProbe::Gamepad) continue;
        if (name_out) *name_out = device_name;
        return path;
    }
    return "";
}

void EvdevGamepad::start(Callback cb) {
    if (tls_evdev_worker == impl_.get()) {
        if (!impl_->running.load()) LOGW("input", "Gamepad start requested from its own worker thread; ignoring");
        return;
    }
    if (impl_->running.exchange(true)) return;
    // Reap threads and wake channels from a previous run that ended internally (for example an
    // input poll failure) before installing a fresh lifecycle.
    impl_->shutdown_threads();
    impl_->running.store(true);
    const bool input_wake_ok = impl_->input_wake.open();
    const int input_wake_err = input_wake_ok ? 0 : errno;
    const bool discovery_wake_ok = impl_->discovery_wake.open();
    const int discovery_wake_err = discovery_wake_ok ? 0 : errno;
    impl_->wake_fallback = !input_wake_ok || !discovery_wake_ok;
    if (impl_->wake_fallback) {
        const int err = !input_wake_ok ? input_wake_err : discovery_wake_err;
        impl_->input_wake.close();
        impl_->discovery_wake.close();
        LOGW("input", "Gamepad wake channel unavailable (%s); using bounded polling fallback", strerror(err));
    }
    impl_->cb_ = std::move(cb);
    Impl *impl = impl_.get();
    try {
        impl->discovery_thread = std::thread([impl] {
            WorkerTlsGuard guard(impl);
            impl->discovery_loop();
        });
        impl->input_thread = std::thread([impl] {
            WorkerTlsGuard guard(impl);
            impl->input_loop();
        });
    } catch (...) {
        impl->shutdown_threads();
        LOGW("input", "Gamepad thread start failed");
    }
}

void EvdevGamepad::set_rumble(int index, const RumbleState &rumble) { impl_->queue_rumble(index, rumble); }

void EvdevGamepad::stop() { impl_->shutdown_threads(); }

EvdevGamepad::~EvdevGamepad() { stop(); }

}  // namespace xs
