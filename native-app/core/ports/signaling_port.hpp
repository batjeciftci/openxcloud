// Signaling port: SDP offer/answer and ICE candidate exchange.
#pragma once

#include <string>
#include <vector>

#include "domain/errors.hpp"
#include "domain/session.hpp"

namespace xs::ports {

class SignalingPort {
public:
    virtual ~SignalingPort() = default;
    virtual Result<std::string> exchange_offer(const SessionId &id, const std::string &sdp_offer) = 0;
    virtual Result<std::vector<std::string>> exchange_candidates(const SessionId &id,
                                                                 const std::vector<std::string> &local) = 0;
};

}  // namespace xs::ports
