// Pure host-testable HTTP policy helpers for the Tizen fetch adapter: RFC 3986 form encoding,
// browser-forbidden header filtering and response size bounds.
#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <string_view>

namespace xs::tizen {

inline constexpr size_t kMaxHttpResponseBytes = 4u * 1024u * 1024u;

inline bool response_size_allowed(size_t size, size_t max_bytes = kMaxHttpResponseBytes) {
    return size <= max_bytes;
}

inline bool is_rfc3986_unreserved(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '.' || c == '_' || c == '~';
}

inline std::string url_encode_rfc3986(std::string_view input) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(input.size());
    for (unsigned char c : input) {
        if (is_rfc3986_unreserved(c)) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

inline std::string encode_form_fields(const std::map<std::string, std::string> &fields) {
    std::string body;
    for (const auto &[k, v] : fields) {
        if (!body.empty()) body.push_back('&');
        body += url_encode_rfc3986(k);
        body.push_back('=');
        body += url_encode_rfc3986(v);
    }
    return body;
}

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

// Direct browser fetch() rejects or ignores forbidden request headers; strip them explicitly.
inline bool is_browser_forbidden_header(std::string_view name) {
    static constexpr std::string_view kForbidden[] = {
        "user-agent",
        "origin",
        "referer",
        "host",
        "connection",
        "content-length",
        "expect",
    };
    for (std::string_view f : kForbidden) {
        if (ascii_iequals(name, f)) return true;
    }
    return false;
}

inline std::map<std::string, std::string> filter_browser_headers(
    const std::map<std::string, std::string> &headers) {
    std::map<std::string, std::string> out;
    for (const auto &[k, v] : headers) {
        if (!is_browser_forbidden_header(k)) out.emplace(k, v);
    }
    return out;
}

}  // namespace xs::tizen
