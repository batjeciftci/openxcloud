#include "posix_companion_service_impl.hpp"

#if XC_ENABLE_COMPANION_SENDER

#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

#include "companion_lan_addrs.hpp"

namespace xs::companion {

std::vector<DiscoveredTv> PosixCompanionService::Impl::discover_tvs(
    int timeout_ms, const std::string &target_host, uint16_t target_udp_port,
    const ports::CompanionPort::CancelCheck &cancelled) {
    const int clamped_timeout = std::clamp(timeout_ms, 100, 10000);
    if (target_udp_port == 0 || detail::is_cancelled(cancelled)) return {};

    int raw_fd = -1;
    uint16_t local_port = 0;
    const std::string bind_ip = target_host == "127.0.0.1" ? "127.0.0.1" : "";
    if (!detail::bind_udp_socket(bind_ip, 0, true, raw_fd, local_port, nullptr)) return {};
    detail::ScopedFd sock(raw_fd);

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
            (void)::sendto(sock.fd, probe.data(), probe.size(), detail::send_flags(),
                           reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
        }
    };

    DiscoveryTable table;
    const int64_t start_wall = detail::steady_now_ms();
    const int64_t deadline = start_wall + clamped_timeout;
    const int64_t retry1 = start_wall + std::min(400, clamped_timeout / 3);
    const int64_t retry2 = start_wall + std::min(900, (clamped_timeout * 2) / 3);
    bool sent1 = retry1 <= start_wall + 50;
    bool sent2 = retry2 <= retry1 + 50;

    send_probe();

    while (true) {
        if (detail::is_cancelled(cancelled)) break;
        const int64_t now_wall = detail::steady_now_ms();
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

    if (detail::is_cancelled(cancelled)) return {};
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

Result<PairedTv> PosixCompanionService::Impl::pair_with_tv(
    const std::string &host, uint16_t tcp_port, const std::string &pin,
    const std::string &expected_fp, const std::string &device_label, int timeout_ms,
    const ports::CompanionPort::CancelCheck &cancelled) {
    if (detail::is_cancelled(cancelled)) {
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
    const int64_t deadline = detail::steady_now_ms() + clamped_timeout;

    detail::ScopedFd sock;
    if (!detail::connect_tcp_nonblocking(host, tcp_port, clamped_timeout, sock, cancelled)) {
        cleanup_kp();
        if (detail::is_cancelled(cancelled)) {
            return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
        }
        return Result<PairedTv>::failure({"network_error", "companion.tv_unreachable"});
    }

    const std::string req_wire = encode_pair_request(req_msg) + "\n";
    if (!detail::send_all_nonblocking(sock.fd, req_wire, deadline, cancelled)) {
        cleanup_kp();
        if (detail::is_cancelled(cancelled)) {
            return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
        }
        return Result<PairedTv>::failure({"network_error", "companion.send_failed"});
    }

    std::string inbuf;
    std::string line;
    if (!detail::recv_line_nonblocking(sock.fd, inbuf, deadline, line, cancelled)) {
        cleanup_kp();
        if (detail::is_cancelled(cancelled)) {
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
    if (!detail::send_all_nonblocking(sock.fd, confirm_wire, deadline, cancelled)) {
        openssl_cleanse(pair_key.data(), pair_key.size());
        cleanup_kp();
        if (detail::is_cancelled(cancelled)) {
            return Result<PairedTv>::failure({"cancelled", "companion.cancelled"});
        }
        return Result<PairedTv>::failure({"network_error", "companion.send_failed"});
    }

    if (!detail::recv_line_nonblocking(sock.fd, inbuf, deadline, line, cancelled)) {
        openssl_cleanse(pair_key.data(), pair_key.size());
        cleanup_kp();
        if (detail::is_cancelled(cancelled)) {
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

void PosixCompanionService::Impl::upsert_paired_tv_and_persist(const PairedTv &tv) {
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

Result<PairedTv> PosixCompanionService::Impl::request_pair_approval(
    const std::string &host, uint16_t tcp_port, const std::string &device_label,
    const ports::CompanionPort::ApprovalPendingCallback &on_pending, int timeout_ms,
    const ports::CompanionPort::CancelCheck &cancelled,
    const ports::CompanionPort::CancelCheck &fast_shutdown) {
    if (detail::is_cancelled(cancelled) || detail::is_cancelled(fast_shutdown)) {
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
        return detail::is_cancelled(cancelled) || detail::is_cancelled(fast_shutdown);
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
        if (detail::is_cancelled(fast_shutdown)) return;
        PairCancelMessage cancel_msg;
        cancel_msg.version = kProtocolVersion;
        cancel_msg.request_id = req_msg.request_id;
        cancel_msg.peer_id = my_id;
        const std::string cancel_wire = encode_pair_cancel(cancel_msg);
        send_tcp_oneway(host, tcp_port, cancel_wire, 120, fast_shutdown);
    };

    const int clamped_total = std::clamp(timeout_ms, 1000, 45000);
    const int64_t deadline = detail::steady_now_ms() + clamped_total;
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
            if (detail::steady_now_ms() >= deadline) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        const int64_t rem_ms = deadline - detail::steady_now_ms();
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

}  // namespace xs::companion

#endif  // XC_ENABLE_COMPANION_SENDER
