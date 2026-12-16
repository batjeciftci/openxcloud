// Transport port: peer connection, data channels and RTP media statistics.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "domain/errors.hpp"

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
};

}  // namespace xs::ports
