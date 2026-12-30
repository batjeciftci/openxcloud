#include "tv_app.hpp"

namespace xs::tv::app_detail {

std::vector<std::string> App::connected_pad_names() {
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
    const ports::PlatformCapabilities caps_before = platform_.capabilities();
    // Modern platforms list paired controllers read-only; legacy 4.x probes bluetooth2 first.
    if (caps_before.list_paired_bluetooth)
        paired = to_pair_devices(platform_.list_paired_bluetooth(connected_pad_names()));
    const ports::PlatformCapabilities caps = platform_.capabilities();
    std::lock_guard<std::mutex> lock(m_);
    pair_state_.paired = paired;
    if (!caps.in_app_bluetooth_pairing) {
        pair_state_.can_pair = false;
        if (caps_before.in_app_bluetooth_pairing) {
            pair_state_.status =
                "In-app Bluetooth pairing needs Homebrew Channel (root) on webOS 4. Pair in TV Settings or "
                "connect over USB.";
            LOGI("pair", "Falling back to TV Settings pairing (bluetooth2 unavailable)");
        } else {
            pair_state_.status.clear();
            LOGI("pair", "Loaded %zu paired controllers (read-only)", paired.size());
        }
        pair_state_.scanning = false;
        return;
    }
    int total = 1 + static_cast<int>(paired.size()) + static_cast<int>(pair_state_.devices.size());
    pair_state_.can_pair = true;
    pair_state_.focus = std::clamp(pair_state_.focus, 0, std::max(0, total - 1));
    pair_state_.status = paired.empty() ? "No paired controllers found. Scan to add one."
                                        : "LEFT / RIGHT chooses Connect, Disconnect or Unpair.";
    pair_state_.scanning = false;
    screen_ = Screen::Pair;
    LOGI("pair", "Loaded %zu paired controllers", paired.size());
}

void App::start_bt_scan() {
    if (!platform_.capabilities().in_app_bluetooth_pairing) return;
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
    std::vector<ports::BluetoothDevice> found_raw, paired_raw;
    std::string err;
    const bool ok = platform_.scan_bluetooth(connected_pad_names(), [this] { return cancel_.load(); }, found_raw,
                                            paired_raw, err);
    if (!ok) {
        const bool pairing_available = platform_.capabilities().in_app_bluetooth_pairing;
        std::lock_guard<std::mutex> lock(m_);
        pair_state_.scanning = false;
        if (!pairing_available) {
            pair_state_.can_pair = false;
            pair_state_.status =
                "In-app Bluetooth pairing needs Homebrew Channel (root) on webOS 4. Pair in TV Settings or "
                "connect over USB.";
        } else if (err == "Turn on Bluetooth in TV Settings, then scan again.") {
            pair_state_.status = err;
        } else {
            pair_state_.status = std::string(i18n::tr("Bluetooth discovery failed")) + ": " + err;
        }
        screen_ = Screen::Pair;
        return;
    }
    if (cancel_) throw Stream::Cancelled();
    const std::vector<screens::PairDevice> found = to_pair_devices(found_raw);
    const std::vector<screens::PairDevice> paired = to_pair_devices(paired_raw);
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
    if (!platform_.capabilities().in_app_bluetooth_pairing || !pair_state_.can_pair) {
        if (k == UiAction::Confirm && companion_sender_enabled()) {
            lock.unlock();
            open_cast_modal(true);
            return;
        }
        if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Menu) {
            lock.unlock();
            return_to_settings();
        }
        return;
    }
    if (pair_state_.confirm_unpair) {
        if (k == UiAction::Back || k == UiAction::Exit) {
            pair_state_.confirm_unpair = false;
        } else if (k == UiAction::Confirm) {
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
        } else {
            pair_state_.confirm_focus =
                application::step_two_button_dialog_focus(pair_state_.confirm_focus, k, true);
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
    std::string err;
    if (!platform_.pair_bluetooth(d.address, err)) throw std::runtime_error(err);
    std::string conn_err;
    const bool connected = platform_.connect_bluetooth(d.address, conn_err);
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
    if (!platform_.connect_bluetooth(d.address, err)) throw std::runtime_error(err);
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
    if (!platform_.disconnect_bluetooth(d.address, err)) throw std::runtime_error(err);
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
    if (!platform_.unpair_bluetooth(address, err)) throw std::runtime_error(err);
    job_refresh_bt();
    std::lock_guard<std::mutex> lock(m_);
    pair_state_.status = std::string(i18n::tr("Unpaired")) + ": " + name;
    screen_ = Screen::Pair;
}

}  // namespace xs::tv::app_detail
