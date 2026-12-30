// webOS Luna service bridge for legacy Bluetooth controller listing/pairing.
#pragma once

#include <string>
#include <vector>

#include "ports/platform_port.hpp"

namespace xs::webos {

std::string luna_send(const std::string &uri, const std::string &json_body, int timeout_ms = 5000,
                      int max_responses = 1);
// Prefers luna-send-pub and falls back to luna-send when pub is unavailable or non-OK.
std::string luna_send_pub(const std::string &uri, const std::string &json_body, int timeout_ms = 5000,
                          int max_responses = 1);
// Bluetooth2 calls prefer luna-send (rooted private bus) and fall back to luna-send-pub on denial/empty.
std::string luna_send_bt(const std::string &uri, const std::string &json_body, int timeout_ms = 5000,
                         int max_responses = 1);
enum class BtAdapterState {
    Available,
    PoweredOff,
    Unavailable,
};
struct BtAdapterStatus {
    BtAdapterState state = BtAdapterState::Unavailable;
    std::string error;
};
std::string sanitize_luna_stderr(const std::string &raw, size_t max_bytes = 256);
bool is_luna_access_denied(const std::string &raw);
BtAdapterStatus parse_bt_adapter_status(const std::string &raw);
bool contains_true(const std::string &text);
std::string lower_ascii(std::string s);
bool bt_looks_like_gamepad(const std::string &name, int class_of_device);
std::vector<ports::BluetoothDevice> parse_bt_devices(const std::string &raw, bool want_paired,
                                                     const std::vector<std::string> &evdev_names);
bool parse_luna_ok(const std::string &raw, std::string *error = nullptr);
// Launches the TV browser for a validated release page URL only.
bool open_browser_url(const std::string &url);
// Launches the Homebrew Channel (constant app id only).
bool open_homebrew_channel();

}  // namespace xs::webos
