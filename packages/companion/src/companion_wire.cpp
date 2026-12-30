#include "companion_wire.hpp"

#include <limits>
#include <nlohmann/json.hpp>

#include "application/companion_protocol.hpp"

namespace xs::companion {
namespace {

using nlohmann::json;

constexpr int kMaxJsonNestingDepth = 8;
constexpr int kMaxRetryAfterSeconds = 3600;

bool exceeds_json_nesting_depth(std::string_view raw, int max_depth) {
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (char ch : raw) {
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
            continue;
        }
        if (ch == '"') {
            in_string = true;
        } else if (ch == '{' || ch == '[') {
            if (++depth > max_depth) return true;
        } else if (ch == '}' || ch == ']') {
            if (depth > 0) --depth;
        }
    }
    return false;
}

bool read_u16(const json &j, const char *key, uint16_t &out) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_number_integer()) return false;
    if (it->is_number_unsigned()) {
        const uint64_t v = it->get<uint64_t>();
        if (v > 65535u) return false;
        out = static_cast<uint16_t>(v);
        return true;
    }
    const int64_t v = it->get<int64_t>();
    if (v < 0 || v > 65535) return false;
    out = static_cast<uint16_t>(v);
    return true;
}

bool read_u32(const json &j, const char *key, uint32_t &out) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_number_integer()) return false;
    if (it->is_number_unsigned()) {
        const uint64_t v = it->get<uint64_t>();
        if (v > std::numeric_limits<uint32_t>::max()) return false;
        out = static_cast<uint32_t>(v);
        return true;
    }
    const int64_t v = it->get<int64_t>();
    if (v < 0 || v > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

bool read_u64(const json &j, const char *key, uint64_t &out) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_number_integer()) return false;
    if (it->is_number_unsigned()) {
        out = it->get<uint64_t>();
        return true;
    }
    const int64_t v = it->get<int64_t>();
    if (v < 0) return false;
    out = static_cast<uint64_t>(v);
    return true;
}

bool read_i64(const json &j, const char *key, int64_t &out) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_number_integer()) return false;
    if (it->is_number_unsigned()) {
        const uint64_t v = it->get<uint64_t>();
        if (v > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) return false;
        out = static_cast<int64_t>(v);
        return true;
    }
    out = it->get<int64_t>();
    return true;
}

bool read_int_opt(const json &j, const char *key, int &out, int fallback, int max_clamped) {
    auto it = j.find(key);
    if (it == j.end()) {
        out = fallback;
        return true;
    }
    if (!it->is_number_integer()) return false;
    if (it->is_number_unsigned()) {
        const uint64_t v = it->get<uint64_t>();
        if (v > static_cast<uint64_t>(std::numeric_limits<int>::max())) return false;
        out = static_cast<int>(std::min<uint64_t>(v, static_cast<uint64_t>(max_clamped)));
        return true;
    }
    const int64_t v = it->get<int64_t>();
    if (v < 0 || v > static_cast<int64_t>(std::numeric_limits<int>::max())) return false;
    out = static_cast<int>(std::min<int64_t>(v, static_cast<int64_t>(max_clamped)));
    return true;
}

bool read_bool(const json &j, const char *key, bool &out) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_boolean()) return false;
    out = it->get<bool>();
    return true;
}

bool read_bool_opt(const json &j, const char *key, bool &out, bool fallback) {
    auto it = j.find(key);
    if (it == j.end()) {
        out = fallback;
        return true;
    }
    if (!it->is_boolean()) return false;
    out = it->get<bool>();
    return true;
}

bool read_string(const json &j, const char *key, std::string &out, size_t max_len) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return false;
    std::string val = it->get<std::string>();
    if (val.size() > max_len || has_control_or_nul(val)) return false;
    out = std::move(val);
    return true;
}

bool read_string_opt(const json &j, const char *key, std::string &out, size_t max_len) {
    auto it = j.find(key);
    if (it == j.end()) {
        out.clear();
        return true;
    }
    if (!it->is_string()) return false;
    std::string val = it->get<std::string>();
    if (val.size() > max_len || has_control_or_nul(val)) return false;
    out = std::move(val);
    return true;
}

std::string dump_bounded(const json &j, size_t max_bytes) {
    std::string s = j.dump();
    if (s.size() > max_bytes || has_control_or_nul(s)) return {};
    return s;
}

bool decode_json_common(std::string_view raw, size_t max_bytes, bool udp, DecodedMessage &out) {
    out = {};
    if (raw.empty() || raw.size() > max_bytes || has_control_or_nul(raw)) return false;
    if (exceeds_json_nesting_depth(raw, kMaxJsonNestingDepth)) return false;
    json j = json::parse(raw.begin(), raw.end(), nullptr, false);
    if (j.is_discarded() || !j.is_object()) return false;

    uint16_t version = 0;
    if (!read_u16(j, "v", version) || version != kProtocolVersion) return false;
    std::string type_str;
    if (!read_string(j, "type", type_str, 32)) return false;
    if (!udp && (type_str == "cast_prepare" || type_str == "cast_launch" ||
                 type_str == "cast_stop")) {
        out.type = MessageType::Unknown;
        out.legacy_unsupported = true;
        return true;
    }
    MessageType type = parse_message_type(type_str);
    if (!udp && type == MessageType::Unknown && type_str == "cast_reply") {
        type = MessageType::Ack;
    }
    if (type == MessageType::Unknown) return false;

    out.type = type;

    if (udp) {
        if (type == MessageType::Discover) {
            out.discover.version = version;
            return true;
        }
        if (type == MessageType::DiscoverReply) {
            auto &m = out.discover_reply;
            m.version = version;
            if (!read_string(j, "tv_id", m.tv_id, kIdHexLen) || !is_valid_id(m.tv_id)) return false;
            std::string raw_label;
            if (!read_string(j, "label", raw_label, 128)) return false;
            m.label = sanitize_label(raw_label, "OpenXCloud TV");
            if (!read_u16(j, "tcp_port", m.tcp_port) || m.tcp_port == 0) return false;
            if (!read_u32(j, "caps", m.caps)) return false;
            if (!read_bool(j, "pairing_open", m.pairing_open)) return false;
            return true;
        }
        return false;
    }

    // TCP messages
    switch (type) {
        case MessageType::PairRequest: {
            if (j.contains("request_id")) {
                if (j.contains("nonce_p") || j.contains("device_id")) return false;
                out.type = MessageType::PairApprovalRequest;
                auto &m = out.pair_approval_request;
                m.version = version;
                if (!read_string(j, "peer_id", m.peer_id, kIdHexLen) || !is_valid_id(m.peer_id))
                    return false;
                auto dnit = j.find("device_name");
                if (dnit == j.end() || !dnit->is_string()) return false;
                const std::string raw_name = dnit->get<std::string>();
                if (raw_name.size() > 128) return false;
                m.device_name = sanitize_approval_device_name(raw_name, "Phone");
                if (!read_string(j, "pk_p", m.pk_p, kKeyHexLen) || !is_valid_key_hex(m.pk_p))
                    return false;
                if (!read_string(j, "request_id", m.request_id, kRequestIdHexLen) ||
                    !is_valid_request_id(m.request_id))
                    return false;
                return true;
            }
            auto &m = out.pair_request;
            m.version = version;
            if (!read_string(j, "device_id", m.device_id, kIdHexLen) || !is_valid_id(m.device_id))
                return false;
            std::string raw_label;
            if (!read_string(j, "device_label", raw_label, 128)) return false;
            m.device_label = sanitize_label(raw_label, "Companion");
            if (!read_string(j, "pk_p", m.pk_p, kKeyHexLen) || !is_valid_key_hex(m.pk_p))
                return false;
            if (!read_string(j, "nonce_p", m.nonce_p, kNonceHexLen) || !is_valid_nonce(m.nonce_p))
                return false;
            return true;
        }
        case MessageType::PairStatus: {
            auto &m = out.pair_status;
            m.version = version;
            if (!read_string(j, "request_id", m.request_id, kRequestIdHexLen) ||
                !is_valid_request_id(m.request_id))
                return false;
            if (!read_string(j, "peer_id", m.peer_id, kIdHexLen) || !is_valid_id(m.peer_id))
                return false;
            return true;
        }
        case MessageType::PairCancel: {
            auto &m = out.pair_cancel;
            m.version = version;
            if (!read_string(j, "request_id", m.request_id, kRequestIdHexLen) ||
                !is_valid_request_id(m.request_id))
                return false;
            if (!read_string(j, "peer_id", m.peer_id, kIdHexLen) || !is_valid_id(m.peer_id))
                return false;
            return true;
        }
        case MessageType::PairStatusReply: {
            auto &m = out.pair_status_reply;
            m.version = version;
            std::string st_str;
            if (!read_string(j, "status", st_str, 24)) return false;
            m.status = parse_approval_status(st_str);
            if (m.status == ApprovalStatus::Unknown) return false;
            if (!read_string(j, "request_id", m.request_id, kRequestIdHexLen) ||
                !is_valid_request_id(m.request_id))
                return false;
            if (m.status == ApprovalStatus::Pending) {
                if (!read_string(j, "tv_id", m.tv_id, kIdHexLen) || !is_valid_id(m.tv_id))
                    return false;
                std::string raw_label;
                if (!read_string(j, "label", raw_label, 128)) return false;
                m.label = sanitize_label(raw_label, "OpenXCloud TV");
                if (!read_string(j, "pk_t", m.pk_t, kKeyHexLen) || !is_valid_key_hex(m.pk_t))
                    return false;
                if (!read_int_opt(j, "expires_in_s", m.expires_in_s, 30, 300)) return false;
                if (j.contains("caps") && !read_u32(j, "caps", m.caps)) return false;
            } else if (m.status == ApprovalStatus::Approved) {
                if (!read_string(j, "tv_id", m.tv_id, kIdHexLen) || !is_valid_id(m.tv_id))
                    return false;
                std::string raw_label;
                if (!read_string(j, "label", raw_label, 128)) return false;
                m.label = sanitize_label(raw_label, "OpenXCloud TV");
                if (!read_u32(j, "caps", m.caps)) return false;
                if (!read_string(j, "tv_proof", m.tv_proof, kKeyHexLen) ||
                    !is_valid_key_hex(m.tv_proof))
                    return false;
            }
            return true;
        }
        case MessageType::PairApprovalRequest:
            return false;
        case MessageType::PairChallenge: {
            auto &m = out.pair_challenge;
            m.version = version;
            if (!read_string(j, "tv_id", m.tv_id, kIdHexLen) || !is_valid_id(m.tv_id)) return false;
            std::string raw_label;
            if (!read_string(j, "label", raw_label, 128)) return false;
            m.label = sanitize_label(raw_label, "OpenXCloud TV");
            if (!read_string(j, "pk_t", m.pk_t, kKeyHexLen) || !is_valid_key_hex(m.pk_t))
                return false;
            if (!read_string(j, "nonce_t", m.nonce_t, kNonceHexLen) || !is_valid_nonce(m.nonce_t))
                return false;
            return true;
        }
        case MessageType::PairConfirm: {
            auto &m = out.pair_confirm;
            m.version = version;
            if (!read_string(j, "device_id", m.device_id, kIdHexLen) || !is_valid_id(m.device_id))
                return false;
            if (!read_string(j, "nonce_p", m.nonce_p, kNonceHexLen) || !is_valid_nonce(m.nonce_p))
                return false;
            if (!read_string(j, "phone_proof", m.phone_proof, kKeyHexLen) ||
                !is_valid_key_hex(m.phone_proof))
                return false;
            return true;
        }
        case MessageType::PairComplete: {
            auto &m = out.pair_complete;
            m.version = version;
            if (!read_string(j, "tv_id", m.tv_id, kIdHexLen) || !is_valid_id(m.tv_id)) return false;
            if (!read_u32(j, "caps", m.caps)) return false;
            if (!read_string(j, "tv_proof", m.tv_proof, kKeyHexLen) ||
                !is_valid_key_hex(m.tv_proof))
                return false;
            return true;
        }
        case MessageType::Status:
        case MessageType::Unpair:
        case MessageType::ControllerBind:
        case MessageType::ControllerInput:
        case MessageType::ControllerUnbind:
        case MessageType::CouchJoin:
        case MessageType::CouchState: {
            auto &env = out.auth_envelope;
            env.version = version;
            env.type = type;
            if (!read_string(j, "device_id", env.device_id, kIdHexLen) ||
                !is_valid_id(env.device_id))
                return false;
            if (!read_i64(j, "ts", env.ts)) return false;
            if (!read_u64(j, "seq", env.seq)) return false;
            if (!read_string(j, "nonce", env.nonce, kNonceHexLen) || !is_valid_nonce(env.nonce))
                return false;
            if (!read_string(j, "hmac", env.hmac, kKeyHexLen) || !is_valid_key_hex(env.hmac))
                return false;
            if (type == MessageType::ControllerUnbind) {
                auto pit = j.find("payload");
                if (pit != j.end()) {
                    if (!pit->is_object()) return false;
                    if (pit->contains("bind_id") && !read_u32(*pit, "bind_id", env.bind_id)) {
                        return false;
                    }
                }
            }
            return true;
        }
        case MessageType::ControllerBindReply: {
            auto &r = out.controller_bind_reply;
            std::string code_str;
            if (!read_string(j, "code", code_str, 32)) return false;
            r.code = parse_status_code(code_str);
            if (!read_string_opt(j, "detail", r.detail, 64)) return false;
            if (!read_u32(j, "bind_id", r.bind_id)) return false;
            if (!read_string(j, "bind_nonce", r.bind_nonce, kNonceHexLen)) return false;
            if (!read_u16(j, "udp_port", r.udp_port)) return false;
            if (r.code == StatusCode::Ok) {
                if (r.bind_id == 0u || !is_valid_nonce(r.bind_nonce) || r.udp_port == 0u) {
                    return false;
                }
            }
            if (!read_int_opt(j, "deadman_ms", r.deadman_ms,
                              static_cast<int>(kControllerDeadmanMs), 10000)) {
                return false;
            }
            if (!read_int_opt(j, "keepalive_ms", r.keepalive_ms,
                              static_cast<int>(kControllerKeepaliveMs), 5000)) {
                return false;
            }
            std::string raw_label;
            if (!read_string_opt(j, "tv_label", raw_label, 128)) return false;
            r.tv_label = sanitize_label(raw_label, "OpenXCloud TV");
            if (!read_bool_opt(j, "rumble_supported", r.rumble_supported, false)) return false;
            return true;
        }
        case MessageType::Ack: {
            auto &r = out.ack_reply;
            std::string code_str;
            if (!read_string(j, "code", code_str, 32)) return false;
            r.code = parse_status_code(code_str);
            if (!read_string_opt(j, "detail", r.detail, 64)) return false;
            return true;
        }
        case MessageType::StatusReply: {
            auto &st = out.status_reply;
            if (!read_string(j, "tv_id", st.tv_id, kIdHexLen) || !is_valid_id(st.tv_id))
                return false;
            std::string raw_label;
            if (!read_string(j, "label", raw_label, 128)) return false;
            st.label = sanitize_label(raw_label, "OpenXCloud TV");
            if (!read_u32(j, "caps", st.caps)) return false;
            if (!read_bool(j, "signed_in", st.signed_in)) return false;
            if (!read_bool(j, "busy", st.busy)) return false;
            if (!read_bool(j, "active_session", st.active_session)) return false;
            return true;
        }
        case MessageType::Error: {
            auto &e = out.error_reply;
            std::string code_str;
            if (!read_string(j, "code", code_str, 32)) return false;
            e.code = parse_status_code(code_str);
            if (!read_string_opt(j, "detail", e.detail, 64)) return false;
            if (!read_int_opt(j, "retry_after_s", e.retry_after_s, 0, kMaxRetryAfterSeconds))
                return false;
            return true;
        }
        case MessageType::Discover:
        case MessageType::DiscoverReply:
        case MessageType::Unknown:
            return false;
    }
    return false;
}

}  // namespace

LineStatus take_ndjson_line(std::string &buffer, size_t max_bytes, std::string &line_out) {
    line_out.clear();
    for (size_t i = 0; i < buffer.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(buffer[i]);
        if (c == '\n') {
            size_t len = i;
            if (len > 0 && buffer[len - 1] == '\r') --len;
            if (len > max_bytes) return LineStatus::TooLarge;
            for (size_t k = 0; k < len; ++k) {
                const unsigned char ch = static_cast<unsigned char>(buffer[k]);
                if (ch < 0x20 || ch == 0x7F) return LineStatus::InvalidChars;
            }
            line_out = buffer.substr(0, len);
            buffer.erase(0, i + 1);
            return LineStatus::Line;
        }
        if (c == '\0' || (c < 0x20 && c != '\r') || c == 0x7F) {
            return LineStatus::InvalidChars;
        }
        if (i >= max_bytes + 1) return LineStatus::TooLarge;
    }
    if (buffer.size() > max_bytes + 1) return LineStatus::TooLarge;
    return LineStatus::NeedMore;
}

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

bool decode_udp_message(std::string_view datagram, DecodedMessage &out) {
    return decode_json_common(datagram, kMaxUdpDatagramBytes, true, out);
}

bool decode_tcp_message(std::string_view line, DecodedMessage &out) {
    return decode_json_common(line, kMaxTcpFrameBytes, false, out);
}

}  // namespace xs::companion
