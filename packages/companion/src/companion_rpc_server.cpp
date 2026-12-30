#include "posix_companion_service_impl.hpp"

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <utility>

#include "ports/log_port.hpp"

namespace xs::companion {

void PosixCompanionService::Impl::close_listener_sockets(std::vector<TcpClient> &clients) {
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

bool PosixCompanionService::Impl::open_listener_sockets(std::string *error) {
    ports::CompanionConfig cfg;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        cfg = config_;
    }

    const uint16_t want_udp = cfg.udp_port != 0 ? cfg.udp_port : resume_udp_port_;
    const uint16_t want_tcp = cfg.tcp_port != 0 ? cfg.tcp_port : resume_tcp_port_;

    int ufd = -1;
    uint16_t uport = 0;
    if (!detail::bind_udp_socket(cfg.bind_host, want_udp, true, ufd, uport, error)) {
        if (want_udp != 0 && cfg.udp_port == 0) {
            if (!detail::bind_udp_socket(cfg.bind_host, 0, true, ufd, uport, error)) return false;
        } else {
            return false;
        }
    }

    int tfd = -1;
    uint16_t tport = 0;
    if (!detail::bind_tcp_listen_socket(cfg.bind_host, want_tcp, tfd, tport, error)) {
        if (want_tcp != 0 && cfg.tcp_port == 0) {
            if (!detail::bind_tcp_listen_socket(cfg.bind_host, 0, tfd, tport, error)) {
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

void PosixCompanionService::Impl::flush_client_output(TcpClient &client, bool &drop) {
    while (client.out_off < client.outbuf.size()) {
        const ssize_t n = ::send(client.fd, client.outbuf.data() + client.out_off,
                                 client.outbuf.size() - client.out_off, detail::send_flags());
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
        client.last_activity_ms = detail::steady_now_ms();
    }
    client.outbuf.clear();
    client.out_off = 0;
    if (client.close_after_write) drop = true;
}

void PosixCompanionService::Impl::drain_client_lines(TcpClient &client, bool &drop) {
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
        if (client.outbuf.size() - client.out_off > detail::kMaxClientOutbufBytes) {
            drop = true;
            break;
        }
    }
}

void PosixCompanionService::Impl::worker_loop() {
    std::vector<TcpClient> clients;
    double discovery_tokens = static_cast<double>(kDiscoveryRateLimitPerSec);
    int64_t discovery_last_ms = detail::steady_now_ms();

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

        const int64_t wall_now = detail::steady_now_ms();
        int poll_timeout_ms = controller_bind_.active() ? 50 : 250;
        for (auto it = clients.begin(); it != clients.end();) {
            const size_t pending_out = it->outbuf.size() - it->out_off;
            const int64_t elapsed = wall_now - it->last_activity_ms;
            const bool done_closing = it->close_after_write && pending_out == 0;
            const bool out_overflow = pending_out > detail::kMaxClientOutbufBytes;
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
            const short ev = (c.close_after_write || pending_out > 0) ? POLLOUT : POLLIN;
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

                const int64_t now_bucket = detail::steady_now_ms();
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
                    (void)::sendto(udp_fd_, wire.data(), wire.size(), detail::send_flags(),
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
                detail::configure_accepted_socket(cfd, idle_timeout_ms);
                if (clients.size() >= kMaxConcurrentClients) {
                    const std::string busy =
                        encode_error_reply({StatusCode::Busy, "too_many_clients", 1}) + "\n";
                    (void)::send(cfd, busy.data(), busy.size(), detail::send_flags());
                    ::close(cfd);
                    continue;
                }
                TcpClient c;
                c.fd = cfd;
                char ip_buf[INET_ADDRSTRLEN] = {};
                if (::inet_ntop(AF_INET, &peer_addr.sin_addr, ip_buf, sizeof(ip_buf))) {
                    c.peer_ip = ip_buf;
                }
                c.last_activity_ms = detail::steady_now_ms();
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
                        client.last_activity_ms = detail::steady_now_ms();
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
                                client.out_off >= client.outbuf.size() && !client.inbuf.empty();
                 ++extra) {
                const size_t before_in = client.inbuf.size();
                drain_client_lines(client, drop);
                if (!drop && client.out_off < client.outbuf.size()) {
                    flush_client_output(client, drop);
                }
                if (client.inbuf.size() == before_in) break;
            }
            if (!drop && client.outbuf.size() - client.out_off > detail::kMaxClientOutbufBytes) {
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

}  // namespace xs::companion
