// Pure C++17 companion protocol state machine, canonical HMAC signing, pairing PIN/lockout
// lifecycle, replay defense, URI/discovery sanitization and Wireless Phone Controller policy.
// No OS, socket, OpenSSL, JSON, thread, mutex, atomic or chrono headers.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "domain/companion.hpp"

namespace xs::companion {

struct KeyPair {
    std::array<uint8_t, kKeyBytes> priv{};
    std::array<uint8_t, kKeyBytes> pub{};
};

// Pure crypto dependency injection so core/ stays free of OpenSSL headers and unit tests can
// drive deterministic fakes alongside real OpenSSL E2E tests.
struct CryptoOps {
    std::function<bool(uint8_t *out, size_t len)> random_bytes;
    std::function<bool(KeyPair &out)> generate_x25519;
    std::function<bool(const std::array<uint8_t, kKeyBytes> &priv,
                       const std::array<uint8_t, kKeyBytes> &peer_pub,
                       std::array<uint8_t, kKeyBytes> &shared_out)>
        x25519_derive;
    std::function<bool(const uint8_t *key, size_t key_len, const uint8_t *msg, size_t msg_len,
                       std::array<uint8_t, kKeyBytes> &mac_out)>
        hmac_sha256;
    std::function<bool(const uint8_t *data, size_t len,
                       std::array<uint8_t, kKeyBytes> &digest_out)>
        sha256;
    std::function<bool(const uint8_t *a, const uint8_t *b, size_t len)> constant_time_eq;
    std::function<void(void *ptr, size_t len)> cleanse;
};

// Validation, encoding and sanitization helpers.
std::string bytes_to_hex(const uint8_t *data, size_t len);
bool hex_to_bytes(std::string_view hex, uint8_t *out, size_t expected_bytes);
bool is_lower_hex(std::string_view text, size_t exact_len);
bool is_valid_id(std::string_view id);
bool is_valid_pin(std::string_view pin);
bool is_valid_match_code(std::string_view code);
bool is_valid_nonce(std::string_view nonce);
bool is_valid_request_id(std::string_view request_id);
bool is_valid_key_hex(std::string_view hex);
bool is_valid_fingerprint(std::string_view fp);
bool is_valid_ipv4(std::string_view host);
bool parse_manual_host_port(std::string_view input, std::string &host_out, uint16_t &port_out);
bool has_control_or_nul(std::string_view text);
std::string sanitize_label(std::string_view raw, std::string_view fallback);
std::string sanitize_approval_device_name(std::string_view raw, std::string_view fallback);
void cleanse_string(const CryptoOps &crypto, std::string &text);

// Random ID/nonce/PIN and public-key fingerprint helpers.
std::string generate_random_hex(const CryptoOps &crypto, size_t byte_len);
std::string generate_pin(const CryptoOps &crypto);
std::string compute_pk_fingerprint(const CryptoOps &crypto,
                                   const std::array<uint8_t, kKeyBytes> &pk);

// Canonical signing input & HMAC-SHA256 authentication.
std::string canonical_payload(const AuthEnvelope &env);
std::string canonical_signing_input(const AuthEnvelope &env);
bool sign_envelope(const CryptoOps &crypto, const std::string &shared_secret_hex,
                   AuthEnvelope &env);
bool verify_envelope_hmac(const CryptoOps &crypto, const std::string &shared_secret_hex,
                          const AuthEnvelope &env);

// Wireless Phone Controller: ephemeral key derivation, explicit-LE 44-byte "OXCI" codec,
// and pure host-testable bind/replay/deadman state machine.
uint8_t compress_controller_trigger_u8(uint16_t trigger);
uint16_t expand_controller_trigger_u16(uint8_t trigger_u8);
int16_t clamp_controller_axis(int16_t axis);
bool is_controller_udp_packet(const uint8_t *data, size_t len);
bool derive_controller_input_key(const CryptoOps &crypto, const std::string &shared_secret_hex,
                                 std::string_view tv_id, std::string_view device_id,
                                 uint32_t bind_id, std::string_view bind_nonce,
                                 std::array<uint8_t, kKeyBytes> &key_out);
bool pack_controller_packet(const CryptoOps &crypto,
                            const std::array<uint8_t, kKeyBytes> &session_input_key,
                            const ControllerInputPacket &pkt,
                            std::array<uint8_t, kControllerPacketBytes> &out);
bool unpack_and_verify_controller_packet(const CryptoOps &crypto,
                                         const std::array<uint8_t, kKeyBytes> &session_input_key,
                                         uint32_t expected_bind_id, const uint8_t *raw, size_t len,
                                         ControllerInputPacket &out);

enum class ControllerPacketAction : uint8_t {
    Drop = 0,
    Input,
    Unbind,
};

struct ControllerPacketResult {
    ControllerPacketAction action = ControllerPacketAction::Drop;
    GamepadState state;
};

enum class ControllerTickAction : uint8_t {
    None = 0,
    DeadmanNeutralize,
    AutoUnbind,
};

struct ControllerTickResult {
    ControllerTickAction action = ControllerTickAction::None;
    std::string device_label;
};

struct ControllerBindResult {
    StatusCode status = StatusCode::Ok;
    ControllerBindReply reply;
    bool newly_connected = false;
    std::string device_label;
    bool expired_previous = false;
    std::string expired_device_label;
};

class CompanionControllerBindState {
public:
    ~CompanionControllerBindState();

    bool active() const { return active_; }
    bool neutralized() const { return neutralized_; }
    uint32_t bind_id() const { return bind_id_; }
    uint32_t last_seq() const { return last_seq_; }
    const std::string &device_id() const { return device_id_; }
    const std::string &device_label() const { return device_label_; }
    const std::array<uint8_t, kKeyBytes> &session_input_key() const { return session_input_key_; }

    ControllerBindResult bind(const CryptoOps &crypto, int64_t now_ms, const std::string &tv_id,
                              const std::string &tv_label, uint16_t udp_port,
                              const std::string &device_id, const std::string &device_label,
                              const std::string &shared_secret_hex,
                              const ControllerBindEligibility &elig);
    bool unbind(const CryptoOps &crypto, const std::string &device_id, uint32_t bind_id,
                std::string *unbound_label_out = nullptr);
    bool clear(const CryptoOps &crypto, std::string *unbound_label_out = nullptr);
    ControllerPacketResult handle_udp_packet(const CryptoOps &crypto, int64_t now_ms,
                                             const uint8_t *raw, size_t len,
                                             std::string *unbound_label_out = nullptr);
    ControllerTickResult tick(const CryptoOps &crypto, int64_t now_ms);

private:
    bool active_ = false;
    bool neutralized_ = false;
    uint32_t bind_id_ = 0;
    uint32_t last_seq_ = 0;
    int64_t last_packet_ms_ = 0;
    std::string device_id_;
    std::string device_label_;
    std::array<uint8_t, kKeyBytes> session_input_key_{};
};

// Pairing URI (openxcloud-cast://v1?... or openxcloud-ctrl://v1?... accepted on parse).
std::string encode_pairing_uri(const PairingUri &uri);
bool parse_pairing_uri(std::string_view raw, PairingUri &out);

// Pure TV 1-click approval eligibility policy shared by check_approval_eligible and
// on_incoming_pair_request so blocking dialogs, Error, Busy, SignIn, PiP, and Streaming
// always reject consistently.
struct TvApprovalUiContext {
    bool receiver_enabled = false;
    bool signed_in = false;
    bool on_sign_in_screen = false;
    bool add_account_active = false;
    bool streaming_screen = false;
    bool active_pip = false;
    bool active_session = false;
    bool boot_intro_or_busy = false;
    bool error_screen = false;
    bool tv_pair_modal_open = false;
    bool blocking_dialog_open = false;
};

inline ApprovalEligibility evaluate_tv_approval_eligibility(const TvApprovalUiContext &ui) {
    ApprovalEligibility elig;
    elig.receiver_enabled = ui.receiver_enabled;
    elig.signed_in = ui.signed_in && !ui.on_sign_in_screen && !ui.add_account_active;
    elig.tv_busy = ui.streaming_screen || ui.active_pip || ui.active_session ||
                   ui.boot_intro_or_busy || ui.error_screen || ui.tv_pair_modal_open ||
                   ui.blocking_dialog_open;
    return elig;
}

inline bool is_approval_eligible(const ApprovalEligibility &elig) {
    return elig.receiver_enabled && elig.signed_in && !elig.tv_busy;
}

// Pure RPC cancellation policy for modal dismiss, waiting-view cancel, and backgrounding:
// always bumps generation unconditionally so same-frame completed results and queued
// continuations can never fire after cancel or close.
enum class CompanionRpcOp : uint8_t {
    Discover = 0,
    Pair = 1,
    ApprovalPair = 2,
    ForgetTv = 6,
    ControllerBind = 7,
    ControllerUnbind = 8,
};

inline bool rpc_is_modal_owned(CompanionRpcOp op) {
    return op == CompanionRpcOp::Discover || op == CompanionRpcOp::ApprovalPair ||
           op == CompanionRpcOp::Pair || op == CompanionRpcOp::ControllerBind;
}

struct CompanionRpcCancelPlan {
    bool bump_generation = true;
    bool set_cancel_flag = false;
    bool clear_pending_continuation = true;
    bool clear_approval_pending = true;
    bool clear_queued_result = false;
};

inline CompanionRpcCancelPlan plan_cancel_approval_wait(bool rpc_running, CompanionRpcOp active_op,
                                                        bool has_queued_result,
                                                        CompanionRpcOp queued_op) {
    CompanionRpcCancelPlan plan;
    plan.bump_generation = true;
    plan.set_cancel_flag = rpc_running && active_op == CompanionRpcOp::ApprovalPair;
    plan.clear_pending_continuation = true;
    plan.clear_approval_pending = true;
    plan.clear_queued_result = has_queued_result && queued_op == CompanionRpcOp::ApprovalPair;
    return plan;
}

inline CompanionRpcCancelPlan plan_close_phone_controller_modal(bool rpc_running,
                                                                CompanionRpcOp active_op,
                                                                bool has_queued_result) {
    CompanionRpcCancelPlan plan;
    plan.bump_generation = true;
    plan.set_cancel_flag = rpc_running && rpc_is_modal_owned(active_op);
    plan.clear_pending_continuation = true;
    plan.clear_approval_pending = true;
    plan.clear_queued_result = has_queued_result;
    return plan;
}

inline bool companion_rpc_is_preemptable(CompanionRpcOp active_op, CompanionRpcOp incoming_op) {
    if (active_op == CompanionRpcOp::ControllerUnbind) {
        return incoming_op != CompanionRpcOp::ControllerUnbind;
    }
    return (active_op == CompanionRpcOp::Discover && incoming_op != CompanionRpcOp::Discover) ||
           (active_op == CompanionRpcOp::ApprovalPair);
}

inline CompanionRpcCancelPlan plan_background_cast_cancel(bool rpc_running,
                                                          CompanionRpcOp active_op,
                                                          bool has_queued_result,
                                                          CompanionRpcOp queued_op) {
    CompanionRpcCancelPlan plan;
    const bool bg_op = (active_op == CompanionRpcOp::Discover ||
                        active_op == CompanionRpcOp::ApprovalPair ||
                        active_op == CompanionRpcOp::ControllerBind ||
                        active_op == CompanionRpcOp::ControllerUnbind);
    plan.bump_generation = true;
    plan.set_cancel_flag = rpc_running && bg_op;
    plan.clear_pending_continuation = true;
    plan.clear_approval_pending = true;
    plan.clear_queued_result =
        has_queued_result &&
        (queued_op == CompanionRpcOp::Discover || queued_op == CompanionRpcOp::ApprovalPair ||
         queued_op == CompanionRpcOp::ControllerBind ||
         queued_op == CompanionRpcOp::ControllerUnbind);
    return plan;
}

// Shared orientation & low-latency Wi-Fi lock ownership across Streaming, CompanionController,
// and GoogleCastController: no exit path may release OS locks while another mode is active.
inline bool should_hold_streaming_session_locks(bool streaming_active,
                                                bool companion_controller_active,
                                                bool google_cast_active = false) {
    return streaming_active || companion_controller_active || google_cast_active;
}

inline const char *controller_bind_error_message_key(std::string_view error_code) {
    if (error_code == "slots_full") return "No free controller slot on TV";
    switch (parse_status_code(error_code)) {
        case StatusCode::Busy: return "Controller already in use on TV";
        case StatusCode::NotSignedIn: return "Sign in on your TV first";
        case StatusCode::Disabled: return "Phone controllers are disabled on this TV";
        case StatusCode::NetworkError:
        case StatusCode::Timeout: return "TV unreachable";
        default: return "Couldn't connect controller";
    }
}

// Pure phone controller bind result guard (shared by App and host tests).
inline bool should_apply_controller_bind_result(uint32_t result_gen, uint32_t current_gen,
                                                bool app_backgrounded, bool modal_open) {
    return result_gen == current_gen && !app_backgrounded && modal_open;
}

enum class CompanionControllerAction : uint8_t {
    None = 0,
    OpenConfirm,
    CloseConfirm,
    DisconnectConfirmed,
};

struct CompanionControllerExitPlan {
    bool was_active = false;
    bool send_fast_unbind = false;
    bool send_tcp_unbind = false;
    std::string tv_id;
    uint32_t bind_id = 0;
};

struct CompanionControllerUiState {
    bool active = false;
    std::string tv_id;
    std::string tv_label;
    uint32_t bind_id = 0;
    bool confirm_open = false;
    int confirm_focus = 1;  // 0 = Disconnect, 1 = Keep playing (safe default)

    void enter(std::string id, std::string label, uint32_t bid) {
        active = true;
        tv_id = std::move(id);
        tv_label = std::move(label);
        bind_id = bid;
        confirm_open = false;
        confirm_focus = 1;
    }

    CompanionControllerExitPlan exit(bool explicit_disconnect) {
        CompanionControllerExitPlan plan;
        plan.was_active = active || !tv_id.empty() || bind_id != 0u;
        plan.send_fast_unbind = plan.was_active;
        plan.send_tcp_unbind = explicit_disconnect && !tv_id.empty() && bind_id != 0u;
        plan.tv_id = std::move(tv_id);
        plan.bind_id = bind_id;
        active = false;
        tv_id.clear();
        tv_label.clear();
        bind_id = 0;
        confirm_open = false;
        confirm_focus = 1;
        return plan;
    }

    CompanionControllerAction open_confirm() {
        if (!active || confirm_open) return CompanionControllerAction::None;
        confirm_open = true;
        confirm_focus = 1;
        return CompanionControllerAction::OpenConfirm;
    }

    CompanionControllerAction handle_action(UiAction k) {
        if (!active) return CompanionControllerAction::None;
        if (!confirm_open) {
            if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Menu ||
                k == UiAction::Confirm) {
                confirm_open = true;
                confirm_focus = 1;
                return CompanionControllerAction::OpenConfirm;
            }
            return CompanionControllerAction::None;
        }
        if (k == UiAction::Back || k == UiAction::Exit) {
            confirm_open = false;
            confirm_focus = 1;
            return CompanionControllerAction::CloseConfirm;
        }
        if (k == UiAction::Confirm) {
            if (confirm_focus == 0) return CompanionControllerAction::DisconnectConfirmed;
            confirm_open = false;
            confirm_focus = 1;
            return CompanionControllerAction::CloseConfirm;
        }
        if (k == UiAction::Up || k == UiAction::Left) {
            confirm_focus = 0;
        } else if (k == UiAction::Down || k == UiAction::Right) {
            confirm_focus = 1;
        }
        return CompanionControllerAction::None;
    }

    CompanionControllerAction handle_confirm_choice(bool disconnect) {
        if (!active || !confirm_open) return CompanionControllerAction::None;
        if (disconnect) {
            confirm_focus = 0;
            return CompanionControllerAction::DisconnectConfirmed;
        }
        confirm_open = false;
        confirm_focus = 1;
        return CompanionControllerAction::CloseConfirm;
    }
};

// Pure account-transition companion cleanup policy: every account switch/commit/rejection
// wipes paired secrets immediately so prior-account credentials never persist across accounts.
enum class CompanionAccountTransition : uint8_t {
    SignOut = 0,
    SwitchAccount = 1,
    AddAccountCommit = 2,
    StartupAuthRejected = 3,
    RestoreDefaults = 4,
};

struct CompanionAccountCleanupPlan {
    bool wipe_pairings_and_stop = true;
    bool resync_receiver_after_wipe = false;
};

inline CompanionAccountCleanupPlan plan_companion_account_cleanup(
    CompanionAccountTransition transition) {
    CompanionAccountCleanupPlan plan;
    plan.wipe_pairings_and_stop = true;
    plan.resync_receiver_after_wipe = (transition == CompanionAccountTransition::RestoreDefaults ||
                                       transition == CompanionAccountTransition::AddAccountCommit);
    return plan;
}

// Pure discovery list with tv_id deduplication, sanitization and 15s TTL pruning.
class DiscoveryTable {
public:
    bool observe(const DiscoverReplyMessage &reply, std::string_view host, int64_t now_ms);
    void prune(int64_t now_ms);
    void clear() { entries_.clear(); }
    const std::vector<DiscoveredTv> &entries() const { return entries_; }

private:
    std::vector<DiscoveredTv> entries_;
};

// Pure sender-side pairing message builders and verifiers.
bool build_pair_request(const CryptoOps &crypto, const std::string &device_id,
                        const std::string &device_label, KeyPair &ephemeral_out,
                        PairRequestMessage &req_out);
bool build_pair_confirm(const CryptoOps &crypto, const KeyPair &phone_kp,
                        const std::string &device_id, const std::string &nonce_p,
                        const std::string &pin, const std::string &expected_fp,
                        const PairChallengeMessage &challenge, PairConfirmMessage &confirm_out,
                        std::array<uint8_t, kKeyBytes> &pair_key_out, StatusCode &error_out);
bool verify_pair_complete(const CryptoOps &crypto, const KeyPair &phone_kp,
                          const std::string &device_id, const std::string &nonce_p,
                          const PairChallengeMessage &challenge,
                          const std::array<uint8_t, kKeyBytes> &pair_key,
                          const PairCompleteMessage &complete,
                          std::string &shared_secret_hex_out);

// Pure sender-side 1-click TV approval pairing builders, key derivation and proof verification.
bool build_approval_pair_request(const CryptoOps &crypto, const std::string &peer_id,
                                 const std::string &device_name, KeyPair &ephemeral_out,
                                 PairApprovalRequestMessage &req_out);
bool compute_approval_client_session(const CryptoOps &crypto, const KeyPair &phone_kp,
                                     const std::string &tv_id, const std::string &peer_id,
                                     const std::string &request_id, const std::string &pk_t_hex,
                                     std::string &match_code_out,
                                     std::array<uint8_t, kKeyBytes> &pair_key_out);
bool verify_approval_server_proof(const CryptoOps &crypto,
                                  const std::array<uint8_t, kKeyBytes> &pair_key,
                                  const std::string &tv_id, const std::string &peer_id,
                                  const std::string &request_id, const std::string &pk_t_hex,
                                  const std::string &pk_p_hex, const std::string &tv_proof_hex,
                                  std::string &shared_secret_hex_out);

struct ApprovalRequestResult {
    StatusCode status = StatusCode::Ok;
    PairStatusReplyMessage reply;
    ApprovalPromptInfo prompt;
    int retry_after_s = 0;
};

struct ApprovalStatusResult {
    StatusCode status = StatusCode::Ok;
    PairStatusReplyMessage reply;
};

struct ApprovalDecisionResult {
    bool ok = false;
    bool store_dirty = false;
    std::string device_name;
};

struct PairChallengeResult {
    StatusCode status = StatusCode::Ok;
    PairChallengeMessage challenge;
    int retry_after_s = 0;
};

struct PairCompleteResult {
    StatusCode status = StatusCode::Ok;
    PairCompleteMessage complete;
    int retry_after_s = 0;
    bool store_dirty = false;
};

struct VerifyCommandResult {
    StatusCode status = StatusCode::Ok;
    bool store_dirty = false;
    bool peer_unpaired = false;
};

// Pure receiver-side pairing, lockout, replay and peer state machine (caller synchronizes).
class CompanionReceiverState {
public:
    void configure(std::string tv_id, std::string label, uint32_t caps);
    void load_store_data(const CompanionStoreData &data);
    CompanionStoreData export_store_data() const;

    const std::string &tv_id() const { return tv_id_; }
    const std::string &label() const { return label_; }
    uint32_t capabilities() const { return caps_; }

    // Returns the expired approval request_id if an approval prompt expired during this tick.
    std::string tick(const CryptoOps &crypto, int64_t now_ms);
    bool is_pairing_open(int64_t now_ms) const;

    PairingSessionInfo open_pairing(const CryptoOps &crypto, int64_t now_ms,
                                    const std::string &host, uint16_t tcp_port,
                                    bool rotate = false);
    void close_pairing(const CryptoOps &crypto);
    PairingSessionInfo pairing_info(int64_t now_ms, const std::string &host,
                                    uint16_t tcp_port) const;

    PairChallengeResult handle_pair_request(const CryptoOps &crypto, int64_t now_ms,
                                            const PairRequestMessage &req);
    PairCompleteResult handle_pair_confirm(const CryptoOps &crypto, int64_t now_ms,
                                           int64_t now_unix_s, const PairConfirmMessage &confirm);

    // Phone-initiated 1-click TV approval handshake (anti-spam + ephemeral X25519 + 4-digit code).
    StatusCode precheck_approval_request(const CryptoOps &crypto, int64_t now_ms,
                                         const PairApprovalRequestMessage &req,
                                         std::string_view peer_ip, int &retry_after_s_out);
    ApprovalRequestResult handle_approval_request(const CryptoOps &crypto, int64_t now_ms,
                                                  const PairApprovalRequestMessage &req,
                                                  std::string_view peer_ip,
                                                  const ApprovalEligibility &elig);
    ApprovalStatusResult handle_approval_status(const CryptoOps &crypto, int64_t now_ms,
                                                const PairStatusMessage &req);
    bool handle_approval_cancel(const CryptoOps &crypto, int64_t now_ms,
                                const PairCancelMessage &req,
                                std::string &cancelled_request_id_out);
    ApprovalPromptInfo pending_approval_info(int64_t now_ms) const;
    ApprovalDecisionResult approve_pending_approval(const CryptoOps &crypto,
                                                    const std::string &request_id, int64_t now_ms,
                                                    int64_t now_unix_s);
    bool decline_pending_approval(const CryptoOps &crypto, const std::string &request_id,
                                  int64_t now_ms);
    std::string cancel_pending_approval(const CryptoOps &crypto, int64_t now_ms);

    VerifyCommandResult verify_command(const CryptoOps &crypto, int64_t now_unix_s,
                                       const AuthEnvelope &env);

    std::vector<PairedPeer> paired_peers() const;
    bool get_peer_credentials(const std::string &device_id, std::string &label_out,
                              std::string &shared_secret_hex_out) const;
    bool unpair_peer(const CryptoOps &crypto, const std::string &device_id);
    void wipe_all(const CryptoOps &crypto, std::string replacement_tv_id = {});

private:
    struct PeerSlot {
        PairedPeer peer;
        std::array<std::string, kNonceRingSize> seen_nonces{};
        size_t nonce_cursor = 0;
        size_t nonce_count = 0;
    };

    struct PendingApproval {
        bool active = false;
        std::string request_id;
        std::string peer_id;
        std::string peer_ip;
        std::string device_name;
        std::string pk_p_hex;
        std::string pk_t_hex;
        std::string match_code;
        std::array<uint8_t, kKeyBytes> dh{};
        int64_t expires_ms = 0;
    };

    struct ApprovalTerminalRecord {
        bool valid = false;
        ApprovalStatus status = ApprovalStatus::Unknown;
        std::string request_id;
        std::string peer_id;
        std::string tv_proof_hex;
        uint32_t caps = caps::kController;
        int64_t grace_until_ms = 0;
    };

    struct CooldownEntry {
        std::string key;  // "id:<peer_id>" or "ip:<peer_ip>"
        int64_t until_ms = 0;
    };

    struct CancelWindowEntry {
        std::string key;  // "id:<peer_id>" or "ip:<peer_ip>"
        int count = 0;
        int64_t window_until_ms = 0;
    };

    void clear_active_pin(const CryptoOps &crypto);
    void clear_pending_approval(const CryptoOps &crypto);
    void clear_terminal_approval(const CryptoOps &crypto);
    void prune_cooldowns(int64_t now_ms);
    int cooldown_retry_seconds(std::string_view peer_id, std::string_view peer_ip,
                               int64_t now_ms) const;
    void arm_cooldown(std::string_view peer_id, std::string_view peer_ip, int64_t now_ms);
    void record_approval_cancel(std::string_view peer_id, std::string_view peer_ip,
                                int64_t now_ms);
    void upsert_peer(const CryptoOps &crypto, PairedPeer peer);
    bool rotate_ephemeral_session(const CryptoOps &crypto, int64_t now_ms);
    int lockout_retry_seconds(int64_t now_ms) const;
    PeerSlot *find_peer(const std::string &device_id);

    std::string tv_id_;
    std::string label_ = "OpenXCloud TV";
    uint32_t caps_ = caps::kController;
    std::vector<PeerSlot> peers_;

    bool pairing_open_ = false;
    std::string pin_;
    KeyPair ephemeral_kp_;
    std::string pk_t_hex_;
    std::string fp_;
    int64_t pin_expires_ms_ = 0;
    int failed_pin_attempts_ = 0;
    int64_t lockout_until_ms_ = 0;

    bool pending_valid_ = false;
    std::string pending_device_id_;
    std::string pending_device_label_;
    std::string pending_pk_p_hex_;
    std::string pending_nonce_p_;
    std::string pending_nonce_t_;
    int64_t pending_expires_ms_ = 0;

    PendingApproval pending_approval_;
    ApprovalTerminalRecord terminal_approval_;
    std::vector<CooldownEntry> approval_cooldowns_;
    std::vector<CancelWindowEntry> approval_cancel_windows_;
};

}  // namespace xs::companion
