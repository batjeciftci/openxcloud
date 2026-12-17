// HTTPS adapter for the published Homebrew release manifest over the narrow UpdatePort.
#pragma once

#include <atomic>
#include <string>
#include <utility>

#include "core/ports/update_port.hpp"

namespace xs::update {

constexpr const char *kHomebrewAppsUrl =
    "https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json";

class HomebrewUpdateClient : public ports::UpdatePort {
public:
    explicit HomebrewUpdateClient(std::string ca_bundle = {}) : ca_bundle_(std::move(ca_bundle)) {}
    Result<ports::LatestRelease> fetch_latest_release() override;
    void cancel() override { cancel_.store(true); }

private:
    std::string ca_bundle_;
    std::atomic<bool> cancel_{false};
};

}  // namespace xs::update
