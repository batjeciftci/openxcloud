// Minimal blocking HTTPS client over libcurl.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "client_cert.hpp"

#if !defined(XC_HTTP_POLICY_ONLY)
#include <functional>
#include <map>

#include <nlohmann/json.hpp>

#include "ports/http_port.hpp"
#endif

namespace xs {

#if !defined(XC_HTTP_POLICY_ONLY)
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
#endif

namespace http {

// Bounded JSON response body: covers full ~3,000-title cloud catalog responses without unbounded growth.
inline constexpr size_t kMaxHttpResponseBytes = 16u * 1024u * 1024u;
inline constexpr size_t kMaxTransportErrorChars = 96u;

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

namespace detail {

inline bool ascii_iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb + ('a' - 'A'));
        if (ca != cb) return false;
    }
    return true;
}

inline bool ascii_istarts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && ascii_iequals(s.substr(0, prefix.size()), prefix);
}

inline bool is_ascii_alpha(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

inline bool is_ascii_digit(unsigned char c) { return c >= '0' && c <= '9'; }

inline bool is_hex_digit(unsigned char c) {
    return is_ascii_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

inline bool looks_like_ipv4(std::string_view tok) {
    // Strip surrounding punctuation and optional :port suffix before checking 4 dotted octets.
    while (!tok.empty() && !is_ascii_digit(static_cast<unsigned char>(tok.front()))) tok.remove_prefix(1);
    while (!tok.empty() && !is_ascii_digit(static_cast<unsigned char>(tok.back()))) tok.remove_suffix(1);
    const size_t colon = tok.find(':');
    if (colon != std::string_view::npos) tok = tok.substr(0, colon);
    int dots = 0;
    int digits = 0;
    for (char ch : tok) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (is_ascii_digit(c)) {
            if (++digits > 3) return false;
        } else if (c == '.') {
            if (digits == 0) return false;
            digits = 0;
            dots++;
        } else {
            return false;
        }
    }
    return dots == 3 && digits > 0;
}

inline bool looks_like_ipv6(std::string_view tok) {
    while (!tok.empty() &&
           (tok.front() == '[' || tok.front() == '(' || tok.front() == '"' || tok.front() == '\'')) {
        tok.remove_prefix(1);
    }
    while (!tok.empty() && (tok.back() == ']' || tok.back() == ')' || tok.back() == '"' ||
                            tok.back() == '\'' || tok.back() == ',' || tok.back() == ';')) {
        tok.remove_suffix(1);
    }
    int colons = 0;
    int hex_chars = 0;
    for (char ch : tok) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c == ':') {
            colons++;
        } else if (is_hex_digit(c)) {
            hex_chars++;
        } else if (c == '.' || c == '%') {
            // IPv4-mapped or zone-scoped IPv6 literal.
        } else {
            return false;
        }
    }
    return colons >= 2 && hex_chars >= 1;
}

inline bool looks_like_email(std::string_view tok) {
    const size_t at = tok.find('@');
    if (at == std::string_view::npos || at == 0 || at + 1 >= tok.size()) return false;
    return tok.find('.', at + 1) != std::string_view::npos;
}

inline bool is_sensitive_token(std::string_view tok) {
    if (tok.find("://") != std::string_view::npos) return true;
    if (tok.find('=') != std::string_view::npos) return true;
    if (looks_like_email(tok) || looks_like_ipv4(tok) || looks_like_ipv6(tok)) return true;
    const size_t q = tok.find('?');
    if (q != std::string_view::npos && q + 1 < tok.size() &&
        (tok.find('/') != std::string_view::npos || tok.find('&', q + 1) != std::string_view::npos)) {
        return true;
    }
    if (ascii_istarts_with(tok, "bearer:") || ascii_istarts_with(tok, "token:") ||
        ascii_istarts_with(tok, "authorization:") || ascii_istarts_with(tok, "eyj")) {
        return true;
    }
    if (tok.size() >= 24) {
        bool pure_alpha = true;
        for (char ch : tok) {
            if (!is_ascii_alpha(static_cast<unsigned char>(ch))) {
                pure_alpha = false;
                break;
            }
        }
        if (!pure_alpha) return true;
    }
    return false;
}

inline bool is_safe_tizen_transport_tag(std::string_view tag) {
    // Allow only compact non-PII "[tizen:sock=<0|1> via=<path>]" tags (<= 36 chars).
    if (tag.size() < 20 || tag.size() > 36) return false;
    if (tag.front() != '[' || tag.back() != ']') return false;
    constexpr std::string_view kPrefix = "[tizen:sock=";
    if (tag.substr(0, kPrefix.size()) != kPrefix) return false;
    const char sock = tag[kPrefix.size()];
    if (sock != '0' && sock != '1') return false;
    constexpr std::string_view kVia = " via=";
    const size_t via_pos = kPrefix.size() + 1;
    if (tag.substr(via_pos, kVia.size()) != kVia) return false;
    const std::string_view path = tag.substr(via_pos + kVia.size(), tag.size() - 1 - (via_pos + kVia.size()));
    if (path.empty()) return false;
    for (char ch : path) {
        const unsigned char c = static_cast<unsigned char>(ch);
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '>';
        if (!ok) return false;
    }
    return true;
}

}  // namespace detail

// Returns a concise, ASCII-safe transport error summary with URLs, query strings,
// credentials/tokens, emails and IP literals redacted, bounded to kMaxTransportErrorChars.
inline std::string sanitize_transport_error(std::string_view raw) {
    std::string normalized;
    normalized.reserve(raw.size());
    bool prev_space = true;
    for (char ch : raw) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c >= 0x7F || c == ' ') {
            if (!prev_space) {
                normalized.push_back(' ');
                prev_space = true;
            }
        } else {
            normalized.push_back(static_cast<char>(c));
            prev_space = false;
        }
    }
    if (!normalized.empty() && normalized.back() == ' ') normalized.pop_back();

    std::string out;
    out.reserve(normalized.size() < kMaxTransportErrorChars ? normalized.size() : kMaxTransportErrorChars);
    bool redact_next = false;
    bool last_was_redacted = false;
    size_t pos = 0;
    if (normalized.size() >= 20 && normalized.compare(0, 7, "[tizen:") == 0) {
        const size_t close = normalized.find(']');
        if (close != std::string::npos) {
            const std::string_view tag(normalized.data(), close + 1);
            if (detail::is_safe_tizen_transport_tag(tag)) {
                out.append(tag.data(), tag.size());
                pos = close + 1;
                if (pos < normalized.size() && normalized[pos] == ' ') pos++;
            }
        }
    }
    while (pos < normalized.size()) {
        size_t end = normalized.find(' ', pos);
        if (end == std::string::npos) end = normalized.size();
        const std::string_view tok(normalized.data() + pos, end - pos);
        pos = end < normalized.size() ? end + 1 : end;

        bool sensitive = redact_next || detail::is_sensitive_token(tok);
        redact_next = false;
        if (!sensitive && (detail::ascii_iequals(tok, "bearer") || detail::ascii_iequals(tok, "xbl3.0"))) {
            redact_next = true;
        }

        const std::string_view emit = sensitive ? std::string_view("[redacted]") : tok;
        if (sensitive && last_was_redacted) continue;
        last_was_redacted = sensitive;

        if (!out.empty()) out.push_back(' ');
        out.append(emit.data(), emit.size());
        if (out.size() >= kMaxTransportErrorChars) {
            out.resize(kMaxTransportErrorChars);
            while (!out.empty() && out.back() == ' ') out.pop_back();
            break;
        }
    }
    return out;
}

inline std::string format_transport_error(std::string_view raw) {
    const std::string detail = sanitize_transport_error(raw);
    if (detail.empty()) return "http.transport";
    return "http.transport: " + detail;
}

#if !defined(XC_HTTP_POLICY_ONLY)
struct RequestOptions {
    long timeout_ms = 30000;
    long connect_timeout_ms = 0;          // 0 = libcurl default bounded by timeout_ms
    std::function<bool()> cancelled;      // optional abort predicate polled by libcurl
    // Samsung cloud requests: prefer the Tizen WebView system client certificate, or native
    // libcurl TLS 1.2 mTLS with the configured BYO client certificate. On transport failure
    // retry native curl with fallback_headers when allowed.
    bool prefer_system_tls = false;
    bool allow_native_fallback = true;
    // Probe-only: disable libcurl connection and TLS session-ticket reuse so login/CSE probes
    // always exercise a fresh mTLS handshake while post-login polling keeps HTTP keep-alive.
    bool require_fresh_tls = false;
    Headers fallback_headers;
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
void set_ca_bundle(const std::string &path);      // empty = curl's default
void set_ca_dir(const std::string &path);         // OpenSSL hash dir, used only without a bundle
void set_client_cert(const ClientCertConfig &config);  // empty paths clear BYO mTLS
bool has_client_cert();

Response request(const std::string &method, const std::string &url,
                 const Headers &headers = {}, const std::string &body = {},
                 const RequestOptions &options = {});
Response get(const std::string &url, const Headers &headers = {},
             const RequestOptions &options = {});
Response post_json(const std::string &url, const json &body, Headers headers = {},
                   const RequestOptions &options = {});
Response post_form(const std::string &url, const std::map<std::string, std::string> &fields,
                   Headers headers = {}, const RequestOptions &options = {});
#endif

}  // namespace http
}  // namespace xs
