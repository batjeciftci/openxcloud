// Xbox Live read-only social adapter: achievements (titlehub) and friends presence (peoplehub).
#pragma once

#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/domain/errors.hpp"
#include "core/domain/social.hpp"
#include "core/ports/auth_port.hpp"
#include "core/ports/http_port.hpp"
#include "core/ports/social_port.hpp"

namespace xs {

// XBL3.0 authorization tuple for Xbox Live service endpoints (http://xboxlive.com).
struct XblCredential {
    std::string xuid;        // optional; "me" used when empty
    std::string user_hash;   // uhs claim
    std::string xsts_token;  // XSTS token for http://xboxlive.com

    bool valid() const { return !user_hash.empty() && !xsts_token.empty(); }
    std::string authorization_header() const { return "XBL3.0 x=" + user_hash + ";" + xsts_token; }
};

// Pure, host-testable JSON parsers (never throw on malformed/unexpected field types).
std::vector<AchievementSummary> parse_achievements_response(const nlohmann::json &body, int max_items = 25);
std::vector<FriendPresence> parse_friends_response(const nlohmann::json &body, int max_items = 40);

class XboxSocialClient : public ports::SocialPort {
public:
    using CredentialProvider = std::function<Result<XblCredential>()>;

    XboxSocialClient(ports::HttpPort &http, ports::AuthPort &auth,
                     CredentialProvider credential_provider = {});

    Result<std::vector<AchievementSummary>> fetch_recent_achievements(int max_items = 25) override;
    Result<std::vector<FriendPresence>> fetch_friends(int max_items = 40) override;

private:
    Result<XblCredential> resolve_credential();

    ports::HttpPort &http_;
    ports::AuthPort &auth_;
    CredentialProvider credential_provider_;
};

}  // namespace xs
