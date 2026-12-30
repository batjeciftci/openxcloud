// Internal shared helpers and constants for packages/cast/src/ modules.
#pragma once

#include <fcntl.h>
#include <openssl/rand.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

#include "application/diagnostics_redaction.hpp"
#include "domain/errors.hpp"
#include "domain/google_cast.hpp"

namespace xs::cast::detail {

using json = nlohmann::json;

inline constexpr int kInputTickMs = 10;
inline constexpr int kInputKeepaliveMs = 200;
inline constexpr int kRouteAMotionIntervalMs = 30;
inline constexpr int kRouteBOfferGatherMs = 150;
inline constexpr int kMaxXboxStatePolls = 300;
inline constexpr int kXboxExchangeTimeoutMs = 15000;

inline constexpr int kLowPowerMaxScreenW = 1280;
inline constexpr int kLowPowerMaxScreenH = 800;
inline constexpr int kLowPowerCapWidth = 1280;
inline constexpr int kLowPowerCapHeight = 720;
inline constexpr int kLowPowerCapMaxKbps = 8000;

inline int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline std::string make_session_nonce() {
    uint8_t raw[8] = {};
    if (RAND_bytes(raw, sizeof(raw)) != 1) {
        const uint32_t t = static_cast<uint32_t>(steady_now_ms() & 0xFFFFFFFFu);
        for (size_t i = 0; i < sizeof(raw); ++i) {
            raw[i] = static_cast<uint8_t>((t >> ((i % 4) * 8)) ^ static_cast<uint32_t>(i * 37u));
        }
    }
    char hex[17] = {};
    for (size_t i = 0; i < sizeof(raw); ++i) {
        std::snprintf(hex + i * 2, 3, "%02x", raw[i]);
    }
    return std::string(hex, 16);
}

inline bool set_nonblocking_cloexec(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) return false;
#ifdef FD_CLOEXEC
    const int fd_flags = ::fcntl(fd, F_GETFD, 0);
    if (fd_flags >= 0) (void)::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC);
#endif
    return true;
}

inline std::string read_string_field(const json &obj, const char *key) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return {};
    return it->get<std::string>();
}

inline int read_int_field(const json &obj, const char *key, int fallback = 0) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_number_integer()) return fallback;
    const int64_t v = it->get<int64_t>();
    if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) return fallback;
    return static_cast<int>(v);
}

inline double read_double_field(const json &obj, const char *key, double fallback = -1.0) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_number()) return fallback;
    const double v = it->get<double>();
    if (!std::isfinite(v)) return fallback;
    return v;
}

inline bool read_bool_field(const json &obj, const char *key, bool fallback = false) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_boolean()) return fallback;
    return it->get<bool>();
}

inline int clamp_percent_u8(int v) { return std::clamp(v, 0, 100); }

inline uint16_t clamp_u16(int v) { return static_cast<uint16_t>(std::clamp(v, 0, 65535)); }

inline uint8_t clamp_u8(int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); }

inline CastError make_cast_error(CastErrorCode code, std::string detail) {
    CastError e;
    e.code = code;
    e.detail = std::move(detail);
    return e;
}

inline DomainError to_result_error(const CastError &err) {
    return DomainError{cast_error_code_name(err.code),
                       err.detail.empty() ? std::string("Google Cast session failed") : err.detail};
}

inline std::string sanitize_cast_log_text(const std::string &text, size_t max_len = 240) {
    std::string safe = application::redact_secrets(text);
    for (char &ch : safe) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (uch < 0x20u || uch == 0x7fu) ch = ' ';
    }
    if (safe.size() > max_len) {
        safe.resize(max_len);
        safe += "...";
    }
    return safe;
}

inline std::string sanitize_decoder_name(const std::string &raw) {
    std::string out;
    out.reserve(std::min<size_t>(raw.size(), 32));
    for (unsigned char c : raw) {
        if (out.size() >= 32) break;
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == ' ';
        if (ok) out.push_back(static_cast<char>(c));
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    return out.empty() ? std::string("unknown") : out;
}

}  // namespace xs::cast::detail
