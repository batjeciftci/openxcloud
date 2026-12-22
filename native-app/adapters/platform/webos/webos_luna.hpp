// webOS Luna service bridge for legacy Bluetooth controller listing/pairing.
#pragma once

#include <string>
#include <vector>

namespace xs::webos {

struct BluetoothDevice {
    std::string name;
    std::string address;
    bool paired = false;
    bool connected = false;
};

std::string command_capture(const std::string &cmd);
std::string luna_send(const std::string &uri, const std::string &json_body, int timeout_ms = 5000);
bool contains_true(const std::string &text);
std::string lower_ascii(std::string s);
bool bt_looks_like_gamepad(const std::string &name, int class_of_device);
std::vector<BluetoothDevice> parse_bt_devices(const std::string &raw, bool want_paired,
                                              const std::vector<std::string> &evdev_names);
bool parse_luna_ok(const std::string &raw, std::string *error = nullptr);
// Launches the TV browser for a validated release page URL only.
bool open_browser_url(const std::string &url);
// Launches the webOS Home app; used when the app claims the remote Home key.
bool open_home_app();

}  // namespace xs::webos
