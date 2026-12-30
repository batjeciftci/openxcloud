// Dual-route Google Cast input wire codecs:
// - Route B: 20-byte explicit little-endian binary packet for local LAN P2P DataChannel "oxc-input"
// - Route A: compact JSON fallback over Cast namespace urn:x-cast:io.github.batjeciftci.openxcloud
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "domain/input.hpp"

namespace xs::cast {

inline constexpr size_t kCastUdpInputPacketBytes = 20;
inline constexpr uint8_t kCastInputFlagKeepalive = 0x01u;
inline constexpr uint8_t kCastInputFlagKeyframe = 0x02u;
inline constexpr uint8_t kCastInputValidFlagsMask =
    kCastInputFlagKeepalive | kCastInputFlagKeyframe;

struct CastInputPacket {
    uint32_t seq = 0;
    GamepadState state;
    uint8_t flags = 0;
};

// RFC 1982 wrap-safe monotonic sequence comparator shared across Route B and Route A.
inline bool is_newer_input_seq(uint32_t incoming_seq, uint32_t last_seq, bool has_last) {
    if (!has_last) return true;
    const uint32_t diff = incoming_seq - last_seq;
    return diff != 0u && diff < 0x80000000u;
}

// Route B: 20-byte explicit little-endian binary packet encoder/decoder.
// Layout: [0..3] seq u32, [4..5] buttons u16, [6..7] lt u16, [8..9] rt u16,
//         [10..11] lx i16, [12..13] ly i16, [14..15] rx i16, [16..17] ry i16,
//         [18] flags u8, [19] reserved u8 (0).
std::array<uint8_t, kCastUdpInputPacketBytes> encode_cast_input_binary(const CastInputPacket &pkt);
bool decode_cast_input_binary(const uint8_t *data, size_t len, CastInputPacket &out);

// Route A: compact JSON fallback codec for Cast TLS namespace.
std::string encode_cast_input_json(const CastInputPacket &pkt);
bool decode_cast_input_json(std::string_view payload, CastInputPacket &out);

}  // namespace xs::cast
