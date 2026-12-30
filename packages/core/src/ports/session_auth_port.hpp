// Session credentials port: the transport opens cloud/console sessions with opaque tokens and the
// protocol adapter's base URI, without knowing the wire auth token chain.
#pragma once

#include <string>
#include <vector>

#include "domain/catalog.hpp"

namespace xs::ports {

struct CloudCredential {
    CatalogOffering offering = CatalogOffering::GamePass;
    std::string token;
    std::string base_uri;
    std::string region;
    double expires = 0;
    // True when the credential targets a cloud endpoint that requires the platform system TLS stack.
    bool prefer_system_tls = false;
};

struct XhomeCredential {
    std::string token;
    std::string base_uri;
    std::string region;
    double expires = 0;
};

class SessionAuthPort {
public:
    virtual ~SessionAuthPort() = default;
    virtual std::vector<CloudCredential> cloud_credentials() = 0;
    virtual CloudCredential cloud_credential() = 0;
    virtual XhomeCredential xhome_credential() = 0;
    virtual std::string transfer_token() = 0;
    // Pin/defer region changes while a live session is using cached credentials.
    virtual void begin_session() {}
    virtual void end_session() {}
};

}  // namespace xs::ports
