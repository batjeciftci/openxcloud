#include "castv2_client.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>

#include "application/diagnostics_redaction.hpp"
#include "ports/log_port.hpp"

namespace xs::cast {
namespace {

constexpr size_t kMaxAppOutboxMessages = 48;
constexpr size_t kMaxOutboxMessages = 64;
constexpr size_t kMaxRxBufferBytes = 2u * kMaxCastFrameBytes;
constexpr size_t kMaxPumpBytesPerCall = 32768;
constexpr int kPollSliceMs = 20;

int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int send_nosignal_flags() {
#ifdef MSG_NOSIGNAL
    return MSG_NOSIGNAL;
#else
    return 0;
#endif
}

bool set_nonblocking_cloexec(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) return false;
#ifdef FD_CLOEXEC
    const int fd_flags = ::fcntl(fd, F_GETFD, 0);
    if (fd_flags >= 0) (void)::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC);
#endif
    return true;
}

std::string make_app_sender_id() {
    uint8_t bytes[4] = {};
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) {
        const uint32_t fallback = static_cast<uint32_t>(steady_now_ms() & 0xFFFFFFFFu);
        bytes[0] = static_cast<uint8_t>((fallback >> 24) & 0xFFu);
        bytes[1] = static_cast<uint8_t>((fallback >> 16) & 0xFFu);
        bytes[2] = static_cast<uint8_t>((fallback >> 8) & 0xFFu);
        bytes[3] = static_cast<uint8_t>(fallback & 0xFFu);
    }
    char buf[32] = {};
    std::snprintf(buf, sizeof(buf), "sender-oxc-%02x%02x%02x%02x", bytes[0], bytes[1], bytes[2],
                  bytes[3]);
    return std::string(buf);
}

CastError make_error(CastErrorCode code, std::string detail) {
    CastError err;
    err.code = code;
    err.detail = std::move(detail);
    return err;
}

std::string sanitize_cast_reason(const std::string &reason) {
    std::string safe = application::redact_secrets(reason);
    for (char &ch : safe) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (uch < 0x20u || uch == 0x7fu) ch = ' ';
    }
    if (safe.size() > 128) {
        safe.resize(128);
        safe += "...";
    }
    return safe;
}

}  // namespace

struct CastV2Client::TlsState {
    SSL_CTX *ctx = nullptr;
    SSL *ssl = nullptr;
    BIO *rbio = nullptr;  // Owned by ssl once attached via SSL_set_bio.
    BIO *wbio = nullptr;  // Owned by ssl once attached via SSL_set_bio.
    std::vector<uint8_t> net_out;
    size_t net_out_offset = 0;
    std::vector<uint8_t> pending_write;
    size_t pending_write_offset = 0;
    std::vector<uint8_t> rx_buf;

    ~TlsState() {
        if (ssl) SSL_free(ssl);
        if (ctx) SSL_CTX_free(ctx);
    }

    bool init() {
        ctx = SSL_CTX_new(TLS_client_method());
        if (!ctx) return false;
        if (SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION) != 1) return false;
        // Cast LAN receivers present per-device self-signed leaf certificates without IP SANs.
        // Security relies on strict RFC 1918 / link-local target filtering and zero secrets over
        // Cast. Peer certificate CN and serial numbers are never inspected or logged.
        SSL_CTX_set_verify(ctx, SSL_VERIFY_NONE, nullptr);

        ssl = SSL_new(ctx);
        if (!ssl) return false;
        rbio = BIO_new(BIO_s_mem());
        wbio = BIO_new(BIO_s_mem());
        if (!rbio || !wbio) {
            if (rbio) BIO_free(rbio);
            if (wbio) BIO_free(wbio);
            rbio = nullptr;
            wbio = nullptr;
            return false;
        }
        SSL_set_bio(ssl, rbio, wbio);
        SSL_set_connect_state(ssl);
        return true;
    }

    void drain_wbio_to_net_out() {
        uint8_t tmp[4096];
        for (;;) {
            const int n = BIO_read(wbio, tmp, static_cast<int>(sizeof(tmp)));
            if (n <= 0) break;
            net_out.insert(net_out.end(), tmp, tmp + n);
        }
    }

    bool has_net_out() const { return net_out_offset < net_out.size(); }

    // Flushes encrypted TLS records to TCP socket with MSG_NOSIGNAL. Returns false on fatal error.
    bool flush_net_out(int fd) {
        drain_wbio_to_net_out();
        while (net_out_offset < net_out.size()) {
            const size_t remaining = net_out.size() - net_out_offset;
            const ssize_t sent =
                ::send(fd, net_out.data() + net_out_offset, remaining, send_nosignal_flags());
            if (sent > 0) {
                net_out_offset += static_cast<size_t>(sent);
                continue;
            }
            if (sent < 0 && errno == EINTR) continue;
            if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            return false;
        }
        if (net_out_offset == net_out.size()) {
            net_out.clear();
            net_out_offset = 0;
        } else if (net_out_offset >= 16384) {
            net_out.erase(net_out.begin(),
                          net_out.begin() + static_cast<std::ptrdiff_t>(net_out_offset));
            net_out_offset = 0;
        }
        return true;
    }

    // Reads up to kMaxPumpBytesPerCall ciphertext bytes from TCP socket into rbio so SSL_read()
    // can drain and enforce kMaxRxBufferBytes and stop_requested_ promptly.
    // Returns 1 on data, 0 on EAGAIN, -1 on EOF/error.
    int pump_socket_to_rbio(int fd) {
        uint8_t tmp[4096];
        size_t total = 0;
        bool got_any = false;
        while (total < kMaxPumpBytesPerCall) {
            const size_t chunk = std::min(sizeof(tmp), kMaxPumpBytesPerCall - total);
            const ssize_t n = ::recv(fd, tmp, chunk, 0);
            if (n > 0) {
                int written = 0;
                while (written < n) {
                    const int w = BIO_write(rbio, tmp + written, static_cast<int>(n) - written);
                    if (w <= 0) return -1;
                    written += w;
                }
                total += static_cast<size_t>(n);
                got_any = true;
                continue;
            }
            if (n == 0) return got_any ? 1 : -1;
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return got_any ? 1 : 0;
            return -1;
        }
        return got_any ? 1 : 0;
    }
};

CastV2Client::CastV2Client() = default;

CastV2Client::~CastV2Client() { close(); }

void CastV2Client::set_app_message_callback(AppMessageCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    app_msg_cb_ = std::move(cb);
}

void CastV2Client::set_disconnect_callback(DisconnectCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    disconnect_cb_ = std::move(cb);
}

void CastV2Client::wake_io_locked() {
    // wake_pipe_[1] is O_NONBLOCK and closed strictly under mutex_, preventing closed/reused FD writes.
    const int wfd = wake_pipe_[1];
    if (wfd >= 0) {
        const uint8_t b = 1;
        const ssize_t ignored = ::write(wfd, &b, 1);
        (void)ignored;
    }
}

void CastV2Client::drain_wake_pipe() {
    const int rfd = wake_pipe_[0];
    if (rfd < 0) return;
    uint8_t buf[64];
    while (::read(rfd, buf, sizeof(buf)) > 0) {
    }
}

bool CastV2Client::enqueue_message_locked(const CastMessage &msg, bool is_control) {
    if (!connected_.load(std::memory_order_acquire) && !io_thread_.joinable() && !tls_) {
        return false;
    }
    // Reserve headroom in outbox_ so Route A input traffic can never drop PING/CLOSE/STOP frames.
    const size_t cap = is_control ? kMaxOutboxMessages : kMaxAppOutboxMessages;
    if (outbox_.size() >= cap) return false;
    std::vector<uint8_t> framed;
    if (!frame_cast_message(msg, framed)) return false;
    outbox_.push_back(std::move(framed));
    net_out_empty_ = false;
    return true;
}

void CastV2Client::close_transport_handles_locked() {
    if (tls_) {
        delete tls_;
        tls_ = nullptr;
    }
    if (sock_fd_ >= 0) {
        ::close(sock_fd_);
        sock_fd_ = -1;
    }
    if (wake_pipe_[0] >= 0) {
        ::close(wake_pipe_[0]);
        wake_pipe_[0] = -1;
    }
    if (wake_pipe_[1] >= 0) {
        ::close(wake_pipe_[1]);
        wake_pipe_[1] = -1;
    }
}

CastError CastV2Client::connect(const std::string &ip, uint16_t port, const CastConfig &config,
                                CancelCheck cancelled) {
    close();

    auto abort_connect = [this](CastError err) -> CastError {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            last_error_ = err;
            connected_.store(false, std::memory_order_release);
            close_transport_handles_locked();
            connect_in_flight_ = false;
        }
        cv_.notify_all();
        return err;
    };

    if (port == 0 || !is_allowed_cast_target_ip(ip, config.allow_loopback_for_tests)) {
        CastError err = make_error(CastErrorCode::InvalidTarget,
                                   "Cast target must be a private LAN or link-local IPv4 address");
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = err;
        return err;
    }

    int local_wake_pipe[2] = {-1, -1};
    if (::pipe(local_wake_pipe) != 0 || !set_nonblocking_cloexec(local_wake_pipe[0]) ||
        !set_nonblocking_cloexec(local_wake_pipe[1])) {
        if (local_wake_pipe[0] >= 0) ::close(local_wake_pipe[0]);
        if (local_wake_pipe[1] >= 0) ::close(local_wake_pipe[1]);
        CastError err = make_error(CastErrorCode::ConnectFailed, "Failed to initialize Cast wake pipe");
        std::lock_guard<std::mutex> lock(mutex_);
        last_error_ = err;
        return err;
    }

    int connect_timeout_ms = 3000;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_requested_.store(false, std::memory_order_release);
        connected_.store(false, std::memory_order_release);
        connect_in_flight_ = true;
        wake_pipe_[0] = local_wake_pipe[0];
        wake_pipe_[1] = local_wake_pipe[1];
        config_ = config;
        if (config_.connect_timeout_ms <= 0) config_.connect_timeout_ms = 3000;
        if (config_.launch_timeout_ms <= 0) config_.launch_timeout_ms = 15000;
        if (config_.heartbeat_interval_ms <= 0) config_.heartbeat_interval_ms = 5000;
        if (config_.heartbeat_timeout_ms <= 0) config_.heartbeat_timeout_ms = 15000;
        connect_timeout_ms = config_.connect_timeout_ms;
        outbox_.clear();
        next_request_id_ = 1;
        app_sender_id_.clear();
        transport_id_.clear();
        session_id_.clear();
        launch_in_flight_ = false;
        launch_target_app_id_.clear();
        launch_completed_ = false;
        launch_result_ = {};
        net_out_empty_ = true;
        last_error_ = {};
    }

    int sock_type = SOCK_STREAM | SOCK_NONBLOCK;
#ifdef SOCK_CLOEXEC
    sock_type |= SOCK_CLOEXEC;
#endif
    sock_fd_ = ::socket(AF_INET, sock_type, IPPROTO_TCP);
    if (sock_fd_ < 0) {
        return abort_connect(make_error(CastErrorCode::ConnectFailed, "Failed to create Cast TCP socket"));
    }
    (void)set_nonblocking_cloexec(sock_fd_);

    const int one = 1;
    (void)::setsockopt(sock_fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    (void)::setsockopt(sock_fd_, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));

    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    if (::inet_pton(AF_INET, ip.c_str(), &dst.sin_addr) != 1) {
        return abort_connect(make_error(CastErrorCode::InvalidTarget, "Invalid IPv4 Cast target"));
    }

    const int64_t deadline_ms = steady_now_ms() + connect_timeout_ms;
    int rc = ::connect(sock_fd_, reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
    if (rc != 0 && errno != EINPROGRESS) {
        return abort_connect(make_error(CastErrorCode::ConnectFailed, "TCP connect failed"));
    }

    if (rc != 0) {
        for (;;) {
            if (stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled())) {
                return abort_connect(make_error(CastErrorCode::Cancelled, "Cast connect cancelled"));
            }
            const int64_t rem = deadline_ms - steady_now_ms();
            if (rem <= 0) {
                return abort_connect(make_error(CastErrorCode::Timeout, "Cast TCP connect timed out"));
            }
            pollfd pfds[2] = {};
            pfds[0].fd = sock_fd_;
            pfds[0].events = POLLOUT;
            pfds[1].fd = wake_pipe_[0];
            pfds[1].events = POLLIN;
            const int slice = static_cast<int>(std::min<int64_t>(rem, kPollSliceMs));
            const int prc = ::poll(pfds, 2, slice);
            if (prc < 0) {
                if (errno == EINTR) continue;
                return abort_connect(make_error(CastErrorCode::ConnectFailed, "TCP poll error"));
            }
            if (prc == 0) continue;
            if (pfds[1].revents & POLLIN) {
                drain_wake_pipe();
                continue;
            }
            if (pfds[0].revents & (POLLOUT | POLLERR | POLLHUP)) {
                int so_err = 0;
                socklen_t so_len = sizeof(so_err);
                if (::getsockopt(sock_fd_, SOL_SOCKET, SO_ERROR, &so_err, &so_len) != 0 ||
                    so_err != 0) {
                    return abort_connect(
                        make_error(CastErrorCode::ConnectFailed, "Cast TCP connection refused"));
                }
                break;
            }
        }
    }

    tls_ = new TlsState();
    if (!tls_->init()) {
        return abort_connect(
            make_error(CastErrorCode::TlsFailed, "Failed to initialize Cast TLS context"));
    }

    // Non-blocking TLS 1.2+ handshake bounded by the same connect deadline.
    for (;;) {
        if (stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled())) {
            return abort_connect(
                make_error(CastErrorCode::Cancelled, "Cast TLS handshake cancelled"));
        }
        ERR_clear_error();
        const int hs = SSL_connect(tls_->ssl);
        if (!tls_->flush_net_out(sock_fd_)) {
            return abort_connect(
                make_error(CastErrorCode::TlsFailed, "Cast TLS write failed during handshake"));
        }
        if (hs == 1) break;

        const int ssl_err = SSL_get_error(tls_->ssl, hs);
        if (ssl_err != SSL_ERROR_WANT_READ && ssl_err != SSL_ERROR_WANT_WRITE) {
            return abort_connect(make_error(CastErrorCode::TlsFailed, "Cast TLS handshake rejected"));
        }

        const int64_t rem = deadline_ms - steady_now_ms();
        if (rem <= 0) {
            return abort_connect(make_error(CastErrorCode::Timeout, "Cast TLS handshake timed out"));
        }

        pollfd pfds[2] = {};
        pfds[0].fd = sock_fd_;
        pfds[0].events = POLLIN | (tls_->has_net_out() ? POLLOUT : 0);
        pfds[1].fd = wake_pipe_[0];
        pfds[1].events = POLLIN;
        const int slice = static_cast<int>(std::min<int64_t>(rem, kPollSliceMs));
        const int prc = ::poll(pfds, 2, slice);
        if (prc < 0) {
            if (errno == EINTR) continue;
            return abort_connect(
                make_error(CastErrorCode::TlsFailed, "Cast TLS handshake poll error"));
        }
        if (prc == 0) continue;
        if (pfds[1].revents & POLLIN) {
            drain_wake_pipe();
            continue;
        }
        if (pfds[0].revents & POLLOUT) {
            if (!tls_->flush_net_out(sock_fd_)) {
                return abort_connect(make_error(CastErrorCode::TlsFailed, "Cast TLS flush error"));
            }
        }
        if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            const int rrc = tls_->pump_socket_to_rbio(sock_fd_);
            if (rrc < 0) {
                return abort_connect(
                    make_error(CastErrorCode::TlsFailed, "Cast peer closed during TLS handshake"));
            }
        }
    }

    LOGI("cast", "Connected CASTV2 TLS transport (port=%u)", static_cast<unsigned>(port));

    // Queue initial receiver-0 CONNECT and launch io_thread_ atomically before releasing connect_in_flight_.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled())) {
            CastError err = make_error(CastErrorCode::Cancelled, "Cast connect cancelled");
            last_error_ = err;
            connected_.store(false, std::memory_order_release);
            close_transport_handles_locked();
            connect_in_flight_ = false;
            cv_.notify_all();
            return err;
        }
        connected_.store(true, std::memory_order_release);
        if (!enqueue_message_locked(
                make_connect_message(kCastPlatformSenderId, kCastPlatformReceiverId), true)) {
            CastError err =
                make_error(CastErrorCode::ProtocolError, "Failed to encode receiver CONNECT");
            last_error_ = err;
            connected_.store(false, std::memory_order_release);
            close_transport_handles_locked();
            connect_in_flight_ = false;
            cv_.notify_all();
            return err;
        }
        io_thread_ = std::thread(&CastV2Client::io_loop, this);
        connect_in_flight_ = false;
    }
    cv_.notify_all();
    return {};
}

bool CastV2Client::request_status() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!connected_.load(std::memory_order_acquire)) return false;
    const int req_id = next_request_id_++;
    if (!enqueue_message_locked(make_get_status_message(req_id), true)) return false;
    wake_io_locked();
    return true;
}

CastLaunchResult CastV2Client::launch_app(const std::string &app_id, CancelCheck cancelled) {
    CastLaunchResult res;
    if (!is_valid_cast_app_id(app_id)) {
        res.error = make_error(CastErrorCode::InvalidAppId, "Invalid Google Cast App ID");
        return res;
    }

    int timeout_ms = 15000;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_.load(std::memory_order_acquire)) {
            res.error = make_error(CastErrorCode::Disconnected, "Cast client is not connected");
            return res;
        }
        timeout_ms = config_.launch_timeout_ms;
        launch_in_flight_ = true;
        launch_target_app_id_ = app_id;
        launch_completed_ = false;
        launch_result_ = {};
        const int req_id = next_request_id_++;
        if (!enqueue_message_locked(make_launch_message(req_id, app_id), true)) {
            launch_in_flight_ = false;
            res.error = make_error(CastErrorCode::ProtocolError, "Failed to queue Cast LAUNCH");
            return res;
        }
        wake_io_locked();
    }
    LOGI("cast", "Launching Cast app %s", app_id.c_str());

    const int64_t deadline_ms = steady_now_ms() + timeout_ms;
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        if (launch_completed_) {
            res = launch_result_;
            launch_in_flight_ = false;
            break;
        }
        if (stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled())) {
            launch_in_flight_ = false;
            res.error = make_error(CastErrorCode::Cancelled, "Cast launch cancelled");
            return res;
        }
        if (!connected_.load(std::memory_order_acquire)) {
            launch_in_flight_ = false;
            res.error = last_error_.ok()
                            ? make_error(CastErrorCode::Disconnected, "Cast disconnected during launch")
                            : last_error_;
            return res;
        }
        const int64_t rem = deadline_ms - steady_now_ms();
        if (rem <= 0) {
            launch_in_flight_ = false;
            res.error = make_error(CastErrorCode::Timeout, "Cast app launch timed out");
            return res;
        }
        const int64_t wait_ms = std::min<int64_t>(rem, kPollSliceMs);
        cv_.wait_for(lock, std::chrono::milliseconds(wait_ms));
    }

    if (!res.ok) return res;
    if (stop_requested_.load(std::memory_order_acquire) ||
        !connected_.load(std::memory_order_acquire)) {
        res.ok = false;
        res.error = make_error(CastErrorCode::Cancelled, "Cast launch aborted on close");
        return res;
    }

    // Connect our unique sender ID to the launched app transport so custom namespace messages route.
    app_sender_id_ = make_app_sender_id();
    transport_id_ = res.transport_id;
    session_id_ = res.session_id;
    if (!enqueue_message_locked(make_connect_message(app_sender_id_, transport_id_), true)) {
        res.ok = false;
        res.error = make_error(CastErrorCode::ProtocolError, "Failed to queue app CONNECT");
        return res;
    }
    wake_io_locked();
    return res;
}

bool CastV2Client::send_app_message(const std::string &payload_json, const std::string &ns) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!connected_.load(std::memory_order_acquire) || transport_id_.empty() ||
        app_sender_id_.empty()) {
        return false;
    }
    CastMessage msg;
    msg.source_id = app_sender_id_;
    msg.destination_id = transport_id_;
    msg.ns = ns;
    msg.payload_type = CastPayloadType::String;
    msg.payload_utf8 = payload_json;
    if (!enqueue_message_locked(msg, false)) return false;
    wake_io_locked();
    return true;
}

bool CastV2Client::stop_app(int flush_timeout_ms) {
    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!connected_.load(std::memory_order_acquire)) return false;
        if (!transport_id_.empty() && !app_sender_id_.empty()) {
            queued = enqueue_message_locked(make_close_message(app_sender_id_, transport_id_),
                                            true) ||
                     queued;
        }
        if (!session_id_.empty()) {
            const int req_id = next_request_id_++;
            queued = enqueue_message_locked(make_stop_message(req_id, session_id_), true) || queued;
        }
        transport_id_.clear();
        session_id_.clear();
        if (queued) wake_io_locked();
    }
    if (!queued) return false;

    if (flush_timeout_ms > 0) {
        const int64_t deadline = steady_now_ms() + flush_timeout_ms;
        std::unique_lock<std::mutex> lock(mutex_);
        while (connected_.load(std::memory_order_acquire) &&
               (!outbox_.empty() || !net_out_empty_)) {
            const int64_t rem = deadline - steady_now_ms();
            if (rem <= 0) break;
            cv_.wait_for(lock, std::chrono::milliseconds(std::min<int64_t>(rem, 10)));
        }
    }
    return true;
}

void CastV2Client::close() {
    std::unique_lock<std::mutex> lock(mutex_);
    stop_requested_.store(true, std::memory_order_release);
    wake_io_locked();
    cv_.notify_all();

    // Wait for any in-flight connect() to abort and release handles cleanly before teardown.
    while (connect_in_flight_) {
        cv_.wait_for(lock, std::chrono::milliseconds(10));
    }

    // Avoid self-join deadlock if close() is invoked from inside an io_thread_ callback.
    if (io_thread_.joinable() && io_thread_.get_id() == std::this_thread::get_id()) {
        connected_.store(false, std::memory_order_release);
        return;
    }

    std::thread thread_to_join;
    if (io_thread_.joinable()) {
        thread_to_join = std::move(io_thread_);
    }
    lock.unlock();
    if (thread_to_join.joinable()) {
        thread_to_join.join();
    }
    lock.lock();
    connected_.store(false, std::memory_order_release);
    close_transport_handles_locked();
    cv_.notify_all();
}

std::string CastV2Client::transport_id() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return transport_id_;
}

std::string CastV2Client::session_id() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return session_id_;
}

std::string CastV2Client::app_sender_id() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return app_sender_id_;
}

CastError CastV2Client::last_error() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_error_;
}

void CastV2Client::fail_transport(CastError err) {
    if (!stop_requested_.load(std::memory_order_acquire)) {
        LOGW("cast", "Cast transport error: %s", err.detail.c_str());
    }
    DisconnectCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (last_error_.ok()) last_error_ = err;
        connected_.store(false, std::memory_order_release);
        if (launch_in_flight_ && !launch_completed_) {
            launch_result_.ok = false;
            launch_result_.error = err;
            launch_completed_ = true;
        }
        cb = disconnect_cb_;
    }
    cv_.notify_all();
    if (cb && !stop_requested_.load(std::memory_order_acquire)) {
        cb(err);
    }
}

void CastV2Client::handle_incoming_message(const CastMessage &msg) {
    const CastControlEvent ev = parse_cast_control_message(msg);
    if (ev.kind == CastControlEvent::Kind::Ping) {
        std::lock_guard<std::mutex> lock(mutex_);
        (void)enqueue_message_locked(make_pong_message(msg.destination_id, msg.source_id), true);
        return;
    }
    if (ev.kind == CastControlEvent::Kind::Pong) {
        return;
    }
    if (ev.kind == CastControlEvent::Kind::Close) {
        if (msg.source_id == kCastPlatformReceiverId) {
            fail_transport(make_error(CastErrorCode::Disconnected, "Cast receiver closed transport"));
            return;
        }
        bool app_closed = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!transport_id_.empty() && msg.source_id == transport_id_) {
                transport_id_.clear();
                session_id_.clear();
                app_closed = true;
            }
        }
        if (app_closed) {
            AppMessageCallback cb;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                cb = app_msg_cb_;
            }
            if (cb) cb(msg);
        }
        return;
    }
    if (ev.kind == CastControlEvent::Kind::LaunchError) {
        const std::string safe_reason = sanitize_cast_reason(ev.error_reason);
        LOGW("cast", "Cast LAUNCH_ERROR: %s", safe_reason.c_str());
        std::lock_guard<std::mutex> lock(mutex_);
        if (launch_in_flight_ && !launch_completed_) {
            const bool rejected =
                (ev.error_reason == "CANCELLED" || ev.error_reason == "NOT_ALLOWED");
            launch_result_.ok = false;
            launch_result_.error = make_error(
                rejected ? CastErrorCode::LaunchRejected : CastErrorCode::LaunchFailed,
                "Cast launch error: " + ev.error_reason);
            launch_completed_ = true;
            cv_.notify_all();
        }
        return;
    }
    if (ev.kind == CastControlEvent::Kind::ReceiverStatus) {
        std::string launched_app_id;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (launch_in_flight_ && !launch_completed_) {
                const CastRunningApp *app = ev.find_app(launch_target_app_id_);
                if (app && !app->transport_id.empty() && !app->session_id.empty()) {
                    launch_result_.ok = true;
                    launch_result_.transport_id = app->transport_id;
                    launch_result_.session_id = app->session_id;
                    launch_result_.namespaces = app->namespaces;
                    launch_result_.error = {};
                    launch_completed_ = true;
                    launched_app_id = launch_target_app_id_;
                    cv_.notify_all();
                }
            }
        }
        if (!launched_app_id.empty()) {
            LOGI("cast", "Cast app %s launched", launched_app_id.c_str());
        }
        return;
    }

    // Forward custom app namespace messages outside the lock so callbacks may reply safely.
    AppMessageCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = app_msg_cb_;
    }
    if (cb) cb(msg);
}

void CastV2Client::io_loop() {
    const int64_t hb_interval_ms = config_.heartbeat_interval_ms;
    const int64_t hb_timeout_ms = config_.heartbeat_timeout_ms;
    int64_t last_rx_ms = steady_now_ms();
    int64_t next_ping_ms = last_rx_ms + hb_interval_ms;

    while (!stop_requested_.load(std::memory_order_acquire) &&
           connected_.load(std::memory_order_acquire)) {
        // 1. Pump outbound queued frames into SSL_write().
        for (;;) {
            if (tls_->pending_write.empty()) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!outbox_.empty()) {
                    tls_->pending_write = std::move(outbox_.front());
                    outbox_.pop_front();
                    tls_->pending_write_offset = 0;
                }
            }
            if (tls_->pending_write.empty()) break;

            const size_t remaining = tls_->pending_write.size() - tls_->pending_write_offset;
            ERR_clear_error();
            const int w = SSL_write(tls_->ssl,
                                    tls_->pending_write.data() + tls_->pending_write_offset,
                                    static_cast<int>(remaining));
            tls_->drain_wbio_to_net_out();
            if (w > 0) {
                tls_->pending_write_offset += static_cast<size_t>(w);
                if (tls_->pending_write_offset >= tls_->pending_write.size()) {
                    tls_->pending_write.clear();
                    tls_->pending_write_offset = 0;
                }
                continue;
            }
            const int ssl_err = SSL_get_error(tls_->ssl, w);
            if (ssl_err == SSL_ERROR_WANT_WRITE || ssl_err == SSL_ERROR_WANT_READ) break;
            fail_transport(make_error(CastErrorCode::TlsFailed, "Cast TLS write failed"));
            return;
        }

        if (!tls_->flush_net_out(sock_fd_)) {
            fail_transport(make_error(CastErrorCode::Disconnected, "Cast TCP send failed"));
            return;
        }

        // Notify stop_app() waiters once outbound queue and encrypted buffer are drained.
        if (tls_->pending_write.empty() && !tls_->has_net_out()) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (outbox_.empty() && !net_out_empty_) {
                net_out_empty_ = true;
                cv_.notify_all();
            }
        }

        // 2. Heartbeat schedule & timeout check.
        const int64_t now_ms = steady_now_ms();
        if (now_ms - last_rx_ms >= hb_timeout_ms) {
            fail_transport(
                make_error(CastErrorCode::HeartbeatTimeout, "Cast receiver heartbeat timed out"));
            return;
        }
        if (now_ms >= next_ping_ms) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                (void)enqueue_message_locked(make_ping_message(), true);
            }
            next_ping_ms = now_ms + hb_interval_ms;
            continue;
        }

        // 3. Poll socket + wake pipe in <= 20 ms slices for fast cancel/shutdown.
        const int64_t to_ping = std::max<int64_t>(1, next_ping_ms - now_ms);
        const int64_t to_timeout = std::max<int64_t>(1, (last_rx_ms + hb_timeout_ms) - now_ms);
        const int poll_ms =
            static_cast<int>(std::min<int64_t>({to_ping, to_timeout, kPollSliceMs}));

        pollfd pfds[2] = {};
        pfds[0].fd = sock_fd_;
        pfds[0].events = POLLIN | (tls_->has_net_out() ? POLLOUT : 0);
        pfds[1].fd = wake_pipe_[0];
        pfds[1].events = POLLIN;

        const int prc = ::poll(pfds, 2, poll_ms);
        if (prc < 0) {
            if (errno == EINTR) continue;
            fail_transport(make_error(CastErrorCode::Disconnected, "Cast poll error"));
            return;
        }
        if (pfds[1].revents & POLLIN) {
            drain_wake_pipe();
        }
        if (stop_requested_.load(std::memory_order_acquire)) break;

        if (pfds[0].revents & POLLOUT) {
            if (!tls_->flush_net_out(sock_fd_)) {
                fail_transport(make_error(CastErrorCode::Disconnected, "Cast TCP flush failed"));
                return;
            }
        }
        if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            const int rrc = tls_->pump_socket_to_rbio(sock_fd_);
            if (rrc < 0) {
                fail_transport(
                    make_error(CastErrorCode::Disconnected, "Cast peer closed connection"));
                return;
            }
        }

        // 4. Drain decrypted plaintext into rx_buf and dispatch complete CASTV2 frames.
        uint8_t plain[4096];
        for (;;) {
            ERR_clear_error();
            const int n = SSL_read(tls_->ssl, plain, static_cast<int>(sizeof(plain)));
            if (n > 0) {
                if (tls_->rx_buf.size() + static_cast<size_t>(n) > kMaxRxBufferBytes) {
                    fail_transport(make_error(CastErrorCode::ProtocolError,
                                              "Cast receive buffer cap exceeded"));
                    return;
                }
                tls_->rx_buf.insert(tls_->rx_buf.end(), plain, plain + n);
                continue;
            }
            const int ssl_err = SSL_get_error(tls_->ssl, n);
            if (ssl_err == SSL_ERROR_WANT_READ || ssl_err == SSL_ERROR_WANT_WRITE) break;
            if (ssl_err == SSL_ERROR_ZERO_RETURN) {
                fail_transport(make_error(CastErrorCode::Disconnected, "Cast TLS closed by peer"));
                return;
            }
            fail_transport(make_error(CastErrorCode::TlsFailed, "Cast TLS read error"));
            return;
        }

        size_t offset = 0;
        while (offset < tls_->rx_buf.size()) {
            CastMessage msg;
            size_t consumed = 0;
            const FrameParseStatus st = try_unframe_cast_message(
                tls_->rx_buf.data() + offset, tls_->rx_buf.size() - offset, msg, consumed);
            if (st == FrameParseStatus::NeedMore) break;
            if (st == FrameParseStatus::Invalid) {
                fail_transport(
                    make_error(CastErrorCode::ProtocolError, "Malformed or oversize CASTV2 frame"));
                return;
            }
            offset += consumed;
            last_rx_ms = steady_now_ms();
            try {
                handle_incoming_message(msg);
            } catch (...) {
                fail_transport(
                    make_error(CastErrorCode::ProtocolError, "Failed to handle CASTV2 message"));
                return;
            }
            if (!connected_.load(std::memory_order_acquire) ||
                stop_requested_.load(std::memory_order_acquire)) {
                break;
            }
        }
        if (offset > 0) {
            tls_->rx_buf.erase(tls_->rx_buf.begin(),
                               tls_->rx_buf.begin() + static_cast<std::ptrdiff_t>(offset));
        }
    }

    // Best-effort non-blocking TLS close_notify on clean shutdown.
    if (tls_ && tls_->ssl && sock_fd_ >= 0) {
        (void)SSL_shutdown(tls_->ssl);
        (void)tls_->flush_net_out(sock_fd_);
    }
    connected_.store(false, std::memory_order_release);
    cv_.notify_all();
}

}  // namespace xs::cast
