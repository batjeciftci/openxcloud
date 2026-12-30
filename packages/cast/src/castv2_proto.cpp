#include "castv2_proto.hpp"

#include <nlohmann/json.hpp>

namespace xs::cast {
namespace {

using json = nlohmann::json;

// Max valid protobuf field number is 2^29 - 1 (RFC/Protobuf spec).
constexpr uint64_t kMaxProtobufFieldNumber = 536870911ull;

std::string json_string_or(const json &obj, const char *key, std::string fallback = {}) {
    const auto it = obj.find(key);
    if (it != obj.end() && it->is_string()) return it->get<std::string>();
    return fallback;
}

void append_varint(std::vector<uint8_t> &out, uint64_t value) {
    do {
        uint8_t byte = static_cast<uint8_t>(value & 0x7Fu);
        value >>= 7;
        if (value != 0u) byte |= 0x80u;
        out.push_back(byte);
    } while (value != 0u);
}

void append_tag(std::vector<uint8_t> &out, uint32_t field_number, uint8_t wire_type) {
    append_varint(out, (static_cast<uint64_t>(field_number) << 3) | wire_type);
}

void append_bytes_field(std::vector<uint8_t> &out, uint32_t field_number, const uint8_t *data,
                        size_t len) {
    append_tag(out, field_number, 2u);
    append_varint(out, static_cast<uint64_t>(len));
    if (len > 0 && data) {
        out.insert(out.end(), data, data + len);
    }
}

void append_string_field(std::vector<uint8_t> &out, uint32_t field_number,
                         const std::string &value) {
    append_bytes_field(out, field_number, reinterpret_cast<const uint8_t *>(value.data()),
                       value.size());
}

bool read_varint(const uint8_t *data, size_t len, size_t &pos, uint64_t &out) {
    out = 0;
    int shift = 0;
    for (int i = 0; i < 10; ++i) {
        if (pos >= len) return false;
        const uint8_t byte = data[pos++];
        if (i == 9 && (byte & 0xFEu) != 0u) {
            // 10th byte of uint64 varint can carry only bit 0 without overflow.
            return false;
        }
        out |= static_cast<uint64_t>(byte & 0x7Fu) << shift;
        if ((byte & 0x80u) == 0u) return true;
        shift += 7;
    }
    return false;
}

bool skip_unknown_field(uint8_t wire_type, const uint8_t *data, size_t len, size_t &pos) {
    switch (wire_type) {
        case 0: {
            uint64_t ignored = 0;
            return read_varint(data, len, pos, ignored);
        }
        case 1: {
            if (len - pos < 8) return false;
            pos += 8;
            return true;
        }
        case 2: {
            uint64_t flen = 0;
            if (!read_varint(data, len, pos, flen)) return false;
            if (flen > static_cast<uint64_t>(len - pos)) return false;
            pos += static_cast<size_t>(flen);
            return true;
        }
        case 5: {
            if (len - pos < 4) return false;
            pos += 4;
            return true;
        }
        default:
            // Reject deprecated groups (wire types 3, 4) and invalid wire types (> 5).
            return false;
    }
}

uint32_t read_be32(const uint8_t *p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

}  // namespace

bool encode_cast_message(const CastMessage &msg, std::vector<uint8_t> &out) {
    out.clear();
    if (msg.source_id.empty() || msg.destination_id.empty() || msg.ns.empty()) return false;
    if (msg.payload_type != CastPayloadType::String && msg.payload_type != CastPayloadType::Binary) {
        return false;
    }

    const size_t approx_payload =
        msg.payload_type == CastPayloadType::String ? msg.payload_utf8.size()
                                                    : msg.payload_binary.size();
    out.reserve(32 + msg.source_id.size() + msg.destination_id.size() + msg.ns.size() +
                approx_payload);

    // Field 1: required ProtocolVersion protocol_version = 1 (always emitted even when 0).
    append_tag(out, 1u, 0u);
    append_varint(out, msg.protocol_version);

    // Field 2: required string source_id = 2.
    append_string_field(out, 2u, msg.source_id);

    // Field 3: required string destination_id = 3.
    append_string_field(out, 3u, msg.destination_id);

    // Field 4: required string namespace = 4.
    append_string_field(out, 4u, msg.ns);

    // Field 5: required PayloadType payload_type = 5 (always emitted even when 0).
    append_tag(out, 5u, 0u);
    append_varint(out, static_cast<uint64_t>(msg.payload_type));

    // Field 6 or 7: optional payload_utf8 / payload_binary.
    if (msg.payload_type == CastPayloadType::String) {
        append_string_field(out, 6u, msg.payload_utf8);
    } else {
        append_bytes_field(out, 7u, msg.payload_binary.data(), msg.payload_binary.size());
    }

    if (out.empty() || out.size() > kMaxCastFrameBytes) {
        out.clear();
        return false;
    }
    return true;
}

bool decode_cast_message(const uint8_t *data, size_t len, CastMessage &out) {
    out = {};
    if (!data || len == 0 || len > kMaxCastFrameBytes) return false;

    bool has_version = false;
    bool has_source = false;
    bool has_dest = false;
    bool has_ns = false;
    bool has_payload_type = false;

    size_t pos = 0;
    while (pos < len) {
        uint64_t tag = 0;
        if (!read_varint(data, len, pos, tag)) return false;
        const uint64_t raw_field = tag >> 3;
        const uint8_t wire_type = static_cast<uint8_t>(tag & 0x07u);
        if (raw_field == 0u || raw_field > kMaxProtobufFieldNumber) return false;
        const uint32_t field_number = static_cast<uint32_t>(raw_field);

        switch (field_number) {
            case 1: {
                if (wire_type != 0u) return false;
                uint64_t v = 0;
                if (!read_varint(data, len, pos, v) || v != 0u) return false;
                out.protocol_version = static_cast<uint32_t>(v);
                has_version = true;
                break;
            }
            case 2:
            case 3:
            case 4:
            case 6: {
                if (wire_type != 2u) return false;
                uint64_t slen = 0;
                if (!read_varint(data, len, pos, slen)) return false;
                if (slen > static_cast<uint64_t>(len - pos)) return false;
                std::string value(reinterpret_cast<const char *>(data + pos),
                                  static_cast<size_t>(slen));
                pos += static_cast<size_t>(slen);
                if (field_number == 2) {
                    out.source_id = std::move(value);
                    has_source = true;
                } else if (field_number == 3) {
                    out.destination_id = std::move(value);
                    has_dest = true;
                } else if (field_number == 4) {
                    out.ns = std::move(value);
                    has_ns = true;
                } else {
                    out.payload_utf8 = std::move(value);
                }
                break;
            }
            case 5: {
                if (wire_type != 0u) return false;
                uint64_t v = 0;
                if (!read_varint(data, len, pos, v) || v > 1u) return false;
                out.payload_type = static_cast<CastPayloadType>(v);
                has_payload_type = true;
                break;
            }
            case 7: {
                if (wire_type != 2u) return false;
                uint64_t blen = 0;
                if (!read_varint(data, len, pos, blen)) return false;
                if (blen > static_cast<uint64_t>(len - pos)) return false;
                out.payload_binary.assign(data + pos, data + pos + static_cast<size_t>(blen));
                pos += static_cast<size_t>(blen);
                break;
            }
            default:
                if (!skip_unknown_field(wire_type, data, len, pos)) return false;
                break;
        }
    }

    if (!has_version || !has_source || !has_dest || !has_ns || !has_payload_type) return false;
    if (out.source_id.empty() || out.destination_id.empty() || out.ns.empty()) return false;
    return true;
}

bool frame_cast_message(const CastMessage &msg, std::vector<uint8_t> &out) {
    out.clear();
    std::vector<uint8_t> body;
    if (!encode_cast_message(msg, body)) return false;
    if (body.empty() || body.size() > kMaxCastFrameBytes) return false;

    const uint32_t body_len = static_cast<uint32_t>(body.size());
    out.reserve(4 + body.size());
    out.push_back(static_cast<uint8_t>((body_len >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((body_len >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((body_len >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(body_len & 0xFFu));
    out.insert(out.end(), body.begin(), body.end());
    return true;
}

FrameParseStatus try_unframe_cast_message(const uint8_t *buf, size_t buf_len, CastMessage &out,
                                          size_t &consumed) {
    consumed = 0;
    if (!buf || buf_len < 4) return FrameParseStatus::NeedMore;

    const uint32_t frame_len = read_be32(buf);
    if (frame_len == 0u || frame_len > kMaxCastFrameBytes) return FrameParseStatus::Invalid;
    if (buf_len - 4 < frame_len) return FrameParseStatus::NeedMore;

    if (!decode_cast_message(buf + 4, frame_len, out)) return FrameParseStatus::Invalid;
    consumed = 4u + static_cast<size_t>(frame_len);
    return FrameParseStatus::Ok;
}

CastMessage make_connect_message(const std::string &source_id, const std::string &destination_id) {
    CastMessage msg;
    msg.source_id = source_id;
    msg.destination_id = destination_id;
    msg.ns = kCastNamespaceConnection;
    msg.payload_type = CastPayloadType::String;
    msg.payload_utf8 = json{
        {"type", "CONNECT"},
        {"origin", json::object()},
        {"userAgent", "OpenXCloud"},
        {"senderInfo",
         {{"sdkType", 2},
          {"version", "1.0"},
          {"browserVersion", "1.0"},
          {"platform", 4},
          {"systemVersion", "1.0"},
          {"connectionType", 1}}},
    }
                           .dump();
    return msg;
}

CastMessage make_close_message(const std::string &source_id, const std::string &destination_id) {
    CastMessage msg;
    msg.source_id = source_id;
    msg.destination_id = destination_id;
    msg.ns = kCastNamespaceConnection;
    msg.payload_type = CastPayloadType::String;
    msg.payload_utf8 = R"({"type":"CLOSE"})";
    return msg;
}

CastMessage make_ping_message(const std::string &source_id, const std::string &destination_id) {
    CastMessage msg;
    msg.source_id = source_id;
    msg.destination_id = destination_id;
    msg.ns = kCastNamespaceHeartbeat;
    msg.payload_type = CastPayloadType::String;
    msg.payload_utf8 = R"({"type":"PING"})";
    return msg;
}

CastMessage make_pong_message(const std::string &source_id, const std::string &destination_id) {
    CastMessage msg;
    msg.source_id = source_id;
    msg.destination_id = destination_id;
    msg.ns = kCastNamespaceHeartbeat;
    msg.payload_type = CastPayloadType::String;
    msg.payload_utf8 = R"({"type":"PONG"})";
    return msg;
}

CastMessage make_get_status_message(int request_id, const std::string &source_id) {
    CastMessage msg;
    msg.source_id = source_id;
    msg.destination_id = kCastPlatformReceiverId;
    msg.ns = kCastNamespaceReceiver;
    msg.payload_type = CastPayloadType::String;
    msg.payload_utf8 = json{{"type", "GET_STATUS"}, {"requestId", request_id}}.dump();
    return msg;
}

CastMessage make_launch_message(int request_id, const std::string &app_id,
                                const std::string &source_id) {
    CastMessage msg;
    msg.source_id = source_id;
    msg.destination_id = kCastPlatformReceiverId;
    msg.ns = kCastNamespaceReceiver;
    msg.payload_type = CastPayloadType::String;
    msg.payload_utf8 =
        json{{"type", "LAUNCH"}, {"requestId", request_id}, {"appId", app_id}}.dump();
    return msg;
}

CastMessage make_stop_message(int request_id, const std::string &session_id,
                              const std::string &source_id) {
    CastMessage msg;
    msg.source_id = source_id;
    msg.destination_id = kCastPlatformReceiverId;
    msg.ns = kCastNamespaceReceiver;
    msg.payload_type = CastPayloadType::String;
    msg.payload_utf8 =
        json{{"type", "STOP"}, {"requestId", request_id}, {"sessionId", session_id}}.dump();
    return msg;
}

CastMessage make_openxcloud_message(const std::string &source_id, const std::string &transport_id,
                                    const std::string &payload_json) {
    CastMessage msg;
    msg.source_id = source_id;
    msg.destination_id = transport_id;
    msg.ns = kCastNamespaceOpenXCloud;
    msg.payload_type = CastPayloadType::String;
    msg.payload_utf8 = payload_json;
    return msg;
}

bool CastRunningApp::has_namespace(std::string_view ns_name) const {
    for (const auto &entry : namespaces) {
        if (entry == ns_name) return true;
    }
    return false;
}

const CastRunningApp *CastControlEvent::find_app(std::string_view app_id) const {
    for (const auto &app : applications) {
        if (app.app_id == app_id) return &app;
    }
    return nullptr;
}

CastControlEvent parse_cast_control_message(const CastMessage &msg) {
    CastControlEvent event;
    if (msg.payload_type != CastPayloadType::String) return event;
    if (msg.ns != kCastNamespaceHeartbeat && msg.ns != kCastNamespaceConnection &&
        msg.ns != kCastNamespaceReceiver) {
        return event;
    }
    const json payload = json::parse(msg.payload_utf8, nullptr, false);
    if (!payload.is_object()) return event;

    const std::string type = json_string_or(payload, "type");
    const auto req_it = payload.find("requestId");
    if (req_it != payload.end() && req_it->is_number_integer()) {
        event.request_id = req_it->get<int>();
    }

    if (msg.ns == kCastNamespaceHeartbeat) {
        if (type == "PING") event.kind = CastControlEvent::Kind::Ping;
        else if (type == "PONG") event.kind = CastControlEvent::Kind::Pong;
        return event;
    }
    if (msg.ns == kCastNamespaceConnection) {
        if (type == "CLOSE") event.kind = CastControlEvent::Kind::Close;
        return event;
    }

    if (type == "LAUNCH_ERROR") {
        event.kind = CastControlEvent::Kind::LaunchError;
        event.error_reason = json_string_or(payload, "reason", "UNKNOWN");
        return event;
    }
    if (type == "RECEIVER_STATUS") {
        event.kind = CastControlEvent::Kind::ReceiverStatus;
        const auto status_it = payload.find("status");
        if (status_it != payload.end() && status_it->is_object()) {
            const json &status = *status_it;
            const auto apps_it = status.find("applications");
            if (apps_it != status.end() && apps_it->is_array()) {
                for (const json &item : *apps_it) {
                    if (!item.is_object()) continue;
                    CastRunningApp app;
                    app.app_id = json_string_or(item, "appId");
                    app.session_id = json_string_or(item, "sessionId");
                    app.transport_id = json_string_or(item, "transportId");
                    app.display_name = json_string_or(item, "displayName");
                    const auto ns_it = item.find("namespaces");
                    if (ns_it != item.end() && ns_it->is_array()) {
                        for (const json &ns_item : *ns_it) {
                            if (ns_item.is_object()) {
                                const std::string name = json_string_or(ns_item, "name");
                                if (!name.empty()) app.namespaces.push_back(name);
                            } else if (ns_item.is_string()) {
                                const std::string name = ns_item.get<std::string>();
                                if (!name.empty()) app.namespaces.push_back(name);
                            }
                        }
                    }
                    if (!app.app_id.empty()) event.applications.push_back(std::move(app));
                }
            }
        }
        return event;
    }
    return event;
}

}  // namespace xs::cast
