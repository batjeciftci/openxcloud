// XBL3.0 authorization tuple for Xbox Live service endpoints (http://xboxlive.com).
#pragma once

#include <string>

namespace xs {

struct XblCredential {
    std::string xuid;        // optional; "me" used when empty
    std::string user_hash;   // uhs claim
    std::string xsts_token;  // XSTS token for http://xboxlive.com

    bool valid() const { return !user_hash.empty() && !xsts_token.empty(); }
    std::string authorization_header() const { return "XBL3.0 x=" + user_hash + ";" + xsts_token; }
};

}  // namespace xs
