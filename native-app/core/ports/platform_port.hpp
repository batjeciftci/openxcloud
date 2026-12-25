// Platform and gamepad backend ports: TV shell services injected by each platform group.
// Pure C++17: no SDL, OS or platform headers.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "domain/input.hpp"
#include "domain/stats.hpp"

namespace xs::ports {

struct PlatformCapabilities {
    bool modern_decoder = true;             // 1080p60/1440p capable platform decoder
    bool in_app_bluetooth_pairing = false;  // legacy in-app Bluetooth pairing path
    bool list_paired_bluetooth = false;     // platform can list paired Bluetooth devices
    bool exclusive_gamepad_hint = false;    // platform supports exclusive gamepad input hint
    bool supports_browser_open = false;
    bool supports_store_update = false;
    bool supports_full_screenshot = false;
    bool supports_audio_buffer_query = false;
    bool supports_remote_exit_menu = true;
    bool supports_fluid_motion = true;      // smooth animations/transitions on capable hardware
    bool supports_rumble = false;           // controller haptic/rumble output backend
};

struct BluetoothDevice {
    std::string address;
    std::string name;
    bool connected = false;
    bool paired = false;
};

class PlatformPort {
public:
    virtual ~PlatformPort() = default;
    virtual PlatformCapabilities capabilities() const = 0;
    virtual bool is_wifi() const { return false; }
    virtual bool open_url(const std::string &url) {
        (void)url;
        return false;
    }
    // Opens the platform's update install surface when supported.
    virtual bool open_update_store() { return false; }
    // Platform-native full-screen capture bytes; width/height may be filled or 0.
    virtual bool capture_full_screen(std::vector<uint8_t> &rgba, int &w, int &h, std::string &error) {
        rgba.clear();
        w = 0;
        h = 0;
        error = "full-screen capture is not supported on this platform";
        return false;
    }
    virtual std::vector<BluetoothDevice> list_paired_bluetooth(const std::vector<std::string> &connected_names) {
        (void)connected_names;
        return {};
    }
    virtual bool scan_bluetooth(const std::vector<std::string> &connected_names,
                                const std::function<bool()> &cancelled,
                                std::vector<BluetoothDevice> &found,
                                std::vector<BluetoothDevice> &paired, std::string &error) {
        (void)connected_names;
        (void)cancelled;
        found.clear();
        paired.clear();
        error = "Bluetooth scanning is not supported on this platform";
        return false;
    }
    virtual bool pair_bluetooth(const std::string &address, std::string &error) {
        (void)address;
        error = "Bluetooth pairing is not supported on this platform";
        return false;
    }
    virtual bool connect_bluetooth(const std::string &address, std::string &error) {
        (void)address;
        error = "Bluetooth connect is not supported on this platform";
        return false;
    }
    virtual bool disconnect_bluetooth(const std::string &address, std::string &error) {
        (void)address;
        error = "Bluetooth disconnect is not supported on this platform";
        return false;
    }
    virtual bool unpair_bluetooth(const std::string &address, std::string &error) {
        (void)address;
        error = "Bluetooth unpair is not supported on this platform";
        return false;
    }
    virtual UiAction map_key(int scancode, int keycode) const {
        (void)scancode;
        (void)keycode;
        return UiAction::None;
    }
    virtual uint16_t map_stream_pad_key(int scancode, int keycode) const {
        (void)scancode;
        (void)keycode;
        return 0;
    }
    virtual bool is_stream_menu_key(int scancode, int keycode) const {
        (void)scancode;
        (void)keycode;
        return false;
    }

    // Platform environment values used by settings, stream profiles and diagnostics.
    virtual std::string system_locale() const { return "en-US"; }
    virtual int tz_offset_minutes() const { return 0; }
    virtual LinkHint link_hint() const { return LinkHint::Unknown; }
    virtual int receive_buffer_kib() const { return 0; }
};

class GamepadBackendPort {
public:
    using EventCallback =
        std::function<void(int index, const GamepadState &raw, bool present, const std::string &name, bool playstation)>;
    virtual ~GamepadBackendPort() = default;
    virtual void start(EventCallback cb) = 0;
    virtual void stop() = 0;
    virtual void set_deadzone(int percent) { (void)percent; }
    virtual void set_rumble(int index, const RumbleState &rumble) {
        (void)index;
        (void)rumble;
    }
    virtual void poll() {}  // for event-loop driven gamepad backends
};

}  // namespace xs::ports
