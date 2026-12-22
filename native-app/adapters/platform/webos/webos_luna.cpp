#include "adapters/platform/webos/webos_luna.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/application/update_check.hpp"

namespace xs::webos {

using nlohmann::json;

namespace {
nlohmann::json parse_first_json(const std::string &text) {
    size_t a = text.find('{'), b = text.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b <= a) return nullptr;
    return nlohmann::json::parse(text.substr(a, b - a + 1), nullptr, false);
}
}  // namespace

std::string command_capture(const std::string &cmd) {
    FILE *p = popen(cmd.c_str(), "r");
    if (!p) return "";
    std::string out;
    char buf[4096];
    while (fgets(buf, sizeof buf, p)) out += buf;
    pclose(p);
    return out;
}

std::string luna_send(const std::string &uri, const std::string &json_body, int timeout_ms) {
    std::string cmd = "/usr/bin/luna-send -n 1 -f -w " + std::to_string(timeout_ms) + " " + uri + " '" + json_body +
                      "' 2>/dev/null";
    return command_capture(cmd);
}

bool contains_true(const std::string &text) {
    return text.find("\"returnValue\": true") != std::string::npos || text.find("\"returnValue\":true") != std::string::npos;
}

std::string lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool bt_looks_like_gamepad(const std::string &name, int class_of_device) {
    if ((class_of_device & 0x1f00) == 0x0500) return true;  // Peripheral / joystick / gamepad
    std::string n = lower_ascii(name);
    static const char *const keys[] = {"xbox",   "dualsense", "dualshock", "controller", "gamepad",
                                       "8bitdo", "stadia",    "switch pro", "joy-con",   "pro controller"};
    for (const char *k : keys)
        if (n.find(k) != std::string::npos) return true;
    return false;
}

// Parses com.webos.service.bluetooth2/device/getStatus. `want_paired` selects paired or unpaired
// gamepads; `evdev_names` lets a paired controller count as connected even when the BT daemon's
// HID status lags behind the kernel input node.
std::vector<BluetoothDevice> parse_bt_devices(const std::string &raw, bool want_paired,
                                                  const std::vector<std::string> &evdev_names) {
    std::vector<BluetoothDevice> out;
    json j = parse_first_json(raw);
    if (!j.is_object() || !j.contains("devices") || !j["devices"].is_array()) return out;
    std::vector<std::string> ev_lower;
    for (const auto &n : evdev_names) ev_lower.push_back(lower_ascii(n));
    for (const auto &d : j["devices"]) {
        if (!d.is_object()) continue;
        bool paired = d.value("paired", false);
        if (paired != want_paired) continue;
        std::string name = d.value("name", ""), addr = d.value("address", "");
        if (name.empty() || addr.empty()) continue;
        int cls = d.value("classOfDevice", 0);
        if (!bt_looks_like_gamepad(name, cls)) continue;
        bool connected = d.value("connected", false);
        if (!connected && d.contains("connectedProfiles") && d["connectedProfiles"].is_array() &&
            !d["connectedProfiles"].empty())
            connected = true;
        if (!connected && paired) {
            std::string nl = lower_ascii(name);
            for (const auto &e : ev_lower) {
                if (!e.empty() && (e.find(nl) != std::string::npos || nl.find(e) != std::string::npos)) {
                    connected = true;
                    break;
                }
            }
        }
        BluetoothDevice dev;
        dev.name = name;
        dev.address = addr;
        dev.paired = paired;
        dev.connected = connected;
        out.push_back(std::move(dev));
    }
    return out;
}

bool parse_luna_ok(const std::string &raw, std::string *error) {
    json j = parse_first_json(raw);
    if (j.is_object() && j.value("returnValue", false)) return true;
    if (error) {
        if (j.is_object()) *error = j.value("errorText", "The TV's Bluetooth service rejected the request.");
        else *error = "The TV's Bluetooth service did not answer.";
    }
    return false;
}

bool open_browser_url(const std::string &url) {
    if (!application::is_release_page_url(url)) return false;
    const std::string body = "{\"id\":\"com.webos.app.browser\",\"params\":{\"target\":\"" + url + "\"}}";
    const std::string raw = luna_send("luna://com.webos.applicationManager/launch", body, 2000);
    return parse_luna_ok(raw, nullptr);
}

bool open_home_app() {
    const std::string raw = luna_send("luna://com.webos.applicationManager/launch",
                                      "{\"id\":\"com.webos.app.home\",\"params\":{\"launchType\":\"homeKey\"}}", 2000);
    return parse_luna_ok(raw, nullptr);
}

}  // namespace xs::webos
