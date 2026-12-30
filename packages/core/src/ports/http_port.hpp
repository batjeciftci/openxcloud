// HTTP port: wire-neutral request/response over the protocol adapter.
#pragma once

#include <functional>
#include <map>
#include <string>

#include "domain/errors.hpp"

namespace xs::ports {

using HttpHeaders = std::map<std::string, std::string>;

struct HttpRequest {
    std::string method = "GET";
    std::string url;
    HttpHeaders headers;
    std::string body;
    std::function<bool()> cancelled;  // optional abort predicate polled by the HTTP adapter
    // Opt-in for a platform TLS transport or a configured client certificate; ignored where
    // unsupported.
    bool prefer_system_tls = false;
    // Whether the adapter may retry over native TLS when the preferred transport is unavailable.
    bool allow_native_fallback = true;
    // Headers for the native/TLS fallback when prefer_system_tls is unavailable or fails.
    HttpHeaders fallback_headers;
};

struct HttpResponse {
    long status = 0;
    std::string body;
    std::string error;
    bool ok() const { return status >= 200 && status < 300; }
};

class HttpPort {
public:
    virtual ~HttpPort() = default;
    virtual Result<HttpResponse> send(const HttpRequest &request) = 0;
};

}  // namespace xs::ports
