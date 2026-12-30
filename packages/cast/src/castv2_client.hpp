// Native C++17 non-blocking OpenSSL TLS 1.2+ CASTV2 client.
// Enforces LAN-only IPv4 targets, 64 KiB frame cap, 5 s PING / 15 s PONG heartbeat,
// and <= 50 ms cancel/shutdown with zero 64-bit atomics and zero peer cert CN/serial logging.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cast_config.hpp"
#include "castv2_proto.hpp"
#include "domain/google_cast.hpp"

namespace xs::cast {

struct CastLaunchResult {
    bool ok = false;
    std::string transport_id;
    std::string session_id;
    std::vector<std::string> namespaces;
    CastError error;
};

class CastV2Client {
public:
    using CancelCheck = std::function<bool()>;
    using AppMessageCallback = std::function<void(const CastMessage &)>;
    using DisconnectCallback = std::function<void(const CastError &)>;

    CastV2Client();
    ~CastV2Client();

    CastV2Client(const CastV2Client &) = delete;
    CastV2Client &operator=(const CastV2Client &) = delete;

    void set_app_message_callback(AppMessageCallback cb);
    void set_disconnect_callback(DisconnectCallback cb);

    // Non-blocking TCP connect + TLS 1.2+ handshake + receiver-0 CONNECT + heartbeat thread start.
    CastError connect(const std::string &ip, uint16_t port, const CastConfig &config,
                      CancelCheck cancelled = {});

    // Requests receiver-0 GET_STATUS (optional diagnostic/probe helper).
    bool request_status();

    // Launches `app_id`, waits for RECEIVER_STATUS with transportId/sessionId, and CONNECTs app.
    CastLaunchResult launch_app(const std::string &app_id, CancelCheck cancelled = {});

    // Sends a UTF-8 JSON message to the launched app transport on `ns`.
    bool send_app_message(const std::string &payload_json,
                          const std::string &ns = kCastNamespaceOpenXCloud);

    // Sends app CLOSE + receiver-0 STOP for the active session and flushes briefly.
    bool stop_app(int flush_timeout_ms = 150);

    // Cancels any in-flight wait and tears down the TLS transport within <= 50 ms.
    void close();

    bool connected() const { return connected_.load(std::memory_order_acquire); }
    std::string transport_id() const;
    std::string session_id() const;
    std::string app_sender_id() const;
    CastError last_error() const;

private:
    struct TlsState;

    void wake_io_locked();
    void drain_wake_pipe();
    bool enqueue_message_locked(const CastMessage &msg, bool is_control = false);
    void io_loop();
    void handle_incoming_message(const CastMessage &msg);
    void fail_transport(CastError err);
    void close_transport_handles_locked();

    mutable std::mutex mutex_;
    std::condition_variable cv_;

    CastConfig config_;
    int sock_fd_ = -1;
    int wake_pipe_[2] = {-1, -1};
    TlsState *tls_ = nullptr;  // Owned exclusively by connect() until io_thread_ starts, then io_thread_.

    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> connected_{false};
    bool connect_in_flight_ = false;
    std::thread io_thread_;

    std::deque<std::vector<uint8_t>> outbox_;
    int next_request_id_ = 1;
    std::string app_sender_id_;
    std::string transport_id_;
    std::string session_id_;

    // Launch synchronization state guarded by mutex_.
    bool launch_in_flight_ = false;
    std::string launch_target_app_id_;
    bool launch_completed_ = false;
    CastLaunchResult launch_result_;

    // Outbox flush indicator for stop_app() guarded by mutex_.
    bool net_out_empty_ = true;

    CastError last_error_;
    AppMessageCallback app_msg_cb_;
    DisconnectCallback disconnect_cb_;
};

}  // namespace xs::cast
