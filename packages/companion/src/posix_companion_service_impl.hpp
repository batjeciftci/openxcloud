// Private implementation header for PosixCompanionService (internal to packages/companion/src/).
// Zero 64-bit atomics and no thread-local storage for Samsung Tizen 5.5+ compatibility.
#pragma once

#include "posix_companion_service.hpp"

#include <netinet/in.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "application/companion_protocol.hpp"
#include "companion_crypto.hpp"
#include "companion_store.hpp"
#include "companion_wire.hpp"

#ifndef XC_ENABLE_COMPANION_SENDER
#define XC_ENABLE_COMPANION_SENDER 1
#endif

namespace xs::companion {
namespace detail {

constexpr size_t kMaxMainQueue = 16;
constexpr size_t kMaxClientOutbufBytes = 2u * kMaxTcpFrameBytes;
constexpr int64_t kLanIpCacheTtlMs = 5000;

#if XC_ENABLE_COMPANION_SENDER
// Strictly 32-bit atomic 20-byte seqlock (zero 64-bit atomics for Tizen 5.5 WASM / ARMv7).
struct AtomicCompanionPad {
    std::atomic<uint32_t> seq{0};    // odd = write in progress, even = stable
    std::atomic<uint32_t> word0{0};  // (buttons << 16) | (lt_u8 << 8) | rt_u8
    std::atomic<uint32_t> word1{0};  // (uint16_t(lx) << 16) | uint16_t(ly)
    std::atomic<uint32_t> word2{0};  // (uint16_t(rx) << 16) | uint16_t(ry)
    std::atomic<uint32_t> meta{0};   // bit 0: present, bits 1..31: generation

    void reset() { store(GamepadState{}, false); }

    void store(const GamepadState &s, bool present) {
        uint32_t cur = seq.load(std::memory_order_relaxed);
        while ((cur & 1u) != 0u ||
               !seq.compare_exchange_weak(cur, cur + 1u, std::memory_order_acq_rel,
                                          std::memory_order_relaxed)) {
            cur &= ~1u;
        }
        const uint32_t lt_u8 = compress_controller_trigger_u8(s.lt);
        const uint32_t rt_u8 = compress_controller_trigger_u8(s.rt);
        const uint32_t w0 = (static_cast<uint32_t>(s.buttons & ~uint16_t{0x0001u}) << 16) |
                            (lt_u8 << 8) | rt_u8;
        const uint32_t w1 =
            (static_cast<uint32_t>(static_cast<uint16_t>(clamp_controller_axis(s.lx))) << 16) |
            static_cast<uint32_t>(static_cast<uint16_t>(clamp_controller_axis(s.ly)));
        const uint32_t w2 =
            (static_cast<uint32_t>(static_cast<uint16_t>(clamp_controller_axis(s.rx))) << 16) |
            static_cast<uint32_t>(static_cast<uint16_t>(clamp_controller_axis(s.ry)));
        const uint32_t next_gen = ((meta.load(std::memory_order_relaxed) >> 1) + 1u) & 0x7FFFFFFFu;
        word0.store(w0, std::memory_order_release);
        word1.store(w1, std::memory_order_release);
        word2.store(w2, std::memory_order_release);
        meta.store((next_gen << 1) | (present ? 1u : 0u), std::memory_order_release);
        seq.store(cur + 2u, std::memory_order_release);
    }

    void load(GamepadState &out, bool &present_out, uint32_t &rev_out) const {
        for (;;) {
            const uint32_t s1 = seq.load(std::memory_order_acquire);
            if ((s1 & 1u) != 0u) continue;
            const uint32_t w0 = word0.load(std::memory_order_acquire);
            const uint32_t w1 = word1.load(std::memory_order_acquire);
            const uint32_t w2 = word2.load(std::memory_order_acquire);
            const uint32_t m = meta.load(std::memory_order_acquire);
            const uint32_t s2 = seq.load(std::memory_order_acquire);
            if (s1 == s2) {
                out.buttons = static_cast<uint16_t>(w0 >> 16);
                out.lt = expand_controller_trigger_u16(static_cast<uint8_t>((w0 >> 8) & 0xFFu));
                out.rt = expand_controller_trigger_u16(static_cast<uint8_t>(w0 & 0xFFu));
                out.lx = static_cast<int16_t>(static_cast<uint16_t>(w1 >> 16));
                out.ly = static_cast<int16_t>(static_cast<uint16_t>(w1 & 0xFFFFu));
                out.rx = static_cast<int16_t>(static_cast<uint16_t>(w2 >> 16));
                out.ry = static_cast<int16_t>(static_cast<uint16_t>(w2 & 0xFFFFu));
                present_out = (m & 1u) != 0u;
                rev_out = s1 >> 1;
                return;
            }
        }
    }
};
static_assert(sizeof(AtomicCompanionPad) == 20, "AtomicCompanionPad must be 20 bytes (5x32-bit)");
#endif

struct ScopedFd {
    int fd = -1;
    ScopedFd() = default;
    explicit ScopedFd(int f) : fd(f) {}
    ~ScopedFd() { reset(); }
    ScopedFd(const ScopedFd &) = delete;
    ScopedFd &operator=(const ScopedFd &) = delete;
    ScopedFd(ScopedFd &&other) noexcept : fd(other.fd) { other.fd = -1; }
    ScopedFd &operator=(ScopedFd &&other) noexcept {
        if (this != &other) {
            reset();
            fd = other.fd;
            other.fd = -1;
        }
        return *this;
    }
    void reset(int next = -1) {
        if (fd >= 0) ::close(fd);
        fd = next;
    }
    int release() {
        int out = fd;
        fd = -1;
        return out;
    }
    bool valid() const { return fd >= 0; }
};

int64_t steady_now_ms();
int send_flags();
int create_nonblocking_socket(int type, int proto);
void configure_accepted_socket(int fd, int timeout_ms);
bool bind_udp_socket(const std::string &host, uint16_t port, bool allow_broadcast, int &fd_out,
                     uint16_t &bound_port_out, std::string *error);
bool bind_tcp_listen_socket(const std::string &host, uint16_t preferred_port, int &fd_out,
                            uint16_t &bound_port_out, std::string *error);

#if XC_ENABLE_COMPANION_SENDER
inline bool is_cancelled(const ports::CompanionPort::CancelCheck &cancelled) {
    return cancelled && cancelled();
}
bool connect_tcp_nonblocking(const std::string &host, uint16_t port, int timeout_ms,
                             ScopedFd &sock_out,
                             const ports::CompanionPort::CancelCheck &cancelled);
bool send_all_nonblocking(int fd, const std::string &data, int64_t deadline_ms,
                          const ports::CompanionPort::CancelCheck &cancelled);
bool recv_line_nonblocking(int fd, std::string &inbuf, int64_t deadline_ms, std::string &line_out,
                           const ports::CompanionPort::CancelCheck &cancelled);
#endif

}  // namespace detail

// Explicit lock order (never invert; never invoke user callbacks or blocking network I/O under
// any mutex; disk I/O runs only under store_mutex_ after releasing state_mutex_):
//   1. store_mutex_ -> state_mutex_
//   2. sender_lifecycle_mutex_ -> state_mutex_
//   3. Leaf locks (never nested with other service locks):
//      main_mutex_, wake_cb_mutex_, pause_mutex_, active_wait_mutex_, ctrl_op_mutex_,
//      MainTask::mutex
struct PosixCompanionService::Impl {
    struct MainTask {
        enum class Kind {
            Status,
            PeerUnpaired,
            StateChanged,
            CheckApprovalEligible,
            IncomingPairRequest,
            PairRequestClosed,
            ControllerBindCheck,
            ControllerPresenceChanged,
        };
        Kind kind = Kind::Status;
        std::string device_id;
        std::string request_id;
        ApprovalPromptInfo approval_prompt;
        bool controller_connected = false;
        std::string controller_label;

        std::mutex mutex;
        std::condition_variable cv;
        bool completed = false;
        bool cancelled = false;
        TvStatusSnapshot status_reply;
        ApprovalEligibility approval_elig;
        ControllerBindEligibility controller_elig;

        void finish_status(TvStatusSnapshot st) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                status_reply = std::move(st);
                completed = true;
            }
            cv.notify_all();
        }
        void finish_approval_elig(ApprovalEligibility elig) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                approval_elig = elig;
                completed = true;
            }
            cv.notify_all();
        }
        void finish_controller_elig(ControllerBindEligibility elig) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                controller_elig = elig;
                completed = true;
            }
            cv.notify_all();
        }
        void finish_void() {
            {
                std::lock_guard<std::mutex> lock(mutex);
                completed = true;
            }
            cv.notify_all();
        }
        void cancel() {
            {
                std::lock_guard<std::mutex> lock(mutex);
                cancelled = true;
                completed = true;
            }
            cv.notify_all();
        }
    };

    struct TcpClient {
        int fd = -1;
        std::string peer_ip;
        std::string inbuf;
        std::string outbuf;
        size_t out_off = 0;
        int64_t last_activity_ms = 0;
        bool close_after_write = false;
    };

    ports::ClockPort &clock_;
    CompanionStore store_;
    CryptoOps crypto_;

    std::mutex store_mutex_;
    mutable std::mutex state_mutex_;
    std::string local_id_;
    CompanionReceiverState receiver_state_;
    std::vector<PairedTv> tvs_;
    ports::CompanionConfig config_;
    ports::CompanionReceiverHandler handler_;
    std::string cached_lan_ipv4_;
    int64_t cached_lan_ipv4_at_ms_ = 0;

    std::mutex main_mutex_;
    std::deque<std::shared_ptr<MainTask>> main_queue_;
    std::atomic<bool> main_pending_{false};

    std::mutex wake_cb_mutex_;
    std::condition_variable wake_cb_done_;
    int wake_cb_inflight_ = 0;
    std::function<void()> wake_cb_;

    std::mutex pause_mutex_;
    std::condition_variable pause_cv_;
    bool pause_requested_ = false;
    bool pause_applied_ = false;

    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> persist_pending_{false};
    std::atomic<uint16_t> bound_tcp_port_{0};
    std::atomic<uint16_t> bound_udp_port_{0};
    uint16_t resume_tcp_port_ = 0;
    uint16_t resume_udp_port_ = 0;

    int wake_fd_ = -1;
    sockaddr_in wake_addr_{};
    int udp_fd_ = -1;
    int tcp_listen_fd_ = -1;
    std::thread worker_;

    // Receiver-side wireless phone controller state (worker-owned when worker_active_ == true,
    // so the 60-100 Hz UDP verification hot path takes zero mutex locks and zero heap allocations).
    CompanionControllerBindState controller_bind_;
    ports::CompanionPort::ControllerInputCallback worker_controller_cb_;
    std::mutex active_wait_mutex_;
    std::weak_ptr<MainTask> active_wait_task_;
    std::mutex ctrl_op_mutex_;
    std::condition_variable ctrl_op_cv_;
    std::atomic<bool> ctrl_op_pending_{false};
    bool worker_active_ = false;
    uint32_t ctrl_op_req_seq_ = 0;
    uint32_t ctrl_op_done_seq_ = 0;
    bool pending_cb_update_ = false;
    ports::CompanionPort::ControllerInputCallback pending_controller_cb_;
    bool pending_unbind_all_ = false;
    std::vector<std::string> pending_unbind_devices_;

#if XC_ENABLE_COMPANION_SENDER
    // Sender-side wireless phone controller UDP state (off UI thread).
    std::mutex sender_lifecycle_mutex_;
    std::atomic<bool> sender_active_{false};
    std::atomic<bool> sender_stopping_{false};
    std::atomic<bool> sender_fast_unbind_{true};
    std::atomic<uint32_t> sender_wake_users_{0x80000000u};
    detail::AtomicCompanionPad tx_pad_;
    int sender_udp_fd_ = -1;
    int sender_wake_fd_ = -1;
    sockaddr_in sender_wake_addr_{};
    sockaddr_in sender_target_addr_{};
    std::string sender_tv_id_;
    uint32_t sender_bind_id_ = 0;
    int sender_keepalive_ms_ = static_cast<int>(kControllerKeepaliveMs);
    std::array<uint8_t, kKeyBytes> sender_key_{};
    std::thread sender_thread_;
#endif

    // Lifecycle, state persistence, and main-thread dispatch (companion_service_lifecycle.cpp).
    Impl(ports::StoragePort &storage, ports::ClockPort &clock);
    ~Impl();
    void ensure_local_id_locked();
    void load_persisted_state_locked();
    bool persist_current_state();
    std::string display_host_locked() const;
    void refresh_cached_lan_ipv4(bool force);
    void wake_worker();
    void drain_wake_socket();
    void invoke_wake_callback();
    void set_wake_callback(std::function<void()> cb);
    std::shared_ptr<MainTask> enqueue_main(std::shared_ptr<MainTask> task);
    void cancel_all_main_tasks();
    void poll_main();
    void notify_active_wait_task();
    bool wait_for_main_task(const std::shared_ptr<MainTask> &task, int timeout_ms);
    bool start_receiver(const ports::CompanionConfig &config,
                        ports::CompanionReceiverHandler handler, std::string *error);
    void stop();
    void set_paused(bool want_paused);
    PairingSessionInfo open_pairing(bool rotate);
    void close_pairing();
    PairingSessionInfo pairing_info() const;
    ApprovalPromptInfo pending_approval_info() const;
    bool approve_pair_request(const std::string &request_id);
    bool decline_pair_request(const std::string &request_id);
    void cancel_pending_approval();
    std::vector<PairedPeer> paired_peers() const;
    std::vector<PairedTv> paired_tvs() const;
    bool unpair_peer(const std::string &device_id);
    bool forget_tv(const std::string &tv_id);
    void wipe_all();

    // Receiver server loop and TCP/UDP dispatch (companion_rpc_server.cpp).
    void close_listener_sockets(std::vector<TcpClient> &clients);
    bool open_listener_sockets(std::string *error);
    std::string handle_tcp_line(const std::string &line, const std::string &peer_ip,
                                bool &close_after);
    void flush_client_output(TcpClient &client, bool &drop);
    void drain_client_lines(TcpClient &client, bool &drop);
    void worker_loop();

    // Receiver-side & sender-side wireless phone controller UDP (companion_udp_controller.cpp).
    void post_controller_presence(bool connected, const std::string &label);
    void tick_controller_bind_at(int64_t now_ms);
    void clear_active_controller_bind(bool notify_presence);
    void service_controller_control_ops();
    void set_controller_input_callback(ports::CompanionPort::ControllerInputCallback cb);
    void request_controller_unbind_sync(bool all, const std::string &device_id = {});

#if XC_ENABLE_COMPANION_SENDER
    // Pairing & discovery client (companion_pairing_client.cpp).
    std::vector<DiscoveredTv> discover_tvs(int timeout_ms, const std::string &target_host,
                                           uint16_t target_udp_port,
                                           const ports::CompanionPort::CancelCheck &cancelled);
    Result<PairedTv> pair_with_tv(const std::string &host, uint16_t tcp_port,
                                  const std::string &pin, const std::string &expected_fp,
                                  const std::string &device_label, int timeout_ms,
                                  const ports::CompanionPort::CancelCheck &cancelled);
    void upsert_paired_tv_and_persist(const PairedTv &tv);
    Result<PairedTv> request_pair_approval(
        const std::string &host, uint16_t tcp_port, const std::string &device_label,
        const ports::CompanionPort::ApprovalPendingCallback &on_pending, int timeout_ms,
        const ports::CompanionPort::CancelCheck &cancelled,
        const ports::CompanionPort::CancelCheck &fast_shutdown);

    // Authenticated RPC client (companion_rpc_client.cpp).
    Result<DecodedMessage> tcp_exchange_single(
        const std::string &host, uint16_t tcp_port, const std::string &wire_line, int timeout_ms,
        const ports::CompanionPort::CancelCheck &cancelled);
    void send_tcp_oneway(const std::string &host, uint16_t tcp_port, const std::string &wire_line,
                         int timeout_ms, const ports::CompanionPort::CancelCheck &abort_check);
    Result<DecodedMessage> send_signed_command(
        const std::string &tv_id, MessageType type, uint32_t bind_id, int timeout_ms,
        const ports::CompanionPort::CancelCheck &cancelled);
    Result<TvStatusSnapshot> query_status(const std::string &tv_id, int timeout_ms,
                                          const ports::CompanionPort::CancelCheck &cancelled);
    Result<void> send_unpair(const std::string &tv_id, int timeout_ms,
                             const ports::CompanionPort::CancelCheck &cancelled);
    Result<ControllerBindReply> bind_controller(
        const std::string &tv_id, int timeout_ms,
        const ports::CompanionPort::CancelCheck &cancelled);
    Result<void> unbind_controller(const std::string &tv_id, uint32_t bind_id, int timeout_ms,
                                   const ports::CompanionPort::CancelCheck &cancelled);

    // Sender-side UDP controller loop (companion_udp_controller.cpp).
    void sender_loop();
    void stop_controller_sender_locked(bool send_fast_unbind);
    void stop_controller_sender_if_target(const std::string &tv_id, bool send_fast_unbind);
    bool start_controller_sender(const std::string &tv_id, const ControllerBindReply &bind);
    void update_controller_input(const GamepadState &state);
    void stop_controller_sender(bool send_fast_unbind);
#else
    void stop_controller_sender_if_target(const std::string &, bool);
    void stop_controller_sender(bool);
#endif
};

}  // namespace xs::companion
