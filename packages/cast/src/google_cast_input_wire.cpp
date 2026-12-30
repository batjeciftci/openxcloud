#include "google_cast_input_wire.hpp"

#include <algorithm>
#include <limits>

#include <nlohmann/json.hpp>

namespace xs::cast {
namespace {

using json = nlohmann::json;

int16_t clamp_axis(int32_t v) {
    if (v < static_cast<int32_t>(PadAxis::kMin)) return PadAxis::kMin;
    if (v > static_cast<int32_t>(PadAxis::kMax)) return PadAxis::kMax;
    return static_cast<int16_t>(v);
}

void write_le16(uint8_t *p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void write_le32(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

uint16_t read_le16(const uint8_t *p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t read_le32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

bool read_u16_field(const json &obj, const char *key, uint16_t &out) {
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_number_integer()) return false;
    const int64_t v = it->get<int64_t>();
    if (v < 0 || v > 65535) return false;
    out = static_cast<uint16_t>(v);
    return true;
}

bool read_i16_field(const json &obj, const char *key, int16_t &out) {
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_number_integer()) return false;
    const int64_t v = it->get<int64_t>();
    if (v < -32768 || v > 32767) return false;
    out = clamp_axis(static_cast<int32_t>(v));
    return true;
}

bool read_optional_flag_field(const json &obj, const char *key, bool &out_set) {
    out_set = false;
    const auto it = obj.find(key);
    if (it == obj.end()) return true;
    if (it->is_boolean()) {
        out_set = it->get<bool>();
        return true;
    }
    if (it->is_number_integer()) {
        out_set = (it->get<int64_t>() != 0);
        return true;
    }
    return false;
}

}  // namespace

std::array<uint8_t, kCastUdpInputPacketBytes> encode_cast_input_binary(const CastInputPacket &pkt) {
    std::array<uint8_t, kCastUdpInputPacketBytes> buf{};
    write_le32(buf.data() + 0, pkt.seq);
    write_le16(buf.data() + 4, pkt.state.buttons);
    write_le16(buf.data() + 6, pkt.state.lt);
    write_le16(buf.data() + 8, pkt.state.rt);
    write_le16(buf.data() + 10, static_cast<uint16_t>(clamp_axis(pkt.state.lx)));
    write_le16(buf.data() + 12, static_cast<uint16_t>(clamp_axis(pkt.state.ly)));
    write_le16(buf.data() + 14, static_cast<uint16_t>(clamp_axis(pkt.state.rx)));
    write_le16(buf.data() + 16, static_cast<uint16_t>(clamp_axis(pkt.state.ry)));
    buf[18] = static_cast<uint8_t>(pkt.flags & kCastInputValidFlagsMask);
    buf[19] = 0u;
    return buf;
}

bool decode_cast_input_binary(const uint8_t *data, size_t len, CastInputPacket &out) {
    out = {};
    if (!data || len != kCastUdpInputPacketBytes) return false;
    const uint8_t flags = data[18];
    const uint8_t reserved = data[19];
    if ((flags & ~kCastInputValidFlagsMask) != 0u || reserved != 0u) return false;

    out.seq = read_le32(data + 0);
    out.state.buttons = read_le16(data + 4);
    out.state.lt = read_le16(data + 6);
    out.state.rt = read_le16(data + 8);
    out.state.lx = clamp_axis(static_cast<int16_t>(read_le16(data + 10)));
    out.state.ly = clamp_axis(static_cast<int16_t>(read_le16(data + 12)));
    out.state.rx = clamp_axis(static_cast<int16_t>(read_le16(data + 14)));
    out.state.ry = clamp_axis(static_cast<int16_t>(read_le16(data + 16)));
    out.flags = flags;
    return true;
}

std::string encode_cast_input_json(const CastInputPacket &pkt) {
    json obj = {
        {"type", "input"},
        {"seq", pkt.seq},
        {"b", pkt.state.buttons},
        {"lt", pkt.state.lt},
        {"rt", pkt.state.rt},
        {"lx", clamp_axis(pkt.state.lx)},
        {"ly", clamp_axis(pkt.state.ly)},
        {"rx", clamp_axis(pkt.state.rx)},
        {"ry", clamp_axis(pkt.state.ry)},
    };
    if ((pkt.flags & kCastInputFlagKeepalive) != 0u) obj["ka"] = 1;
    if ((pkt.flags & kCastInputFlagKeyframe) != 0u) obj["kf"] = 1;
    return obj.dump();
}

bool decode_cast_input_json(std::string_view payload, CastInputPacket &out) {
    out = {};
    const json obj = json::parse(payload.begin(), payload.end(), nullptr, false);
    if (!obj.is_object()) return false;
    const auto type_it = obj.find("type");
    if (type_it == obj.end() || !type_it->is_string() || type_it->get<std::string>() != "input") {
        return false;
    }

    auto seq_it = obj.find("seq");
    if (seq_it == obj.end() || !seq_it->is_number_integer()) return false;
    const int64_t seq_val = seq_it->get<int64_t>();
    if (seq_val < 0 || seq_val > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
        return false;
    }
    out.seq = static_cast<uint32_t>(seq_val);

    if (!read_u16_field(obj, "b", out.state.buttons)) return false;
    if (!read_u16_field(obj, "lt", out.state.lt)) return false;
    if (!read_u16_field(obj, "rt", out.state.rt)) return false;
    if (!read_i16_field(obj, "lx", out.state.lx)) return false;
    if (!read_i16_field(obj, "ly", out.state.ly)) return false;
    if (!read_i16_field(obj, "rx", out.state.rx)) return false;
    if (!read_i16_field(obj, "ry", out.state.ry)) return false;

    bool ka = false;
    bool kf = false;
    if (!read_optional_flag_field(obj, "ka", ka)) return false;
    if (!read_optional_flag_field(obj, "kf", kf)) return false;
    if (ka) out.flags |= kCastInputFlagKeepalive;
    if (kf) out.flags |= kCastInputFlagKeyframe;
    return true;
}

}  // namespace xs::cast
