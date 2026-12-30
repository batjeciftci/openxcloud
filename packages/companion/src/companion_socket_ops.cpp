#include "posix_companion_service_impl.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>

namespace xs::companion::detail {
namespace {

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

}  // namespace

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

}  // namespace xs::companion::detail
