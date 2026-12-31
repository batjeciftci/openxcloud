// App-specific helpers and persisted settings shared by the TV shell TUs.
#pragma once

#include <string>
#include <thread>
#include <vector>

#include "settings_store.hpp"
#include "ports/log_port.hpp"
#include "ports/platform_port.hpp"
#include "i18n.hpp"
#include "screens.hpp"
#include "shell_settings.hpp"
#include "application/settings.hpp"
#include "domain/catalog.hpp"
#include "ports/media_ports.hpp"
#include "ports/storage_port.hpp"
#include "ports/transport_port.hpp"
#include "ports/update_port.hpp"

namespace xs::tv::app_detail {

// Joins a joinable std::thread on scope exit so early returns cannot destroy a joinable thread.
class JoinGuard {
public:
    explicit JoinGuard(std::thread &thread) : thread_(thread) {}
    ~JoinGuard() {
        if (thread_.joinable()) thread_.join();
    }
    JoinGuard(const JoinGuard &) = delete;
    JoinGuard &operator=(const JoinGuard &) = delete;

private:
    std::thread &thread_;
};

constexpr bool kPreviewBuild =
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
    true;
#else
    false;
#endif

constexpr ports::UpdateChannel update_channel() {
    return kPreviewBuild ? ports::UpdateChannel::Preview : ports::UpdateChannel::Release;
}

unsigned library_facet_bit(int facet);
const char *library_facet_slug(int facet);
const char *library_facet_name(int facet);
bool library_facet_selected(CatalogFilterMask filters, int facet);
const char *library_sort_name(LibrarySort sort);
std::string setting_slug(const std::string &label);
void log_stats(ports::TransportPort &transport, ports::MediaSinkPort &sink);

std::vector<screens::PairDevice> to_pair_devices(const std::vector<ports::BluetoothDevice> &in);

}  // namespace xs::tv::app_detail
