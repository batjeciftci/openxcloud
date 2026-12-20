// HTTPS adapter for the published Homebrew release or preview channel manifest.
#pragma once

#include <atomic>
#include <string>
#include <utility>

#include "core/ports/update_port.hpp"

namespace xs::update {

constexpr const char *kHomebrewAppsUrl =
    "https://github.com/batjeciftci/openxcloud/releases/latest/download/apps.json";
constexpr const char *kPreviewAppsUrl =
    "https://github.com/batjeciftci/openxcloud/releases/download/preview/apps.json";

class HomebrewUpdateClient : public ports::UpdatePort {
public:
    explicit HomebrewUpdateClient(std::string ca_bundle = {},
                                  ports::UpdateChannel channel = ports::UpdateChannel::Release)
        : ca_bundle_(std::move(ca_bundle)), channel_(channel) {}
    Result<ports::LatestRelease> fetch_latest_release() override;
    void cancel() override { cancel_.store(true); }

private:
    std::string ca_bundle_;
    ports::UpdateChannel channel_;
    std::atomic<bool> cancel_{false};
};

}  // namespace xs::update
