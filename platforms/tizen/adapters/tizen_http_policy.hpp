// Pure host-testable HTTP policy helpers for the Tizen fetch adapter: RFC 3986 form encoding,
// browser-forbidden header filtering and response size bounds.
#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <string_view>

namespace xs::tizen {

inline constexpr size_t kMaxHttpResponseBytes = 16u * 1024u * 1024u;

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
        "accept-encoding",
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

// Fall back once from native Tizen sockets/libcurl to direct TV fetch only for transport
// failures on a real Tizen TV runtime, never on cancellation, response body overflow, or a
// request that opted out of native fallback (including BYO mTLS probes and BYO requests).
inline bool should_fallback_native_curl_to_fetch(long status, std::string_view error, bool overflow,
                                                 bool cancelled, bool tv_fetch_supported,
                                                 bool allow_native_fallback = true) {
    if (status != 0 || overflow || cancelled || !tv_fetch_supported || !allow_native_fallback)
        return false;
    return !ascii_iequals(error, "cancelled");
}

// Compact, non-PII Tizen transport markers ("[tizen:sock=<0|1> via=<path>]") for logs and
// transport failure strings so real-TV screenshots immediately identify the active stack.
inline std::string format_tizen_transport_tag(bool native_sockets, std::string_view via) {
    std::string clean_via;
    clean_via.reserve(via.size() < 24 ? via.size() : 24);
    for (char ch : via) {
        if (clean_via.size() >= 24) break;
        unsigned char c = static_cast<unsigned char>(ch);
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c + ('a' - 'A'));
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '>') {
            clean_via.push_back(static_cast<char>(c));
        }
    }
    if (clean_via.empty()) clean_via = "unknown";
    return std::string("[tizen:sock=") + (native_sockets ? "1" : "0") + " via=" + clean_via + "]";
}

inline std::string format_tizen_transport_error(bool native_sockets, std::string_view via,
                                                std::string_view error) {
    std::string out = format_tizen_transport_tag(native_sockets, via);
    if (!error.empty()) {
        out.push_back(' ');
        out.append(error.data(), error.size());
    }
    return out;
}

// Samsung Tizen cloud requests try the real TV WebView fetch/XHR bridge first so its TLS
// stack can present the system client certificate; non-TV/desktop runs keep existing selection.
// A BYO client certificate with native sockets uses native libcurl TLS 1.2 mTLS directly.
inline bool should_prefer_tizen_webview(bool prefer_system_tls, bool real_tizen_tv,
                                        bool byo_client_cert, bool native_sockets) {
    if (byo_client_cert && native_sockets) return false;
    return prefer_system_tls && real_tizen_tv;
}

// After a WebView transport failure, retry native curl with non-Samsung fallback headers only
// when native sockets exist, the caller allows native fallback, and the failure is not
// cancellation or the 16 MiB response cap.
inline bool should_fallback_tizen_webview_to_native_curl(long status, std::string_view error,
                                                         bool native_sockets, bool cancelled,
                                                         bool allow_native_fallback) {
    if (!allow_native_fallback || status != 0 || cancelled || !native_sockets) return false;
    if (ascii_iequals(error, "cancelled")) return false;
    return error.find("exceeds 16 MiB limit") == std::string_view::npos;
}

// Without native sockets on a real Tizen TV the existing fallback is direct WebView fetch;
// retry it once with non-Samsung headers unless native fallback is disallowed, cancellation
// or the 16 MiB cap terminated it.
inline bool should_retry_tizen_tv_fetch(long status, std::string_view error, bool native_sockets,
                                        bool real_tizen_tv, bool cancelled,
                                        bool allow_native_fallback = true) {
    if (!allow_native_fallback || status != 0 || cancelled || native_sockets || !real_tizen_tv)
        return false;
    if (ascii_iequals(error, "cancelled")) return false;
    return error.find("exceeds 16 MiB limit") == std::string_view::npos;
}

// Activates the Samsung TV cloud identity transport on the Tizen composition root only.
void configure_samsung_tv_identity(bool active, std::string duid, std::string os_version = {});

}  // namespace xs::tizen
