#include "posix_companion_service.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "companion_crypto.hpp"
#include "companion_lan_addrs.hpp"
#include "companion_store.hpp"
#include "companion_wire.hpp"
#include "application/companion_protocol.hpp"
#include "ports/log_port.hpp"

#ifndef XC_ENABLE_COMPANION_SENDER
#define XC_ENABLE_COMPANION_SENDER 1
#endif

namespace xs::companion {
namespace {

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

int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int send_flags() {
#ifdef MSG_NOSIGNAL
    return MSG_NOSIGNAL;
#else
    return 0;
#endif
}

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

int create_nonblocking_socket(int type, int proto) {
    int flags = type | SOCK_NONBLOCK;
#if !defined(__EMSCRIPTEN__) && defined(SOCK_CLOEXEC)
    flags |= SOCK_CLOEXEC;
#endif
    return ::socket(AF_INET, flags, proto);
}

void configure_accepted_socket(int fd, int timeout_ms) {
    const int clamped = std::max(100, timeout_ms);
    timeval tv{};
    tv.tv_sec = clamped / 1000;
    tv.tv_usec = (clamped % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#if !defined(__EMSCRIPTEN__)
    const int fd_flags = ::fcntl(fd, F_GETFD, 0);
    if (fd_flags >= 0) ::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC);
    const int fl = ::fcntl(fd, F_GETFL, 0);
    if (fl >= 0) ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
#endif
}

bool parse_bind_address(const std::string &host, in_addr &out) {
    if (host.empty()) {
        out.s_addr = htonl(INADDR_ANY);
        return true;
    }
    return ::inet_pton(AF_INET, host.c_str(), &out) == 1;
}

bool query_bound_port(int fd, uint16_t &port_out) {
    sockaddr_in sin{};
    socklen_t len = sizeof(sin);
    if (::getsockname(fd, reinterpret_cast<sockaddr *>(&sin), &len) != 0) return false;
    port_out = ntohs(sin.sin_port);
    return port_out != 0;
}

bool bind_udp_socket(const std::string &host, uint16_t port, bool allow_broadcast, int &fd_out,
                     uint16_t &bound_port_out, std::string *error) {
    fd_out = -1;
    bound_port_out = 0;
    ScopedFd sock(create_nonblocking_socket(SOCK_DGRAM, IPPROTO_UDP));
    if (!sock.valid()) {
        if (error) *error = std::string("udp socket: ") + std::strerror(errno);
        return false;
    }
    int yes = 1;
    ::setsockopt(sock.fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    if (allow_broadcast) {
        ::setsockopt(sock.fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (!parse_bind_address(host, addr.sin_addr)) {
        if (error) *error = "invalid bind_host";
        return false;
    }
    if (::bind(sock.fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
        if (error) *error = std::string("udp bind: ") + std::strerror(errno);
        return false;
    }
    if (!query_bound_port(sock.fd, bound_port_out)) {
        if (error) *error = "udp getsockname failed";
        return false;
    }
    fd_out = sock.release();
    return true;
}

bool bind_tcp_listen_socket(const std::string &host, uint16_t preferred_port, int &fd_out,
                            uint16_t &bound_port_out, std::string *error) {
    fd_out = -1;
    bound_port_out = 0;
    in_addr bind_ip{};
    if (!parse_bind_address(host, bind_ip)) {
        if (error) *error = "invalid bind_host";
        return false;
    }

    auto try_bind = [&](uint16_t port) -> int {
        ScopedFd sock(create_nonblocking_socket(SOCK_STREAM, IPPROTO_TCP));
        if (!sock.valid()) return -1;
        int yes = 1;
        ::setsockopt(sock.fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr = bind_ip;
        addr.sin_port = htons(port);
        if (::bind(sock.fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
            return -1;
        }
        if (::listen(sock.fd, 8) != 0) return -1;
        return sock.release();
    };

    int fd = try_bind(preferred_port);
    if (fd < 0 && preferred_port != 0 && errno == EADDRINUSE) {
        fd = try_bind(0);
    }
    if (fd < 0) {
        if (error) *error = std::string("tcp bind/listen: ") + std::strerror(errno);
        return false;
    }
    if (!query_bound_port(fd, bound_port_out)) {
        ::close(fd);
        if (error) *error = "tcp getsockname failed";
        return false;
    }
    fd_out = fd;
    return true;
}

#if XC_ENABLE_COMPANION_SENDER
bool is_cancelled(const ports::CompanionPort::CancelCheck &cancelled) {
    return cancelled && cancelled();
}

bool connect_tcp_nonblocking(const std::string &host, uint16_t port, int timeout_ms,
                             ScopedFd &sock_out,
                             const ports::CompanionPort::CancelCheck &cancelled) {
    sock_out.reset();
    if (is_cancelled(cancelled)) return false;
    if (!is_valid_ipv4(host) || port == 0) return false;
    ScopedFd sock(create_nonblocking_socket(SOCK_STREAM, IPPROTO_TCP));
    if (!sock.valid()) return false;
    configure_accepted_socket(sock.fd, timeout_ms);

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    if (::inet_pton(AF_INET, host.c_str(), &dst.sin_addr) != 1) return false;

    const int rc = ::connect(sock.fd, reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
    if (rc != 0) {
        if (errno != EINPROGRESS) return false;
        const int64_t deadline = steady_now_ms() + std::max(1, timeout_ms);
        while (true) {
            if (is_cancelled(cancelled)) return false;
            const int64_t rem = deadline - steady_now_ms();
            if (rem <= 0) return false;
            pollfd pfd{sock.fd, POLLOUT, 0};
            const int pr = ::poll(&pfd, 1, static_cast<int>(std::min<int64_t>(rem, 25)));
            if (pr < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (pr == 0) continue;
            if (!(pfd.revents & (POLLOUT | POLLERR | POLLHUP))) return false;
            break;
        }
        int so_err = 0;
        socklen_t err_len = sizeof(so_err);
        if (::getsockopt(sock.fd, SOL_SOCKET, SO_ERROR, &so_err, &err_len) != 0 || so_err != 0) {
            return false;
        }
    }
    sock_out = std::move(sock);
    return true;
}

bool send_all_nonblocking(int fd, const std::string &data, int64_t deadline_ms,
                          const ports::CompanionPort::CancelCheck &cancelled) {
    size_t off = 0;
    while (off < data.size()) {
        if (is_cancelled(cancelled)) return false;
        const int64_t rem = deadline_ms - steady_now_ms();
        if (rem <= 0) return false;
        pollfd pfd{fd, POLLOUT, 0};
        const int pr = ::poll(&pfd, 1, static_cast<int>(std::min<int64_t>(rem, 25)));
        if (pr < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pr == 0) continue;
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
        const ssize_t n = ::send(fd, data.data() + off, data.size() - off, send_flags());
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return false;
        }
        if (n == 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

bool recv_line_nonblocking(int fd, std::string &inbuf, int64_t deadline_ms, std::string &line_out,
                           const ports::CompanionPort::CancelCheck &cancelled) {
    while (true) {
        const LineStatus st = take_ndjson_line(inbuf, kMaxTcpFrameBytes, line_out);
        if (st == LineStatus::Line) return true;
        if (st == LineStatus::TooLarge || st == LineStatus::InvalidChars) return false;
        if (is_cancelled(cancelled)) return false;

        const int64_t rem = deadline_ms - steady_now_ms();
        if (rem <= 0) return false;
        pollfd pfd{fd, POLLIN, 0};
        const int pr = ::poll(&pfd, 1, static_cast<int>(std::min<int64_t>(rem, 25)));
        if (pr < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pr == 0) continue;
        char buf[2048];
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return false;
        }
        if (n == 0) return false;
        inbuf.append(buf, static_cast<size_t>(n));
        if (inbuf.size() > kMaxTcpFrameBytes + 2) return false;
    }
}
#endif

}  // namespace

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

    // Lock order: store_mutex_ -> state_mutex_. Never acquire store_mutex_ while holding state_mutex_.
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
    AtomicCompanionPad tx_pad_;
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

    Impl(ports::StoragePort &storage, ports::ClockPort &clock)
        : clock_(clock), store_(storage), crypto_(openssl_crypto_ops()) {
        load_persisted_state_locked();
    }

    ~Impl() {
        stop_controller_sender(true);
        stop();
        {
            std::lock_guard<std::mutex> lock(ctrl_op_mutex_);
            (void)controller_bind_.clear(crypto_);
            worker_controller_cb_ = {};
        }
        std::lock_guard<std::mutex> lock(state_mutex_);
        for (auto &tv : tvs_) cleanse_string(crypto_, tv.shared_secret_hex);
        tvs_.clear();
        receiver_state_.wipe_all(crypto_);
    }

    void ensure_local_id_locked() {
        if (!is_valid_id(local_id_)) {
            local_id_ = generate_random_hex(crypto_, kIdHexLen / 2);
        }
    }

    void load_persisted_state_locked() {
        bool valid = false;
        CompanionStoreData data = store_.load(&valid);
        if (valid) {
            if (is_valid_id(data.local_id)) local_id_ = data.local_id;
            receiver_state_.load_store_data(data);
            tvs_ = std::move(data.tvs);
        }
        cleanse_store_data(data);
        ensure_local_id_locked();
        receiver_state_.configure(local_id_, config_.tv_label, config_.capabilities);
    }

    // Serializes disk persistence without holding state_mutex_ across open/write/fsync/rename.
    bool persist_current_state() {
        std::lock_guard<std::mutex> store_lock(store_mutex_);
        CompanionStoreData data;
        {
            std::lock_guard<std::mutex> state_lock(state_mutex_);
            ensure_local_id_locked();
            data = receiver_state_.export_store_data();
            data.local_id = local_id_;
            data.tvs = tvs_;
        }
        const bool ok = store_.save(data);
        cleanse_store_data(data);
        return ok;
    }

    std::string display_host_locked() const {
        if (!config_.bind_host.empty() && is_valid_ipv4(config_.bind_host)) {
            return config_.bind_host;
        }
        return cached_lan_ipv4_;
    }

    // Probes primary LAN IPv4 outside state_mutex_ with a bounded cache TTL.
    void refresh_cached_lan_ipv4(bool force) {
        const int64_t now = steady_now_ms();
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!config_.bind_host.empty() && is_valid_ipv4(config_.bind_host)) {
                cached_lan_ipv4_ = config_.bind_host;
                cached_lan_ipv4_at_ms_ = now;
                return;
            }
            if (!force && !cached_lan_ipv4_.empty() &&
                now - cached_lan_ipv4_at_ms_ < kLanIpCacheTtlMs) {
                return;
            }
        }
        std::string detected = select_primary_lan_ipv4();
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            cached_lan_ipv4_ = std::move(detected);
            cached_lan_ipv4_at_ms_ = steady_now_ms();
        }
    }

    void wake_worker() {
        if (wake_fd_ < 0) return;
        const uint8_t b = 1;
        (void)::sendto(wake_fd_, &b, 1, send_flags(),
                       reinterpret_cast<const sockaddr *>(&wake_addr_), sizeof(wake_addr_));
    }

    void drain_wake_socket() {
        if (wake_fd_ < 0) return;
        uint8_t buf[64];
        while (::recvfrom(wake_fd_, buf, sizeof(buf), 0, nullptr, nullptr) > 0) {
        }
    }

    void invoke_wake_callback() {
        std::function<void()> cb;
        {
            std::lock_guard<std::mutex> lock(wake_cb_mutex_);
            cb = wake_cb_;
            if (!cb) return;
            ++wake_cb_inflight_;
        }
        try {
            cb();
        } catch (...) {
        }
        {
            std::lock_guard<std::mutex> lock(wake_cb_mutex_);
            if (--wake_cb_inflight_ == 0) wake_cb_done_.notify_all();
        }
    }

    void set_wake_callback(std::function<void()> cb) {
        std::unique_lock<std::mutex> lock(wake_cb_mutex_);
        wake_cb_done_.wait(lock, [this] { return wake_cb_inflight_ == 0; });
        wake_cb_ = std::move(cb);
    }

    std::shared_ptr<MainTask> enqueue_main(std::shared_ptr<MainTask> task) {
        bool queued = false;
        {
            std::lock_guard<std::mutex> lock(main_mutex_);
            if (main_queue_.size() >= kMaxMainQueue) {
                task->cancel();
                return task;
            }
            main_queue_.push_back(task);
            main_pending_.store(true, std::memory_order_release);
            queued = true;
        }
        if (queued) invoke_wake_callback();
        return task;
    }

    void cancel_all_main_tasks() {
        std::deque<std::shared_ptr<MainTask>> pending;
        {
            std::lock_guard<std::mutex> lock(main_mutex_);
            pending.swap(main_queue_);
            main_pending_.store(false, std::memory_order_release);
        }
        for (auto &task : pending) task->cancel();
    }

    void poll_main() {
        if (!main_pending_.load(std::memory_order_acquire)) return;
        std::deque<std::shared_ptr<MainTask>> batch;
        {
            std::lock_guard<std::mutex> lock(main_mutex_);
            batch.swap(main_queue_);
            main_pending_.store(false, std::memory_order_release);
        }
        ports::CompanionReceiverHandler handler_copy;
        std::string tv_id_copy;
        std::string tv_label_copy;
        uint32_t caps_copy = caps::kController;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            handler_copy = handler_;
            tv_id_copy = receiver_state_.tv_id();
            tv_label_copy = receiver_state_.label();
            caps_copy = receiver_state_.capabilities();
        }
        for (auto &task : batch) {
            try {
                switch (task->kind) {
                    case MainTask::Kind::Status: {
                        TvStatusSnapshot st;
                        if (handler_copy.get_status) {
                            st = handler_copy.get_status();
                        }
                        if (!is_valid_id(st.tv_id)) st.tv_id = tv_id_copy;
                        if (st.label.empty()) st.label = tv_label_copy;
                        if (st.caps == 0) st.caps = caps_copy;
                        task->finish_status(std::move(st));
                        break;
                    }
                    case MainTask::Kind::PeerUnpaired:
                        if (handler_copy.on_peer_unpaired) {
                            handler_copy.on_peer_unpaired(task->device_id);
                        }
                        task->finish_void();
                        break;
                    case MainTask::Kind::StateChanged:
                        if (handler_copy.on_state_changed) {
                            handler_copy.on_state_changed();
                        }
                        task->finish_void();
                        break;
                    case MainTask::Kind::CheckApprovalEligible: {
                        ApprovalEligibility elig;
                        if (handler_copy.check_approval_eligible) {
                            elig = handler_copy.check_approval_eligible();
                        } else if (handler_copy.get_status) {
                            const TvStatusSnapshot st = handler_copy.get_status();
                            elig.receiver_enabled = true;
                            elig.signed_in = st.signed_in;
                            elig.tv_busy = st.busy || st.active_session;
                        }
                        task->finish_approval_elig(elig);
                        break;
                    }
                    case MainTask::Kind::IncomingPairRequest:
                        if (handler_copy.on_incoming_pair_request) {
                            handler_copy.on_incoming_pair_request(task->approval_prompt);
                        }
                        task->finish_void();
                        break;
                    case MainTask::Kind::PairRequestClosed:
                        if (handler_copy.on_pair_request_closed) {
                            handler_copy.on_pair_request_closed(task->request_id);
                        }
                        task->finish_void();
                        break;
                    case MainTask::Kind::ControllerBindCheck: {
                        ControllerBindEligibility elig;
                        if (handler_copy.check_controller_bind_eligible) {
                            elig = handler_copy.check_controller_bind_eligible();
                        } else if (handler_copy.get_status) {
                            const TvStatusSnapshot st = handler_copy.get_status();
                            elig.receiver_enabled = true;
                            elig.signed_in = st.signed_in;
                            elig.has_free_slot = true;
                        }
                        task->finish_controller_elig(elig);
                        break;
                    }
                    case MainTask::Kind::ControllerPresenceChanged:
                        if (handler_copy.on_controller_presence_changed) {
                            handler_copy.on_controller_presence_changed(task->controller_connected,
                                                                        task->controller_label);
                        }
                        task->finish_void();
                        break;
                }
            } catch (...) {
                task->cancel();
            }
        }
    }

    void close_listener_sockets(std::vector<TcpClient> &clients) {
        for (auto &c : clients) {
            if (c.fd >= 0) ::close(c.fd);
        }
        clients.clear();
        if (tcp_listen_fd_ >= 0) {
            ::close(tcp_listen_fd_);
            tcp_listen_fd_ = -1;
        }
        if (udp_fd_ >= 0) {
            ::close(udp_fd_);
            udp_fd_ = -1;
        }
    }

    bool open_listener_sockets(std::string *error) {
        ports::CompanionConfig cfg;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            cfg = config_;
        }

        const uint16_t want_udp = cfg.udp_port != 0 ? cfg.udp_port : resume_udp_port_;
        const uint16_t want_tcp = cfg.tcp_port != 0 ? cfg.tcp_port : resume_tcp_port_;

        int ufd = -1;
        uint16_t uport = 0;
        if (!bind_udp_socket(cfg.bind_host, want_udp, true, ufd, uport, error)) {
            if (want_udp != 0 && cfg.udp_port == 0) {
                if (!bind_udp_socket(cfg.bind_host, 0, true, ufd, uport, error)) return false;
            } else {
                return false;
            }
        }

        int tfd = -1;
        uint16_t tport = 0;
        if (!bind_tcp_listen_socket(cfg.bind_host, want_tcp, tfd, tport, error)) {
            if (want_tcp != 0 && cfg.tcp_port == 0) {
                if (!bind_tcp_listen_socket(cfg.bind_host, 0, tfd, tport, error)) {
                    ::close(ufd);
                    return false;
                }
            } else {
                ::close(ufd);
                return false;
            }
        }

        udp_fd_ = ufd;
        tcp_listen_fd_ = tfd;
        resume_udp_port_ = uport;
        resume_tcp_port_ = tport;
        bound_udp_port_.store(uport, std::memory_order_release);
        bound_tcp_port_.store(tport, std::memory_order_release);
        return true;
    }

    void notify_active_wait_task() {
        std::shared_ptr<MainTask> task;
        {
            std::lock_guard<std::mutex> lock(active_wait_mutex_);
            task = active_wait_task_.lock();
        }
        if (task) {
            {
                std::lock_guard<std::mutex> tlock(task->mutex);
            }
            task->cv.notify_all();
        }
    }

    // Waits on a main-thread task while still servicing controller control ops promptly so main-
    // thread unpair_peer() / set_controller_input_callback() / wipe_all() never stall 1500 ms.
    bool wait_for_main_task(const std::shared_ptr<MainTask> &task, int timeout_ms) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeout_ms));
        {
            std::lock_guard<std::mutex> lock(active_wait_mutex_);
            active_wait_task_ = task;
        }
        bool ok = false;
        while (true) {
            if (ctrl_op_pending_.exchange(false, std::memory_order_acq_rel)) {
                service_controller_control_ops();
            }
            std::unique_lock<std::mutex> lock(task->mutex);
            if (task->completed) {
                ok = !task->cancelled;
                break;
            }
            if (stopping_.load(std::memory_order_acquire) ||
                paused_.load(std::memory_order_acquire)) {
                break;
            }
            if (ctrl_op_pending_.load(std::memory_order_acquire)) {
                continue;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) break;
            const auto remain =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
            task->cv.wait_for(lock, std::min(remain, std::chrono::milliseconds(25)));
        }
        {
            std::lock_guard<std::mutex> lock(active_wait_mutex_);
            active_wait_task_.reset();
        }
        return ok;
    }

    void post_controller_presence(bool connected, const std::string &label) {
        auto note = std::make_shared<MainTask>();
        note->kind = MainTask::Kind::ControllerPresenceChanged;
        note->controller_connected = connected;
        note->controller_label = label;
        enqueue_main(std::move(note));
    }

    void tick_controller_bind_at(int64_t now_ms) {
        if (!controller_bind_.active()) return;
        const ControllerTickResult ctrl_tick = controller_bind_.tick(crypto_, now_ms);
        if (ctrl_tick.action == ControllerTickAction::DeadmanNeutralize) {
            if (worker_controller_cb_) {
                worker_controller_cb_(GamepadState{}, true, controller_bind_.device_label());
            }
        } else if (ctrl_tick.action == ControllerTickAction::AutoUnbind) {
            if (worker_controller_cb_) {
                worker_controller_cb_(GamepadState{}, false, ctrl_tick.device_label);
            }
            post_controller_presence(false, ctrl_tick.device_label);
        }
    }

    void clear_active_controller_bind(bool notify_presence) {
        std::string label;
        if (controller_bind_.clear(crypto_, &label)) {
            if (worker_controller_cb_) {
                worker_controller_cb_(GamepadState{}, false, label);
            }
            if (notify_presence) {
                post_controller_presence(false, label);
            }
        }
    }

    void service_controller_control_ops() {
        bool do_cb = false;
        ports::CompanionPort::ControllerInputCallback next_cb;
        bool do_unbind_all = false;
        std::vector<std::string> unbind_devices;
        uint32_t batch_seq = 0;
        {
            std::lock_guard<std::mutex> lock(ctrl_op_mutex_);
            batch_seq = ctrl_op_req_seq_;
            do_cb = pending_cb_update_;
            if (do_cb) {
                next_cb = std::move(pending_controller_cb_);
                pending_cb_update_ = false;
            }
            do_unbind_all = pending_unbind_all_;
            pending_unbind_all_ = false;
            unbind_devices.swap(pending_unbind_devices_);
        }
        if (do_unbind_all) {
            clear_active_controller_bind(true);
        } else if (!unbind_devices.empty() && controller_bind_.active()) {
            for (const auto &dev : unbind_devices) {
                if (controller_bind_.device_id() == dev) {
                    clear_active_controller_bind(true);
                    break;
                }
            }
        }
        if (do_cb) {
            worker_controller_cb_ = std::move(next_cb);
        }
        {
            std::lock_guard<std::mutex> lock(ctrl_op_mutex_);
            ctrl_op_done_seq_ = batch_seq;
        }
        ctrl_op_cv_.notify_all();
    }

    void set_controller_input_callback(ports::CompanionPort::ControllerInputCallback cb) {
        std::unique_lock<std::mutex> lock(ctrl_op_mutex_);
        if (!worker_active_) {
            worker_controller_cb_ = std::move(cb);
            return;
        }
        pending_cb_update_ = true;
        pending_controller_cb_ = std::move(cb);
        const uint32_t target = ++ctrl_op_req_seq_;
        ctrl_op_pending_.store(true, std::memory_order_release);
        lock.unlock();
        wake_worker();
        notify_active_wait_task();
        lock.lock();
        ctrl_op_cv_.wait(lock, [this, target] {
            return !worker_active_ || ctrl_op_done_seq_ >= target;
        });
    }

    void request_controller_unbind_sync(bool all, const std::string &device_id = {}) {
        std::unique_lock<std::mutex> lock(ctrl_op_mutex_);
        if (!worker_active_) {
            if (all) {
                (void)controller_bind_.clear(crypto_);
            } else if (!device_id.empty() && controller_bind_.device_id() == device_id) {
                (void)controller_bind_.clear(crypto_);
            }
            return;
        }
        if (all) {
            pending_unbind_all_ = true;
        } else if (!device_id.empty()) {
            pending_unbind_devices_.push_back(device_id);
        }
        const uint32_t target = ++ctrl_op_req_seq_;
        ctrl_op_pending_.store(true, std::memory_order_release);
        lock.unlock();
        wake_worker();
        notify_active_wait_task();
        lock.lock();
        ctrl_op_cv_.wait(lock, [this, target] {
            return !worker_active_ || ctrl_op_done_seq_ >= target;
        });
    }

    bool start_receiver(const ports::CompanionConfig &config,
                        ports::CompanionReceiverHandler handler, std::string *error) {
        if (running_.load(std::memory_order_acquire)) stop();

        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            config_ = config;
            if (config_.client_idle_timeout_ms <= 0) {
                config_.client_idle_timeout_ms = kClientIdleTimeoutMs;
            }
            if (config_.main_dispatch_timeout_ms <= 0) {
                config_.main_dispatch_timeout_ms = 1500;
            }
            handler_ = std::move(handler);
            ensure_local_id_locked();
            receiver_state_.configure(local_id_, config_.tv_label, config_.capabilities);
        }

        resume_udp_port_ = 0;
        resume_tcp_port_ = 0;
        bound_udp_port_.store(0, std::memory_order_release);
        bound_tcp_port_.store(0, std::memory_order_release);
        refresh_cached_lan_ipv4(true);

        // Internal socket-only wake channel (127.0.0.1:0 UDP; compatible with Tizen SOCKFS poll).
        uint16_t wake_port = 0;
        if (!bind_udp_socket("127.0.0.1", 0, false, wake_fd_, wake_port, error)) {
            return false;
        }
        wake_addr_ = {};
        wake_addr_.sin_family = AF_INET;
        wake_addr_.sin_port = htons(wake_port);
        ::inet_pton(AF_INET, "127.0.0.1", &wake_addr_.sin_addr);

        if (!open_listener_sockets(error)) {
            ::close(wake_fd_);
            wake_fd_ = -1;
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(pause_mutex_);
            pause_requested_ = false;
            pause_applied_ = false;
        }
        paused_.store(false, std::memory_order_release);
        stopping_.store(false, std::memory_order_release);
        running_.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(ctrl_op_mutex_);
            worker_active_ = true;
        }

        try {
            worker_ = std::thread([this] { worker_loop(); });
        } catch (const std::exception &e) {
            {
                std::lock_guard<std::mutex> lock(ctrl_op_mutex_);
                worker_active_ = false;
            }
            ctrl_op_cv_.notify_all();
            running_.store(false, std::memory_order_release);
            std::vector<TcpClient> empty;
            close_listener_sockets(empty);
            ::close(wake_fd_);
            wake_fd_ = -1;
            if (error) *error = std::string("companion worker thread: ") + e.what();
            return false;
        }
        return true;
    }

    void stop() {
        const bool was_running = running_.exchange(false, std::memory_order_acq_rel);
        stopping_.store(true, std::memory_order_release);
        cancel_all_main_tasks();
        {
            std::lock_guard<std::mutex> lock(pause_mutex_);
        }
        pause_cv_.notify_all();
        if (was_running) wake_worker();
        if (worker_.joinable()) worker_.join();
        if (persist_pending_.exchange(false, std::memory_order_acq_rel)) {
            persist_current_state();
        }

        std::vector<TcpClient> empty;
        close_listener_sockets(empty);
        if (wake_fd_ >= 0) {
            ::close(wake_fd_);
            wake_fd_ = -1;
        }
        cancel_all_main_tasks();
        paused_.store(false, std::memory_order_release);
        bound_tcp_port_.store(0, std::memory_order_release);
        bound_udp_port_.store(0, std::memory_order_release);
    }

    void set_paused(bool want_paused) {
        if (want_paused) {
            close_pairing();
            cancel_pending_approval();
        }
        if (!running_.load(std::memory_order_acquire)) {
            paused_.store(want_paused, std::memory_order_release);
            return;
        }
        if (want_paused) {
            paused_.store(true, std::memory_order_release);
            cancel_all_main_tasks();
        }
        std::unique_lock<std::mutex> lock(pause_mutex_);
        pause_requested_ = want_paused;
        paused_.store(want_paused, std::memory_order_release);
        wake_worker();
        pause_cv_.wait(lock, [this, want_paused] {
            return stopping_.load(std::memory_order_acquire) ||
                   !running_.load(std::memory_order_acquire) ||
                   pause_applied_ == want_paused;
        });
    }

    PairingSessionInfo open_pairing(bool rotate) {
        refresh_cached_lan_ipv4(true);
        std::lock_guard<std::mutex> lock(state_mutex_);
        ensure_local_id_locked();
        receiver_state_.configure(local_id_, config_.tv_label, config_.capabilities);
        const std::string host = display_host_locked();
        const uint16_t port = bound_tcp_port_.load(std::memory_order_acquire);
        return receiver_state_.open_pairing(crypto_, clock_.monotonic_ms(), host, port, rotate);
    }

    void close_pairing() {
        std::lock_guard<std::mutex> lock(state_mutex_);
        receiver_state_.close_pairing(crypto_);
    }

    PairingSessionInfo pairing_info() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        const std::string host = display_host_locked();
        const uint16_t port = bound_tcp_port_.load(std::memory_order_acquire);
        return receiver_state_.pairing_info(clock_.monotonic_ms(), host, port);
    }

    ApprovalPromptInfo pending_approval_info() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return receiver_state_.pending_approval_info(clock_.monotonic_ms());
    }

    bool approve_pair_request(const std::string &request_id) {
        ApprovalDecisionResult res;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            res = receiver_state_.approve_pending_approval(
                crypto_, request_id, clock_.monotonic_ms(),
                static_cast<int64_t>(clock_.unix_seconds()));
        }
        if (res.store_dirty) {
            // Defer disk persistence onto the companion worker so UI Allow never blocks on I/O.
            if (running_.load(std::memory_order_acquire)) {
                persist_pending_.store(true, std::memory_order_release);
                wake_worker();
            } else {
                persist_current_state();
            }
        }
        return res.ok;
    }

    bool decline_pair_request(const std::string &request_id) {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return receiver_state_.decline_pending_approval(crypto_, request_id, clock_.monotonic_ms());
    }

    void cancel_pending_approval() {
        std::lock_guard<std::mutex> lock(state_mutex_);
        (void)receiver_state_.cancel_pending_approval(crypto_, clock_.monotonic_ms());
    }

    std::vector<PairedPeer> paired_peers() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return receiver_state_.paired_peers();
    }

    std::vector<PairedTv> paired_tvs() const {
        std::lock_guard<std::mutex> lock(state_mutex_);
        return tvs_;
    }

    bool unpair_peer(const std::string &device_id) {
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!receiver_state_.unpair_peer(crypto_, device_id)) return false;
        }
        request_controller_unbind_sync(false, device_id);
        persist_current_state();
        return true;
    }

    bool forget_tv(const std::string &tv_id) {
        stop_controller_sender_if_target(tv_id, true);
        bool removed = false;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            for (auto it = tvs_.begin(); it != tvs_.end(); ++it) {
                if (it->tv_id == tv_id) {
                    cleanse_string(crypto_, it->shared_secret_hex);
                    tvs_.erase(it);
                    removed = true;
                    break;
                }
            }
        }
        if (removed) persist_current_state();
        return removed;
    }

    void wipe_all() {
        stop_controller_sender(true);
        cancel_all_main_tasks();
        request_controller_unbind_sync(true);
        {
            std::lock_guard<std::mutex> store_lock(store_mutex_);
            persist_pending_.store(false, std::memory_order_release);
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                for (auto &tv : tvs_) cleanse_string(crypto_, tv.shared_secret_hex);
                tvs_.clear();
                const std::string next_id = generate_random_hex(crypto_, kIdHexLen / 2);
                if (is_valid_id(next_id)) local_id_ = next_id;
                receiver_state_.wipe_all(crypto_, local_id_);
            }
            store_.wipe();
        }
        auto note = std::make_shared<MainTask>();
        note->kind = MainTask::Kind::StateChanged;
        enqueue_main(std::move(note));
    }

    std::string handle_tcp_line(const std::string &line, const std::string &peer_ip,
                                bool &close_after) {
        close_after = false;
        DecodedMessage msg;
        if (!decode_tcp_message(line, msg)) {
            close_after = true;
            return encode_error_reply({StatusCode::InvalidMessage, "invalid_message", 0});
        }
        if (msg.legacy_unsupported) {
            close_after = true;
            return encode_error_reply({StatusCode::Unsupported, "unsupported", 0});
        }

        const int64_t now_ms = clock_.monotonic_ms();
        const int64_t now_unix_s = static_cast<int64_t>(clock_.unix_seconds());

        if (msg.type == MessageType::PairApprovalRequest) {
            close_after = true;
            int retry_s = 0;
            int dispatch_timeout_ms = 1500;
            StatusCode pre_st = StatusCode::Ok;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                dispatch_timeout_ms = config_.main_dispatch_timeout_ms;
                pre_st = receiver_state_.precheck_approval_request(
                    crypto_, now_ms, msg.pair_approval_request, peer_ip, retry_s);
            }
            if (pre_st != StatusCode::Ok) {
                return encode_error_reply({pre_st, status_code_name(pre_st), retry_s});
            }

            auto elig_task = std::make_shared<MainTask>();
            elig_task->kind = MainTask::Kind::CheckApprovalEligible;
            enqueue_main(elig_task);
            if (!wait_for_main_task(elig_task, dispatch_timeout_ms)) {
                return encode_error_reply({StatusCode::Timeout, "main_dispatch_timeout", 0});
            }
            ApprovalEligibility elig;
            {
                std::lock_guard<std::mutex> lock(elig_task->mutex);
                elig = elig_task->approval_elig;
            }

            ApprovalRequestResult res;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                res = receiver_state_.handle_approval_request(
                    crypto_, clock_.monotonic_ms(), msg.pair_approval_request, peer_ip, elig);
            }
            if (res.status != StatusCode::Ok) {
                return encode_error_reply(
                    {res.status, status_code_name(res.status), res.retry_after_s});
            }
            auto notify = std::make_shared<MainTask>();
            notify->kind = MainTask::Kind::IncomingPairRequest;
            notify->approval_prompt = res.prompt;
            enqueue_main(std::move(notify));
            return encode_pair_status_reply(res.reply);
        }

        if (msg.type == MessageType::PairStatus) {
            close_after = true;
            ApprovalStatusResult res;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                res = receiver_state_.handle_approval_status(crypto_, now_ms, msg.pair_status);
            }
            if (res.status != StatusCode::Ok) {
                return encode_error_reply({res.status, status_code_name(res.status), 0});
            }
            return encode_pair_status_reply(res.reply);
        }

        if (msg.type == MessageType::PairCancel) {
            close_after = true;
            std::string cancelled_id;
            bool was_active = false;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                was_active = receiver_state_.handle_approval_cancel(
                    crypto_, now_ms, msg.pair_cancel, cancelled_id);
            }
            if (was_active) {
                auto note = std::make_shared<MainTask>();
                note->kind = MainTask::Kind::PairRequestClosed;
                note->request_id = std::move(cancelled_id);
                enqueue_main(std::move(note));
            }
            PairStatusReplyMessage reply;
            reply.version = kProtocolVersion;
            reply.status = ApprovalStatus::Cancelled;
            reply.request_id = msg.pair_cancel.request_id;
            return encode_pair_status_reply(reply);
        }

        if (msg.type == MessageType::PairRequest) {
            PairChallengeResult res;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                res = receiver_state_.handle_pair_request(crypto_, now_ms, msg.pair_request);
            }
            if (res.status != StatusCode::Ok) {
                close_after = true;
                return encode_error_reply({res.status, status_code_name(res.status), res.retry_after_s});
            }
            return encode_pair_challenge(res.challenge);
        }

        if (msg.type == MessageType::PairConfirm) {
            PairCompleteResult res;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                res = receiver_state_.handle_pair_confirm(crypto_, now_ms, now_unix_s,
                                                          msg.pair_confirm);
            }
            if (res.store_dirty) {
                persist_current_state();
                auto note = std::make_shared<MainTask>();
                note->kind = MainTask::Kind::StateChanged;
                enqueue_main(std::move(note));
            }
            close_after = true;
            if (res.status != StatusCode::Ok) {
                return encode_error_reply({res.status, status_code_name(res.status), res.retry_after_s});
            }
            return encode_pair_complete(res.complete);
        }

        const bool is_auth_cmd =
            msg.type == MessageType::Status || msg.type == MessageType::Unpair ||
            msg.type == MessageType::ControllerBind || msg.type == MessageType::ControllerUnbind ||
            is_reserved_future_type(msg.type);
        if (!is_auth_cmd) {
            close_after = true;
            return encode_error_reply({StatusCode::InvalidMessage, "unexpected_message", 0});
        }

        VerifyCommandResult verified;
        int dispatch_timeout_ms = 1500;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            dispatch_timeout_ms = config_.main_dispatch_timeout_ms;
            verified = receiver_state_.verify_command(crypto_, now_unix_s, msg.auth_envelope);
        }
        if (verified.store_dirty) persist_current_state();
        if (verified.status != StatusCode::Ok) {
            close_after = true;
            return encode_error_reply({verified.status, status_code_name(verified.status), 0});
        }

        if (msg.type == MessageType::Unpair) {
            if (controller_bind_.active() &&
                controller_bind_.device_id() == msg.auth_envelope.device_id) {
                clear_active_controller_bind(true);
            }
            auto task = std::make_shared<MainTask>();
            task->kind = MainTask::Kind::PeerUnpaired;
            task->device_id = msg.auth_envelope.device_id;
            enqueue_main(std::move(task));
            return encode_ack_reply({StatusCode::Ok, "unpaired"});
        }

        if (msg.type == MessageType::ControllerBind) {
            auto elig_task = std::make_shared<MainTask>();
            elig_task->kind = MainTask::Kind::ControllerBindCheck;
            enqueue_main(elig_task);
            if (!wait_for_main_task(elig_task, dispatch_timeout_ms)) {
                return encode_error_reply({StatusCode::Timeout, "main_dispatch_timeout", 0});
            }
            ControllerBindEligibility elig;
            {
                std::lock_guard<std::mutex> lock(elig_task->mutex);
                elig = elig_task->controller_elig;
            }
            std::string tv_id;
            std::string tv_label;
            std::string peer_label;
            std::string peer_secret;
            bool peer_found = false;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                tv_id = receiver_state_.tv_id();
                tv_label = receiver_state_.label();
                peer_found = receiver_state_.get_peer_credentials(msg.auth_envelope.device_id,
                                                                  peer_label, peer_secret);
            }
            if (!peer_found) {
                cleanse_string(crypto_, peer_secret);
                close_after = true;
                return encode_error_reply({StatusCode::Unauthorized, "unauthorized", 0});
            }
            const int64_t bind_now_ms = clock_.monotonic_ms();
            // Emit 5000 ms auto-unbind side effects before bind() eligibility checks so a
            // rejected bind after expiry never leaves a stuck present=true slot.
            tick_controller_bind_at(bind_now_ms);
            const uint16_t udp_port = bound_udp_port_.load(std::memory_order_acquire);
            const ControllerBindResult bind_res = controller_bind_.bind(
                crypto_, bind_now_ms, tv_id, tv_label, udp_port,
                msg.auth_envelope.device_id, peer_label, peer_secret, elig);
            cleanse_string(crypto_, peer_secret);
            if (bind_res.status != StatusCode::Ok) {
                close_after = true;
                const std::string detail = bind_res.reply.detail.empty()
                                               ? std::string(status_code_name(bind_res.status))
                                               : bind_res.reply.detail;
                return encode_error_reply({bind_res.status, detail, 0});
            }
            if (worker_controller_cb_) {
                worker_controller_cb_(GamepadState{}, true, controller_bind_.device_label());
            }
            if (bind_res.newly_connected) {
                post_controller_presence(true, bind_res.device_label);
            }
            return encode_controller_bind_reply(bind_res.reply);
        }

        if (msg.type == MessageType::ControllerUnbind) {
            std::string unbound_label;
            if (controller_bind_.unbind(crypto_, msg.auth_envelope.device_id,
                                        msg.auth_envelope.bind_id, &unbound_label)) {
                if (worker_controller_cb_) {
                    worker_controller_cb_(GamepadState{}, false, unbound_label);
                }
                post_controller_presence(false, unbound_label);
            }
            return encode_ack_reply({StatusCode::Ok, "unbound"});
        }

        auto task = std::make_shared<MainTask>();
        task->device_id = msg.auth_envelope.device_id;
        task->kind = MainTask::Kind::Status;

        enqueue_main(task);
        if (!wait_for_main_task(task, dispatch_timeout_ms)) {
            return encode_error_reply({StatusCode::Timeout, "main_dispatch_timeout", 0});
        }
        std::lock_guard<std::mutex> lock(task->mutex);
        return encode_status_reply(task->status_reply);
    }

    void flush_client_output(TcpClient &client, bool &drop) {
        while (client.out_off < client.outbuf.size()) {
            const ssize_t n = ::send(client.fd, client.outbuf.data() + client.out_off,
                                     client.outbuf.size() - client.out_off, send_flags());
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    if (client.out_off > 0) {
                        client.outbuf.erase(0, client.out_off);
                        client.out_off = 0;
                    }
                    return;
                }
                drop = true;
                return;
            }
            if (n == 0) {
                drop = true;
                return;
            }
            client.out_off += static_cast<size_t>(n);
            client.last_activity_ms = steady_now_ms();
        }
        client.outbuf.clear();
        client.out_off = 0;
        if (client.close_after_write) drop = true;
    }

    void drain_client_lines(TcpClient &client, bool &drop) {
        while (!drop && !client.close_after_write) {
            if (stopping_.load(std::memory_order_acquire) ||
                paused_.load(std::memory_order_acquire)) {
                break;
            }
            if (client.outbuf.size() - client.out_off >= kMaxTcpFrameBytes) {
                break;
            }
            std::string line;
            const LineStatus st = take_ndjson_line(client.inbuf, kMaxTcpFrameBytes, line);
            if (st == LineStatus::NeedMore) break;
            if (st == LineStatus::TooLarge || st == LineStatus::InvalidChars) {
                client.inbuf.clear();
                client.outbuf +=
                    encode_error_reply({StatusCode::InvalidMessage,
                                        st == LineStatus::TooLarge ? "frame_too_large"
                                                                   : "invalid_chars",
                                        0}) +
                    "\n";
                client.close_after_write = true;
                break;
            }
            bool close_after = false;
            const std::string reply = handle_tcp_line(line, client.peer_ip, close_after);
            if (!reply.empty()) {
                client.outbuf += reply;
                client.outbuf.push_back('\n');
            }
            if (close_after) {
                client.inbuf.clear();
                client.close_after_write = true;
                break;
            }
            if (client.outbuf.size() - client.out_off > kMaxClientOutbufBytes) {
                drop = true;
                break;
            }
        }
    }

    void worker_loop() {
        std::vector<TcpClient> clients;
        double discovery_tokens = static_cast<double>(kDiscoveryRateLimitPerSec);
        int64_t discovery_last_ms = steady_now_ms();

        while (!stopping_.load(std::memory_order_acquire)) {
            // Apply pause/resume transitions synchronously with set_paused().
            {
                bool want_pause = false;
                bool applied = false;
                {
                    std::lock_guard<std::mutex> lock(pause_mutex_);
                    want_pause = pause_requested_;
                    applied = pause_applied_;
                }
                if (want_pause && !applied) {
                    clear_active_controller_bind(true);
                    close_listener_sockets(clients);
                    bound_tcp_port_.store(0, std::memory_order_release);
                    bound_udp_port_.store(0, std::memory_order_release);
                    {
                        std::lock_guard<std::mutex> lock(pause_mutex_);
                        pause_applied_ = true;
                    }
                    pause_cv_.notify_all();
                } else if (!want_pause && applied) {
                    std::string err;
                    if (!open_listener_sockets(&err)) {
                        LOGW("companion", "Failed to reopen companion sockets on resume: %s",
                             err.c_str());
                        bound_tcp_port_.store(0, std::memory_order_release);
                        bound_udp_port_.store(0, std::memory_order_release);
                    } else {
                        refresh_cached_lan_ipv4(true);
                    }
                    {
                        std::lock_guard<std::mutex> lock(pause_mutex_);
                        pause_applied_ = false;
                    }
                    pause_cv_.notify_all();
                }
            }

            if (ctrl_op_pending_.exchange(false, std::memory_order_acq_rel)) {
                service_controller_control_ops();
            }

            if (persist_pending_.exchange(false, std::memory_order_acq_rel)) {
                persist_current_state();
            }

            tick_controller_bind_at(clock_.monotonic_ms());

            std::string expired_approval_id;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                expired_approval_id = receiver_state_.tick(crypto_, clock_.monotonic_ms());
            }
            if (!expired_approval_id.empty()) {
                auto note = std::make_shared<MainTask>();
                note->kind = MainTask::Kind::PairRequestClosed;
                note->request_id = std::move(expired_approval_id);
                enqueue_main(std::move(note));
            }

            int idle_timeout_ms = kClientIdleTimeoutMs;
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                idle_timeout_ms = config_.client_idle_timeout_ms;
            }

            const int64_t wall_now = steady_now_ms();
            int poll_timeout_ms = controller_bind_.active() ? 50 : 250;
            for (auto it = clients.begin(); it != clients.end();) {
                const size_t pending_out = it->outbuf.size() - it->out_off;
                const int64_t elapsed = wall_now - it->last_activity_ms;
                const bool done_closing = it->close_after_write && pending_out == 0;
                const bool out_overflow = pending_out > kMaxClientOutbufBytes;
                if (done_closing || out_overflow || elapsed >= idle_timeout_ms) {
                    ::close(it->fd);
                    it = clients.erase(it);
                } else {
                    const int64_t rem = idle_timeout_ms - elapsed;
                    if (rem < poll_timeout_ms) {
                        poll_timeout_ms = static_cast<int>(std::max<int64_t>(10, rem));
                    }
                    ++it;
                }
            }

            std::vector<pollfd> pfds;
            pfds.reserve(3 + clients.size());
            pfds.push_back({wake_fd_, POLLIN, 0});
            const size_t udp_idx = udp_fd_ >= 0 ? pfds.size() : static_cast<size_t>(-1);
            if (udp_fd_ >= 0) pfds.push_back({udp_fd_, POLLIN, 0});
            const size_t tcp_idx = tcp_listen_fd_ >= 0 ? pfds.size() : static_cast<size_t>(-1);
            if (tcp_listen_fd_ >= 0) pfds.push_back({tcp_listen_fd_, POLLIN, 0});
            const size_t clients_base = pfds.size();
            for (const auto &c : clients) {
                const size_t pending_out = c.outbuf.size() - c.out_off;
                // Backpressure & busy-spin prevention: never poll POLLIN while closing or backlogged.
                short ev = 0;
                if (c.close_after_write || pending_out > 0) {
                    ev = POLLOUT;
                } else {
                    ev = POLLIN;
                }
                pfds.push_back({c.fd, ev, 0});
            }

            const int pr = ::poll(pfds.data(), pfds.size(), poll_timeout_ms);
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pr == 0) continue;

            if (pfds[0].revents & POLLIN) drain_wake_socket();

            // UDP demux: 44-byte binary "OXCI" input hot path (zero allocs, zero mutex locks)
            // alongside rate-limited JSON discovery responder.
            if (udp_idx != static_cast<size_t>(-1) && (pfds[udp_idx].revents & POLLIN)) {
                for (int burst = 0; burst < 32; ++burst) {
                    char buf[kMaxUdpDatagramBytes + 1];
                    sockaddr_in src{};
                    socklen_t src_len = sizeof(src);
                    const ssize_t n = ::recvfrom(udp_fd_, buf, sizeof(buf), 0,
                                                 reinterpret_cast<sockaddr *>(&src), &src_len);
                    if (n <= 0) break;
                    if (static_cast<size_t>(n) > kMaxUdpDatagramBytes) continue;

                    const auto *bytes = reinterpret_cast<const uint8_t *>(buf);
                    if (is_controller_udp_packet(bytes, static_cast<size_t>(n))) {
                        std::string unbind_label;
                        const ControllerPacketResult pkt_res = controller_bind_.handle_udp_packet(
                            crypto_, clock_.monotonic_ms(), bytes, static_cast<size_t>(n),
                            &unbind_label);
                        if (pkt_res.action == ControllerPacketAction::Input) {
                            if (worker_controller_cb_) {
                                worker_controller_cb_(pkt_res.state, true,
                                                      controller_bind_.device_label());
                            }
                        } else if (pkt_res.action == ControllerPacketAction::Unbind) {
                            if (worker_controller_cb_) {
                                worker_controller_cb_(GamepadState{}, false, unbind_label);
                            }
                            post_controller_presence(false, unbind_label);
                        }
                        continue;
                    }

                    DecodedMessage msg;
                    if (!decode_udp_message(std::string_view(buf, static_cast<size_t>(n)), msg) ||
                        msg.type != MessageType::Discover) {
                        continue;
                    }

                    const int64_t now_bucket = steady_now_ms();
                    const int64_t dt = std::max<int64_t>(0, now_bucket - discovery_last_ms);
                    discovery_last_ms = now_bucket;
                    discovery_tokens = std::min(
                        static_cast<double>(kDiscoveryRateLimitPerSec),
                        discovery_tokens +
                            (static_cast<double>(dt) * kDiscoveryRateLimitPerSec) / 1000.0);
                    if (discovery_tokens < 1.0) continue;
                    discovery_tokens -= 1.0;

                    DiscoverReplyMessage reply;
                    {
                        std::lock_guard<std::mutex> lock(state_mutex_);
                        reply.version = kProtocolVersion;
                        reply.tv_id = receiver_state_.tv_id();
                        reply.label = receiver_state_.label();
                        reply.tcp_port = bound_tcp_port_.load(std::memory_order_acquire);
                        reply.caps = receiver_state_.capabilities();
                        reply.pairing_open = receiver_state_.is_pairing_open(clock_.monotonic_ms());
                    }
                    const std::string wire = encode_discover_reply(reply);
                    if (!wire.empty() && reply.tcp_port != 0) {
                        (void)::sendto(udp_fd_, wire.data(), wire.size(), send_flags(),
                                       reinterpret_cast<const sockaddr *>(&src), src_len);
                    }
                }
            }

            // Accept new TCP connections (strictly bounded at kMaxConcurrentClients = 4).
            if (tcp_idx != static_cast<size_t>(-1) && (pfds[tcp_idx].revents & POLLIN)) {
                for (int acc = 0; acc < 8; ++acc) {
                    sockaddr_in peer_addr{};
                    socklen_t peer_len = sizeof(peer_addr);
                    const int cfd = ::accept(
                        tcp_listen_fd_, reinterpret_cast<sockaddr *>(&peer_addr), &peer_len);
                    if (cfd < 0) break;
                    configure_accepted_socket(cfd, idle_timeout_ms);
                    if (clients.size() >= kMaxConcurrentClients) {
                        const std::string busy =
                            encode_error_reply({StatusCode::Busy, "too_many_clients", 1}) + "\n";
                        (void)::send(cfd, busy.data(), busy.size(), send_flags());
                        ::close(cfd);
                        continue;
                    }
                    TcpClient c;
                    c.fd = cfd;
                    char ip_buf[INET_ADDRSTRLEN] = {};
                    if (::inet_ntop(AF_INET, &peer_addr.sin_addr, ip_buf, sizeof(ip_buf))) {
                        c.peer_ip = ip_buf;
                    }
                    c.last_activity_ms = steady_now_ms();
                    clients.push_back(std::move(c));
                }
            }

            // Service active TCP clients.
            std::vector<int> dead_fds;
            for (size_t i = 0; i < clients.size(); ++i) {
                const size_t p_idx = clients_base + i;
                if (p_idx >= pfds.size()) break;
                const short revents = pfds[p_idx].revents;
                if (revents == 0) continue;

                TcpClient &client = clients[i];
                bool drop = false;
                if (revents & (POLLERR | POLLNVAL)) {
                    drop = true;
                }
                if (!drop && (revents & POLLOUT) && client.out_off < client.outbuf.size()) {
                    flush_client_output(client, drop);
                }
                if (!drop && client.close_after_write) {
                    if (client.out_off >= client.outbuf.size() || (revents & POLLHUP)) {
                        drop = true;
                    }
                }
                if (!drop && !client.close_after_write && client.out_off >= client.outbuf.size()) {
                    if (!client.inbuf.empty()) {
                        drain_client_lines(client, drop);
                    }
                    if (!drop && !client.close_after_write &&
                        client.out_off >= client.outbuf.size() && (revents & (POLLIN | POLLHUP))) {
                        char buf[2048];
                        const ssize_t n = ::recv(client.fd, buf, sizeof(buf), 0);
                        if (n < 0) {
                            if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                                drop = true;
                            }
                        } else if (n == 0) {
                            drop = true;
                        } else {
                            client.last_activity_ms = steady_now_ms();
                            client.inbuf.append(buf, static_cast<size_t>(n));
                            drain_client_lines(client, drop);
                        }
                    }
                }
                if (!drop && client.out_off < client.outbuf.size()) {
                    flush_client_output(client, drop);
                }
                // Drain remaining buffered lines in bounded steps when output flushed cleanly.
                for (int extra = 0; extra < 3 && !drop && !client.close_after_write &&
                                    client.out_off >= client.outbuf.size() &&
                                    !client.inbuf.empty();
                     ++extra) {
                    const size_t before_in = client.inbuf.size();
                    drain_client_lines(client, drop);
                    if (!drop && client.out_off < client.outbuf.size()) {
                        flush_client_output(client, drop);
                    }
                    if (client.inbuf.size() == before_in) break;
                }
                if (!drop && client.outbuf.size() - client.out_off > kMaxClientOutbufBytes) {
                    drop = true;
                }
                if (!drop && client.close_after_write && client.out_off >= client.outbuf.size()) {
                    drop = true;
                }
                if (drop) dead_fds.push_back(client.fd);
            }

            if (!dead_fds.empty()) {
                for (int fd : dead_fds) {
                    auto it = std::find_if(clients.begin(), clients.end(),
                                           [fd](const TcpClient &c) { return c.fd == fd; });
                    if (it != clients.end()) {
                        ::close(it->fd);
                        clients.erase(it);
                    }
                }
            }
        }

        clear_active_controller_bind(false);
        close_listener_sockets(clients);
        {
            std::lock_guard<std::mutex> lock(ctrl_op_mutex_);
            if (pending_cb_update_) {
                worker_controller_cb_ = std::move(pending_controller_cb_);
                pending_cb_update_ = false;
            }
            pending_unbind_all_ = false;
            pending_unbind_devices_.clear();
            worker_active_ = false;
            ctrl_op_done_seq_ = ctrl_op_req_seq_;
        }
        ctrl_op_cv_.notify_all();
        {
            std::lock_guard<std::mutex> lock(pause_mutex_);
            running_.store(false, std::memory_order_release);
            bound_tcp_port_.store(0, std::memory_order_release);
            bound_udp_port_.store(0, std::memory_order_release);
        }
        pause_cv_.notify_all();
    }

#if XC_ENABLE_COMPANION_SENDER
    std::vector<DiscoveredTv> discover_tvs(int timeout_ms, const std::string &target_host,
                                           uint16_t target_udp_port,
                                           const ports::CompanionPort::CancelCheck &cancelled) {
        const int clamped_timeout = std::clamp(timeout_ms, 100, 10000);
        if (target_udp_port == 0 || is_cancelled(cancelled)) return {};

        int raw_fd = -1;
        uint16_t local_port = 0;
        const std::string bind_ip = target_host == "127.0.0.1" ? "127.0.0.1" : "";
        if (!bind_udp_socket(bind_ip, 0, true, raw_fd, local_port, nullptr)) return {};
        ScopedFd sock(raw_fd);

        std::vector<std::string> targets;
        if (!target_host.empty()) {
            if (!is_valid_ipv4(target_host)) return {};
            targets.push_back(target_host);
        } else {
            targets = discovery_broadcast_targets();
        }

        const std::string probe = encode_discover();
        if (probe.empty()) return {};

        auto send_probe = [&]() {
            for (const auto &ip : targets) {
                sockaddr_in dst{};
                dst.sin_family = AF_INET;
                dst.sin_port = htons(target_udp_port);
                if (::inet_pton(AF_INET, ip.c_str(), &dst.sin_addr) != 1) continue;
                (void)::sendto(sock.fd, probe.data(), probe.size(), send_flags(),
                               reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
            }
        };

        DiscoveryTable table;
        const int64_t start_wall = steady_now_ms();
        const int64_t deadline = start_wall + clamped_timeout;
        const int64_t retry1 = start_wall + std::min(400, clamped_timeout / 3);
        const int64_t retry2 = start_wall + std::min(900, (clamped_timeout * 2) / 3);
        bool sent1 = retry1 <= start_wall + 50;
        bool sent2 = retry2 <= retry1 + 50;

        send_probe();

        while (true) {
            if (is_cancelled(cancelled)) break;
            const int64_t now_wall = steady_now_ms();
            if (now_wall >= deadline) break;
            if (!sent1 && now_wall >= retry1) {
                send_probe();
                sent1 = true;
            }
            if (!sent2 && now_wall >= retry2) {
                send_probe();
                sent2 = true;
            }

            const int wait_ms = static_cast<int>(std::min<int64_t>(25, deadline - now_wall));
            pollfd pfd{sock.fd, POLLIN, 0};
            const int pr = ::poll(&pfd, 1, std::max(1, wait_ms));
            if (pr <= 0) continue;
            if (!(pfd.revents & POLLIN)) continue;

            for (int r = 0; r < 16; ++r) {
                char buf[kMaxUdpDatagramBytes + 1];
                sockaddr_in src{};
                socklen_t src_len = sizeof(src);
                const ssize_t n = ::recvfrom(sock.fd, buf, sizeof(buf), 0,
                                             reinterpret_cast<sockaddr *>(&src), &src_len);
                if (n <= 0) break;
                if (static_cast<size_t>(n) > kMaxUdpDatagramBytes) continue;

                DecodedMessage msg;
                if (!decode_udp_message(std::string_view(buf, static_cast<size_t>(n)), msg) ||
                    msg.type != MessageType::DiscoverReply) {
                    continue;
                }
                char ip_buf[INET_ADDRSTRLEN] = {};
                if (!::inet_ntop(AF_INET, &src.sin_addr, ip_buf, sizeof(ip_buf))) continue;
                table.observe(msg.discover_reply, ip_buf, clock_.monotonic_ms());
            }
        }

        if (is_cancelled(cancelled)) return {};
        table.prune(clock_.monotonic_ms());
        const std::vector<DiscoveredTv> found = table.entries();
        bool store_dirty = false;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            for (const auto &d : found) {
                for (auto &tv : tvs_) {
                    if (tv.tv_id != d.tv_id) continue;
                    const std::string clean_label = sanitize_label(d.label, tv.label);
                    if (tv.last_host != d.host || tv.tcp_port != d.tcp_port ||
                        tv.label != clean_label || tv.caps != d.caps) {
                        tv.last_host = d.host;
                        tv.tcp_port = d.tcp_port;
                        tv.label = clean_label;
                        tv.caps = d.caps;
                        store_dirty = true;
                    }
                    break;
                }
            }
        }
        if (store_dirty) persist_current_state();
        return found;
    }

    Result<PairedTv> pair_with_tv(const std::string &host, uint16_t tcp_port,
                                  const std::string &pin, const std::string &expected_fp,
                                  const std::string &device_label, int timeout_ms,
                                  const ports::CompanionPort::CancelCheck &cancelled) {
        if (is_cancelled(cancelled)) {
            return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
        }
        if (!is_valid_ipv4(host) || tcp_port == 0 || !is_valid_pin(pin)) {
            return Result<PairedTv>::failure({"invalid_message", "companion.invalid_pairing_input"});
        }
        if (!expected_fp.empty() && !is_valid_fingerprint(expected_fp)) {
            return Result<PairedTv>::failure(
                {"fingerprint_mismatch", "companion.fingerprint_mismatch"});
        }

        std::string my_id;
        std::string my_label;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            ensure_local_id_locked();
            my_id = local_id_;
            my_label = device_label.empty() ? config_.device_label : device_label;
        }

        KeyPair phone_kp{};
        PairRequestMessage req_msg;
        if (!build_pair_request(crypto_, my_id, my_label, phone_kp, req_msg)) {
            return Result<PairedTv>::failure({"internal_error", "companion.crypto_failed"});
        }
        auto cleanup_kp = [&]() {
            openssl_cleanse(phone_kp.priv.data(), phone_kp.priv.size());
        };

        const int clamped_timeout = std::clamp(timeout_ms, 200, 15000);
        const int64_t deadline = steady_now_ms() + clamped_timeout;

        ScopedFd sock;
        if (!connect_tcp_nonblocking(host, tcp_port, clamped_timeout, sock, cancelled)) {
            cleanup_kp();
            if (is_cancelled(cancelled)) {
                return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<PairedTv>::failure({"network_error", "companion.tv_unreachable"});
        }

        const std::string req_wire = encode_pair_request(req_msg) + "\n";
        if (!send_all_nonblocking(sock.fd, req_wire, deadline, cancelled)) {
            cleanup_kp();
            if (is_cancelled(cancelled)) {
                return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<PairedTv>::failure({"network_error", "companion.send_failed"});
        }

        std::string inbuf;
        std::string line;
        if (!recv_line_nonblocking(sock.fd, inbuf, deadline, line, cancelled)) {
            cleanup_kp();
            if (is_cancelled(cancelled)) {
                return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<PairedTv>::failure({"timeout", "companion.timeout"});
        }

        DecodedMessage ch_decoded;
        if (!decode_tcp_message(line, ch_decoded)) {
            cleanup_kp();
            return Result<PairedTv>::failure({"invalid_message", "companion.invalid_reply"});
        }
        if (ch_decoded.type == MessageType::Error) {
            cleanup_kp();
            const char *code = status_code_name(ch_decoded.error_reply.code);
            return Result<PairedTv>::failure({code, std::string("companion.") + code});
        }
        if (ch_decoded.type != MessageType::PairChallenge) {
            cleanup_kp();
            return Result<PairedTv>::failure({"invalid_message", "companion.unexpected_reply"});
        }

        PairConfirmMessage confirm_msg;
        std::array<uint8_t, kKeyBytes> pair_key{};
        StatusCode confirm_err = StatusCode::Ok;
        if (!build_pair_confirm(crypto_, phone_kp, my_id, req_msg.nonce_p, pin, expected_fp,
                                ch_decoded.pair_challenge, confirm_msg, pair_key, confirm_err)) {
            openssl_cleanse(pair_key.data(), pair_key.size());
            cleanup_kp();
            const char *code = status_code_name(confirm_err);
            return Result<PairedTv>::failure({code, std::string("companion.") + code});
        }

        const std::string confirm_wire = encode_pair_confirm(confirm_msg) + "\n";
        if (!send_all_nonblocking(sock.fd, confirm_wire, deadline, cancelled)) {
            openssl_cleanse(pair_key.data(), pair_key.size());
            cleanup_kp();
            if (is_cancelled(cancelled)) {
                return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<PairedTv>::failure({"network_error", "companion.send_failed"});
        }

        if (!recv_line_nonblocking(sock.fd, inbuf, deadline, line, cancelled)) {
            openssl_cleanse(pair_key.data(), pair_key.size());
            cleanup_kp();
            if (is_cancelled(cancelled)) {
                return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<PairedTv>::failure({"timeout", "companion.timeout"});
        }

        DecodedMessage comp_decoded;
        if (!decode_tcp_message(line, comp_decoded)) {
            openssl_cleanse(pair_key.data(), pair_key.size());
            cleanup_kp();
            return Result<PairedTv>::failure({"invalid_message", "companion.invalid_reply"});
        }
        if (comp_decoded.type == MessageType::Error) {
            openssl_cleanse(pair_key.data(), pair_key.size());
            cleanup_kp();
            const char *code = status_code_name(comp_decoded.error_reply.code);
            return Result<PairedTv>::failure({code, std::string("companion.") + code});
        }
        if (comp_decoded.type != MessageType::PairComplete) {
            openssl_cleanse(pair_key.data(), pair_key.size());
            cleanup_kp();
            return Result<PairedTv>::failure({"invalid_message", "companion.unexpected_reply"});
        }

        std::string shared_secret_hex;
        const bool verified = verify_pair_complete(
            crypto_, phone_kp, my_id, req_msg.nonce_p, ch_decoded.pair_challenge, pair_key,
            comp_decoded.pair_complete, shared_secret_hex);
        openssl_cleanse(pair_key.data(), pair_key.size());
        cleanup_kp();
        if (!verified) {
            cleanse_string(crypto_, shared_secret_hex);
            return Result<PairedTv>::failure({"auth_failed", "companion.tv_proof_invalid"});
        }

        PairedTv tv;
        tv.tv_id = ch_decoded.pair_challenge.tv_id;
        tv.label = sanitize_label(ch_decoded.pair_challenge.label, "OpenXCloud TV");
        tv.last_host = host;
        tv.tcp_port = tcp_port;
        tv.caps = comp_decoded.pair_complete.caps;
        tv.shared_secret_hex = std::move(shared_secret_hex);
        tv.next_seq = 1;
        tv.paired_at_s = std::max<int64_t>(0, static_cast<int64_t>(clock_.unix_seconds()));

        upsert_paired_tv_and_persist(tv);
        return tv;
    }

    void upsert_paired_tv_and_persist(const PairedTv &tv) {
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            bool replaced = false;
            for (auto &existing : tvs_) {
                if (existing.tv_id == tv.tv_id) {
                    cleanse_string(crypto_, existing.shared_secret_hex);
                    existing = tv;
                    replaced = true;
                    break;
                }
            }
            if (!replaced) {
                if (tvs_.size() >= kMaxPairedDevices) {
                    auto oldest = std::min_element(
                        tvs_.begin(), tvs_.end(),
                        [](const PairedTv &a, const PairedTv &b) {
                            return a.paired_at_s < b.paired_at_s;
                        });
                    cleanse_string(crypto_, oldest->shared_secret_hex);
                    tvs_.erase(oldest);
                }
                tvs_.push_back(tv);
            }
        }
        persist_current_state();
    }

    Result<DecodedMessage> tcp_exchange_single(
        const std::string &host, uint16_t tcp_port, const std::string &wire_line, int timeout_ms,
        const ports::CompanionPort::CancelCheck &cancelled) {
        if (is_cancelled(cancelled)) {
            return Result<DecodedMessage>::failure({"cancelled", "companion.cancelled"});
        }
        const int clamped_timeout = std::clamp(timeout_ms, 100, 15000);
        const int64_t deadline = steady_now_ms() + clamped_timeout;
        ScopedFd sock;
        if (!connect_tcp_nonblocking(host, tcp_port, clamped_timeout, sock, cancelled)) {
            if (is_cancelled(cancelled)) {
                return Result<DecodedMessage>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<DecodedMessage>::failure({"network_error", "companion.tv_unreachable"});
        }
        if (!send_all_nonblocking(sock.fd, wire_line + "\n", deadline, cancelled)) {
            if (is_cancelled(cancelled)) {
                return Result<DecodedMessage>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<DecodedMessage>::failure({"network_error", "companion.send_failed"});
        }
        std::string inbuf;
        std::string line;
        if (!recv_line_nonblocking(sock.fd, inbuf, deadline, line, cancelled)) {
            if (is_cancelled(cancelled)) {
                return Result<DecodedMessage>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<DecodedMessage>::failure({"timeout", "companion.timeout"});
        }
        DecodedMessage decoded;
        if (!decode_tcp_message(line, decoded)) {
            return Result<DecodedMessage>::failure({"invalid_message", "companion.invalid_reply"});
        }
        return decoded;
    }

    void send_tcp_oneway(const std::string &host, uint16_t tcp_port, const std::string &wire_line,
                         int timeout_ms, const ports::CompanionPort::CancelCheck &abort_check) {
        if (is_cancelled(abort_check)) return;
        const int clamped_timeout = std::clamp(timeout_ms, 10, 500);
        const int64_t deadline = steady_now_ms() + clamped_timeout;
        ScopedFd sock;
        if (!connect_tcp_nonblocking(host, tcp_port, clamped_timeout, sock, abort_check)) return;
        (void)send_all_nonblocking(sock.fd, wire_line + "\n", deadline, abort_check);
    }

    Result<PairedTv> request_pair_approval(
        const std::string &host, uint16_t tcp_port, const std::string &device_label,
        const ports::CompanionPort::ApprovalPendingCallback &on_pending, int timeout_ms,
        const ports::CompanionPort::CancelCheck &cancelled,
        const ports::CompanionPort::CancelCheck &fast_shutdown) {
        if (is_cancelled(cancelled) || is_cancelled(fast_shutdown)) {
            return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
        }
        if (!is_valid_ipv4(host) || tcp_port == 0) {
            return Result<PairedTv>::failure({"invalid_message", "companion.invalid_pairing_input"});
        }

        std::string my_id;
        std::string my_label;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            ensure_local_id_locked();
            my_id = local_id_;
            my_label = device_label.empty() ? config_.device_label : device_label;
        }

        KeyPair phone_kp{};
        PairApprovalRequestMessage req_msg;
        if (!build_approval_pair_request(crypto_, my_id, my_label, phone_kp, req_msg)) {
            return Result<PairedTv>::failure({"internal_error", "companion.crypto_failed"});
        }

        auto combined_cancel = [&]() {
            return is_cancelled(cancelled) || is_cancelled(fast_shutdown);
        };

        const std::string req_wire = encode_pair_approval_request(req_msg);
        auto init_res = tcp_exchange_single(host, tcp_port, req_wire, 3000, combined_cancel);
        if (!init_res) {
            openssl_cleanse(phone_kp.priv.data(), phone_kp.priv.size());
            return Result<PairedTv>::failure(init_res.error());
        }
        if (init_res->type == MessageType::Error) {
            openssl_cleanse(phone_kp.priv.data(), phone_kp.priv.size());
            const char *code = status_code_name(init_res->error_reply.code);
            std::string key = std::string("companion.") + code;
            if (init_res->error_reply.retry_after_s > 0) {
                key += ":" + std::to_string(init_res->error_reply.retry_after_s);
            }
            return Result<PairedTv>::failure({code, std::move(key)});
        }
        if (init_res->type != MessageType::PairStatusReply ||
            init_res->pair_status_reply.status != ApprovalStatus::Pending ||
            init_res->pair_status_reply.request_id != req_msg.request_id) {
            openssl_cleanse(phone_kp.priv.data(), phone_kp.priv.size());
            return Result<PairedTv>::failure({"invalid_message", "companion.unexpected_reply"});
        }

        const PairStatusReplyMessage &init_reply = init_res->pair_status_reply;
        std::string match_code;
        std::array<uint8_t, kKeyBytes> pair_key{};
        const bool session_ok = compute_approval_client_session(
            crypto_, phone_kp, init_reply.tv_id, my_id, req_msg.request_id, init_reply.pk_t,
            match_code, pair_key);
        openssl_cleanse(phone_kp.priv.data(), phone_kp.priv.size());
        if (!session_ok) {
            openssl_cleanse(pair_key.data(), pair_key.size());
            return Result<PairedTv>::failure({"auth_failed", "companion.auth_failed"});
        }

        const std::string tv_id = init_reply.tv_id;
        const std::string tv_label = sanitize_label(init_reply.label, "OpenXCloud TV");
        const std::string pk_t = init_reply.pk_t;
        int last_expires_s = init_reply.expires_in_s;

        if (on_pending) {
            on_pending({tv_id, tv_label, req_msg.request_id, match_code, last_expires_s});
        }

        auto send_best_effort_cancel = [&]() {
            // Skip network cancel on app shutdown so teardown always finishes in <= 50 ms even
            // against a blackholed TV IP; on UI cancel use a tight <= 120 ms connect+send only.
            if (is_cancelled(fast_shutdown)) return;
            PairCancelMessage cancel_msg;
            cancel_msg.version = kProtocolVersion;
            cancel_msg.request_id = req_msg.request_id;
            cancel_msg.peer_id = my_id;
            const std::string cancel_wire = encode_pair_cancel(cancel_msg);
            send_tcp_oneway(host, tcp_port, cancel_wire, 120, fast_shutdown);
        };

        const int clamped_total = std::clamp(timeout_ms, 1000, 45000);
        const int64_t deadline = steady_now_ms() + clamped_total;
        PairStatusMessage poll_msg;
        poll_msg.version = kProtocolVersion;
        poll_msg.request_id = req_msg.request_id;
        poll_msg.peer_id = my_id;
        const std::string poll_wire = encode_pair_status(poll_msg);

        while (true) {
            // Sleep ~400 ms in 25 ms cancellable chunks so Back/Cancel/shutdown abort promptly.
            for (int step = 0; step < 16; ++step) {
                if (combined_cancel()) {
                    send_best_effort_cancel();
                    openssl_cleanse(pair_key.data(), pair_key.size());
                    return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
                }
                if (steady_now_ms() >= deadline) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            const int64_t rem_ms = deadline - steady_now_ms();
            if (rem_ms <= 0) break;

            const int rpc_timeout = static_cast<int>(std::min<int64_t>(2000, rem_ms));
            auto st_res =
                tcp_exchange_single(host, tcp_port, poll_wire, rpc_timeout, combined_cancel);
            if (!st_res) {
                if (combined_cancel()) {
                    send_best_effort_cancel();
                    openssl_cleanse(pair_key.data(), pair_key.size());
                    return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
                }
                openssl_cleanse(pair_key.data(), pair_key.size());
                return Result<PairedTv>::failure(st_res.error());
            }
            if (st_res->type == MessageType::Error) {
                openssl_cleanse(pair_key.data(), pair_key.size());
                const char *code = status_code_name(st_res->error_reply.code);
                return Result<PairedTv>::failure({code, std::string("companion.") + code});
            }
            if (st_res->type != MessageType::PairStatusReply ||
                st_res->pair_status_reply.request_id != req_msg.request_id) {
                openssl_cleanse(pair_key.data(), pair_key.size());
                return Result<PairedTv>::failure({"invalid_message", "companion.unexpected_reply"});
            }

            const PairStatusReplyMessage &st = st_res->pair_status_reply;
            if (st.status == ApprovalStatus::Pending) {
                if (on_pending && st.expires_in_s != last_expires_s) {
                    last_expires_s = st.expires_in_s;
                    on_pending({tv_id, tv_label, req_msg.request_id, match_code, last_expires_s});
                }
                continue;
            }
            if (st.status == ApprovalStatus::Approved) {
                std::string shared_secret_hex;
                const bool verified = verify_approval_server_proof(
                    crypto_, pair_key, tv_id, my_id, req_msg.request_id, pk_t, req_msg.pk_p,
                    st.tv_proof, shared_secret_hex);
                openssl_cleanse(pair_key.data(), pair_key.size());
                if (!verified || st.tv_id != tv_id) {
                    cleanse_string(crypto_, shared_secret_hex);
                    return Result<PairedTv>::failure({"auth_failed", "companion.tv_proof_invalid"});
                }
                PairedTv tv;
                tv.tv_id = tv_id;
                tv.label = sanitize_label(st.label.empty() ? tv_label : st.label, "OpenXCloud TV");
                tv.last_host = host;
                tv.tcp_port = tcp_port;
                tv.caps = st.caps;
                tv.shared_secret_hex = std::move(shared_secret_hex);
                tv.next_seq = 1;
                tv.paired_at_s =
                    std::max<int64_t>(0, static_cast<int64_t>(clock_.unix_seconds()));
                upsert_paired_tv_and_persist(tv);
                return tv;
            }
            openssl_cleanse(pair_key.data(), pair_key.size());
            if (st.status == ApprovalStatus::Declined) {
                return Result<PairedTv>::failure({"declined", "companion.declined"});
            }
            if (st.status == ApprovalStatus::Cancelled) {
                return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<PairedTv>::failure({"expired", "companion.expired"});
        }

        send_best_effort_cancel();
        openssl_cleanse(pair_key.data(), pair_key.size());
        return Result<PairedTv>::failure({"expired", "companion.expired"});
    }

    Result<DecodedMessage> send_signed_command(
        const std::string &tv_id, MessageType type, uint32_t bind_id, int timeout_ms,
        const ports::CompanionPort::CancelCheck &cancelled) {
        if (is_cancelled(cancelled)) {
            return Result<DecodedMessage>::failure({"cancelled", "companion.cancelled"});
        }
        std::string host;
        uint16_t port = 0;
        std::string secret_hex;
        std::string my_id;
        uint64_t seq = 0;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            ensure_local_id_locked();
            my_id = local_id_;
            auto it = std::find_if(tvs_.begin(), tvs_.end(),
                                   [&](const PairedTv &t) { return t.tv_id == tv_id; });
            if (it == tvs_.end()) {
                return Result<DecodedMessage>::failure(
                    {"unauthorized", "companion.tv_not_paired"});
            }
            host = it->last_host;
            port = it->tcp_port;
            secret_hex = it->shared_secret_hex;
            seq = std::max<uint64_t>(1, it->next_seq);
            it->next_seq = seq + 1;
        }
        persist_current_state();

        AuthEnvelope env;
        env.version = kProtocolVersion;
        env.type = type;
        env.device_id = my_id;
        env.ts = static_cast<int64_t>(clock_.unix_seconds());
        env.seq = seq;
        env.nonce = generate_random_hex(crypto_, kNonceHexLen / 2);
        env.bind_id = bind_id;
        const bool signed_ok = sign_envelope(crypto_, secret_hex, env);
        cleanse_string(crypto_, secret_hex);
        if (!signed_ok) {
            return Result<DecodedMessage>::failure({"internal_error", "companion.sign_failed"});
        }

        const std::string wire = encode_auth_envelope(env);
        if (wire.empty()) {
            return Result<DecodedMessage>::failure({"invalid_message", "companion.encode_failed"});
        }

        const int clamped_timeout = std::clamp(timeout_ms, 200, 15000);
        const int64_t deadline = steady_now_ms() + clamped_timeout;
        ScopedFd sock;
        if (!connect_tcp_nonblocking(host, port, clamped_timeout, sock, cancelled)) {
            if (is_cancelled(cancelled)) {
                return Result<DecodedMessage>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<DecodedMessage>::failure({"network_error", "companion.tv_unreachable"});
        }
        if (!send_all_nonblocking(sock.fd, wire + "\n", deadline, cancelled)) {
            if (is_cancelled(cancelled)) {
                return Result<DecodedMessage>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<DecodedMessage>::failure({"network_error", "companion.send_failed"});
        }

        std::string inbuf;
        std::string line;
        if (!recv_line_nonblocking(sock.fd, inbuf, deadline, line, cancelled)) {
            if (is_cancelled(cancelled)) {
                return Result<DecodedMessage>::failure({"cancelled", "companion.cancelled"});
            }
            return Result<DecodedMessage>::failure({"timeout", "companion.timeout"});
        }
        DecodedMessage decoded;
        if (!decode_tcp_message(line, decoded)) {
            return Result<DecodedMessage>::failure({"invalid_message", "companion.invalid_reply"});
        }
        return decoded;
    }

    Result<TvStatusSnapshot> query_status(const std::string &tv_id, int timeout_ms,
                                          const ports::CompanionPort::CancelCheck &cancelled) {
        auto res = send_signed_command(tv_id, MessageType::Status, 0u, timeout_ms, cancelled);
        if (!res) return Result<TvStatusSnapshot>::failure(res.error());
        if (res->type == MessageType::Error) {
            const char *code = status_code_name(res->error_reply.code);
            return Result<TvStatusSnapshot>::failure({code, std::string("companion.") + code});
        }
        if (res->type == MessageType::StatusReply) return res->status_reply;
        return Result<TvStatusSnapshot>::failure({"invalid_message", "companion.unexpected_reply"});
    }

    Result<void> send_unpair(const std::string &tv_id, int timeout_ms,
                             const ports::CompanionPort::CancelCheck &cancelled) {
        auto res = send_signed_command(tv_id, MessageType::Unpair, 0u, timeout_ms, cancelled);
        if (!is_cancelled(cancelled)) {
            stop_controller_sender_if_target(tv_id, !res.ok());
            forget_tv(tv_id);
        }
        if (!res) return Result<void>::failure(res.error());
        if (res->type == MessageType::Error) {
            const char *code = status_code_name(res->error_reply.code);
            return Result<void>::failure({code, std::string("companion.") + code});
        }
        return Result<void>{};
    }

    Result<ControllerBindReply> bind_controller(
        const std::string &tv_id, int timeout_ms,
        const ports::CompanionPort::CancelCheck &cancelled) {
        auto res =
            send_signed_command(tv_id, MessageType::ControllerBind, 0u, timeout_ms, cancelled);
        if (!res) return Result<ControllerBindReply>::failure(res.error());
        if (res->type == MessageType::Error) {
            if (res->error_reply.code == StatusCode::Busy &&
                res->error_reply.detail == "slots_full") {
                return Result<ControllerBindReply>::failure({"slots_full", "companion.slots_full"});
            }
            const char *code = status_code_name(res->error_reply.code);
            return Result<ControllerBindReply>::failure({code, std::string("companion.") + code});
        }
        if (res->type == MessageType::ControllerBindReply) {
            if (res->controller_bind_reply.code != StatusCode::Ok) {
                if (res->controller_bind_reply.code == StatusCode::Busy &&
                    res->controller_bind_reply.detail == "slots_full") {
                    return Result<ControllerBindReply>::failure(
                        {"slots_full", "companion.slots_full"});
                }
                const char *code = status_code_name(res->controller_bind_reply.code);
                return Result<ControllerBindReply>::failure(
                    {code, std::string("companion.") + code});
            }
            return res->controller_bind_reply;
        }
        return Result<ControllerBindReply>::failure(
            {"invalid_message", "companion.unexpected_reply"});
    }

    Result<void> unbind_controller(const std::string &tv_id, uint32_t bind_id, int timeout_ms,
                                   const ports::CompanionPort::CancelCheck &cancelled) {
        auto res =
            send_signed_command(tv_id, MessageType::ControllerUnbind, bind_id, timeout_ms, cancelled);
        if (!res) return Result<void>::failure(res.error());
        if (res->type == MessageType::Error) {
            const char *code = status_code_name(res->error_reply.code);
            return Result<void>::failure({code, std::string("companion.") + code});
        }
        return Result<void>{};
    }

    void sender_loop() {
        uint32_t tx_seq = 0;
        uint32_t last_sent_rev = 0;
        int64_t last_send_ms = 0;
        std::array<uint8_t, kControllerPacketBytes> pkt_buf{};

        auto send_packet = [&](const GamepadState &state, uint8_t flags) {
            ControllerInputPacket pkt;
            pkt.version = kControllerWireVersion;
            pkt.flags = flags;
            pkt.reserved = 0;
            pkt.bind_id = sender_bind_id_;
            pkt.seq = ++tx_seq;
            pkt.state = state;
            if (pack_controller_packet(crypto_, sender_key_, pkt, pkt_buf)) {
                (void)::sendto(sender_udp_fd_, pkt_buf.data(), pkt_buf.size(), send_flags(),
                               reinterpret_cast<const sockaddr *>(&sender_target_addr_),
                               sizeof(sender_target_addr_));
            }
        };

        while (!sender_stopping_.load(std::memory_order_acquire)) {
            GamepadState current{};
            bool present = false;
            uint32_t rev = 0;
            tx_pad_.load(current, present, rev);
            const int64_t now_ms = steady_now_ms();
            if (last_send_ms == 0 || rev != last_sent_rev) {
                send_packet(current, 0u);
                last_sent_rev = rev;
                last_send_ms = now_ms;
            } else if (now_ms - last_send_ms >= sender_keepalive_ms_) {
                send_packet(current, kControllerFlagKeepalive);
                last_send_ms = now_ms;
            }

            if (sender_stopping_.load(std::memory_order_acquire)) break;
            const int64_t elapsed = steady_now_ms() - last_send_ms;
            const int wait_ms = static_cast<int>(
                std::clamp<int64_t>(sender_keepalive_ms_ - elapsed, 1, sender_keepalive_ms_));
            pollfd pfd{sender_wake_fd_, POLLIN, 0};
            const int pr = ::poll(&pfd, 1, wait_ms);
            if (pr > 0 && (pfd.revents & POLLIN)) {
                uint8_t drain_buf[64];
                while (::recvfrom(sender_wake_fd_, drain_buf, sizeof(drain_buf), 0, nullptr,
                                  nullptr) > 0) {
                }
            }
        }

        if (sender_fast_unbind_.load(std::memory_order_acquire) && sender_udp_fd_ >= 0) {
            for (int i = 0; i < kControllerFastUnbindPackets; ++i) {
                send_packet(GamepadState{}, kControllerFlagUnbind);
            }
        }
        openssl_cleanse(pkt_buf.data(), pkt_buf.size());
        openssl_cleanse(sender_key_.data(), sender_key_.size());
        sender_key_.fill(0);
    }

    void stop_controller_sender_locked(bool send_fast_unbind) {
        sender_fast_unbind_.store(send_fast_unbind, std::memory_order_release);
        sender_stopping_.store(true, std::memory_order_release);
        sender_wake_users_.fetch_or(0x80000000u, std::memory_order_acq_rel);
        while ((sender_wake_users_.load(std::memory_order_acquire) & 0x7FFFFFFFu) != 0u) {
            std::this_thread::yield();
        }
        if (sender_wake_fd_ >= 0) {
            const uint8_t b = 1;
            (void)::sendto(sender_wake_fd_, &b, 1, send_flags(),
                           reinterpret_cast<const sockaddr *>(&sender_wake_addr_),
                           sizeof(sender_wake_addr_));
        }
        if (sender_thread_.joinable()) {
            sender_thread_.join();
        }
        openssl_cleanse(sender_key_.data(), sender_key_.size());
        sender_key_.fill(0);
        if (sender_udp_fd_ >= 0) {
            ::close(sender_udp_fd_);
            sender_udp_fd_ = -1;
        }
        if (sender_wake_fd_ >= 0) {
            ::close(sender_wake_fd_);
            sender_wake_fd_ = -1;
        }
        sender_tv_id_.clear();
        sender_bind_id_ = 0;
        sender_active_.store(false, std::memory_order_release);
    }

    void stop_controller_sender_if_target(const std::string &tv_id, bool send_fast_unbind) {
        std::lock_guard<std::mutex> lock(sender_lifecycle_mutex_);
        if ((sender_active_.load(std::memory_order_acquire) || sender_thread_.joinable()) &&
            sender_tv_id_ == tv_id) {
            stop_controller_sender_locked(send_fast_unbind);
        }
    }

    bool start_controller_sender(const std::string &tv_id, const ControllerBindReply &bind) {
        std::lock_guard<std::mutex> lock(sender_lifecycle_mutex_);
        if (sender_active_.load(std::memory_order_acquire) || sender_thread_.joinable()) {
            stop_controller_sender_locked(false);
        }
        if (bind.code != StatusCode::Ok || bind.bind_id == 0u || !is_valid_nonce(bind.bind_nonce) ||
            bind.udp_port == 0u) {
            return false;
        }

        std::string host;
        std::string secret_hex;
        std::string my_id;
        {
            std::lock_guard<std::mutex> slock(state_mutex_);
            ensure_local_id_locked();
            my_id = local_id_;
            auto it = std::find_if(tvs_.begin(), tvs_.end(),
                                   [&](const PairedTv &t) { return t.tv_id == tv_id; });
            if (it == tvs_.end()) return false;
            host = it->last_host;
            secret_hex = it->shared_secret_hex;
        }
        if (!is_valid_ipv4(host)) {
            cleanse_string(crypto_, secret_hex);
            return false;
        }
        std::array<uint8_t, kKeyBytes> derived_key{};
        const bool key_ok = derive_controller_input_key(crypto_, secret_hex, tv_id, my_id,
                                                        bind.bind_id, bind.bind_nonce, derived_key);
        cleanse_string(crypto_, secret_hex);
        if (!key_ok) {
            openssl_cleanse(derived_key.data(), derived_key.size());
            return false;
        }

        sockaddr_in target{};
        target.sin_family = AF_INET;
        target.sin_port = htons(bind.udp_port);
        if (::inet_pton(AF_INET, host.c_str(), &target.sin_addr) != 1) {
            openssl_cleanse(derived_key.data(), derived_key.size());
            return false;
        }

        ScopedFd udp_sock(create_nonblocking_socket(SOCK_DGRAM, IPPROTO_UDP));
        if (!udp_sock.valid()) {
            openssl_cleanse(derived_key.data(), derived_key.size());
            return false;
        }
        int wake_raw = -1;
        uint16_t wake_port = 0;
        if (!bind_udp_socket("127.0.0.1", 0, false, wake_raw, wake_port, nullptr)) {
            openssl_cleanse(derived_key.data(), derived_key.size());
            return false;
        }
        ScopedFd wake_sock(wake_raw);

        sender_target_addr_ = target;
        sender_wake_addr_ = {};
        sender_wake_addr_.sin_family = AF_INET;
        sender_wake_addr_.sin_port = htons(wake_port);
        ::inet_pton(AF_INET, "127.0.0.1", &sender_wake_addr_.sin_addr);
        sender_tv_id_ = tv_id;
        sender_bind_id_ = bind.bind_id;
        sender_keepalive_ms_ =
            std::clamp(bind.keepalive_ms > 0 ? bind.keepalive_ms
                                             : static_cast<int>(kControllerKeepaliveMs),
                       25, 1000);
        sender_key_ = derived_key;
        openssl_cleanse(derived_key.data(), derived_key.size());
        sender_udp_fd_ = udp_sock.release();
        sender_wake_fd_ = wake_sock.release();

        tx_pad_.reset();
        sender_fast_unbind_.store(true, std::memory_order_release);
        sender_stopping_.store(false, std::memory_order_release);
        sender_active_.store(true, std::memory_order_release);
        sender_wake_users_.store(0u, std::memory_order_release);

        try {
            sender_thread_ = std::thread([this] { sender_loop(); });
        } catch (...) {
            stop_controller_sender_locked(false);
            return false;
        }
        return true;
    }

    void update_controller_input(const GamepadState &state) {
        tx_pad_.store(state, true);
        uint32_t cur = sender_wake_users_.load(std::memory_order_acquire);
        while ((cur & 0x80000000u) == 0u) {
            if (sender_wake_users_.compare_exchange_weak(cur, cur + 1u, std::memory_order_acq_rel,
                                                         std::memory_order_acquire)) {
                if (sender_active_.load(std::memory_order_acquire) && sender_wake_fd_ >= 0) {
                    const uint8_t b = 1;
                    (void)::sendto(sender_wake_fd_, &b, 1, send_flags(),
                                   reinterpret_cast<const sockaddr *>(&sender_wake_addr_),
                                   sizeof(sender_wake_addr_));
                }
                sender_wake_users_.fetch_sub(1u, std::memory_order_release);
                break;
            }
        }
    }

    void stop_controller_sender(bool send_fast_unbind) {
        std::lock_guard<std::mutex> lock(sender_lifecycle_mutex_);
        stop_controller_sender_locked(send_fast_unbind);
    }
#else
    void stop_controller_sender_if_target(const std::string &, bool) {}
    void stop_controller_sender(bool) {}
#endif
};

PosixCompanionService::PosixCompanionService(ports::StoragePort &storage, ports::ClockPort &clock)
    : impl_(std::make_unique<Impl>(storage, clock)) {}

PosixCompanionService::~PosixCompanionService() = default;

bool PosixCompanionService::start_receiver(const ports::CompanionConfig &config,
                                           ports::CompanionReceiverHandler handler,
                                           std::string *error) {
    return impl_->start_receiver(config, std::move(handler), error);
}

void PosixCompanionService::stop() { impl_->stop(); }

bool PosixCompanionService::running() const { return impl_->running_.load(std::memory_order_acquire); }

void PosixCompanionService::set_paused(bool paused) { impl_->set_paused(paused); }

bool PosixCompanionService::paused() const { return impl_->paused_.load(std::memory_order_acquire); }

uint16_t PosixCompanionService::bound_tcp_port() const {
    return impl_->bound_tcp_port_.load(std::memory_order_acquire);
}

uint16_t PosixCompanionService::bound_udp_port() const {
    return impl_->bound_udp_port_.load(std::memory_order_acquire);
}

void PosixCompanionService::set_wake_callback(std::function<void()> cb) {
    impl_->set_wake_callback(std::move(cb));
}

void PosixCompanionService::poll_main() { impl_->poll_main(); }

PairingSessionInfo PosixCompanionService::open_pairing(bool rotate) {
    return impl_->open_pairing(rotate);
}

void PosixCompanionService::close_pairing() { impl_->close_pairing(); }

PairingSessionInfo PosixCompanionService::pairing_info() const { return impl_->pairing_info(); }

ApprovalPromptInfo PosixCompanionService::pending_approval_info() const {
    return impl_->pending_approval_info();
}

bool PosixCompanionService::approve_pair_request(const std::string &request_id) {
    return impl_->approve_pair_request(request_id);
}

bool PosixCompanionService::decline_pair_request(const std::string &request_id) {
    return impl_->decline_pair_request(request_id);
}

void PosixCompanionService::cancel_pending_approval() { impl_->cancel_pending_approval(); }

std::vector<PairedPeer> PosixCompanionService::paired_peers() const { return impl_->paired_peers(); }

std::vector<PairedTv> PosixCompanionService::paired_tvs() const { return impl_->paired_tvs(); }

bool PosixCompanionService::unpair_peer(const std::string &device_id) {
    return impl_->unpair_peer(device_id);
}

bool PosixCompanionService::forget_tv(const std::string &tv_id) { return impl_->forget_tv(tv_id); }

void PosixCompanionService::wipe_all() { impl_->wipe_all(); }

std::vector<DiscoveredTv> PosixCompanionService::discover_tvs(
    int timeout_ms, const std::string &target_host, uint16_t target_udp_port,
    ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->discover_tvs(timeout_ms, target_host, target_udp_port, cancelled);
#else
    (void)timeout_ms;
    (void)target_host;
    (void)target_udp_port;
    (void)cancelled;
    return {};
#endif
}

Result<PairedTv> PosixCompanionService::pair_with_tv(
    const std::string &host, uint16_t tcp_port, const std::string &pin,
    const std::string &expected_fp, const std::string &device_label, int timeout_ms,
    ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->pair_with_tv(host, tcp_port, pin, expected_fp, device_label, timeout_ms,
                               cancelled);
#else
    (void)host;
    (void)tcp_port;
    (void)pin;
    (void)expected_fp;
    (void)device_label;
    (void)timeout_ms;
    (void)cancelled;
    return Result<PairedTv>::failure({"unsupported", "companion.unsupported"});
#endif
}

Result<PairedTv> PosixCompanionService::request_pair_approval(
    const std::string &host, uint16_t tcp_port, const std::string &device_label,
    ports::CompanionPort::ApprovalPendingCallback on_pending, int timeout_ms,
    ports::CompanionPort::CancelCheck cancelled,
    ports::CompanionPort::CancelCheck fast_shutdown) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->request_pair_approval(host, tcp_port, device_label, on_pending, timeout_ms,
                                        cancelled, fast_shutdown);
#else
    (void)host;
    (void)tcp_port;
    (void)device_label;
    (void)on_pending;
    (void)timeout_ms;
    (void)cancelled;
    (void)fast_shutdown;
    return Result<PairedTv>::failure({"unsupported", "companion.unsupported"});
#endif
}

Result<TvStatusSnapshot> PosixCompanionService::query_status(
    const std::string &tv_id, int timeout_ms, ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->query_status(tv_id, timeout_ms, cancelled);
#else
    (void)tv_id;
    (void)timeout_ms;
    (void)cancelled;
    return Result<TvStatusSnapshot>::failure({"unsupported", "companion.unsupported"});
#endif
}

Result<void> PosixCompanionService::send_unpair(const std::string &tv_id, int timeout_ms,
                                                ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->send_unpair(tv_id, timeout_ms, cancelled);
#else
    (void)tv_id;
    (void)timeout_ms;
    (void)cancelled;
    return Result<void>::failure({"unsupported", "companion.unsupported"});
#endif
}

void PosixCompanionService::set_controller_input_callback(
    ports::CompanionPort::ControllerInputCallback cb) {
    impl_->set_controller_input_callback(std::move(cb));
}

Result<ControllerBindReply> PosixCompanionService::bind_controller(
    const std::string &tv_id, int timeout_ms, ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->bind_controller(tv_id, timeout_ms, cancelled);
#else
    (void)tv_id;
    (void)timeout_ms;
    (void)cancelled;
    return Result<ControllerBindReply>::failure({"unsupported", "companion.unsupported"});
#endif
}

Result<void> PosixCompanionService::unbind_controller(
    const std::string &tv_id, uint32_t bind_id, int timeout_ms,
    ports::CompanionPort::CancelCheck cancelled) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->unbind_controller(tv_id, bind_id, timeout_ms, cancelled);
#else
    (void)tv_id;
    (void)bind_id;
    (void)timeout_ms;
    (void)cancelled;
    return Result<void>::failure({"unsupported", "companion.unsupported"});
#endif
}

bool PosixCompanionService::start_controller_sender(const std::string &tv_id,
                                                    const ControllerBindReply &bind) {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->start_controller_sender(tv_id, bind);
#else
    (void)tv_id;
    (void)bind;
    return false;
#endif
}

void PosixCompanionService::update_controller_input(const GamepadState &state) {
#if XC_ENABLE_COMPANION_SENDER
    impl_->update_controller_input(state);
#else
    (void)state;
#endif
}

void PosixCompanionService::stop_controller_sender(bool send_fast_unbind) {
    impl_->stop_controller_sender(send_fast_unbind);
}

bool PosixCompanionService::controller_sender_active() const {
#if XC_ENABLE_COMPANION_SENDER
    return impl_->sender_active_.load(std::memory_order_acquire);
#else
    return false;
#endif
}

}  // namespace xs::companion
