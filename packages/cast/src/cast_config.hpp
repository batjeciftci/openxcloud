// Native Google Cast wire constants, App ID resolution, and LAN target validation.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "domain/google_cast.hpp"

#ifndef XC_GOOGLE_CAST_APP_ID
#define XC_GOOGLE_CAST_APP_ID "771890A5"
#endif

namespace xs::cast {

inline constexpr const char *kDefaultGoogleCastAppId = XC_GOOGLE_CAST_APP_ID;

inline constexpr const char *kCastNamespaceConnection = "urn:x-cast:com.google.cast.tp.connection";
inline constexpr const char *kCastNamespaceHeartbeat = "urn:x-cast:com.google.cast.tp.heartbeat";
inline constexpr const char *kCastNamespaceReceiver = "urn:x-cast:com.google.cast.receiver";
inline constexpr const char *kCastNamespaceOpenXCloud = "urn:x-cast:io.github.batjeciftci.openxcloud";

inline constexpr const char *kCastPlatformSenderId = "sender-0";
inline constexpr const char *kCastPlatformReceiverId = "receiver-0";

// Hard 64 KiB cap on individual CASTV2 TLS frames on both send and receive.
inline constexpr size_t kMaxCastFrameBytes = 65536;

// Resolves effective Cast App ID: validated runtime override -> compile-time default -> empty.
inline std::string resolve_cast_app_id(
    std::string_view runtime_override,
    std::string_view compile_time_default = kDefaultGoogleCastAppId) {
    if (is_valid_cast_app_id(runtime_override)) return std::string(runtime_override);
    if (is_valid_cast_app_id(compile_time_default)) return std::string(compile_time_default);
    return {};
}

// Parses a strict canonical dotted-quad IPv4 address (no leading zeros, whitespace, or ports).
inline bool parse_strict_ipv4(std::string_view text, uint8_t out_octets[4]) {
    if (text.empty() || text.size() > 15) return false;
    size_t pos = 0;
    for (int part = 0; part < 4; ++part) {
        if (part > 0) {
            if (pos >= text.size() || text[pos] != '.') return false;
            ++pos;
        }
        if (pos >= text.size()) return false;
        const size_t start = pos;
        uint32_t value = 0;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            value = value * 10u + static_cast<uint32_t>(text[pos] - '0');
            if (value > 255u) return false;
            ++pos;
        }
        const size_t digits = pos - start;
        if (digits == 0 || digits > 3) return false;
        if (digits > 1 && text[start] == '0') return false;
        out_octets[part] = static_cast<uint8_t>(value);
    }
    return pos == text.size();
}

// Enforces LAN-only Cast targets (RFC 1918 + IPv4 link-local). Loopback 127.0.0.1 is permitted
// strictly when allow_loopback is opted in for local loopback tests.
inline bool is_allowed_cast_target_ip(std::string_view ip, bool allow_loopback = false) {
    uint8_t o[4] = {};
    if (!parse_strict_ipv4(ip, o)) return false;
    // RFC 1918 private LAN ranges.
    if (o[0] == 10u) return true;
    if (o[0] == 172u && o[1] >= 16u && o[1] <= 31u) return true;
    if (o[0] == 192u && o[1] == 168u) return true;
    // RFC 3927 IPv4 link-local (excluding network/broadcast endpoints).
    if (o[0] == 169u && o[1] == 254u) {
        if ((o[2] == 0u && o[3] == 0u) || (o[2] == 255u && o[3] == 255u)) return false;
        return true;
    }
    if (allow_loopback && o[0] == 127u && o[1] == 0u && o[2] == 0u && o[3] == 1u) return true;
    return false;
}

}  // namespace xs::cast
