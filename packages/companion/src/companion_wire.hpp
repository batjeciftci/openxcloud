// Strict NDJSON wire framing and message codecs for the companion LAN protocol.
// Enforces <= 4096 B TCP lines, <= 1024 B UDP datagrams and zero NUL/control characters.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "domain/companion.hpp"

namespace xs::companion {

enum class LineStatus : uint8_t {
    NeedMore = 0,
    Line,
    TooLarge,
    InvalidChars,
};

struct DecodedMessage {
    MessageType type = MessageType::Unknown;
    bool legacy_unsupported = false;
    DiscoverMessage discover;
    DiscoverReplyMessage discover_reply;
    PairRequestMessage pair_request;
    PairChallengeMessage pair_challenge;
    PairConfirmMessage pair_confirm;
    PairCompleteMessage pair_complete;
    PairApprovalRequestMessage pair_approval_request;
    PairStatusMessage pair_status;
    PairStatusReplyMessage pair_status_reply;
    PairCancelMessage pair_cancel;
    AuthEnvelope auth_envelope;
    AckReply ack_reply;
    ControllerBindReply controller_bind_reply;
    TvStatusSnapshot status_reply;
    ErrorReply error_reply;
};

LineStatus take_ndjson_line(std::string &buffer, size_t max_bytes, std::string &line_out);

std::string encode_discover();
std::string encode_discover_reply(const DiscoverReplyMessage &msg);
std::string encode_pair_request(const PairRequestMessage &msg);
std::string encode_pair_challenge(const PairChallengeMessage &msg);
std::string encode_pair_confirm(const PairConfirmMessage &msg);
std::string encode_pair_complete(const PairCompleteMessage &msg);
std::string encode_pair_approval_request(const PairApprovalRequestMessage &msg);
std::string encode_pair_status(const PairStatusMessage &msg);
std::string encode_pair_status_reply(const PairStatusReplyMessage &msg);
std::string encode_pair_cancel(const PairCancelMessage &msg);
std::string encode_auth_envelope(const AuthEnvelope &env);
std::string encode_ack_reply(const AckReply &reply);
std::string encode_controller_bind_reply(const ControllerBindReply &reply);
std::string encode_status_reply(const TvStatusSnapshot &status);
std::string encode_error_reply(const ErrorReply &err);

bool decode_udp_message(std::string_view datagram, DecodedMessage &out);
bool decode_tcp_message(std::string_view line, DecodedMessage &out);

}  // namespace xs::companion
