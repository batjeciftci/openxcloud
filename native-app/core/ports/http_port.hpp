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
