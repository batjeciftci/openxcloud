#include "companion_wire.hpp"

#include <nlohmann/json.hpp>

#include "application/companion_protocol.hpp"

namespace xs::companion {
namespace {

using nlohmann::json;

std::string dump_bounded(const json &j, size_t max_bytes) {
    std::string s = j.dump();
    if (s.size() > max_bytes || has_control_or_nul(s)) return {};
    return s;
}

}  // namespace

std::string encode_discover() {
    return dump_bounded(json{{"v", kProtocolVersion}, {"type", "discover"}}, kMaxUdpDatagramBytes);
}

std::string encode_discover_reply(const DiscoverReplyMessage &msg) {
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", "discover_reply"},
             {"tv_id", msg.tv_id},
             {"label", sanitize_label(msg.label, "OpenXCloud TV")},
             {"tcp_port", msg.tcp_port},
             {"caps", msg.caps},
             {"pairing_open", msg.pairing_open}},
        kMaxUdpDatagramBytes);
}

std::string encode_pair_request(const PairRequestMessage &msg) {
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", "pair_request"},
             {"device_id", msg.device_id},
             {"device_label", sanitize_label(msg.device_label, "Companion")},
             {"pk_p", msg.pk_p},
             {"nonce_p", msg.nonce_p}},
        kMaxTcpFrameBytes);
}

std::string encode_pair_challenge(const PairChallengeMessage &msg) {
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", "pair_challenge"},
             {"tv_id", msg.tv_id},
             {"label", sanitize_label(msg.label, "OpenXCloud TV")},
             {"pk_t", msg.pk_t},
             {"nonce_t", msg.nonce_t}},
        kMaxTcpFrameBytes);
}

std::string encode_pair_confirm(const PairConfirmMessage &msg) {
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", "pair_confirm"},
             {"device_id", msg.device_id},
             {"nonce_p", msg.nonce_p},
             {"phone_proof", msg.phone_proof}},
        kMaxTcpFrameBytes);
}

std::string encode_pair_complete(const PairCompleteMessage &msg) {
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", "pair_complete"},
             {"tv_id", msg.tv_id},
             {"caps", msg.caps},
             {"tv_proof", msg.tv_proof}},
        kMaxTcpFrameBytes);
}

std::string encode_pair_approval_request(const PairApprovalRequestMessage &msg) {
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", "pair_request"},
             {"peer_id", msg.peer_id},
             {"device_name", sanitize_approval_device_name(msg.device_name, "Phone")},
             {"pk_p", msg.pk_p},
             {"request_id", msg.request_id}},
        kMaxTcpFrameBytes);
}

std::string encode_pair_status(const PairStatusMessage &msg) {
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", "pair_status"},
             {"request_id", msg.request_id},
             {"peer_id", msg.peer_id}},
        kMaxTcpFrameBytes);
}

std::string encode_pair_cancel(const PairCancelMessage &msg) {
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", "pair_cancel"},
             {"request_id", msg.request_id},
             {"peer_id", msg.peer_id}},
        kMaxTcpFrameBytes);
}

std::string encode_pair_status_reply(const PairStatusReplyMessage &msg) {
    json j{{"v", kProtocolVersion},
           {"type", "pair_status_reply"},
           {"status", approval_status_name(msg.status)},
           {"request_id", msg.request_id}};
    if (msg.status == ApprovalStatus::Pending) {
        j["tv_id"] = msg.tv_id;
        j["label"] = sanitize_label(msg.label, "OpenXCloud TV");
        j["caps"] = msg.caps;
        j["pk_t"] = msg.pk_t;
        j["expires_in_s"] = msg.expires_in_s;
    } else if (msg.status == ApprovalStatus::Approved) {
        j["tv_id"] = msg.tv_id;
        j["label"] = sanitize_label(msg.label, "OpenXCloud TV");
        j["caps"] = msg.caps;
        j["tv_proof"] = msg.tv_proof;
    }
    return dump_bounded(j, kMaxTcpFrameBytes);
}

std::string encode_auth_envelope(const AuthEnvelope &env) {
    json payload = json::object();
    if (env.type == MessageType::ControllerUnbind) {
        payload = json{{"bind_id", env.bind_id}};
    }
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", message_type_name(env.type)},
             {"device_id", env.device_id},
             {"ts", env.ts},
             {"seq", env.seq},
             {"nonce", env.nonce},
             {"payload", std::move(payload)},
             {"hmac", env.hmac}},
        kMaxTcpFrameBytes);
}

std::string encode_ack_reply(const AckReply &reply) {
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", "ack"},
             {"code", status_code_name(reply.code)},
             {"detail", reply.detail}},
        kMaxTcpFrameBytes);
}

std::string encode_controller_bind_reply(const ControllerBindReply &reply) {
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", "controller_bind_reply"},
             {"code", status_code_name(reply.code)},
             {"detail", reply.detail},
             {"bind_id", reply.bind_id},
             {"bind_nonce", reply.bind_nonce},
             {"udp_port", reply.udp_port},
             {"deadman_ms", reply.deadman_ms},
             {"keepalive_ms", reply.keepalive_ms},
             {"tv_label", sanitize_label(reply.tv_label, "OpenXCloud TV")},
             {"rumble_supported", reply.rumble_supported}},
        kMaxTcpFrameBytes);
}

std::string encode_status_reply(const TvStatusSnapshot &status) {
    return dump_bounded(
        json{{"v", kProtocolVersion},
             {"type", "status_reply"},
             {"tv_id", status.tv_id},
             {"label", sanitize_label(status.label, "OpenXCloud TV")},
             {"caps", status.caps},
             {"signed_in", status.signed_in},
             {"busy", status.busy},
             {"active_session", status.active_session}},
        kMaxTcpFrameBytes);
}

std::string encode_error_reply(const ErrorReply &err) {
    json j = {{"v", kProtocolVersion},
              {"type", "error"},
              {"code", status_code_name(err.code)},
              {"detail", err.detail}};
    if (err.retry_after_s > 0) j["retry_after_s"] = err.retry_after_s;
    return dump_bounded(j, kMaxTcpFrameBytes);
}

}  // namespace xs::companion
