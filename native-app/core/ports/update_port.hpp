// Narrow update port: asks an adapter for the latest published release version.
// No network, JSON or HTTP types cross into core.
#pragma once

#include <string>

#include "domain/errors.hpp"

namespace xs::ports {

struct LatestRelease {
    std::string version;  // raw version string as published by the release manifest
};

class UpdatePort {
public:
    virtual ~UpdatePort() = default;
    virtual Result<LatestRelease> fetch_latest_release() = 0;
    // Best-effort cancellation for shutdown; adapters may abort an in-flight fetch.
    virtual void cancel() {}
};

}  // namespace xs::ports
