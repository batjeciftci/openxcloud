// Minimal blocking HTTPS client over libcurl.
#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <string>

#include <nlohmann/json.hpp>

#include "core/ports/http_port.hpp"

namespace xs {

using json = nlohmann::json;
using Headers = std::map<std::string, std::string>;

struct Response {
    long status = 0;          // HTTP status; 0 on transport error
    std::string body;
    std::string error;        // curl error text on transport failure

    bool ok() const { return status >= 200 && status < 300; }
    json json_body() const;   // parsed body, or null if empty/not JSON
};

// HttpPort implementation backed by libcurl (composition root / application use cases).
class CurlHttpClient : public ports::HttpPort {
public:
    Result<ports::HttpResponse> send(const ports::HttpRequest &request) override;
};

namespace http {

// Bounded JSON response body: covers catalog/auth/update responses without unbounded growth.
inline constexpr size_t kMaxHttpResponseBytes = 4u * 1024u * 1024u;

// Appends response bytes only if the result stays within max_bytes; leaves body untouched
// on overflow. Exposed for focused host tests without network I/O.
inline bool append_http_body(std::string &body, const char *data, size_t size,
                             size_t max_bytes = kMaxHttpResponseBytes) {
    if (size == 0) return true;
    if (!data) return false;
    if (size > max_bytes || body.size() > max_bytes - size) return false;
    body.append(data, size);
    return true;
}

struct RequestOptions {
    long timeout_ms = 30000;
    long connect_timeout_ms = 0;          // 0 = libcurl default bounded by timeout_ms
    std::function<bool()> cancelled;      // optional abort predicate polled by libcurl
};

// Installs a thread-scoped abort predicate for HTTP issued on this thread (auth/catalog/profile
// background work). Nested scopes restore the previous predicate when they leave scope.
class CancelScope {
public:
    explicit CancelScope(std::function<bool()> cancelled);
    ~CancelScope();
    CancelScope(const CancelScope &) = delete;
    CancelScope &operator=(const CancelScope &) = delete;

private:
    std::function<bool()> previous_;
};

// Returns the calling thread's active cancellation predicate (empty when none), so adapters
// that fan out nested HTTP workers can propagate it with CancelScope.
std::function<bool()> current_cancel_check();

void global_init();
void set_ca_bundle(const std::string &path);  // empty = curl's default

Response request(const std::string &method, const std::string &url,
                 const Headers &headers = {}, const std::string &body = {},
                 const RequestOptions &options = {});
Response get(const std::string &url, const Headers &headers = {},
             const RequestOptions &options = {});
Response post_json(const std::string &url, const json &body, Headers headers = {},
                   const RequestOptions &options = {});
Response post_form(const std::string &url, const std::map<std::string, std::string> &fields,
                   Headers headers = {}, const RequestOptions &options = {});

}  // namespace http
}  // namespace xs
