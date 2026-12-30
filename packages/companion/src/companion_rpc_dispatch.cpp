#include "posix_companion_service_impl.hpp"

#include <utility>

namespace xs::companion {

std::string PosixCompanionService::Impl::handle_tcp_line(const std::string &line,
                                                         const std::string &peer_ip,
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
            return encode_error_reply(
                {res.status, status_code_name(res.status), res.retry_after_s});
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
            return encode_error_reply(
                {res.status, status_code_name(res.status), res.retry_after_s});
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
            crypto_, bind_now_ms, tv_id, tv_label, udp_port, msg.auth_envelope.device_id,
            peer_label, peer_secret, elig);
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

}  // namespace xs::companion
