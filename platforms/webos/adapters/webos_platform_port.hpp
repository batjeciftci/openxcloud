// webOS platform services implementing ports::PlatformPort for the shared TV shell.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "ports/platform_port.hpp"

namespace xs::webos {

class WebosPlatformPort : public ports::PlatformPort {
public:
    // Optional explicit release (empty = probe the TV) keeps startup logging to one probe.
    explicit WebosPlatformPort(std::string release = {});

    const std::string &release() const { return release_; }
    const char *platform_id() const override { return "webos"; }
    ports::PlatformCapabilities capabilities() const override;
    bool is_wifi() const override;
    bool open_url(const std::string &url) override;
    bool open_update_store() override;
    bool capture_full_screen(std::vector<uint8_t> &rgba, int &w, int &h, std::string &error) override;
    std::vector<ports::BluetoothDevice> list_paired_bluetooth(
        const std::vector<std::string> &connected_names) override;
    bool scan_bluetooth(const std::vector<std::string> &connected_names, const std::function<bool()> &cancelled,
                        std::vector<ports::BluetoothDevice> &found, std::vector<ports::BluetoothDevice> &paired,
                        std::string &error) override;
    bool pair_bluetooth(const std::string &address, std::string &error) override;
    bool connect_bluetooth(const std::string &address, std::string &error) override;
    bool disconnect_bluetooth(const std::string &address, std::string &error) override;
    bool unpair_bluetooth(const std::string &address, std::string &error) override;
    UiAction map_key(int scancode, int keycode) const override;
    uint16_t map_stream_pad_key(int scancode, int keycode) const override;
    bool is_stream_menu_key(int scancode, int keycode) const override;
    std::string system_locale() const override;
    int tz_offset_minutes() const override;
    LinkHint link_hint() const override;
    int receive_buffer_kib() const override;

private:
    std::string release_;
    ports::PlatformCapabilities caps_;
    bool legacy_bt2_release_ = false;
    mutable std::atomic<bool> bt2_pairing_available_{false};
};

}  // namespace xs::webos
