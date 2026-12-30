// Pure domain types and constants for Wireless Phone Controller and companion protocols.
// Pure C++17: no OS, socket, OpenSSL, JSON, thread, chrono or Xbox wire headers/terms.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "domain/input.hpp"

namespace xs::companion {

inline constexpr uint16_t kProtocolVersion = 1;
inline constexpr uint16_t kDefaultPort = 47961;
inline constexpr size_t kMaxTcpFrameBytes = 4096;
inline constexpr size_t kMaxUdpDatagramBytes = 1024;
inline constexpr size_t kMaxStoreBytes = 32u * 1024u;
inline constexpr size_t kMaxPairedDevices = 8;
inline constexpr size_t kMaxDiscoveredTvs = 16;
inline constexpr size_t kMaxConcurrentClients = 4;
inline constexpr size_t kMaxLabelBytes = 32;
inline constexpr size_t kMaxApprovalDeviceNameBytes = 48;
inline constexpr size_t kMaxPairingUriBytes = 256;
inline constexpr size_t kIdHexLen = 16;
inline constexpr size_t kPinLen = 6;
inline constexpr size_t kMatchCodeLen = 4;
inline constexpr size_t kFingerprintHexLen = 16;
inline constexpr size_t kNonceHexLen = 32;
inline constexpr size_t kRequestIdHexLen = 32;
inline constexpr size_t kKeyBytes = 32;
inline constexpr size_t kKeyHexLen = 64;
inline constexpr size_t kNonceRingSize = 64;
inline constexpr int64_t kPinTtlMs = 180000;
inline constexpr int64_t kHandshakeTtlMs = 30000;
inline constexpr int64_t kLockoutDurationMs = 30000;
inline constexpr int64_t kApprovalPromptTtlMs = 30000;
inline constexpr int64_t kApprovalCooldownMs = 30000;
inline constexpr int64_t kApprovalCancelWindowMs = 60000;
inline constexpr int kMaxApprovalCancelsBeforeCooldown = 2;
inline constexpr int64_t kApprovalGraceMs = 10000;
inline constexpr size_t kMaxApprovalCooldownEntries = 32;
inline constexpr int kMaxFailedPinAttempts = 5;
inline constexpr int64_t kTimestampSkewSeconds = 300;
inline constexpr int64_t kMinSyncedUnixSeconds = 1700000000;
inline constexpr int64_t kDiscoveryTtlMs = 15000;
inline constexpr int kClientIdleTimeoutMs = 3000;
inline constexpr int kDiscoveryRateLimitPerSec = 10;

// Wireless Phone Controller binary UDP ("OXCI") wire constants and safety timings.
inline constexpr uint8_t kControllerWireVersion = 1;
inline constexpr size_t kControllerPacketBytes = 44;
inline constexpr size_t kControllerMacBytes = 16;
inline constexpr char kControllerPacketMagic[4] = {'O', 'X', 'C', 'I'};
inline constexpr uint8_t kControllerFlagKeepalive = 0x01u;
inline constexpr uint8_t kControllerFlagUnbind = 0x02u;
inline constexpr uint8_t kControllerValidFlagsMask =
    kControllerFlagKeepalive | kControllerFlagUnbind;
inline constexpr int64_t kControllerDeadmanMs = 500;
inline constexpr int64_t kControllerKeepaliveMs = 150;
inline constexpr int64_t kControllerAutoUnbindMs = 5000;
inline constexpr int kControllerFastUnbindPackets = 3;

namespace caps {
inline constexpr uint32_t kController = 1u << 1;  // Wireless Phone Controller (v1 active)
inline constexpr uint32_t kCouch = 1u << 2;       // Reserved: Couch Mode multi-device join
}  // namespace caps

enum class MessageType : uint8_t {
    Unknown = 0,
    // Discovery (UDP)
    Discover = 1,
    DiscoverReply = 2,
    // Pairing (TCP, unauthenticated -> establishes shared_secret)
    PairRequest = 10,
    PairChallenge = 11,
    PairConfirm = 12,
    PairComplete = 13,
    // Phone-initiated 1-click TV approval pairing (TCP, ephemeral X25519 + visual match code)
    PairApprovalRequest = 14,
    PairStatus = 15,
    PairStatusReply = 16,
    PairCancel = 17,
    // Companion status & lifecycle (TCP, HMAC-SHA256 authenticated)
    Status = 20,
    StatusReply = 21,
    Unpair = 25,
    Ack = 26,
    Error = 29,
    // Wireless Phone Controller (TCP bind/unbind + binary UDP "OXCI")
    ControllerBind = 40,
    ControllerInput = 41,  // Reserved for binary UDP ("OXCI"); rejected on JSON TCP
    ControllerUnbind = 42,
    ControllerBindReply = 43,
    // Reserved for future milestones (v1 rejects cleanly with StatusCode::Unsupported)
    CouchJoin = 50,
    CouchState = 51,
};

enum class StatusCode : uint8_t {
    Ok = 0,
    NotSignedIn,
    Busy,
    Unauthorized,
    ReplayRejected,
    ClockSkew,
    PairingClosed,
    AuthFailed,
    LockedOut,
    Unsupported,
    InvalidMessage,
    FingerprintMismatch,
    NetworkError,
    Timeout,
    InternalError,
    TvBusy,
    PairBusy,
    Disabled,
    Cooldown,
    Declined,
    Expired,
    Cancelled,
};

enum class ApprovalStatus : uint8_t {
    Unknown = 0,
    Pending,
    Approved,
    Declined,
    Expired,
    Cancelled,
};

struct ApprovalEligibility {
    bool receiver_enabled = true;
    bool signed_in = false;
    bool tv_busy = false;
};

struct ApprovalPromptInfo {
    bool active = false;
    std::string request_id;
    std::string peer_id;
    std::string device_name;
    std::string match_code;  // 4 digits "0000"-"9999"
    int64_t expires_in_ms = 0;
};

struct ApprovalPendingInfo {
    std::string tv_id;
    std::string tv_label;
    std::string request_id;
    std::string match_code;
    int expires_in_s = 0;
};

struct PairedPeer {
    std::string device_id;          // 16 lower-hex
    std::string label;              // sanitized <= 32 bytes
    std::string shared_secret_hex;  // 64 lower-hex
    uint64_t last_seq = 0;
    int64_t paired_at_s = 0;
};

struct PairedTv {
    std::string tv_id;              // 16 lower-hex
    std::string label;              // sanitized <= 32 bytes
    std::string last_host;          // IPv4 dotted quad
    uint16_t tcp_port = kDefaultPort;
    uint32_t caps = caps::kController;
    std::string shared_secret_hex;  // 64 lower-hex
    uint64_t next_seq = 1;
    int64_t paired_at_s = 0;
};

struct CompanionStoreData {
    uint16_t version = kProtocolVersion;
    std::string local_id;  // 16 lower-hex (tv_id on TV, device_id on phone/tablet)
    std::vector<PairedPeer> peers;
    std::vector<PairedTv> tvs;
};

struct DiscoveredTv {
    std::string tv_id;
    std::string label;
    std::string host;
    uint16_t tcp_port = kDefaultPort;
    uint32_t caps = 0;
    bool pairing_open = false;
    int64_t last_seen_ms = 0;
};

struct PairingUri {
    std::string host;
    uint16_t port = kDefaultPort;
    std::string tv_id;
    std::string pin;
    std::string fingerprint;  // optional 16 lower-hex sha256(pk_t)[0..8]
};

struct PairingSessionInfo {
    bool active = false;
    bool locked_out = false;
    std::string tv_id;
    std::string label;
    std::string host;
    uint16_t tcp_port = 0;
    std::string pin;
    std::string fingerprint;
    std::string qr_uri;
    int64_t expires_in_ms = 0;
    int64_t lockout_remaining_ms = 0;
};

struct TvStatusSnapshot {
    std::string tv_id;
    std::string label;
    uint32_t caps = caps::kController;
    bool signed_in = false;
    bool busy = false;
    bool active_session = false;
};

struct DiscoverMessage {
    uint16_t version = kProtocolVersion;
};

struct DiscoverReplyMessage {
    uint16_t version = kProtocolVersion;
    std::string tv_id;
    std::string label;
    uint16_t tcp_port = kDefaultPort;
    uint32_t caps = caps::kController;
    bool pairing_open = false;
};

struct PairRequestMessage {
    uint16_t version = kProtocolVersion;
    std::string device_id;
    std::string device_label;
    std::string pk_p;
    std::string nonce_p;
};

struct PairChallengeMessage {
    uint16_t version = kProtocolVersion;
    std::string tv_id;
    std::string label;
    std::string pk_t;
    std::string nonce_t;
};

struct PairConfirmMessage {
    uint16_t version = kProtocolVersion;
    std::string device_id;
    std::string nonce_p;
    std::string phone_proof;
};

struct PairCompleteMessage {
    uint16_t version = kProtocolVersion;
    std::string tv_id;
    uint32_t caps = caps::kController;
    std::string tv_proof;
};

struct PairApprovalRequestMessage {
    uint16_t version = kProtocolVersion;
    std::string peer_id;
    std::string device_name;
    std::string pk_p;
    std::string request_id;
};

struct PairStatusMessage {
    uint16_t version = kProtocolVersion;
    std::string request_id;
    std::string peer_id;
};

struct PairCancelMessage {
    uint16_t version = kProtocolVersion;
    std::string request_id;
    std::string peer_id;
};

struct PairStatusReplyMessage {
    uint16_t version = kProtocolVersion;
    ApprovalStatus status = ApprovalStatus::Unknown;
    std::string tv_id;
    std::string label;
    uint32_t caps = caps::kController;
    std::string pk_t;
    std::string request_id;
    int expires_in_s = 0;
    std::string tv_proof;
};

struct ControllerBindEligibility {
    bool receiver_enabled = true;
    bool signed_in = false;
    bool has_free_slot = true;
};

struct ControllerBindReply {
    StatusCode code = StatusCode::Ok;
    std::string detail;
    uint32_t bind_id = 0;
    std::string bind_nonce;  // 32 lower-hex chars
    uint16_t udp_port = kDefaultPort;
    int deadman_ms = static_cast<int>(kControllerDeadmanMs);
    int keepalive_ms = static_cast<int>(kControllerKeepaliveMs);
    std::string tv_label;
    bool rumble_supported = false;
};

struct ControllerInputPacket {
    uint8_t version = kControllerWireVersion;
    uint8_t flags = 0;
    uint16_t reserved = 0;
    uint32_t bind_id = 0;
    uint32_t seq = 0;
    GamepadState state;
};

struct AuthEnvelope {
    uint16_t version = kProtocolVersion;
    MessageType type = MessageType::Unknown;
    std::string device_id;
    int64_t ts = 0;
    uint64_t seq = 0;
    std::string nonce;
    uint32_t bind_id = 0;
    std::string hmac;
};

struct AckReply {
    StatusCode code = StatusCode::Ok;
    std::string detail;
};

struct ErrorReply {
    StatusCode code = StatusCode::InvalidMessage;
    std::string detail;
    int retry_after_s = 0;
};

inline bool is_reserved_future_type(MessageType type) {
    return type == MessageType::ControllerInput || type == MessageType::CouchJoin ||
           type == MessageType::CouchState;
}

inline const char *message_type_name(MessageType type) {
    switch (type) {
        case MessageType::Discover: return "discover";
        case MessageType::DiscoverReply: return "discover_reply";
        case MessageType::PairRequest: return "pair_request";
        case MessageType::PairChallenge: return "pair_challenge";
        case MessageType::PairConfirm: return "pair_confirm";
        case MessageType::PairComplete: return "pair_complete";
        case MessageType::PairApprovalRequest: return "pair_request";
        case MessageType::PairStatus: return "pair_status";
        case MessageType::PairStatusReply: return "pair_status_reply";
        case MessageType::PairCancel: return "pair_cancel";
        case MessageType::Status: return "status";
        case MessageType::StatusReply: return "status_reply";
        case MessageType::Unpair: return "unpair";
        case MessageType::Ack: return "ack";
        case MessageType::Error: return "error";
        case MessageType::ControllerBind: return "controller_bind";
        case MessageType::ControllerInput: return "controller_input";
        case MessageType::ControllerUnbind: return "controller_unbind";
        case MessageType::ControllerBindReply: return "controller_bind_reply";
        case MessageType::CouchJoin: return "couch_join";
        case MessageType::CouchState: return "couch_state";
        case MessageType::Unknown: break;
    }
    return "unknown";
}

inline MessageType parse_message_type(std::string_view name) {
    if (name == "discover") return MessageType::Discover;
    if (name == "discover_reply") return MessageType::DiscoverReply;
    if (name == "pair_request") return MessageType::PairRequest;
    if (name == "pair_challenge") return MessageType::PairChallenge;
    if (name == "pair_confirm") return MessageType::PairConfirm;
    if (name == "pair_complete") return MessageType::PairComplete;
    if (name == "pair_status") return MessageType::PairStatus;
    if (name == "pair_status_reply") return MessageType::PairStatusReply;
    if (name == "pair_cancel") return MessageType::PairCancel;
    if (name == "status") return MessageType::Status;
    if (name == "status_reply") return MessageType::StatusReply;
    if (name == "unpair") return MessageType::Unpair;
    if (name == "ack") return MessageType::Ack;
    if (name == "error") return MessageType::Error;
    if (name == "controller_bind") return MessageType::ControllerBind;
    if (name == "controller_input") return MessageType::ControllerInput;
    if (name == "controller_unbind") return MessageType::ControllerUnbind;
    if (name == "controller_bind_reply") return MessageType::ControllerBindReply;
    if (name == "couch_join") return MessageType::CouchJoin;
    if (name == "couch_state") return MessageType::CouchState;
    return MessageType::Unknown;
}

inline const char *status_code_name(StatusCode code) {
    switch (code) {
        case StatusCode::Ok: return "ok";
        case StatusCode::NotSignedIn: return "not_signed_in";
        case StatusCode::Busy: return "busy";
        case StatusCode::Unauthorized: return "unauthorized";
        case StatusCode::ReplayRejected: return "replay_rejected";
        case StatusCode::ClockSkew: return "clock_skew";
        case StatusCode::PairingClosed: return "pairing_closed";
        case StatusCode::AuthFailed: return "auth_failed";
        case StatusCode::LockedOut: return "locked_out";
        case StatusCode::Unsupported: return "unsupported";
        case StatusCode::InvalidMessage: return "invalid_message";
        case StatusCode::FingerprintMismatch: return "fingerprint_mismatch";
        case StatusCode::NetworkError: return "network_error";
        case StatusCode::Timeout: return "timeout";
        case StatusCode::InternalError: return "internal_error";
        case StatusCode::TvBusy: return "tv_busy";
        case StatusCode::PairBusy: return "pair_busy";
        case StatusCode::Disabled: return "disabled";
        case StatusCode::Cooldown: return "cooldown";
        case StatusCode::Declined: return "declined";
        case StatusCode::Expired: return "expired";
        case StatusCode::Cancelled: return "cancelled";
    }
    return "internal_error";
}

inline StatusCode parse_status_code(std::string_view name) {
    if (name == "ok") return StatusCode::Ok;
    if (name == "not_signed_in") return StatusCode::NotSignedIn;
    if (name == "busy") return StatusCode::Busy;
    if (name == "unauthorized") return StatusCode::Unauthorized;
    if (name == "replay_rejected") return StatusCode::ReplayRejected;
    if (name == "clock_skew") return StatusCode::ClockSkew;
    if (name == "pairing_closed") return StatusCode::PairingClosed;
    if (name == "auth_failed") return StatusCode::AuthFailed;
    if (name == "locked_out") return StatusCode::LockedOut;
    if (name == "unsupported") return StatusCode::Unsupported;
    if (name == "invalid_message") return StatusCode::InvalidMessage;
    if (name == "fingerprint_mismatch") return StatusCode::FingerprintMismatch;
    if (name == "network_error") return StatusCode::NetworkError;
    if (name == "timeout") return StatusCode::Timeout;
    if (name == "tv_busy") return StatusCode::TvBusy;
    if (name == "pair_busy") return StatusCode::PairBusy;
    if (name == "disabled") return StatusCode::Disabled;
    if (name == "cooldown") return StatusCode::Cooldown;
    if (name == "declined") return StatusCode::Declined;
    if (name == "expired") return StatusCode::Expired;
    if (name == "cancelled") return StatusCode::Cancelled;
    return StatusCode::InternalError;
}

inline const char *approval_status_name(ApprovalStatus status) {
    switch (status) {
        case ApprovalStatus::Pending: return "pending";
        case ApprovalStatus::Approved: return "approved";
        case ApprovalStatus::Declined: return "declined";
        case ApprovalStatus::Expired: return "expired";
        case ApprovalStatus::Cancelled: return "cancelled";
        case ApprovalStatus::Unknown: break;
    }
    return "unknown";
}

inline ApprovalStatus parse_approval_status(std::string_view name) {
    if (name == "pending") return ApprovalStatus::Pending;
    if (name == "approved") return ApprovalStatus::Approved;
    if (name == "declined") return ApprovalStatus::Declined;
    if (name == "expired") return ApprovalStatus::Expired;
    if (name == "cancelled") return ApprovalStatus::Cancelled;
    return ApprovalStatus::Unknown;
}

}  // namespace xs::companion
