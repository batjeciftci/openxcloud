#include "webos/adapters/webos_platform_port.hpp"

#include <chrono>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <SDL2/SDL.h>

#include "core/ports/log_port.hpp"
#include "webos/adapters/remote/remote_input.hpp"
#include "webos/adapters/webos_luna.hpp"
#include "webos/adapters/webos_network.hpp"
#include "webos/adapters/webos_platform.hpp"
#include "webos/adapters/webos_release.hpp"
#include "webos/adapters/webos_screenshot.hpp"

namespace xs::webos {

WebosPlatformPort::WebosPlatformPort(std::string release) {
    if (release.empty()) release = webos_release();
    release_ = std::move(release);
    const std::vector<int> ver = version_parts(release_);
    caps_.modern_decoder = webos_fluid_motion_supported(ver);
    caps_.supports_fluid_motion = caps_.modern_decoder;
    caps_.supports_rumble = true;
    caps_.in_app_bluetooth_pairing = webos_bluetooth2_pairing_supported(ver);
    caps_.list_paired_bluetooth = !ver.empty() && ver[0] >= 4;
    caps_.exclusive_gamepad_hint =
        !ver.empty() && (ver[0] > 8 || (ver[0] == 8 && ver.size() > 1 && ver[1] >= 3));
    caps_.supports_browser_open = true;
    caps_.supports_store_update = true;
    caps_.supports_full_screenshot = true;
    caps_.supports_audio_buffer_query = true;
    caps_.supports_remote_exit_menu = true;
    if (caps_.exclusive_gamepad_hint) LOGI("main", "webOS >= 8.3: cloudgame_active available while streaming");
}

bool WebosPlatformPort::is_wifi() const { return detect_link_hint() == LinkHint::Wifi; }

bool WebosPlatformPort::open_url(const std::string &url) { return open_browser_url(url); }

bool WebosPlatformPort::open_update_store() { return open_homebrew_channel(); }

bool WebosPlatformPort::capture_full_screen(std::vector<uint8_t> &rgba, int &w, int &h, std::string &error) {
    w = 0;
    h = 0;
    return capture_screen_composite(rgba, error);
}

std::vector<ports::BluetoothDevice> WebosPlatformPort::list_paired_bluetooth(
    const std::vector<std::string> &connected_names) {
    const std::string raw = luna_send("luna://com.webos.service.bluetooth2/device/getStatus", "{}", 5000);
    return parse_bt_devices(raw, true, connected_names);
}

bool WebosPlatformPort::scan_bluetooth(const std::vector<std::string> &connected_names,
                                       const std::function<bool()> &cancelled,
                                       std::vector<ports::BluetoothDevice> &found,
                                       std::vector<ports::BluetoothDevice> &paired, std::string &error) {
    found.clear();
    paired.clear();
    error.clear();
    const std::string start = luna_send("luna://com.webos.service.bluetooth2/adapter/startDiscovery", "{}", 6000);
    if (!parse_luna_ok(start, &error)) return false;
    for (int i = 0; i < 10; i++) {
        if (cancelled && cancelled()) break;
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const std::string out = luna_send("luna://com.webos.service.bluetooth2/device/getStatus", "{}", 5000);
        auto now_paired = parse_bt_devices(out, true, connected_names);
        auto now_found = parse_bt_devices(out, false, {});
        if (!now_paired.empty() || !paired.empty()) paired = std::move(now_paired);
        if (!now_found.empty()) found = std::move(now_found);
    }
    luna_send("luna://com.webos.service.bluetooth2/adapter/cancelDiscovery", "{}", 4000);
    return true;
}

bool WebosPlatformPort::pair_bluetooth(const std::string &address, std::string &error) {
    const std::string out = luna_send("luna://com.webos.service.bluetooth2/adapter/pair",
                                      "{\"address\":\"" + address + "\",\"subscribe\":true}", 20000, 8);
    LOGD("pair", "pair response: %s", out.substr(0, 300).c_str());
    const bool ok = out.find("endPairing") != std::string::npos && contains_true(out);
    if (!ok)
        error = "The controller did not finish pairing. Make sure it is in pairing mode and try again.";
    return ok;
}

bool WebosPlatformPort::connect_bluetooth(const std::string &address, std::string &error) {
    const std::string out = luna_send("luna://com.webos.service.bluetooth2/hid/connect",
                                      "{\"address\":\"" + address + "\"}", 12000);
    LOGD("pair", "hid/connect response: %s", out.substr(0, 160).c_str());
    return parse_luna_ok(out, &error);
}

bool WebosPlatformPort::disconnect_bluetooth(const std::string &address, std::string &error) {
    const std::string out = luna_send("luna://com.webos.service.bluetooth2/hid/disconnect",
                                      "{\"address\":\"" + address + "\"}", 10000);
    LOGD("pair", "hid/disconnect response: %s", out.substr(0, 160).c_str());
    return parse_luna_ok(out, &error);
}

bool WebosPlatformPort::unpair_bluetooth(const std::string &address, std::string &error) {
    const std::string out = luna_send("luna://com.webos.service.bluetooth2/adapter/unpair",
                                      "{\"address\":\"" + address + "\"}", 10000);
    LOGD("pair", "adapter/unpair response: %s", out.substr(0, 160).c_str());
    return parse_luna_ok(out, &error);
}

UiAction WebosPlatformPort::map_key(int scancode, int keycode) const {
    SDL_KeyboardEvent key{};
    key.keysym.scancode = static_cast<SDL_Scancode>(scancode);
    key.keysym.sym = static_cast<SDL_Keycode>(keycode);
    return remote::classify(key);
}

uint16_t WebosPlatformPort::map_stream_pad_key(int scancode, int keycode) const {
    (void)keycode;
    return remote::pad_button(static_cast<SDL_Scancode>(scancode));
}

bool WebosPlatformPort::is_stream_menu_key(int scancode, int keycode) const {
    (void)keycode;
    return scancode == SDL_SCANCODE_WEBOS_EXIT;
}

std::string WebosPlatformPort::system_locale() const { return xs::system_locale(); }

int WebosPlatformPort::tz_offset_minutes() const { return xs::tz_offset_minutes(); }

LinkHint WebosPlatformPort::link_hint() const { return detect_link_hint(); }

int WebosPlatformPort::receive_buffer_kib() const { return xs::webos::receive_buffer_kib(); }

}  // namespace xs::webos
