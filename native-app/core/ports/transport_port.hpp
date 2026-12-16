// Transport port: peer connection, data channels and RTP media statistics.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "domain/errors.hpp"
#include "domain/stats.hpp"

namespace xs::ports {

struct TransportConfig {
    bool prefer_ipv6 = false;
    unsigned max_kbps = 0;
};

class TransportPort {
public:
    virtual ~TransportPort() = default;
    virtual Result<void> connect(const TransportConfig &config) = 0;
    virtual void disconnect() = 0;
    virtual bool send_control(const std::string &message) = 0;
    virtual bool send_input(const std::vector<std::byte> &report) = 0;
    virtual void request_keyframe() = 0;
    // Session background/paused state (paused PiP fallback / hidden stream): suppress media work
    // and keyframe requests while keepalive/session stays alive.
    virtual void set_background(bool) {}
    virtual void set_picture_in_picture(bool) {}
    // Snapshot of transport/stream metrics so UI and app code do not depend on a concrete Stream.
    virtual StreamStats stats_snapshot() const = 0;
    // True once the adaptive policy has observed a loss/delivery-gap reduction this session.
    virtual bool network_trouble() const { return false; }
};

}  // namespace xs::ports
