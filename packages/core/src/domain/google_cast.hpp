// Pure domain types and invariants for native Google Cast discovery and session control.
// Pure C++17: no OS, socket, OpenSSL, JSON, thread, chrono, atomic or Xbox wire headers/terms.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "domain/input.hpp"

namespace xs::cast {

inline constexpr uint16_t kDefaultCastPort = 8009;
inline constexpr size_t kCastAppIdLen = 8;
inline constexpr size_t kMaxCastDeviceIdBytes = 64;
inline constexpr size_t kMaxCastFriendlyNameBytes = 64;
inline constexpr size_t kMaxCastModelNameBytes = 64;
inline constexpr size_t kMaxCastDiscoveredDevices = 32;

// Google Cast mDNS TXT `ca` capability bitmask bits.
namespace caps {
inline constexpr uint32_t kVideoOut = 0x0001u;
inline constexpr uint32_t kVideoIn = 0x0002u;
inline constexpr uint32_t kAudioOut = 0x0004u;
inline constexpr uint32_t kAudioIn = 0x0008u;
inline constexpr uint32_t kMultizoneGroup = 0x0020u;
}  // namespace caps

struct CastDevice {
    std::string id;
    std::string friendly_name;
    std::string model_name;
    std::string ip;
    uint16_t port = kDefaultCastPort;
    uint32_t capabilities = 0;

    bool supports_video() const { return (capabilities & caps::kVideoOut) != 0u; }
    bool valid() const { return !id.empty() && !ip.empty() && port != 0u; }
};

enum class CastSessionState : uint8_t {
    Idle = 0,
    Discovering = 1,
    Connecting = 2,
    Launching = 3,
    Signaling = 4,
    Streaming = 5,
    Stopping = 6,
    Error = 7,
};

enum class CastInputRoute : uint8_t {
    LocalUdp = 0,
    CastFallback = 1,
};

enum class CastErrorCode : uint8_t {
    None = 0,
    NotConfigured = 1,
    InvalidAppId = 2,
    InvalidTarget = 3,
    ConnectFailed = 4,
    TlsFailed = 5,
    Timeout = 6,
    LaunchRejected = 7,
    LaunchFailed = 8,
    ProtocolError = 9,
    HeartbeatTimeout = 10,
    Disconnected = 11,
    Cancelled = 12,
    SessionFailed = 13,
};

struct CastError {
    CastErrorCode code = CastErrorCode::None;
    std::string detail;

    bool ok() const { return code == CastErrorCode::None; }
};

// Google Cast Developer Console custom receiver App IDs are exactly 8 uppercase hex characters.
inline bool is_valid_cast_app_id(std::string_view app_id) {
    if (app_id.size() != kCastAppIdLen) return false;
    for (char ch : app_id) {
        const bool digit = ch >= '0' && ch <= '9';
        const bool upper_hex = ch >= 'A' && ch <= 'F';
        if (!digit && !upper_hex) return false;
    }
    return true;
}

// Strips ASCII control bytes and caps length to keep mDNS TXT labels safe for UI display.
inline std::string sanitize_cast_label(std::string_view raw, size_t max_bytes) {
    std::string out;
    out.reserve(raw.size() < max_bytes ? raw.size() : max_bytes);
    bool last_space = true;
    for (unsigned char c : raw) {
        if (out.size() >= max_bytes) break;
        if (c < 0x20u || c == 0x7Fu) {
            if (!last_space && out.size() < max_bytes) {
                out.push_back(' ');
                last_space = true;
            }
            continue;
        }
        if (c == ' ') {
            if (last_space) continue;
            last_space = true;
        } else {
            last_space = false;
        }
        out.push_back(static_cast<char>(c));
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

struct CastConfig {
    std::string app_id;
    int connect_timeout_ms = 3000;
    int launch_timeout_ms = 15000;
    int heartbeat_interval_ms = 5000;
    int heartbeat_timeout_ms = 15000;
    int local_input_timeout_ms = 2500;
    // Loopback target (127.0.0.1) is denied by default and enabled only in local E2E tests.
    bool allow_loopback_for_tests = false;

    bool has_valid_app_id() const { return is_valid_cast_app_id(app_id); }
};

// Session launch parameters handed to GoogleCastPort; strictly free of auth tokens or account PII.
struct CastSessionRequest {
    CastDevice device;
    std::string title;
    std::string target_id;
    bool home_mode = false;
    int width = 1920;
    int height = 1080;
    int max_fps = 60;
    int max_kbps = 0;
    std::string resolution_alias;
};

struct CastSessionStatus {
    CastSessionState state = CastSessionState::Idle;
    CastInputRoute input_route = CastInputRoute::LocalUdp;
    std::string device_name;
    std::string title;
    int idle_warning_seconds = 0;
    CastError error;
};

inline const char *cast_session_state_name(CastSessionState state) {
    switch (state) {
        case CastSessionState::Idle: return "idle";
        case CastSessionState::Discovering: return "discovering";
        case CastSessionState::Connecting: return "connecting";
        case CastSessionState::Launching: return "launching";
        case CastSessionState::Signaling: return "signaling";
        case CastSessionState::Streaming: return "streaming";
        case CastSessionState::Stopping: return "stopping";
        case CastSessionState::Error: return "error";
    }
    return "unknown";
}

inline const char *cast_input_route_name(CastInputRoute route) {
    switch (route) {
        case CastInputRoute::LocalUdp: return "local_udp";
        case CastInputRoute::CastFallback: return "cast_fallback";
    }
    return "unknown";
}

inline const char *cast_error_code_name(CastErrorCode code) {
    switch (code) {
        case CastErrorCode::None: return "none";
        case CastErrorCode::NotConfigured: return "not_configured";
        case CastErrorCode::InvalidAppId: return "invalid_app_id";
        case CastErrorCode::InvalidTarget: return "invalid_target";
        case CastErrorCode::ConnectFailed: return "connect_failed";
        case CastErrorCode::TlsFailed: return "tls_failed";
        case CastErrorCode::Timeout: return "timeout";
        case CastErrorCode::LaunchRejected: return "launch_rejected";
        case CastErrorCode::LaunchFailed: return "launch_failed";
        case CastErrorCode::ProtocolError: return "protocol_error";
        case CastErrorCode::HeartbeatTimeout: return "heartbeat_timeout";
        case CastErrorCode::Disconnected: return "disconnected";
        case CastErrorCode::Cancelled: return "cancelled";
        case CastErrorCode::SessionFailed: return "session_failed";
    }
    return "unknown";
}

}  // namespace xs::cast
