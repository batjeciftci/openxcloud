// Narrow update port: asks an adapter for the latest published build version in a channel.
// No network, JSON or HTTP types cross into core.
#pragma once

#include <string>

#include "domain/errors.hpp"

namespace xs::ports {

enum class UpdateChannel { Release, Preview };

struct LatestRelease {
    std::string version;        // raw version string as published by the channel manifest
    std::string release_notes;  // optional compact plain-text summary from the manifest
};

class UpdatePort {
public:
    virtual ~UpdatePort() = default;
    virtual Result<LatestRelease> fetch_latest_release() = 0;
    // Best-effort cancellation for shutdown; adapters may abort an in-flight fetch.
    virtual void cancel() {}
};

}  // namespace xs::ports
