// Native C++17 Google Cast (CASTV2) sender service implementing xs::ports::GoogleCastPort.
// Runs mDNS discovery, CASTV2 TLS control, Xbox split-signaling (Cloud & Remote Play),
// Route B local LAN UDP input (libdatachannel 20-byte LE) with automatic Route A Cast JSON
// fallback, rumble forwarding, and tracked SessionTeardown DELETE off the UI thread.
// Zero 64-bit atomics, zero thread_local, zero secrets over Cast, <= 50 ms cancel/shutdown.
//
// Explicit lock order (never invert; never invoke callbacks, blocking I/O, or .join() while
// holding any mutex):
//   lifecycle_mutex_ -> mutex_ -> local_peer_mutex_ / ctx_mutex_ / http_mutex_
// Leaf-only:
//   AtomicCastPad::mutex_ is never nested with any GoogleCastService mutex.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cast_config.hpp"
#include "castv2_client.hpp"
#include "http.hpp"
#include "session_teardown.hpp"
#include "ports/google_cast_port.hpp"
#include "ports/session_auth_port.hpp"

namespace rtc {
class PeerConnection;
class DataChannel;
}  // namespace rtc

namespace xs::cast {

// Caps low-power Cast receivers (e.g. Nest Hub 1024x600, touch smart displays <= 1280x800,
// or receivers reporting can_display_1080p == false) to 1280x720, modern_web = false, and
// max_kbps <= 8000 while keeping 1080p/4K Chromecasts (whose CSS viewport is 1280x720) uncapped.
bool apply_receiver_display_cap(int screen_w, int screen_h, CastSessionRequest &req,
                                bool &modern_web, bool can_display_1080p = true,
                                bool is_touch_display = false);

struct GoogleCastServiceOptions {
    std::function<void(bool)> set_multicast_lock;
    std::function<std::string()> locale_provider;
    std::function<int()> tz_offset_provider;
    std::function<bool()> prefer_ipv6_provider;

    // Optional deterministic test hooks (unused in production).
    using HttpFn = std::function<Response(const std::string &method, const std::string &url,
                                          const Headers &headers, const std::string &body,
                                          const http::RequestOptions &options)>;
    HttpFn http_fn;
    bool disable_route_b_for_tests = false;
    int receiver_ready_wait_ms = 1200;
    int signaling_timeout_ms = 15000;
    int keepalive_interval_override_ms = 0;
};

// Thread-safe gamepad snapshot guarded by a tiny leaf mutex with 32-bit atomic generation counters
// (zero 64-bit atomics, multi-writer safe, ARMv7/ARM64 weak-memory safe).
class AtomicCastPad {
public:
    void store(const GamepadState &state, bool request_keyframe);
    GamepadState load(bool &request_keyframe_out) const;
    GamepadState peek(bool &request_keyframe_out) const;
    void clear_keyframe() const;
    uint32_t generation() const { return change_gen_.load(std::memory_order_acquire); }
    uint32_t urgent_generation() const { return urgent_gen_.load(std::memory_order_acquire); }
    void reset();

private:
    mutable std::mutex mutex_;
    GamepadState state_{};
    mutable bool keyframe_pending_ = false;
    std::atomic<uint32_t> change_gen_{0};
    std::atomic<uint32_t> urgent_gen_{0};
};

class GoogleCastService : public ports::GoogleCastPort {
public:
    explicit GoogleCastService(ports::SessionAuthPort &auth,
                               GoogleCastServiceOptions options = {});
    ~GoogleCastService() override;

    GoogleCastService(const GoogleCastService &) = delete;
    GoogleCastService &operator=(const GoogleCastService &) = delete;

    std::vector<CastDevice> discover_devices(int timeout_ms = 2500,
                                             CancelCheck cancelled = {}) override;

    Result<void> start_session(const CastSessionRequest &request, const CastConfig &config,
                               CancelCheck cancelled = {}) override;

    void send_input(const GamepadState &state, bool request_keyframe = false) override;

    void stop_session() override;

    CastSessionStatus status() const override;
    bool active() const override;

    void set_status_callback(StatusCallback cb) override;
    void set_rumble_callback(RumbleCallback cb) override;

    // Diagnostic counter for host tests verifying non-spinning input-worker wait cadence.
    uint32_t debug_worker_iterations() const {
        return worker_loop_iterations_.load(std::memory_order_acquire);
    }

private:
    struct LocalIceCandidate {
        std::string candidate;
        std::string sdp_mid;
        int sdp_mline_index = 0;
    };

    struct ActiveSessionContext {
        CastSessionRequest request;
        CastConfig config;
        std::string session_nonce;
        std::string base_uri;
        std::string session_path;
        std::string transfer_uri;
        bool home_mode = false;
        bool modern_web = false;
        bool prefer_ipv6 = false;
        bool prefer_system_tls = false;
        std::string os_name = "windows";
        std::string locale = "en-US";
        int tz_offset_minutes = 0;
        int keepalive_s = 20;
        bool auth_session_begun = false;
    };

    Response perform_http(const std::string &method, const std::string &url,
                          const Headers &headers, const std::string &body,
                          const http::RequestOptions &options) const;
    Response xbox_api(const ActiveSessionContext &ctx, const std::string &method,
                      const std::string &path, const json &body,
                      const CancelCheck &cancelled) const;
    Response xbox_session_api(const ActiveSessionContext &ctx, const std::string &method,
                              const std::string &suffix, const json &body,
                              const CancelCheck &cancelled) const;
    json poll_xbox_exchange(const ActiveSessionContext &ctx, const std::string &suffix,
                            int timeout_ms, const CancelCheck &cancelled);

    void set_status_and_notify(CastSessionState state, CastInputRoute route,
                               const std::string &device_name, const std::string &title,
                               int idle_warning_seconds, CastError error);
    void update_status_locked(CastSessionState state, CastError error);
    void notify_status_snapshot(const CastSessionStatus &snap);

    void handle_cast_app_message(const CastMessage &msg);
    void handle_cast_disconnect(const CastError &err);

    void start_local_input_peer(const std::string &session_nonce);
    void close_local_input_peer();
    void session_worker_loop(ActiveSessionContext ctx);
    void http_worker_loop();
    void activate_http_worker(const ActiveSessionContext &ctx, const std::string &ice_ufrag);
    void deactivate_http_worker();
    void cleanup_remote_ended_session();
    void enqueue_session_delete(const ActiveSessionContext &ctx);
    void stop_session_internal(bool preserve_error_status);

    ports::SessionAuthPort &auth_;
    GoogleCastServiceOptions options_;
    SessionTeardown teardown_;
    CastV2Client cast_client_;
    AtomicCastPad pad_snapshot_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    CastSessionStatus status_;
    StatusCallback status_cb_;
    RumbleCallback rumble_cb_;

    // Session synchronization state guarded by mutex_.
    std::string current_nonce_;
    bool receiver_ready_ = false;
    int receiver_screen_w_ = 0;
    int receiver_screen_h_ = 0;
    bool receiver_can_display_1080p_ = true;
    bool receiver_is_touch_display_ = false;
    bool sdp_offer_received_ = false;
    std::string receiver_sdp_offer_;
    std::string receiver_ice_ufrag_;
    std::vector<LocalIceCandidate> receiver_ice_candidates_;
    std::string remote_error_detail_;
    bool remote_disconnected_ = false;
    std::string remote_disconnect_reason_;
    bool local_input_answer_received_ = false;
    std::string local_input_answer_sdp_;
    std::vector<LocalIceCandidate> local_input_remote_ice_;

    // Dedicated cancellable Xbox HTTP worker for /keepalive and late /ice POSTs so the 10 ms
    // input loop and stop_session() never block on libcurl or DNS.
    std::mutex http_mutex_;
    std::condition_variable http_cv_;
    bool http_shutdown_ = false;
    bool http_session_active_ = false;
    std::atomic<uint32_t> http_gen_{0};
    ActiveSessionContext http_ctx_;
    std::string http_ice_ufrag_;
    int64_t http_next_keepalive_ms_ = 0;
    std::deque<LocalIceCandidate> http_late_ice_;
    std::thread http_thread_;

    // Local P2P Route B WebRTC peer guarded by local_peer_mutex_.
    std::mutex local_peer_mutex_;
    std::shared_ptr<rtc::PeerConnection> local_input_pc_;
    std::shared_ptr<rtc::DataChannel> local_input_dc_;
    std::atomic<bool> local_input_open_{false};
    std::atomic<bool> local_input_failed_{false};
    std::vector<LocalIceCandidate> local_input_gathered_;
    bool local_input_offer_sent_ = false;
    std::string local_input_offer_sdp_;

    // Session lifecycle & worker state.
    // Lock order: lifecycle_mutex_ -> mutex_ -> local_peer_mutex_ / ctx_mutex_ / http_mutex_.
    // session_worker_loop() and http_worker_loop() never acquire lifecycle_mutex_.
    std::mutex lifecycle_mutex_;
    std::condition_variable lifecycle_cv_;
    bool start_in_progress_ = false;
    bool stop_in_progress_ = false;
    std::atomic<uint32_t> session_epoch_{0};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> active_{false};
    std::atomic<uint32_t> worker_loop_iterations_{0};
    std::thread session_thread_;
    std::mutex ctx_mutex_;
    bool has_active_ctx_ = false;
    ActiveSessionContext active_ctx_;
};

}  // namespace xs::cast
