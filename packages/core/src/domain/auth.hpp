// Opaque auth session values; wire token fields stay in the protocol adapter.
#pragma once

#include <string>

namespace xs {

struct AuthToken {
    std::string value;
    double expires_at = 0;
};

struct AuthSession {
    AuthToken token;
    std::string account_id;
};

struct SignInRequest {
    std::string uri;
    std::string code;
    int expires_in_seconds = 0;
};

}  // namespace xs
