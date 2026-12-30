// Hand-encoded proto2 CASTV2 `CastMessage` codec, 4-byte BE framing (64 KiB cap),
// and control-namespace JSON builders/parsers. Zero libprotobuf dependency.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "cast_config.hpp"

namespace xs::cast {

enum class CastPayloadType : uint32_t {
    String = 0,
    Binary = 1,
};

struct CastMessage {
    uint32_t protocol_version = 0;  // CASTV2_1_0 (required proto2 field 1)
    std::string source_id;          // required proto2 field 2
    std::string destination_id;     // required proto2 field 3
    std::string ns;                 // required proto2 field 4 (`namespace`)
    CastPayloadType payload_type = CastPayloadType::String;  // required proto2 field 5
    std::string payload_utf8;                                // optional proto2 field 6
    std::vector<uint8_t> payload_binary;                     // optional proto2 field 7
};

// Encodes `CastMessage` to proto2 wire bytes (always emitting required fields 1 and 5 even when 0).
// Fails if required string fields are empty or encoded size exceeds kMaxCastFrameBytes.
bool encode_cast_message(const CastMessage &msg, std::vector<uint8_t> &out);

// Decodes proto2 wire bytes into `CastMessage`, skipping unknown fields safely by wire type
// and rejecting groups (wire types 3/4), truncated varints, or missing required fields.
bool decode_cast_message(const uint8_t *data, size_t len, CastMessage &out);

// Encodes `CastMessage` with a 4-byte big-endian length prefix (`1 <= len <= kMaxCastFrameBytes`).
bool frame_cast_message(const CastMessage &msg, std::vector<uint8_t> &out);

enum class FrameParseStatus : uint8_t {
    NeedMore = 0,
    Ok = 1,
    Invalid = 2,
};

// Attempts to parse one length-prefixed CASTV2 frame from `buf`.
// Rejects `frame_len == 0` or `frame_len > kMaxCastFrameBytes` with `Invalid`.
FrameParseStatus try_unframe_cast_message(const uint8_t *buf, size_t buf_len, CastMessage &out,
                                          size_t &consumed);

// Standard CASTV2 control and OpenXCloud custom namespace message builders.
CastMessage make_connect_message(const std::string &source_id, const std::string &destination_id);
CastMessage make_close_message(const std::string &source_id, const std::string &destination_id);
CastMessage make_ping_message(const std::string &source_id = kCastPlatformSenderId,
                              const std::string &destination_id = kCastPlatformReceiverId);
CastMessage make_pong_message(const std::string &source_id = kCastPlatformSenderId,
                              const std::string &destination_id = kCastPlatformReceiverId);
CastMessage make_get_status_message(int request_id,
                                    const std::string &source_id = kCastPlatformSenderId);
CastMessage make_launch_message(int request_id, const std::string &app_id,
                                const std::string &source_id = kCastPlatformSenderId);
CastMessage make_stop_message(int request_id, const std::string &session_id,
                              const std::string &source_id = kCastPlatformSenderId);
CastMessage make_openxcloud_message(const std::string &source_id, const std::string &transport_id,
                                    const std::string &payload_json);

struct CastRunningApp {
    std::string app_id;
    std::string session_id;
    std::string transport_id;
    std::string display_name;
    std::vector<std::string> namespaces;

    bool has_namespace(std::string_view ns_name) const;
};

struct CastControlEvent {
    enum class Kind : uint8_t {
        Unknown = 0,
        Ping = 1,
        Pong = 2,
        Close = 3,
        ReceiverStatus = 4,
        LaunchError = 5,
    };

    Kind kind = Kind::Unknown;
    int request_id = 0;
    std::string error_reason;
    std::vector<CastRunningApp> applications;

    const CastRunningApp *find_app(std::string_view app_id) const;
};

// Parses `tp.heartbeat`, `tp.connection`, and `receiver` control messages.
CastControlEvent parse_cast_control_message(const CastMessage &msg);

}  // namespace xs::cast
