// Companion LAN service port: receiver and sender contracts for Wireless Phone Controller.
// Pure C++17: no OS, socket, OpenSSL, JSON, thread or chrono headers.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "domain/companion.hpp"
#include "domain/errors.hpp"

namespace xs::ports {

struct CompanionReceiverHandler {
    // Invoked on the main UI thread via CompanionPort::poll_main().
    std::function<companion::TvStatusSnapshot()> get_status;
    std::function<void(const std::string &device_id)> on_peer_unpaired;
    std::function<void()> on_state_changed;
    std::function<companion::ApprovalEligibility()> check_approval_eligible;
    std::function<void(const companion::ApprovalPromptInfo &)> on_incoming_pair_request;
    std::function<void(const std::string &request_id)> on_pair_request_closed;
    std::function<companion::ControllerBindEligibility()> check_controller_bind_eligible;
    std::function<void(bool connected, const std::string &device_label)>
        on_controller_presence_changed;
};

struct CompanionConfig {
    std::string bind_host;  // empty = any interface; "127.0.0.1" for loopback testing
    uint16_t udp_port = companion::kDefaultPort;
    uint16_t tcp_port = companion::kDefaultPort;
    std::string tv_label = "OpenXCloud TV";
    std::string device_label = "OpenXCloud";
    uint32_t capabilities = companion::caps::kController;
    int client_idle_timeout_ms = companion::kClientIdleTimeoutMs;
    int main_dispatch_timeout_ms = 1500;
};

class CompanionPort {
public:
    virtual ~CompanionPort() = default;

    virtual bool start_receiver(const CompanionConfig &config, CompanionReceiverHandler handler,
                                std::string *error = nullptr) = 0;
    virtual void stop() = 0;
    virtual bool running() const = 0;
    virtual void set_paused(bool paused) = 0;
    virtual bool paused() const = 0;

    virtual uint16_t bound_tcp_port() const = 0;
    virtual uint16_t bound_udp_port() const = 0;

    virtual void set_wake_callback(std::function<void()> cb) = 0;
    virtual void poll_main() = 0;

    virtual companion::PairingSessionInfo open_pairing(bool rotate = false) = 0;
    virtual void close_pairing() = 0;
    virtual companion::PairingSessionInfo pairing_info() const = 0;

    virtual companion::ApprovalPromptInfo pending_approval_info() const = 0;
    virtual bool approve_pair_request(const std::string &request_id) = 0;
    virtual bool decline_pair_request(const std::string &request_id) = 0;
    virtual void cancel_pending_approval() = 0;

    virtual std::vector<companion::PairedPeer> paired_peers() const = 0;
    virtual std::vector<companion::PairedTv> paired_tvs() const = 0;
    virtual bool unpair_peer(const std::string &device_id) = 0;
    virtual bool forget_tv(const std::string &tv_id) = 0;
    virtual void wipe_all() = 0;

    // Sender RPCs: blocking LAN I/O; always invoke off the UI thread.
    // Optional cancellation predicate lets callers abort in-flight poll() waits promptly.
    using CancelCheck = std::function<bool()>;
    using ApprovalPendingCallback = std::function<void(const companion::ApprovalPendingInfo &)>;

    virtual std::vector<companion::DiscoveredTv> discover_tvs(
        int timeout_ms = 1500, const std::string &target_host = {},
        uint16_t target_udp_port = companion::kDefaultPort, CancelCheck cancelled = {}) = 0;
    virtual Result<companion::PairedTv> pair_with_tv(const std::string &host, uint16_t tcp_port,
                                                     const std::string &pin,
                                                     const std::string &expected_fp = {},
                                                     const std::string &device_label = {},
                                                     int timeout_ms = 4000,
                                                     CancelCheck cancelled = {}) = 0;
    virtual Result<companion::PairedTv> request_pair_approval(
        const std::string &host, uint16_t tcp_port, const std::string &device_label = {},
        ApprovalPendingCallback on_pending = {}, int timeout_ms = 35000,
        CancelCheck cancelled = {}, CancelCheck fast_shutdown = {}) = 0;
    virtual Result<companion::TvStatusSnapshot> query_status(const std::string &tv_id,
                                                             int timeout_ms = 3000,
                                                             CancelCheck cancelled = {}) = 0;
    virtual Result<void> send_unpair(const std::string &tv_id, int timeout_ms = 3000,
                                     CancelCheck cancelled = {}) = 0;

    // Wireless Phone Controller: receiver push callback (off UI thread) and sender UDP session.
    using ControllerInputCallback =
        std::function<void(const GamepadState &state, bool present, const std::string &name)>;
    virtual void set_controller_input_callback(ControllerInputCallback cb) = 0;

    virtual Result<companion::ControllerBindReply> bind_controller(
        const std::string &tv_id, int timeout_ms = 3000, CancelCheck cancelled = {}) = 0;
    virtual Result<void> unbind_controller(const std::string &tv_id, uint32_t bind_id,
                                           int timeout_ms = 1500, CancelCheck cancelled = {}) = 0;
    virtual bool start_controller_sender(const std::string &tv_id,
                                         const companion::ControllerBindReply &bind) = 0;
    virtual void update_controller_input(const GamepadState &state) = 0;
    virtual void stop_controller_sender(bool send_fast_unbind = true) = 0;
    virtual bool controller_sender_active() const = 0;
};

}  // namespace xs::ports
