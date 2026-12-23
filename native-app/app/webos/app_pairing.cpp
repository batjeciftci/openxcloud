#include "app/webos/app_webos.hpp"

namespace xs::webos::app_detail {

std::vector<std::string> App::evdev_names() {
    const auto pad_snapshot = active_input_snapshot();
    std::vector<std::string> names;
    for (int i = 0; i < 4; i++)
        if ((pad_snapshot.pads_mask & (1u << i)) &&
            !pad_snapshot.pad_names[static_cast<size_t>(i)].empty())
            names.push_back(pad_snapshot.pad_names[static_cast<size_t>(i)]);
    return names;
}

void App::job_refresh_bt() {
    std::vector<screens::PairDevice> paired;
    // webOS 5+ lists paired controllers read-only via bluetooth2; webOS 3.x has no bluetooth2 service.
    if (g_modern_tv || g_bluetooth2_pairing) {
        auto names = evdev_names();
        std::string raw = luna_send("luna://com.webos.service.bluetooth2/device/getStatus", "{}", 5000);
        paired = to_pair_devices(parse_bt_devices(raw, true, names));
    }
    std::lock_guard<std::mutex> lock(m_);
    pair_state_.paired = paired;
    if (!g_bluetooth2_pairing) {
        pair_state_.status.clear();
        pair_state_.scanning = false;
        LOGI("pair", "Loaded %zu paired controllers (read-only)", paired.size());
        return;
    }
    int total = 1 + static_cast<int>(paired.size()) + static_cast<int>(pair_state_.devices.size());
    pair_state_.focus = std::clamp(pair_state_.focus, 0, std::max(0, total - 1));
    pair_state_.status = paired.empty() ? "No paired controllers found. Scan to add one."
                                        : "LEFT / RIGHT chooses Connect, Disconnect or Unpair.";
    pair_state_.scanning = false;
    screen_ = Screen::Pair;
    LOGI("pair", "Loaded %zu paired controllers", paired.size());
}

void App::start_bt_scan() {
    if (!g_bluetooth2_pairing) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!pair_state_.can_pair || pair_state_.scanning) return;
        pair_state_.scanning = true;
        pair_state_.devices.clear();
        pair_state_.focus = 0;
        pair_state_.status = "Searching for controllers\xE2\x80\xA6";
        screen_ = Screen::Pair;
    }
    set_failure_title("Couldn\xE2\x80\x99t search for controllers");
    run([this] { job_scan_bt(); }, "", false);
    on_error_ok_ = [this] { start_bt_scan(); };
    on_error_back_ = [this] { open_controllers(); };
}

void App::job_scan_bt() {
    auto names = evdev_names();
    std::string start = luna_send("luna://com.webos.service.bluetooth2/adapter/startDiscovery", "{}", 6000);
    std::string err;
    if (!parse_luna_ok(start, &err)) {
        std::lock_guard<std::mutex> lock(m_);
        pair_state_.scanning = false;
        pair_state_.status = std::string(i18n::tr("Bluetooth discovery failed")) + ": " + err;
        screen_ = Screen::Pair;
        return;
    }
    std::vector<screens::PairDevice> found, paired;
    for (int i = 0; i < 10; i++) {
        if (cancel_) break;
        std::this_thread::sleep_for(std::chrono::seconds(1));
        std::string out = luna_send("luna://com.webos.service.bluetooth2/device/getStatus", "{}", 5000);
        auto now_paired = to_pair_devices(parse_bt_devices(out, true, names));
        auto now_found = to_pair_devices(parse_bt_devices(out, false, {}));
        if (!now_paired.empty() || !paired.empty()) paired = now_paired;
        if (!now_found.empty()) found = now_found;
        if (!now_paired.empty() || !now_found.empty()) {
            std::lock_guard<std::mutex> lock(m_);
            pair_state_.paired = paired;
            pair_state_.devices = found;
            pair_state_.status =
                found.empty() ? std::string(i18n::tr("Searching for controllers\xE2\x80\xA6"))
                              : std::string(i18n::tr("New controllers found")) + ": " +
                                    std::to_string(found.size());
        }
    }
    luna_send("luna://com.webos.service.bluetooth2/adapter/cancelDiscovery", "{}", 4000);
    if (cancel_) throw Stream::Cancelled();
    std::lock_guard<std::mutex> lock(m_);
    if (!paired.empty() || pair_state_.paired.empty()) pair_state_.paired = paired;
    pair_state_.devices = found;
    pair_state_.scanning = false;
    pair_state_.focus = found.empty() ? 0 : 1 + static_cast<int>(pair_state_.paired.size());
    pair_state_.status = found.empty()
                             ? "No new controllers found. Put yours in pairing mode and scan again."
                             : "Select your controller and press OK / A to pair.";
    screen_ = Screen::Pair;
    LOGI("pair", "Scan found %zu new, %zu paired controllers", found.size(), pair_state_.paired.size());
}

void App::pair_key(UiAction k) {
    std::unique_lock<std::mutex> lock(m_);
    if (!g_bluetooth2_pairing || !pair_state_.can_pair) {
        if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Menu) {
            lock.unlock();
            return_to_settings();
        }
        return;
    }
    if (pair_state_.confirm_unpair) {
        if (k == UiAction::Left || k == UiAction::Right) pair_state_.confirm_focus ^= 1;
        else if (k == UiAction::Back || k == UiAction::Exit) pair_state_.confirm_unpair = false;
        else if (k == UiAction::Confirm) {
            if (pair_state_.confirm_focus == 0) {
                std::string addr, name = pair_state_.confirm_name;
                for (const auto &d : pair_state_.paired)
                    if (d.name == name) addr = d.address;
                pair_state_.confirm_unpair = false;
                if (!addr.empty()) {
                    lock.unlock();
                    unpair_bt(name, addr);
                }
            } else {
                pair_state_.confirm_unpair = false;
            }
        }
        return;
    }
    int paired_n = static_cast<int>(pair_state_.paired.size());
    int disc_n = static_cast<int>(pair_state_.devices.size());
    int total = 1 + paired_n + disc_n;
    pair_state_.focus = std::clamp(pair_state_.focus, 0, std::max(0, total - 1));
    if (k == UiAction::Up) pair_state_.focus = std::max(0, pair_state_.focus - 1);
    else if (k == UiAction::Down) pair_state_.focus = std::min(std::max(0, total - 1), pair_state_.focus + 1);
    else if (k == UiAction::PageDown || k == UiAction::PageUp) {
        if (!pair_state_.scanning) {
            lock.unlock();
            start_bt_scan();
        }
    } else if (k == UiAction::Left || k == UiAction::Right) {
        if (pair_state_.focus >= 1 && pair_state_.focus <= paired_n) {
            auto &d = pair_state_.paired[static_cast<size_t>(pair_state_.focus - 1)];
            d.action ^= 1;
            pair_state_.status = std::string(i18n::tr("Action")) + ": " +
                                 i18n::tr(d.action == 1 ? "Unpair" : (d.connected ? "Disconnect" : "Connect"));
        }
    } else if (k == UiAction::Confirm) {
        if (pair_state_.focus == 0) {
            if (!pair_state_.scanning) {
                lock.unlock();
                start_bt_scan();
            }
        } else if (pair_state_.focus <= paired_n) {
            screens::PairDevice d = pair_state_.paired[static_cast<size_t>(pair_state_.focus - 1)];
            if (d.action == 1) {
                pair_state_.confirm_unpair = true;
                pair_state_.confirm_focus = 1;
                pair_state_.confirm_name = d.name;
            } else {
                lock.unlock();
                if (d.connected) disconnect_bt(d);
                else connect_bt(d);
            }
        } else {
            screens::PairDevice d = pair_state_.devices[static_cast<size_t>(pair_state_.focus - 1 - paired_n)];
            lock.unlock();
            connect_pair(d);
        }
    } else if (k == UiAction::Back || k == UiAction::Exit) {
        if (pair_state_.scanning) cancel_ = true;
        lock.unlock();
        return_to_settings();
    }
}

void App::connect_pair(const screens::PairDevice &d) {
    set_failure_title("Couldn\xE2\x80\x99t pair controller");
    run([this, d] { job_pair_bt(d); }, std::string(i18n::tr("Pairing")) + " " + d.name, false);
    on_error_ok_ = [this, d] { connect_pair(d); };
    on_error_back_ = [this] { open_controllers(); };
}

void App::job_pair_bt(const screens::PairDevice &d) {
    LOGI("pair", "Pairing %s", d.name.c_str());
    {
        std::lock_guard<std::mutex> lock(m_);
        busy_detail_ = std::string(i18n::tr("Waiting for")) + " " + d.name + " " +
                       i18n::tr("to confirm\xE2\x80\xA6");
    }
    std::string cmd = "/usr/bin/luna-send -n 8 -f -w 20000 luna://com.webos.service.bluetooth2/adapter/pair "
                      "'{\"address\":\"" +
                      d.address + "\",\"subscribe\":true}' 2>/dev/null";
    std::string out = command_capture(cmd);
    LOGD("pair", "pair response: %s", out.substr(0, 300).c_str());
    bool ok = out.find("endPairing") != std::string::npos && contains_true(out);
    if (!ok) throw std::runtime_error("The controller did not finish pairing. Make sure it is in pairing mode and try again.");
    std::string conn = luna_send("luna://com.webos.service.bluetooth2/hid/connect",
                                 "{\"address\":\"" + d.address + "\"}", 10000);
    LOGD("pair", "hid/connect response: %s", conn.substr(0, 160).c_str());
    std::string conn_err;
    bool connected = parse_luna_ok(conn, &conn_err);
    job_refresh_bt();
    std::lock_guard<std::mutex> lock(m_);
    pair_state_.focus = 0;
    pair_state_.devices.clear();
    pair_state_.status = std::string(i18n::tr(connected ? "Connected" : "Paired")) + ": " + d.name;
    pair_state_.scanning = false;
    screen_ = Screen::Pair;
    LOGI("pair", "%s", pair_state_.status.c_str());
}

void App::connect_bt(const screens::PairDevice &d) {
    set_failure_title("Couldn\xE2\x80\x99t connect controller");
    run([this, d] { job_connect_bt(d); }, std::string(i18n::tr("Connecting to")) + " " + d.name, false);
    on_error_ok_ = [this, d] { connect_bt(d); };
    on_error_back_ = [this] { open_controllers(); };
}

void App::job_connect_bt(const screens::PairDevice &d) {
    std::string err;
    std::string out = luna_send("luna://com.webos.service.bluetooth2/hid/connect",
                                "{\"address\":\"" + d.address + "\"}", 12000);
    LOGD("pair", "hid/connect response: %s", out.substr(0, 160).c_str());
    if (!parse_luna_ok(out, &err)) throw std::runtime_error(err);
    job_refresh_bt();
    std::lock_guard<std::mutex> lock(m_);
    pair_state_.status = std::string(i18n::tr("Connected")) + ": " + d.name;
    screen_ = Screen::Pair;
}

void App::disconnect_bt(const screens::PairDevice &d) {
    set_failure_title("Couldn\xE2\x80\x99t disconnect controller");
    run([this, d] { job_disconnect_bt(d); }, std::string(i18n::tr("Disconnecting")) + " " + d.name, false);
    on_error_ok_ = [this, d] { disconnect_bt(d); };
    on_error_back_ = [this] { open_controllers(); };
}

void App::job_disconnect_bt(const screens::PairDevice &d) {
    std::string err;
    std::string out = luna_send("luna://com.webos.service.bluetooth2/hid/disconnect",
                                "{\"address\":\"" + d.address + "\"}", 10000);
    LOGD("pair", "hid/disconnect response: %s", out.substr(0, 160).c_str());
    if (!parse_luna_ok(out, &err)) throw std::runtime_error(err);
    job_refresh_bt();
    std::lock_guard<std::mutex> lock(m_);
    pair_state_.status = std::string(i18n::tr("Disconnected")) + ": " + d.name;
    screen_ = Screen::Pair;
}

void App::unpair_bt(const std::string &name, const std::string &address) {
    set_failure_title("Couldn\xE2\x80\x99t unpair controller");
    run([this, name, address] { job_unpair_bt(name, address); }, std::string(i18n::tr("Unpairing")) + " " + name, false);
    on_error_ok_ = [this, name, address] { unpair_bt(name, address); };
    on_error_back_ = [this] { open_controllers(); };
}

void App::job_unpair_bt(const std::string &name, const std::string &address) {
    std::string err;
    std::string out = luna_send("luna://com.webos.service.bluetooth2/adapter/unpair",
                                "{\"address\":\"" + address + "\"}", 10000);
    LOGD("pair", "adapter/unpair response: %s", out.substr(0, 160).c_str());
    if (!parse_luna_ok(out, &err)) throw std::runtime_error(err);
    job_refresh_bt();
    std::lock_guard<std::mutex> lock(m_);
    pair_state_.status = std::string(i18n::tr("Unpaired")) + ": " + name;
    screen_ = Screen::Pair;
}

}  // namespace xs::webos::app_detail
