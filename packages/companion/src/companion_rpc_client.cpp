#include "posix_companion_service_impl.hpp"

#if XC_ENABLE_COMPANION_SENDER

#include <algorithm>

namespace xs::companion {

Result<DecodedMessage> PosixCompanionService::Impl::tcp_exchange_single(
    const std::string &host, uint16_t tcp_port, const std::string &wire_line, int timeout_ms,
    const ports::CompanionPort::CancelCheck &cancelled) {
    if (detail::is_cancelled(cancelled)) {
        return Result<DecodedMessage>::failure({"cancelled", "companion.cancelled"});
    }
    const int clamped_timeout = std::clamp(timeout_ms, 100, 15000);
    const int64_t deadline = detail::steady_now_ms() + clamped_timeout;
    detail::ScopedFd sock;
    if (!detail::connect_tcp_nonblocking(host, tcp_port, clamped_timeout, sock, cancelled)) {
        if (detail::is_cancelled(cancelled)) {
            return Result<DecodedMessage>::failure({"cancelled", "companion.cancelled"});
        }
        return Result<DecodedMessage>::failure({"network_error", "companion.tv_unreachable"});
    }
    if (!detail::send_all_nonblocking(sock.fd, wire_line + "\n", deadline, cancelled)) {
        if (detail::is_cancelled(cancelled)) {
            return Result<DecodedMessage>::failure({"cancelled", "companion.cancelled"});
        }
        return Result<DecodedMessage>::failure({"network_error", "companion.send_failed"});
    }
    std::string inbuf;
    std::string line;
    if (!detail::recv_line_nonblocking(sock.fd, inbuf, deadline, line, cancelled)) {
        if (detail::is_cancelled(cancelled)) {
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

void PosixCompanionService::Impl::send_tcp_oneway(
    const std::string &host, uint16_t tcp_port, const std::string &wire_line, int timeout_ms,
    const ports::CompanionPort::CancelCheck &abort_check) {
    if (detail::is_cancelled(abort_check)) return;
    const int clamped_timeout = std::clamp(timeout_ms, 10, 500);
    const int64_t deadline = detail::steady_now_ms() + clamped_timeout;
    detail::ScopedFd sock;
    if (!detail::connect_tcp_nonblocking(host, tcp_port, clamped_timeout, sock, abort_check)) {
        return;
    }
    (void)detail::send_all_nonblocking(sock.fd, wire_line + "\n", deadline, abort_check);
}

Result<DecodedMessage> PosixCompanionService::Impl::send_signed_command(
    const std::string &tv_id, MessageType type, uint32_t bind_id, int timeout_ms,
    const ports::CompanionPort::CancelCheck &cancelled) {
    if (detail::is_cancelled(cancelled)) {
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
            return Result<DecodedMessage>::failure({"unauthorized", "companion.tv_not_paired"});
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

    return tcp_exchange_single(host, port, wire, std::clamp(timeout_ms, 200, 15000), cancelled);
}

Result<TvStatusSnapshot> PosixCompanionService::Impl::query_status(
    const std::string &tv_id, int timeout_ms,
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

Result<void> PosixCompanionService::Impl::send_unpair(
    const std::string &tv_id, int timeout_ms,
    const ports::CompanionPort::CancelCheck &cancelled) {
    auto res = send_signed_command(tv_id, MessageType::Unpair, 0u, timeout_ms, cancelled);
    if (!detail::is_cancelled(cancelled)) {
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

Result<ControllerBindReply> PosixCompanionService::Impl::bind_controller(
    const std::string &tv_id, int timeout_ms,
    const ports::CompanionPort::CancelCheck &cancelled) {
    auto res = send_signed_command(tv_id, MessageType::ControllerBind, 0u, timeout_ms, cancelled);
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
            return Result<ControllerBindReply>::failure({code, std::string("companion.") + code});
        }
        return res->controller_bind_reply;
    }
    return Result<ControllerBindReply>::failure({"invalid_message", "companion.unexpected_reply"});
}

Result<void> PosixCompanionService::Impl::unbind_controller(
    const std::string &tv_id, uint32_t bind_id, int timeout_ms,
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

}  // namespace xs::companion

#endif  // XC_ENABLE_COMPANION_SENDER
