#include "application/companion_protocol.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <utility>

namespace xs::companion {
namespace {

bool is_all_zero(const std::array<uint8_t, kKeyBytes> &buf) {
    uint8_t acc = 0;
    for (uint8_t b : buf) acc |= b;
    return acc == 0;
}

void cleanse_bytes(const CryptoOps &crypto, void *ptr, size_t len) {
    if (!ptr || len == 0) return;
    if (crypto.cleanse) {
        crypto.cleanse(ptr, len);
    } else {
        volatile uint8_t *p = static_cast<volatile uint8_t *>(ptr);
        for (size_t i = 0; i < len; ++i) p[i] = 0;
    }
}

bool compute_hmac(const CryptoOps &crypto, const uint8_t *key, size_t key_len,
                  std::string_view msg, std::array<uint8_t, kKeyBytes> &out) {
    if (!crypto.hmac_sha256 || !key || key_len == 0) return false;
    return crypto.hmac_sha256(key, key_len, reinterpret_cast<const uint8_t *>(msg.data()),
                              msg.size(), out);
}

bool derive_pair_key(const CryptoOps &crypto, const std::array<uint8_t, kKeyBytes> &dh,
                     std::string_view tv_id, std::string_view device_id, std::string_view pin,
                     std::string_view nonce_t, std::string_view nonce_p,
                     std::array<uint8_t, kKeyBytes> &pair_key_out) {
    if (is_all_zero(dh)) return false;
    std::string msg;
    msg.reserve(32 + tv_id.size() + device_id.size() + pin.size() + nonce_t.size() +
                nonce_p.size());
    msg += "oxc-companion-v1:pair|";
    msg.append(tv_id.data(), tv_id.size());
    msg.push_back('|');
    msg.append(device_id.data(), device_id.size());
    msg.push_back('|');
    msg.append(pin.data(), pin.size());
    msg.push_back('|');
    msg.append(nonce_t.data(), nonce_t.size());
    msg.push_back('|');
    msg.append(nonce_p.data(), nonce_p.size());
    const bool ok = compute_hmac(crypto, dh.data(), dh.size(), msg, pair_key_out);
    cleanse_string(crypto, msg);
    return ok;
}

bool derive_proof(const CryptoOps &crypto, const std::array<uint8_t, kKeyBytes> &pair_key,
                  std::string_view tag, std::string_view pk_t_hex, std::string_view pk_p_hex,
                  std::string_view nonce_t, std::string_view nonce_p,
                  std::array<uint8_t, kKeyBytes> &proof_out) {
    std::string msg;
    msg.reserve(tag.size() + pk_t_hex.size() + pk_p_hex.size() + nonce_t.size() + nonce_p.size() +
                8);
    msg.append(tag.data(), tag.size());
    msg.push_back('|');
    msg.append(pk_t_hex.data(), pk_t_hex.size());
    msg.push_back('|');
    msg.append(pk_p_hex.data(), pk_p_hex.size());
    msg.push_back('|');
    msg.append(nonce_t.data(), nonce_t.size());
    msg.push_back('|');
    msg.append(nonce_p.data(), nonce_p.size());
    return compute_hmac(crypto, pair_key.data(), pair_key.size(), msg, proof_out);
}

bool derive_shared_secret(const CryptoOps &crypto, const std::array<uint8_t, kKeyBytes> &pair_key,
                          std::string_view tv_id, std::string_view device_id,
                          std::array<uint8_t, kKeyBytes> &secret_out) {
    std::string msg;
    msg.reserve(32 + tv_id.size() + device_id.size());
    msg += "oxc-companion-v1:secret|";
    msg.append(tv_id.data(), tv_id.size());
    msg.push_back('|');
    msg.append(device_id.data(), device_id.size());
    return compute_hmac(crypto, pair_key.data(), pair_key.size(), msg, secret_out);
}

bool derive_approval_hmac(const CryptoOps &crypto, const uint8_t *key, size_t key_len,
                          std::string_view domain_tag, std::string_view tv_id,
                          std::string_view peer_id, std::string_view request_id,
                          std::string_view pk_t_hex, std::string_view pk_p_hex,
                          std::array<uint8_t, kKeyBytes> &out) {
    std::string msg;
    msg.reserve(domain_tag.size() + tv_id.size() + peer_id.size() + request_id.size() +
                pk_t_hex.size() + pk_p_hex.size() + 8);
    msg.append(domain_tag.data(), domain_tag.size());
    msg.push_back('|');
    msg.append(tv_id.data(), tv_id.size());
    msg.push_back('|');
    msg.append(peer_id.data(), peer_id.size());
    msg.push_back('|');
    msg.append(request_id.data(), request_id.size());
    msg.push_back('|');
    msg.append(pk_t_hex.data(), pk_t_hex.size());
    msg.push_back('|');
    msg.append(pk_p_hex.data(), pk_p_hex.size());
    const bool ok = compute_hmac(crypto, key, key_len, msg, out);
    cleanse_string(crypto, msg);
    return ok;
}

bool derive_approval_match_code_internal(const CryptoOps &crypto,
                                         const std::array<uint8_t, kKeyBytes> &dh,
                                         std::string_view tv_id, std::string_view peer_id,
                                         std::string_view request_id, std::string_view pk_t_hex,
                                         std::string_view pk_p_hex, std::string &code_out) {
    code_out.clear();
    if (is_all_zero(dh)) return false;
    std::array<uint8_t, kKeyBytes> mac{};
    if (!derive_approval_hmac(crypto, dh.data(), dh.size(), "oxc-companion-v1:approval-code", tv_id,
                              peer_id, request_id, pk_t_hex, pk_p_hex, mac)) {
        cleanse_bytes(crypto, mac.data(), mac.size());
        return false;
    }
    const uint32_t v = (static_cast<uint32_t>(mac[0]) << 24) |
                       (static_cast<uint32_t>(mac[1]) << 16) |
                       (static_cast<uint32_t>(mac[2]) << 8) | static_cast<uint32_t>(mac[3]);
    cleanse_bytes(crypto, mac.data(), mac.size());
    uint32_t code = v % 10000u;
    code_out.assign(kMatchCodeLen, '0');
    for (size_t i = kMatchCodeLen; i > 0; --i) {
        code_out[i - 1] = static_cast<char>('0' + (code % 10u));
        code /= 10u;
    }
    return true;
}

bool is_utf8_continuation(unsigned char c) { return (c & 0xC0u) == 0x80u; }

size_t clamp_utf8_prefix(std::string_view s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s.size();
    size_t n = max_bytes;
    while (n > 0 && is_utf8_continuation(static_cast<unsigned char>(s[n]))) --n;
    return n;
}

std::string sanitize_utf8_bounded(std::string_view raw, std::string_view fallback,
                                  size_t max_bytes) {
    std::string cleaned;
    cleaned.reserve(std::min(raw.size(), max_bytes));
    for (char ch : raw) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7F) continue;
        cleaned.push_back(ch);
    }
    size_t begin = 0;
    while (begin < cleaned.size() && cleaned[begin] == ' ') ++begin;
    size_t end = cleaned.size();
    while (end > begin && cleaned[end - 1] == ' ') --end;
    std::string trimmed = cleaned.substr(begin, end - begin);
    if (trimmed.size() > max_bytes) {
        trimmed.resize(clamp_utf8_prefix(trimmed, max_bytes));
        while (!trimmed.empty() && trimmed.back() == ' ') trimmed.pop_back();
    }
    if (trimmed.empty()) {
        std::string fb(fallback.data(), fallback.size());
        if (fb.size() > max_bytes) fb.resize(clamp_utf8_prefix(fb, max_bytes));
        return fb;
    }
    return trimmed;
}

bool parse_strict_port(std::string_view text, uint16_t &port_out) {
    if (text.empty() || text.size() > 5) return false;
    if (text[0] == '0') return false;
    uint32_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10u + static_cast<uint32_t>(c - '0');
        if (value > 65535u) return false;
    }
    if (value == 0u) return false;
    port_out = static_cast<uint16_t>(value);
    return true;
}

}  // namespace

std::string bytes_to_hex(const uint8_t *data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    if (!data || len == 0) return {};
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0x0Fu]);
        out.push_back(kHex[data[i] & 0x0Fu]);
    }
    return out;
}

bool hex_to_bytes(std::string_view hex, uint8_t *out, size_t expected_bytes) {
    if (!out || hex.size() != expected_bytes * 2) return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        return -1;
    };
    for (size_t i = 0; i < expected_bytes; ++i) {
        const int hi = nibble(hex[i * 2]);
        const int lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool is_lower_hex(std::string_view text, size_t exact_len) {
    if (text.size() != exact_len) return false;
    for (char c : text) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return false;
    }
    return true;
}

bool is_valid_id(std::string_view id) { return is_lower_hex(id, kIdHexLen); }

bool is_valid_pin(std::string_view pin) {
    if (pin.size() != kPinLen) return false;
    for (char c : pin) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

bool is_valid_match_code(std::string_view code) {
    if (code.size() != kMatchCodeLen) return false;
    for (char c : code) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

bool is_valid_nonce(std::string_view nonce) { return is_lower_hex(nonce, kNonceHexLen); }

bool is_valid_request_id(std::string_view request_id) {
    return is_lower_hex(request_id, kRequestIdHexLen);
}

bool is_valid_key_hex(std::string_view hex) { return is_lower_hex(hex, kKeyHexLen); }

bool is_valid_fingerprint(std::string_view fp) { return is_lower_hex(fp, kFingerprintHexLen); }

bool is_valid_ipv4(std::string_view host) {
    if (host.size() < 7 || host.size() > 15) return false;
    size_t pos = 0;
    for (int part = 0; part < 4; ++part) {
        if (pos >= host.size()) return false;
        const size_t start = pos;
        int val = 0;
        while (pos < host.size() && host[pos] >= '0' && host[pos] <= '9') {
            if (pos - start >= 3) return false;
            val = val * 10 + (host[pos] - '0');
            ++pos;
        }
        const size_t digits = pos - start;
        if (digits == 0 || val > 255) return false;
        if (digits > 1 && host[start] == '0') return false;
        if (part < 3) {
            if (pos >= host.size() || host[pos] != '.') return false;
            ++pos;
        }
    }
    return pos == host.size();
}

bool parse_manual_host_port(std::string_view input, std::string &host_out, uint16_t &port_out) {
    while (!input.empty() && (input.front() == ' ' || input.front() == '\t')) input.remove_prefix(1);
    while (!input.empty() && (input.back() == ' ' || input.back() == '\t')) input.remove_suffix(1);
    if (input.empty()) return false;
    const size_t colon = input.find(':');
    std::string_view host_part = input;
    uint16_t port = kDefaultPort;
    if (colon != std::string_view::npos) {
        if (input.find(':', colon + 1) != std::string_view::npos) return false;
        host_part = input.substr(0, colon);
        if (!parse_strict_port(input.substr(colon + 1), port)) return false;
    }
    if (!is_valid_ipv4(host_part)) return false;
    host_out.assign(host_part.data(), host_part.size());
    port_out = port;
    return true;
}

bool has_control_or_nul(std::string_view text) {
    for (char ch : text) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7F) return true;
    }
    return false;
}

std::string sanitize_label(std::string_view raw, std::string_view fallback) {
    return sanitize_utf8_bounded(raw, fallback, kMaxLabelBytes);
}

std::string sanitize_approval_device_name(std::string_view raw, std::string_view fallback) {
    return sanitize_utf8_bounded(raw, fallback, kMaxApprovalDeviceNameBytes);
}

void cleanse_string(const CryptoOps &crypto, std::string &text) {
    if (!text.empty()) {
        cleanse_bytes(crypto, &text[0], text.size());
    }
    text.clear();
}

std::string generate_random_hex(const CryptoOps &crypto, size_t byte_len) {
    if (!crypto.random_bytes || byte_len == 0 || byte_len > 64) return {};
    std::array<uint8_t, 64> buf{};
    if (!crypto.random_bytes(buf.data(), byte_len)) return {};
    std::string hex = bytes_to_hex(buf.data(), byte_len);
    cleanse_bytes(crypto, buf.data(), byte_len);
    return hex;
}

std::string generate_pin(const CryptoOps &crypto) {
    if (!crypto.random_bytes) return {};
    // Rejection sampling over [0, 4294000000) eliminates modulo bias for 10^6 PINs.
    constexpr uint32_t kMod = 1000000u;
    constexpr uint32_t kLimit = (std::numeric_limits<uint32_t>::max() / kMod) * kMod;
    for (int attempt = 0; attempt < 64; ++attempt) {
        uint8_t raw[4] = {};
        if (!crypto.random_bytes(raw, sizeof(raw))) return {};
        const uint32_t v = (static_cast<uint32_t>(raw[0]) << 24) |
                           (static_cast<uint32_t>(raw[1]) << 16) |
                           (static_cast<uint32_t>(raw[2]) << 8) | static_cast<uint32_t>(raw[3]);
        cleanse_bytes(crypto, raw, sizeof(raw));
        if (v < kLimit) {
            uint32_t code = v % kMod;
            std::string pin(kPinLen, '0');
            for (size_t i = kPinLen; i > 0; --i) {
                pin[i - 1] = static_cast<char>('0' + (code % 10u));
                code /= 10u;
            }
            return pin;
        }
    }
    return {};
}

std::string compute_pk_fingerprint(const CryptoOps &crypto,
                                   const std::array<uint8_t, kKeyBytes> &pk) {
    if (!crypto.sha256) return {};
    std::array<uint8_t, kKeyBytes> digest{};
    if (!crypto.sha256(pk.data(), pk.size(), digest)) return {};
    return bytes_to_hex(digest.data(), kFingerprintHexLen / 2);
}

std::string canonical_payload(const AuthEnvelope &env) {
    if (env.type == MessageType::ControllerUnbind) {
        return std::to_string(env.bind_id);
    }
    return {};
}

std::string canonical_signing_input(const AuthEnvelope &env) {
    std::string out;
    const std::string payload = canonical_payload(env);
    out.reserve(96 + payload.size());
    out += "oxc-v1\n";
    out += message_type_name(env.type);
    out.push_back('\n');
    out += env.device_id;
    out.push_back('\n');
    out += std::to_string(env.ts);
    out.push_back('\n');
    out += std::to_string(env.seq);
    out.push_back('\n');
    out += env.nonce;
    out.push_back('\n');
    out += payload;
    return out;
}

bool sign_envelope(const CryptoOps &crypto, const std::string &shared_secret_hex,
                   AuthEnvelope &env) {
    std::array<uint8_t, kKeyBytes> key{};
    if (!hex_to_bytes(shared_secret_hex, key.data(), key.size())) return false;
    const std::string input = canonical_signing_input(env);
    std::array<uint8_t, kKeyBytes> mac{};
    const bool ok = compute_hmac(crypto, key.data(), key.size(), input, mac);
    cleanse_bytes(crypto, key.data(), key.size());
    if (!ok) return false;
    env.hmac = bytes_to_hex(mac.data(), mac.size());
    return true;
}

bool verify_envelope_hmac(const CryptoOps &crypto, const std::string &shared_secret_hex,
                          const AuthEnvelope &env) {
    if (!crypto.constant_time_eq) return false;
    std::array<uint8_t, kKeyBytes> key{};
    std::array<uint8_t, kKeyBytes> received{};
    if (!hex_to_bytes(shared_secret_hex, key.data(), key.size()) ||
        !hex_to_bytes(env.hmac, received.data(), received.size())) {
        cleanse_bytes(crypto, key.data(), key.size());
        return false;
    }
    const std::string input = canonical_signing_input(env);
    std::array<uint8_t, kKeyBytes> expected{};
    const bool mac_ok = compute_hmac(crypto, key.data(), key.size(), input, expected);
    cleanse_bytes(crypto, key.data(), key.size());
    const bool eq =
        mac_ok && crypto.constant_time_eq(received.data(), expected.data(), expected.size());
    cleanse_bytes(crypto, expected.data(), expected.size());
    return eq;
}

namespace {

void write_le16(uint8_t *dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void write_le32(uint8_t *dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

uint16_t read_le16(const uint8_t *src) {
    return static_cast<uint16_t>(static_cast<uint16_t>(src[0]) |
                                 (static_cast<uint16_t>(src[1]) << 8));
}

uint32_t read_le32(const uint8_t *src) {
    return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) | (static_cast<uint32_t>(src[3]) << 24);
}

std::string uint32_to_hex8(uint32_t value) {
    uint8_t be[4] = {
        static_cast<uint8_t>((value >> 24) & 0xFFu),
        static_cast<uint8_t>((value >> 16) & 0xFFu),
        static_cast<uint8_t>((value >> 8) & 0xFFu),
        static_cast<uint8_t>(value & 0xFFu),
    };
    return bytes_to_hex(be, sizeof(be));
}

uint32_t generate_nonzero_u32(const CryptoOps &crypto) {
    if (!crypto.random_bytes) return 0;
    for (int attempt = 0; attempt < 16; ++attempt) {
        uint8_t raw[4] = {};
        if (!crypto.random_bytes(raw, sizeof(raw))) return 0;
        const uint32_t v = read_le32(raw);
        cleanse_bytes(crypto, raw, sizeof(raw));
        if (v != 0u) return v;
    }
    return 0;
}

}  // namespace

uint8_t compress_controller_trigger_u8(uint16_t trigger) {
    return static_cast<uint8_t>((static_cast<uint32_t>(trigger) + 128u) / 257u);
}

uint16_t expand_controller_trigger_u16(uint8_t trigger_u8) {
    return static_cast<uint16_t>(static_cast<uint32_t>(trigger_u8) * 257u);
}

int16_t clamp_controller_axis(int16_t axis) {
    return axis < PadAxis::kMin ? PadAxis::kMin : axis;
}

bool is_controller_udp_packet(const uint8_t *data, size_t len) {
    return data != nullptr && len == kControllerPacketBytes &&
           data[0] == static_cast<uint8_t>(kControllerPacketMagic[0]) &&
           data[1] == static_cast<uint8_t>(kControllerPacketMagic[1]) &&
           data[2] == static_cast<uint8_t>(kControllerPacketMagic[2]) &&
           data[3] == static_cast<uint8_t>(kControllerPacketMagic[3]);
}

bool derive_controller_input_key(const CryptoOps &crypto, const std::string &shared_secret_hex,
                                 std::string_view tv_id, std::string_view device_id,
                                 uint32_t bind_id, std::string_view bind_nonce,
                                 std::array<uint8_t, kKeyBytes> &key_out) {
    key_out.fill(0);
    if (!crypto.hmac_sha256 || bind_id == 0u || !is_valid_id(tv_id) || !is_valid_id(device_id) ||
        !is_valid_nonce(bind_nonce) || !is_valid_key_hex(shared_secret_hex)) {
        return false;
    }
    std::array<uint8_t, kKeyBytes> secret{};
    if (!hex_to_bytes(shared_secret_hex, secret.data(), secret.size()) || is_all_zero(secret)) {
        cleanse_bytes(crypto, secret.data(), secret.size());
        return false;
    }
    const std::string bind_hex = uint32_to_hex8(bind_id);
    std::string info;
    info.reserve(32 + tv_id.size() + device_id.size() + bind_hex.size() + bind_nonce.size());
    info += "oxc-companion-v1:input-key|";
    info.append(tv_id.data(), tv_id.size());
    info.push_back('|');
    info.append(device_id.data(), device_id.size());
    info.push_back('|');
    info += bind_hex;
    info.push_back('|');
    info.append(bind_nonce.data(), bind_nonce.size());
    const bool ok = compute_hmac(crypto, secret.data(), secret.size(), info, key_out);
    cleanse_bytes(crypto, secret.data(), secret.size());
    cleanse_string(crypto, info);
    if (!ok || is_all_zero(key_out)) {
        cleanse_bytes(crypto, key_out.data(), key_out.size());
        return false;
    }
    return true;
}

bool pack_controller_packet(const CryptoOps &crypto,
                            const std::array<uint8_t, kKeyBytes> &session_input_key,
                            const ControllerInputPacket &pkt,
                            std::array<uint8_t, kControllerPacketBytes> &out) {
    out.fill(0);
    if (!crypto.hmac_sha256 || pkt.version != kControllerWireVersion ||
        (pkt.flags & ~kControllerValidFlagsMask) != 0u || pkt.reserved != 0u ||
        pkt.bind_id == 0u || is_all_zero(session_input_key)) {
        return false;
    }
    out[0] = static_cast<uint8_t>(kControllerPacketMagic[0]);
    out[1] = static_cast<uint8_t>(kControllerPacketMagic[1]);
    out[2] = static_cast<uint8_t>(kControllerPacketMagic[2]);
    out[3] = static_cast<uint8_t>(kControllerPacketMagic[3]);
    out[4] = pkt.version;
    out[5] = pkt.flags;
    write_le16(&out[6], pkt.reserved);
    write_le32(&out[8], pkt.bind_id);
    write_le32(&out[12], pkt.seq);
    write_le16(&out[16], static_cast<uint16_t>(pkt.state.buttons & ~uint16_t{0x0001u}));
    out[18] = compress_controller_trigger_u8(pkt.state.lt);
    out[19] = compress_controller_trigger_u8(pkt.state.rt);
    write_le16(&out[20], static_cast<uint16_t>(clamp_controller_axis(pkt.state.lx)));
    write_le16(&out[22], static_cast<uint16_t>(clamp_controller_axis(pkt.state.ly)));
    write_le16(&out[24], static_cast<uint16_t>(clamp_controller_axis(pkt.state.rx)));
    write_le16(&out[26], static_cast<uint16_t>(clamp_controller_axis(pkt.state.ry)));

    std::array<uint8_t, kKeyBytes> full_mac{};
    const bool ok =
        crypto.hmac_sha256(session_input_key.data(), session_input_key.size(), out.data(), 28u,
                           full_mac);
    if (!ok) {
        cleanse_bytes(crypto, full_mac.data(), full_mac.size());
        out.fill(0);
        return false;
    }
    for (size_t i = 0; i < kControllerMacBytes; ++i) {
        out[28u + i] = full_mac[i];
    }
    cleanse_bytes(crypto, full_mac.data(), full_mac.size());
    return true;
}

bool unpack_and_verify_controller_packet(const CryptoOps &crypto,
                                         const std::array<uint8_t, kKeyBytes> &session_input_key,
                                         uint32_t expected_bind_id, const uint8_t *raw, size_t len,
                                         ControllerInputPacket &out) {
    out = {};
    if (!is_controller_udp_packet(raw, len) || !crypto.hmac_sha256 || !crypto.constant_time_eq ||
        is_all_zero(session_input_key)) {
        return false;
    }
    const uint8_t version = raw[4];
    const uint8_t flags = raw[5];
    const uint16_t reserved = read_le16(&raw[6]);
    const uint32_t bind_id = read_le32(&raw[8]);
    if (version != kControllerWireVersion || (flags & ~kControllerValidFlagsMask) != 0u ||
        reserved != 0u || bind_id == 0u ||
        (expected_bind_id != 0u && bind_id != expected_bind_id)) {
        return false;
    }

    std::array<uint8_t, kKeyBytes> expected_mac{};
    const bool mac_ok =
        crypto.hmac_sha256(session_input_key.data(), session_input_key.size(), raw, 28u,
                           expected_mac);
    const bool verified =
        mac_ok && crypto.constant_time_eq(&raw[28], expected_mac.data(), kControllerMacBytes);
    cleanse_bytes(crypto, expected_mac.data(), expected_mac.size());
    if (!verified) return false;

    out.version = version;
    out.flags = flags;
    out.reserved = reserved;
    out.bind_id = bind_id;
    out.seq = read_le32(&raw[12]);
    out.state.buttons = static_cast<uint16_t>(read_le16(&raw[16]) & ~uint16_t{0x0001u});
    out.state.lt = expand_controller_trigger_u16(raw[18]);
    out.state.rt = expand_controller_trigger_u16(raw[19]);
    out.state.lx = clamp_controller_axis(static_cast<int16_t>(read_le16(&raw[20])));
    out.state.ly = clamp_controller_axis(static_cast<int16_t>(read_le16(&raw[22])));
    out.state.rx = clamp_controller_axis(static_cast<int16_t>(read_le16(&raw[24])));
    out.state.ry = clamp_controller_axis(static_cast<int16_t>(read_le16(&raw[26])));
    return true;
}

CompanionControllerBindState::~CompanionControllerBindState() {
    volatile uint8_t *p = session_input_key_.data();
    for (size_t i = 0; i < session_input_key_.size(); ++i) p[i] = 0;
}

ControllerBindResult CompanionControllerBindState::bind(
    const CryptoOps &crypto, int64_t now_ms, const std::string &tv_id, const std::string &tv_label,
    uint16_t udp_port, const std::string &device_id, const std::string &device_label,
    const std::string &shared_secret_hex, const ControllerBindEligibility &elig) {
    ControllerBindResult res;
    if (active_ && now_ms - last_packet_ms_ >= kControllerAutoUnbindMs) {
        res.expired_previous = clear(crypto, &res.expired_device_label);
    }
    if (!elig.receiver_enabled) {
        res.status = StatusCode::Disabled;
        res.reply.code = StatusCode::Disabled;
        res.reply.detail = "receiver_disabled";
        return res;
    }
    if (!elig.signed_in) {
        res.status = StatusCode::NotSignedIn;
        res.reply.code = StatusCode::NotSignedIn;
        res.reply.detail = "not_signed_in";
        return res;
    }
    if (active_ && device_id_ != device_id) {
        res.status = StatusCode::Busy;
        res.reply.code = StatusCode::Busy;
        res.reply.detail = "controller_in_use";
        return res;
    }
    if (!elig.has_free_slot) {
        res.status = StatusCode::Busy;
        res.reply.code = StatusCode::Busy;
        res.reply.detail = "slots_full";
        return res;
    }
    if (udp_port == 0u || !is_valid_id(tv_id) || !is_valid_id(device_id) ||
        !is_valid_key_hex(shared_secret_hex)) {
        res.status = StatusCode::InternalError;
        res.reply.code = StatusCode::InternalError;
        res.reply.detail = "bind_config_invalid";
        return res;
    }

    const uint32_t next_bind_id = generate_nonzero_u32(crypto);
    const std::string bind_nonce = generate_random_hex(crypto, kNonceHexLen / 2);
    std::array<uint8_t, kKeyBytes> next_key{};
    if (next_bind_id == 0u || !is_valid_nonce(bind_nonce) ||
        !derive_controller_input_key(crypto, shared_secret_hex, tv_id, device_id, next_bind_id,
                                     bind_nonce, next_key)) {
        cleanse_bytes(crypto, next_key.data(), next_key.size());
        res.status = StatusCode::InternalError;
        res.reply.code = StatusCode::InternalError;
        res.reply.detail = "key_derive_failed";
        return res;
    }

    const bool was_active = active_;
    cleanse_bytes(crypto, session_input_key_.data(), session_input_key_.size());
    active_ = true;
    neutralized_ = false;
    bind_id_ = next_bind_id;
    last_seq_ = 0u;
    last_packet_ms_ = now_ms;
    device_id_ = device_id;
    device_label_ = sanitize_label(device_label, "Phone");
    session_input_key_ = next_key;
    cleanse_bytes(crypto, next_key.data(), next_key.size());

    res.status = StatusCode::Ok;
    res.newly_connected = !was_active;
    res.device_label = device_label_;
    res.reply.code = StatusCode::Ok;
    res.reply.detail = "bound";
    res.reply.bind_id = bind_id_;
    res.reply.bind_nonce = bind_nonce;
    res.reply.udp_port = udp_port;
    res.reply.deadman_ms = static_cast<int>(kControllerDeadmanMs);
    res.reply.keepalive_ms = static_cast<int>(kControllerKeepaliveMs);
    res.reply.tv_label = sanitize_label(tv_label, "OpenXCloud TV");
    res.reply.rumble_supported = false;
    return res;
}

bool CompanionControllerBindState::unbind(const CryptoOps &crypto, const std::string &device_id,
                                          uint32_t bind_id, std::string *unbound_label_out) {
    if (!active_ || device_id_ != device_id) return false;
    if (bind_id != 0u && bind_id != bind_id_) return false;
    return clear(crypto, unbound_label_out);
}

bool CompanionControllerBindState::clear(const CryptoOps &crypto, std::string *unbound_label_out) {
    const bool was_active = active_;
    if (was_active && unbound_label_out) *unbound_label_out = device_label_;
    cleanse_bytes(crypto, session_input_key_.data(), session_input_key_.size());
    session_input_key_.fill(0);
    active_ = false;
    neutralized_ = false;
    bind_id_ = 0u;
    last_seq_ = 0u;
    last_packet_ms_ = 0;
    device_id_.clear();
    device_label_.clear();
    return was_active;
}

ControllerPacketResult CompanionControllerBindState::handle_udp_packet(
    const CryptoOps &crypto, int64_t now_ms, const uint8_t *raw, size_t len,
    std::string *unbound_label_out) {
    ControllerPacketResult res;
    if (!active_) return res;

    // Verify-before-update: authenticate header, bind_id, and 128-bit constant-time HMAC BEFORE
    // checking or advancing last_seq_ so spoofed packets can never poison the replay window.
    ControllerInputPacket pkt;
    if (!unpack_and_verify_controller_packet(crypto, session_input_key_, bind_id_, raw, len, pkt)) {
        return res;
    }

    // Wrap-safe strictly monotonic sequence check (equivalent to int32_t(seq - last_seq_) > 0).
    const uint32_t delta = pkt.seq - last_seq_;
    if (delta == 0u || delta >= 0x80000000u) {
        return res;
    }
    last_seq_ = pkt.seq;

    if ((pkt.flags & kControllerFlagUnbind) != 0u) {
        (void)clear(crypto, unbound_label_out);
        res.action = ControllerPacketAction::Unbind;
        return res;
    }

    last_packet_ms_ = now_ms;
    neutralized_ = false;
    res.action = ControllerPacketAction::Input;
    res.state = pkt.state;
    return res;
}

ControllerTickResult CompanionControllerBindState::tick(const CryptoOps &crypto, int64_t now_ms) {
    ControllerTickResult res;
    if (!active_) return res;
    const int64_t elapsed = now_ms - last_packet_ms_;
    if (elapsed >= kControllerAutoUnbindMs) {
        res.action = ControllerTickAction::AutoUnbind;
        (void)clear(crypto, &res.device_label);
        return res;
    }
    if (elapsed >= kControllerDeadmanMs && !neutralized_) {
        neutralized_ = true;
        res.action = ControllerTickAction::DeadmanNeutralize;
        res.device_label = device_label_;
    }
    return res;
}

std::string encode_pairing_uri(const PairingUri &uri) {
    if (!is_valid_ipv4(uri.host) || uri.port == 0 || !is_valid_id(uri.tv_id) ||
        !is_valid_pin(uri.pin)) {
        return {};
    }
    if (!uri.fingerprint.empty() && !is_valid_fingerprint(uri.fingerprint)) return {};
    std::string out = "openxcloud-cast://v1?h=" + uri.host + "&p=" + std::to_string(uri.port) +
                      "&id=" + uri.tv_id + "&pin=" + uri.pin;
    if (!uri.fingerprint.empty()) {
        out += "&fp=" + uri.fingerprint;
    }
    return out;
}

bool parse_pairing_uri(std::string_view raw, PairingUri &out) {
    out = {};
    if (raw.empty() || raw.size() > kMaxPairingUriBytes || has_control_or_nul(raw)) return false;
    constexpr std::string_view kCastPrefix = "openxcloud-cast://v1?";
    constexpr std::string_view kCtrlPrefix = "openxcloud-ctrl://v1?";
    std::string_view query;
    if (raw.size() > kCastPrefix.size() && raw.substr(0, kCastPrefix.size()) == kCastPrefix) {
        query = raw.substr(kCastPrefix.size());
    } else if (raw.size() > kCtrlPrefix.size() &&
               raw.substr(0, kCtrlPrefix.size()) == kCtrlPrefix) {
        query = raw.substr(kCtrlPrefix.size());
    } else {
        return false;
    }

    bool has_h = false, has_p = false, has_id = false, has_pin = false, has_fp = false;
    size_t pos = 0;
    while (pos <= query.size()) {
        const size_t amp = query.find('&', pos);
        const std::string_view part =
            amp == std::string_view::npos ? query.substr(pos) : query.substr(pos, amp - pos);
        if (part.empty()) return false;
        const size_t eq = part.find('=');
        if (eq == std::string_view::npos || eq == 0 || eq + 1 >= part.size()) return false;
        const std::string_view key = part.substr(0, eq);
        const std::string_view val = part.substr(eq + 1);
        if (val.find('=') != std::string_view::npos) return false;

        if (key == "h") {
            if (has_h || !is_valid_ipv4(val)) return false;
            out.host.assign(val.data(), val.size());
            has_h = true;
        } else if (key == "p") {
            if (has_p || !parse_strict_port(val, out.port)) return false;
            has_p = true;
        } else if (key == "id") {
            if (has_id || !is_valid_id(val)) return false;
            out.tv_id.assign(val.data(), val.size());
            has_id = true;
        } else if (key == "pin") {
            if (has_pin || !is_valid_pin(val)) return false;
            out.pin.assign(val.data(), val.size());
            has_pin = true;
        } else if (key == "fp") {
            if (has_fp || !is_valid_fingerprint(val)) return false;
            out.fingerprint.assign(val.data(), val.size());
            has_fp = true;
        } else {
            return false;
        }

        if (amp == std::string_view::npos) break;
        pos = amp + 1;
    }

    if (!has_h || !has_p || !has_id || !has_pin) {
        out = {};
        return false;
    }
    return true;
}

bool DiscoveryTable::observe(const DiscoverReplyMessage &reply, std::string_view host,
                             int64_t now_ms) {
    if (reply.version != kProtocolVersion || !is_valid_id(reply.tv_id) || !is_valid_ipv4(host) ||
        reply.tcp_port == 0) {
        return false;
    }
    const std::string clean_label = sanitize_label(reply.label, "OpenXCloud TV");
    for (auto &entry : entries_) {
        if (entry.tv_id == reply.tv_id) {
            entry.label = clean_label;
            entry.host.assign(host.data(), host.size());
            entry.tcp_port = reply.tcp_port;
            entry.caps = reply.caps;
            entry.pairing_open = reply.pairing_open;
            entry.last_seen_ms = now_ms;
            return true;
        }
    }
    if (entries_.size() >= kMaxDiscoveredTvs) {
        auto oldest = std::min_element(
            entries_.begin(), entries_.end(),
            [](const DiscoveredTv &a, const DiscoveredTv &b) {
                return a.last_seen_ms < b.last_seen_ms;
            });
        entries_.erase(oldest);
    }
    DiscoveredTv tv;
    tv.tv_id = reply.tv_id;
    tv.label = clean_label;
    tv.host.assign(host.data(), host.size());
    tv.tcp_port = reply.tcp_port;
    tv.caps = reply.caps;
    tv.pairing_open = reply.pairing_open;
    tv.last_seen_ms = now_ms;
    entries_.push_back(std::move(tv));
    return true;
}

void DiscoveryTable::prune(int64_t now_ms) {
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [now_ms](const DiscoveredTv &tv) {
                                      return now_ms - tv.last_seen_ms >= kDiscoveryTtlMs;
                                  }),
                   entries_.end());
}

bool build_pair_request(const CryptoOps &crypto, const std::string &device_id,
                        const std::string &device_label, KeyPair &ephemeral_out,
                        PairRequestMessage &req_out) {
    if (!is_valid_id(device_id) || !crypto.generate_x25519 || !crypto.random_bytes) return false;
    if (!crypto.generate_x25519(ephemeral_out)) return false;
    const std::string nonce_p = generate_random_hex(crypto, kNonceHexLen / 2);
    if (!is_valid_nonce(nonce_p)) {
        cleanse_bytes(crypto, ephemeral_out.priv.data(), ephemeral_out.priv.size());
        return false;
    }
    req_out = {};
    req_out.version = kProtocolVersion;
    req_out.device_id = device_id;
    req_out.device_label = sanitize_label(device_label, "OpenXCloud");
    req_out.pk_p = bytes_to_hex(ephemeral_out.pub.data(), ephemeral_out.pub.size());
    req_out.nonce_p = nonce_p;
    return true;
}

bool build_pair_confirm(const CryptoOps &crypto, const KeyPair &phone_kp,
                        const std::string &device_id, const std::string &nonce_p,
                        const std::string &pin, const std::string &expected_fp,
                        const PairChallengeMessage &challenge, PairConfirmMessage &confirm_out,
                        std::array<uint8_t, kKeyBytes> &pair_key_out, StatusCode &error_out) {
    error_out = StatusCode::InvalidMessage;
    if (challenge.version != kProtocolVersion || !is_valid_id(challenge.tv_id) ||
        !is_valid_key_hex(challenge.pk_t) || !is_valid_nonce(challenge.nonce_t) ||
        !is_valid_id(device_id) || !is_valid_nonce(nonce_p) || !is_valid_pin(pin)) {
        return false;
    }
    if (!crypto.x25519_derive || !crypto.hmac_sha256 || !crypto.constant_time_eq) {
        error_out = StatusCode::InternalError;
        return false;
    }

    std::array<uint8_t, kKeyBytes> pk_t{};
    if (!hex_to_bytes(challenge.pk_t, pk_t.data(), pk_t.size())) return false;

    if (!expected_fp.empty()) {
        if (!is_valid_fingerprint(expected_fp)) {
            error_out = StatusCode::FingerprintMismatch;
            return false;
        }
        const std::string actual_fp = compute_pk_fingerprint(crypto, pk_t);
        if (actual_fp.size() != expected_fp.size() ||
            !crypto.constant_time_eq(reinterpret_cast<const uint8_t *>(actual_fp.data()),
                                     reinterpret_cast<const uint8_t *>(expected_fp.data()),
                                     expected_fp.size())) {
            error_out = StatusCode::FingerprintMismatch;
            return false;
        }
    }

    std::array<uint8_t, kKeyBytes> dh{};
    if (!crypto.x25519_derive(phone_kp.priv, pk_t, dh) || is_all_zero(dh)) {
        cleanse_bytes(crypto, dh.data(), dh.size());
        error_out = StatusCode::AuthFailed;
        return false;
    }

    const bool key_ok = derive_pair_key(crypto, dh, challenge.tv_id, device_id, pin,
                                        challenge.nonce_t, nonce_p, pair_key_out);
    cleanse_bytes(crypto, dh.data(), dh.size());
    if (!key_ok) {
        cleanse_bytes(crypto, pair_key_out.data(), pair_key_out.size());
        error_out = StatusCode::InternalError;
        return false;
    }

    const std::string pk_p_hex = bytes_to_hex(phone_kp.pub.data(), phone_kp.pub.size());
    std::array<uint8_t, kKeyBytes> phone_proof{};
    if (!derive_proof(crypto, pair_key_out, "client-proof", challenge.pk_t, pk_p_hex,
                      challenge.nonce_t, nonce_p, phone_proof)) {
        cleanse_bytes(crypto, pair_key_out.data(), pair_key_out.size());
        error_out = StatusCode::InternalError;
        return false;
    }

    confirm_out = {};
    confirm_out.version = kProtocolVersion;
    confirm_out.device_id = device_id;
    confirm_out.nonce_p = nonce_p;
    confirm_out.phone_proof = bytes_to_hex(phone_proof.data(), phone_proof.size());
    cleanse_bytes(crypto, phone_proof.data(), phone_proof.size());
    error_out = StatusCode::Ok;
    return true;
}

bool verify_pair_complete(const CryptoOps &crypto, const KeyPair &phone_kp,
                          const std::string &device_id, const std::string &nonce_p,
                          const PairChallengeMessage &challenge,
                          const std::array<uint8_t, kKeyBytes> &pair_key,
                          const PairCompleteMessage &complete,
                          std::string &shared_secret_hex_out) {
    shared_secret_hex_out.clear();
    if (!crypto.constant_time_eq || complete.version != kProtocolVersion ||
        complete.tv_id != challenge.tv_id || !is_valid_key_hex(complete.tv_proof)) {
        return false;
    }
    std::array<uint8_t, kKeyBytes> received_proof{};
    if (!hex_to_bytes(complete.tv_proof, received_proof.data(), received_proof.size())) {
        return false;
    }
    const std::string pk_p_hex = bytes_to_hex(phone_kp.pub.data(), phone_kp.pub.size());
    std::array<uint8_t, kKeyBytes> expected_proof{};
    if (!derive_proof(crypto, pair_key, "server-proof", challenge.pk_t, pk_p_hex,
                      challenge.nonce_t, nonce_p, expected_proof)) {
        return false;
    }
    const bool valid = crypto.constant_time_eq(received_proof.data(), expected_proof.data(),
                                               expected_proof.size());
    cleanse_bytes(crypto, expected_proof.data(), expected_proof.size());
    if (!valid) return false;

    std::array<uint8_t, kKeyBytes> secret{};
    if (!derive_shared_secret(crypto, pair_key, challenge.tv_id, device_id, secret)) {
        cleanse_bytes(crypto, secret.data(), secret.size());
        return false;
    }
    shared_secret_hex_out = bytes_to_hex(secret.data(), secret.size());
    cleanse_bytes(crypto, secret.data(), secret.size());
    return true;
}

bool build_approval_pair_request(const CryptoOps &crypto, const std::string &peer_id,
                                 const std::string &device_name, KeyPair &ephemeral_out,
                                 PairApprovalRequestMessage &req_out) {
    if (!is_valid_id(peer_id) || !crypto.generate_x25519 || !crypto.random_bytes) return false;
    if (!crypto.generate_x25519(ephemeral_out)) return false;
    const std::string req_id = generate_random_hex(crypto, kRequestIdHexLen / 2);
    if (!is_valid_request_id(req_id)) {
        cleanse_bytes(crypto, ephemeral_out.priv.data(), ephemeral_out.priv.size());
        return false;
    }
    req_out = {};
    req_out.version = kProtocolVersion;
    req_out.peer_id = peer_id;
    req_out.device_name = sanitize_approval_device_name(device_name, "Phone");
    req_out.pk_p = bytes_to_hex(ephemeral_out.pub.data(), ephemeral_out.pub.size());
    req_out.request_id = req_id;
    return true;
}

bool compute_approval_client_session(const CryptoOps &crypto, const KeyPair &phone_kp,
                                     const std::string &tv_id, const std::string &peer_id,
                                     const std::string &request_id, const std::string &pk_t_hex,
                                     std::string &match_code_out,
                                     std::array<uint8_t, kKeyBytes> &pair_key_out) {
    match_code_out.clear();
    pair_key_out.fill(0);
    if (!is_valid_id(tv_id) || !is_valid_id(peer_id) || !is_valid_request_id(request_id) ||
        !is_valid_key_hex(pk_t_hex) || !crypto.x25519_derive || !crypto.hmac_sha256) {
        return false;
    }
    std::array<uint8_t, kKeyBytes> pk_t{};
    if (!hex_to_bytes(pk_t_hex, pk_t.data(), pk_t.size())) return false;
    std::array<uint8_t, kKeyBytes> dh{};
    if (!crypto.x25519_derive(phone_kp.priv, pk_t, dh) || is_all_zero(dh)) {
        cleanse_bytes(crypto, dh.data(), dh.size());
        return false;
    }
    const std::string pk_p_hex = bytes_to_hex(phone_kp.pub.data(), phone_kp.pub.size());
    const bool code_ok = derive_approval_match_code_internal(crypto, dh, tv_id, peer_id, request_id,
                                                             pk_t_hex, pk_p_hex, match_code_out);
    const bool key_ok =
        code_ok && derive_approval_hmac(crypto, dh.data(), dh.size(), "oxc-companion-v1:approval-key",
                                        tv_id, peer_id, request_id, pk_t_hex, pk_p_hex, pair_key_out);
    cleanse_bytes(crypto, dh.data(), dh.size());
    if (!key_ok) {
        match_code_out.clear();
        cleanse_bytes(crypto, pair_key_out.data(), pair_key_out.size());
        return false;
    }
    return true;
}

bool verify_approval_server_proof(const CryptoOps &crypto,
                                  const std::array<uint8_t, kKeyBytes> &pair_key,
                                  const std::string &tv_id, const std::string &peer_id,
                                  const std::string &request_id, const std::string &pk_t_hex,
                                  const std::string &pk_p_hex, const std::string &tv_proof_hex,
                                  std::string &shared_secret_hex_out) {
    shared_secret_hex_out.clear();
    if (!crypto.constant_time_eq || !crypto.hmac_sha256 || !is_valid_id(tv_id) ||
        !is_valid_id(peer_id) || !is_valid_request_id(request_id) || !is_valid_key_hex(pk_t_hex) ||
        !is_valid_key_hex(pk_p_hex) || !is_valid_key_hex(tv_proof_hex) || is_all_zero(pair_key)) {
        return false;
    }
    std::array<uint8_t, kKeyBytes> received{};
    if (!hex_to_bytes(tv_proof_hex, received.data(), received.size())) return false;
    std::array<uint8_t, kKeyBytes> expected{};
    const bool ok =
        derive_approval_hmac(crypto, pair_key.data(), pair_key.size(),
                             "oxc-companion-v1:approval-proof", tv_id, peer_id, request_id,
                             pk_t_hex, pk_p_hex, expected) &&
        crypto.constant_time_eq(received.data(), expected.data(), expected.size());
    cleanse_bytes(crypto, expected.data(), expected.size());
    if (!ok) return false;
    shared_secret_hex_out = bytes_to_hex(pair_key.data(), pair_key.size());
    return true;
}

void CompanionReceiverState::configure(std::string tv_id, std::string label, uint32_t caps) {
    if (is_valid_id(tv_id)) tv_id_ = std::move(tv_id);
    label_ = sanitize_label(label, "OpenXCloud TV");
    caps_ = caps;
}

void CompanionReceiverState::load_store_data(const CompanionStoreData &data) {
    if (is_valid_id(data.local_id)) tv_id_ = data.local_id;
    peers_.clear();
    for (const auto &p : data.peers) {
        if (peers_.size() >= kMaxPairedDevices) break;
        if (!is_valid_id(p.device_id) || !is_valid_key_hex(p.shared_secret_hex)) continue;
        if (find_peer(p.device_id) != nullptr) continue;
        PeerSlot slot;
        slot.peer = p;
        slot.peer.label = sanitize_label(p.label, "Companion");
        peers_.push_back(std::move(slot));
    }
}

CompanionStoreData CompanionReceiverState::export_store_data() const {
    CompanionStoreData out;
    out.version = kProtocolVersion;
    out.local_id = tv_id_;
    out.peers.reserve(peers_.size());
    for (const auto &slot : peers_) out.peers.push_back(slot.peer);
    return out;
}

void CompanionReceiverState::clear_active_pin(const CryptoOps &crypto) {
    cleanse_string(crypto, pin_);
    cleanse_bytes(crypto, ephemeral_kp_.priv.data(), ephemeral_kp_.priv.size());
    ephemeral_kp_ = {};
    pk_t_hex_.clear();
    fp_.clear();
    pin_expires_ms_ = 0;
    pending_valid_ = false;
    pending_device_id_.clear();
    pending_device_label_.clear();
    pending_pk_p_hex_.clear();
    pending_nonce_p_.clear();
    pending_nonce_t_.clear();
    pending_expires_ms_ = 0;
}

void CompanionReceiverState::clear_pending_approval(const CryptoOps &crypto) {
    cleanse_bytes(crypto, pending_approval_.dh.data(), pending_approval_.dh.size());
    cleanse_string(crypto, pending_approval_.match_code);
    pending_approval_ = {};
}

void CompanionReceiverState::clear_terminal_approval(const CryptoOps &crypto) {
    cleanse_string(crypto, terminal_approval_.tv_proof_hex);
    terminal_approval_ = {};
}

void CompanionReceiverState::prune_cooldowns(int64_t now_ms) {
    approval_cooldowns_.erase(
        std::remove_if(approval_cooldowns_.begin(), approval_cooldowns_.end(),
                       [now_ms](const CooldownEntry &e) { return now_ms >= e.until_ms; }),
        approval_cooldowns_.end());
    approval_cancel_windows_.erase(
        std::remove_if(approval_cancel_windows_.begin(), approval_cancel_windows_.end(),
                       [now_ms](const CancelWindowEntry &e) {
                           return now_ms >= e.window_until_ms;
                       }),
        approval_cancel_windows_.end());
}

int CompanionReceiverState::cooldown_retry_seconds(std::string_view peer_id,
                                                   std::string_view peer_ip, int64_t now_ms) const {
    const std::string id_key = peer_id.empty() ? std::string() : ("id:" + std::string(peer_id));
    const std::string ip_key = peer_ip.empty() ? std::string() : ("ip:" + std::string(peer_ip));
    int64_t max_rem_ms = 0;
    for (const auto &e : approval_cooldowns_) {
        if (now_ms >= e.until_ms) continue;
        if ((!id_key.empty() && e.key == id_key) || (!ip_key.empty() && e.key == ip_key)) {
            max_rem_ms = std::max(max_rem_ms, e.until_ms - now_ms);
        }
    }
    return max_rem_ms > 0 ? static_cast<int>((max_rem_ms + 999) / 1000) : 0;
}

void CompanionReceiverState::arm_cooldown(std::string_view peer_id, std::string_view peer_ip,
                                          int64_t now_ms) {
    prune_cooldowns(now_ms);
    const int64_t until_ms = now_ms + kApprovalCooldownMs;
    auto insert_key = [&](const std::string &key) {
        if (key.empty()) return;
        for (auto &e : approval_cooldowns_) {
            if (e.key == key) {
                e.until_ms = std::max(e.until_ms, until_ms);
                return;
            }
        }
        if (approval_cooldowns_.size() >= kMaxApprovalCooldownEntries) {
            auto oldest = std::min_element(
                approval_cooldowns_.begin(), approval_cooldowns_.end(),
                [](const CooldownEntry &a, const CooldownEntry &b) {
                    return a.until_ms < b.until_ms;
                });
            approval_cooldowns_.erase(oldest);
        }
        approval_cooldowns_.push_back({key, until_ms});
    };
    if (!peer_id.empty()) insert_key("id:" + std::string(peer_id));
    if (!peer_ip.empty()) insert_key("ip:" + std::string(peer_ip));
}

void CompanionReceiverState::record_approval_cancel(std::string_view peer_id,
                                                    std::string_view peer_ip, int64_t now_ms) {
    prune_cooldowns(now_ms);
    bool should_cooldown = false;
    auto bump_key = [&](const std::string &key) {
        if (key.empty()) return;
        for (auto &e : approval_cancel_windows_) {
            if (e.key == key) {
                if (now_ms >= e.window_until_ms) {
                    e.count = 1;
                    e.window_until_ms = now_ms + kApprovalCancelWindowMs;
                } else {
                    ++e.count;
                    e.window_until_ms = now_ms + kApprovalCancelWindowMs;
                }
                if (e.count >= kMaxApprovalCancelsBeforeCooldown) should_cooldown = true;
                return;
            }
        }
        if (approval_cancel_windows_.size() >= kMaxApprovalCooldownEntries) {
            auto oldest = std::min_element(
                approval_cancel_windows_.begin(), approval_cancel_windows_.end(),
                [](const CancelWindowEntry &a, const CancelWindowEntry &b) {
                    return a.window_until_ms < b.window_until_ms;
                });
            approval_cancel_windows_.erase(oldest);
        }
        approval_cancel_windows_.push_back({key, 1, now_ms + kApprovalCancelWindowMs});
        if (1 >= kMaxApprovalCancelsBeforeCooldown) should_cooldown = true;
    };
    if (!peer_id.empty()) bump_key("id:" + std::string(peer_id));
    if (!peer_ip.empty()) bump_key("ip:" + std::string(peer_ip));
    if (should_cooldown) {
        arm_cooldown(peer_id, peer_ip, now_ms);
    }
}

void CompanionReceiverState::upsert_peer(const CryptoOps &crypto, PairedPeer peer) {
    if (PeerSlot *existing = find_peer(peer.device_id)) {
        cleanse_string(crypto, existing->peer.shared_secret_hex);
        existing->peer = std::move(peer);
        existing->seen_nonces.fill({});
        existing->nonce_cursor = 0;
        existing->nonce_count = 0;
        return;
    }
    if (peers_.size() >= kMaxPairedDevices) {
        auto oldest = std::min_element(
            peers_.begin(), peers_.end(),
            [](const PeerSlot &a, const PeerSlot &b) {
                return a.peer.paired_at_s < b.peer.paired_at_s;
            });
        cleanse_string(crypto, oldest->peer.shared_secret_hex);
        peers_.erase(oldest);
    }
    PeerSlot slot;
    slot.peer = std::move(peer);
    peers_.push_back(std::move(slot));
}

bool CompanionReceiverState::rotate_ephemeral_session(const CryptoOps &crypto, int64_t now_ms) {
    std::string previous_pin = pin_;
    auto cleanse_prev = [&]() { cleanse_string(crypto, previous_pin); };
    clear_active_pin(crypto);
    if (!crypto.generate_x25519 || !crypto.random_bytes || !crypto.sha256) {
        cleanse_prev();
        return false;
    }

    KeyPair next_kp{};
    if (!crypto.generate_x25519(next_kp)) {
        cleanse_prev();
        return false;
    }

    std::string next_pin;
    for (int i = 0; i < 8; ++i) {
        next_pin = generate_pin(crypto);
        if (is_valid_pin(next_pin) && next_pin != previous_pin) break;
    }
    cleanse_prev();
    if (!is_valid_pin(next_pin)) {
        cleanse_bytes(crypto, next_kp.priv.data(), next_kp.priv.size());
        return false;
    }

    const std::string next_fp = compute_pk_fingerprint(crypto, next_kp.pub);
    if (!is_valid_fingerprint(next_fp)) {
        cleanse_bytes(crypto, next_kp.priv.data(), next_kp.priv.size());
        cleanse_string(crypto, next_pin);
        return false;
    }

    ephemeral_kp_ = next_kp;
    cleanse_bytes(crypto, next_kp.priv.data(), next_kp.priv.size());
    pk_t_hex_ = bytes_to_hex(ephemeral_kp_.pub.data(), ephemeral_kp_.pub.size());
    fp_ = next_fp;
    pin_ = std::move(next_pin);
    pin_expires_ms_ = now_ms + kPinTtlMs;
    return true;
}

int CompanionReceiverState::lockout_retry_seconds(int64_t now_ms) const {
    if (now_ms >= lockout_until_ms_) return 0;
    const int64_t rem_ms = lockout_until_ms_ - now_ms;
    return static_cast<int>((rem_ms + 999) / 1000);
}

CompanionReceiverState::PeerSlot *CompanionReceiverState::find_peer(const std::string &device_id) {
    for (auto &slot : peers_) {
        if (slot.peer.device_id == device_id) return &slot;
    }
    return nullptr;
}

std::string CompanionReceiverState::tick(const CryptoOps &crypto, int64_t now_ms) {
    std::string expired_approval_id;
    if (pending_valid_ && now_ms >= pending_expires_ms_) {
        pending_valid_ = false;
        pending_device_id_.clear();
        pending_device_label_.clear();
        pending_pk_p_hex_.clear();
        pending_nonce_p_.clear();
        pending_nonce_t_.clear();
        pending_expires_ms_ = 0;
    }
    if (pairing_open_ && !pin_.empty() && now_ms >= pin_expires_ms_) {
        pairing_open_ = false;
        clear_active_pin(crypto);
    }
    if (pending_approval_.active && now_ms >= pending_approval_.expires_ms) {
        expired_approval_id = pending_approval_.request_id;
        arm_cooldown(pending_approval_.peer_id, pending_approval_.peer_ip, now_ms);
        clear_terminal_approval(crypto);
        terminal_approval_.valid = true;
        terminal_approval_.status = ApprovalStatus::Expired;
        terminal_approval_.request_id = pending_approval_.request_id;
        terminal_approval_.peer_id = pending_approval_.peer_id;
        terminal_approval_.grace_until_ms = now_ms + kApprovalGraceMs;
        clear_pending_approval(crypto);
    }
    if (terminal_approval_.valid && now_ms >= terminal_approval_.grace_until_ms) {
        clear_terminal_approval(crypto);
    }
    prune_cooldowns(now_ms);
    return expired_approval_id;
}

bool CompanionReceiverState::is_pairing_open(int64_t now_ms) const {
    return pairing_open_ && !pin_.empty() && now_ms < pin_expires_ms_;
}

PairingSessionInfo CompanionReceiverState::open_pairing(const CryptoOps &crypto, int64_t now_ms,
                                                        const std::string &host,
                                                        uint16_t tcp_port, bool rotate) {
    tick(crypto, now_ms);
    if (now_ms < lockout_until_ms_) {
        // Keep lockout enforced even if modal reopens; ensure rotated PIN exists for after lockout.
        if (pin_.empty()) rotate_ephemeral_session(crypto, now_ms);
        pairing_open_ = !pin_.empty();
        return pairing_info(now_ms, host, tcp_port);
    }
    if (!pairing_open_ || pin_.empty() || now_ms >= pin_expires_ms_ || rotate) {
        if (rotate_ephemeral_session(crypto, now_ms)) {
            pairing_open_ = true;
        } else {
            pairing_open_ = false;
        }
    }
    return pairing_info(now_ms, host, tcp_port);
}

void CompanionReceiverState::close_pairing(const CryptoOps &crypto) {
    pairing_open_ = false;
    clear_active_pin(crypto);
    // Intentionally preserve lockout_until_ms_ so closing the modal cannot bypass rate limiting.
}

PairingSessionInfo CompanionReceiverState::pairing_info(int64_t now_ms, const std::string &host,
                                                        uint16_t tcp_port) const {
    PairingSessionInfo info;
    info.tv_id = tv_id_;
    info.label = label_;
    info.host = host;
    info.tcp_port = tcp_port;
    info.locked_out = now_ms < lockout_until_ms_;
    info.lockout_remaining_ms = info.locked_out ? (lockout_until_ms_ - now_ms) : 0;
    info.active = is_pairing_open(now_ms);
    if (info.active) {
        info.pin = pin_;
        info.fingerprint = fp_;
        info.expires_in_ms = std::max<int64_t>(0, pin_expires_ms_ - now_ms);
        if (is_valid_ipv4(host) && tcp_port != 0) {
            PairingUri uri;
            uri.host = host;
            uri.port = tcp_port;
            uri.tv_id = tv_id_;
            uri.pin = pin_;
            uri.fingerprint = fp_;
            info.qr_uri = encode_pairing_uri(uri);
        }
    }
    return info;
}

PairChallengeResult CompanionReceiverState::handle_pair_request(const CryptoOps &crypto,
                                                                int64_t now_ms,
                                                                const PairRequestMessage &req) {
    PairChallengeResult res;
    if (req.version != kProtocolVersion || !is_valid_id(req.device_id) ||
        !is_valid_key_hex(req.pk_p) || !is_valid_nonce(req.nonce_p)) {
        res.status = StatusCode::InvalidMessage;
        return res;
    }
    tick(crypto, now_ms);
    if (now_ms < lockout_until_ms_) {
        res.status = StatusCode::LockedOut;
        res.retry_after_s = lockout_retry_seconds(now_ms);
        return res;
    }
    if (!is_pairing_open(now_ms)) {
        res.status = StatusCode::PairingClosed;
        return res;
    }
    const std::string nonce_t = generate_random_hex(crypto, kNonceHexLen / 2);
    if (!is_valid_nonce(nonce_t)) {
        res.status = StatusCode::InternalError;
        return res;
    }

    pending_valid_ = true;
    pending_device_id_ = req.device_id;
    pending_device_label_ = sanitize_label(req.device_label, "Companion");
    pending_pk_p_hex_ = req.pk_p;
    pending_nonce_p_ = req.nonce_p;
    pending_nonce_t_ = nonce_t;
    pending_expires_ms_ = now_ms + kHandshakeTtlMs;

    res.status = StatusCode::Ok;
    res.challenge.version = kProtocolVersion;
    res.challenge.tv_id = tv_id_;
    res.challenge.label = label_;
    res.challenge.pk_t = pk_t_hex_;
    res.challenge.nonce_t = nonce_t;
    return res;
}

PairCompleteResult CompanionReceiverState::handle_pair_confirm(const CryptoOps &crypto,
                                                               int64_t now_ms, int64_t now_unix_s,
                                                               const PairConfirmMessage &confirm) {
    PairCompleteResult res;
    if (confirm.version != kProtocolVersion || !is_valid_id(confirm.device_id) ||
        !is_valid_nonce(confirm.nonce_p) || !is_valid_key_hex(confirm.phone_proof)) {
        res.status = StatusCode::InvalidMessage;
        return res;
    }
    tick(crypto, now_ms);
    if (now_ms < lockout_until_ms_) {
        res.status = StatusCode::LockedOut;
        res.retry_after_s = lockout_retry_seconds(now_ms);
        return res;
    }
    if (!is_pairing_open(now_ms)) {
        res.status = StatusCode::PairingClosed;
        return res;
    }
    if (!pending_valid_ || pending_device_id_ != confirm.device_id ||
        pending_nonce_p_ != confirm.nonce_p) {
        res.status = StatusCode::AuthFailed;
        return res;
    }

    auto record_pin_failure = [&]() {
        pending_valid_ = false;
        pending_device_id_.clear();
        pending_device_label_.clear();
        pending_pk_p_hex_.clear();
        pending_nonce_p_.clear();
        pending_nonce_t_.clear();
        pending_expires_ms_ = 0;

        ++failed_pin_attempts_;
        if (failed_pin_attempts_ >= kMaxFailedPinAttempts) {
            failed_pin_attempts_ = 0;
            lockout_until_ms_ = now_ms + kLockoutDurationMs;
            // Immediately rotate PIN and ephemeral X25519 keypair; keep modal open for post-lockout.
            pairing_open_ = rotate_ephemeral_session(crypto, now_ms);
            res.status = StatusCode::LockedOut;
            res.retry_after_s = lockout_retry_seconds(now_ms);
        } else {
            res.status = StatusCode::AuthFailed;
        }
    };

    if (!crypto.x25519_derive || !crypto.hmac_sha256 || !crypto.constant_time_eq) {
        res.status = StatusCode::InternalError;
        return res;
    }

    std::array<uint8_t, kKeyBytes> peer_pub{};
    std::array<uint8_t, kKeyBytes> received_proof{};
    if (!hex_to_bytes(pending_pk_p_hex_, peer_pub.data(), peer_pub.size()) ||
        !hex_to_bytes(confirm.phone_proof, received_proof.data(), received_proof.size())) {
        record_pin_failure();
        return res;
    }

    std::array<uint8_t, kKeyBytes> dh{};
    if (!crypto.x25519_derive(ephemeral_kp_.priv, peer_pub, dh) || is_all_zero(dh)) {
        cleanse_bytes(crypto, dh.data(), dh.size());
        record_pin_failure();
        return res;
    }

    std::array<uint8_t, kKeyBytes> pair_key{};
    const bool key_ok = derive_pair_key(crypto, dh, tv_id_, pending_device_id_, pin_,
                                        pending_nonce_t_, pending_nonce_p_, pair_key);
    cleanse_bytes(crypto, dh.data(), dh.size());
    if (!key_ok) {
        cleanse_bytes(crypto, pair_key.data(), pair_key.size());
        res.status = StatusCode::InternalError;
        return res;
    }

    std::array<uint8_t, kKeyBytes> expected_proof{};
    const bool proof_ok =
        derive_proof(crypto, pair_key, "client-proof", pk_t_hex_, pending_pk_p_hex_,
                     pending_nonce_t_, pending_nonce_p_, expected_proof);
    const bool matched =
        proof_ok && crypto.constant_time_eq(received_proof.data(), expected_proof.data(),
                                            expected_proof.size());
    cleanse_bytes(crypto, expected_proof.data(), expected_proof.size());
    if (!matched) {
        cleanse_bytes(crypto, pair_key.data(), pair_key.size());
        record_pin_failure();
        return res;
    }

    std::array<uint8_t, kKeyBytes> shared_secret{};
    std::array<uint8_t, kKeyBytes> tv_proof{};
    const bool secret_ok =
        derive_shared_secret(crypto, pair_key, tv_id_, pending_device_id_, shared_secret) &&
        derive_proof(crypto, pair_key, "server-proof", pk_t_hex_, pending_pk_p_hex_,
                     pending_nonce_t_, pending_nonce_p_, tv_proof);
    cleanse_bytes(crypto, pair_key.data(), pair_key.size());
    if (!secret_ok) {
        cleanse_bytes(crypto, shared_secret.data(), shared_secret.size());
        cleanse_bytes(crypto, tv_proof.data(), tv_proof.size());
        res.status = StatusCode::InternalError;
        return res;
    }

    failed_pin_attempts_ = 0;

    PairedPeer peer;
    peer.device_id = pending_device_id_;
    peer.label = pending_device_label_;
    peer.shared_secret_hex = bytes_to_hex(shared_secret.data(), shared_secret.size());
    peer.last_seq = 0;
    peer.paired_at_s = std::max<int64_t>(0, now_unix_s);
    cleanse_bytes(crypto, shared_secret.data(), shared_secret.size());

    upsert_peer(crypto, std::move(peer));

    res.status = StatusCode::Ok;
    res.complete.version = kProtocolVersion;
    res.complete.tv_id = tv_id_;
    res.complete.caps = caps_;
    res.complete.tv_proof = bytes_to_hex(tv_proof.data(), tv_proof.size());
    res.store_dirty = true;
    cleanse_bytes(crypto, tv_proof.data(), tv_proof.size());

    // Single-use PIN invalidation: close pairing and cleanse ephemeral secrets immediately.
    pairing_open_ = false;
    clear_active_pin(crypto);
    return res;
}

StatusCode CompanionReceiverState::precheck_approval_request(const CryptoOps &crypto,
                                                             int64_t now_ms,
                                                             const PairApprovalRequestMessage &req,
                                                             std::string_view peer_ip,
                                                             int &retry_after_s_out) {
    retry_after_s_out = 0;
    if (req.version != kProtocolVersion || !is_valid_id(req.peer_id) ||
        !is_valid_key_hex(req.pk_p) || !is_valid_request_id(req.request_id)) {
        return StatusCode::InvalidMessage;
    }
    tick(crypto, now_ms);
    const int cd = cooldown_retry_seconds(req.peer_id, peer_ip, now_ms);
    if (cd > 0) {
        retry_after_s_out = cd;
        return StatusCode::Cooldown;
    }
    if (pending_approval_.active) {
        return StatusCode::PairBusy;
    }
    return StatusCode::Ok;
}

ApprovalRequestResult CompanionReceiverState::handle_approval_request(
    const CryptoOps &crypto, int64_t now_ms, const PairApprovalRequestMessage &req,
    std::string_view peer_ip, const ApprovalEligibility &elig) {
    ApprovalRequestResult res;
    if (req.version != kProtocolVersion || !is_valid_id(req.peer_id) ||
        !is_valid_key_hex(req.pk_p) || !is_valid_request_id(req.request_id)) {
        res.status = StatusCode::InvalidMessage;
        return res;
    }
    tick(crypto, now_ms);
    if (!elig.receiver_enabled) {
        res.status = StatusCode::Disabled;
        return res;
    }
    if (!elig.signed_in) {
        res.status = StatusCode::NotSignedIn;
        return res;
    }
    if (elig.tv_busy) {
        res.status = StatusCode::TvBusy;
        return res;
    }
    const int cd = cooldown_retry_seconds(req.peer_id, peer_ip, now_ms);
    if (cd > 0) {
        res.status = StatusCode::Cooldown;
        res.retry_after_s = cd;
        return res;
    }
    if (pending_approval_.active) {
        res.status = StatusCode::PairBusy;
        return res;
    }
    if (!crypto.generate_x25519 || !crypto.x25519_derive || !crypto.hmac_sha256) {
        res.status = StatusCode::InternalError;
        return res;
    }

    std::array<uint8_t, kKeyBytes> peer_pub{};
    if (!hex_to_bytes(req.pk_p, peer_pub.data(), peer_pub.size())) {
        res.status = StatusCode::InvalidMessage;
        return res;
    }
    KeyPair tv_kp{};
    if (!crypto.generate_x25519(tv_kp)) {
        res.status = StatusCode::InternalError;
        return res;
    }
    std::array<uint8_t, kKeyBytes> dh{};
    const bool dh_ok = crypto.x25519_derive(tv_kp.priv, peer_pub, dh) && !is_all_zero(dh);
    cleanse_bytes(crypto, tv_kp.priv.data(), tv_kp.priv.size());
    if (!dh_ok) {
        cleanse_bytes(crypto, dh.data(), dh.size());
        res.status = StatusCode::AuthFailed;
        return res;
    }
    const std::string pk_t_hex = bytes_to_hex(tv_kp.pub.data(), tv_kp.pub.size());
    std::string match_code;
    if (!derive_approval_match_code_internal(crypto, dh, tv_id_, req.peer_id, req.request_id,
                                             pk_t_hex, req.pk_p, match_code)) {
        cleanse_bytes(crypto, dh.data(), dh.size());
        res.status = StatusCode::InternalError;
        return res;
    }

    clear_pending_approval(crypto);
    pending_approval_.active = true;
    pending_approval_.request_id = req.request_id;
    pending_approval_.peer_id = req.peer_id;
    pending_approval_.peer_ip.assign(peer_ip.data(), peer_ip.size());
    pending_approval_.device_name = sanitize_approval_device_name(req.device_name, "Phone");
    pending_approval_.pk_p_hex = req.pk_p;
    pending_approval_.pk_t_hex = pk_t_hex;
    pending_approval_.match_code = match_code;
    pending_approval_.dh = dh;
    pending_approval_.expires_ms = now_ms + kApprovalPromptTtlMs;
    cleanse_bytes(crypto, dh.data(), dh.size());

    res.status = StatusCode::Ok;
    res.reply.version = kProtocolVersion;
    res.reply.status = ApprovalStatus::Pending;
    res.reply.tv_id = tv_id_;
    res.reply.label = label_;
    res.reply.caps = caps_;
    res.reply.pk_t = pk_t_hex;
    res.reply.request_id = req.request_id;
    res.reply.expires_in_s = static_cast<int>(kApprovalPromptTtlMs / 1000);

    res.prompt = pending_approval_info(now_ms);
    return res;
}

ApprovalStatusResult CompanionReceiverState::handle_approval_status(const CryptoOps &crypto,
                                                                    int64_t now_ms,
                                                                    const PairStatusMessage &req) {
    ApprovalStatusResult res;
    if (req.version != kProtocolVersion || !is_valid_request_id(req.request_id) ||
        !is_valid_id(req.peer_id)) {
        res.status = StatusCode::InvalidMessage;
        return res;
    }
    tick(crypto, now_ms);

    res.status = StatusCode::Ok;
    res.reply.version = kProtocolVersion;
    res.reply.request_id = req.request_id;

    if (pending_approval_.active && pending_approval_.request_id == req.request_id &&
        pending_approval_.peer_id == req.peer_id) {
        const int64_t rem_ms = std::max<int64_t>(0, pending_approval_.expires_ms - now_ms);
        res.reply.status = ApprovalStatus::Pending;
        res.reply.tv_id = tv_id_;
        res.reply.label = label_;
        res.reply.caps = caps_;
        res.reply.pk_t = pending_approval_.pk_t_hex;
        res.reply.expires_in_s = static_cast<int>((rem_ms + 999) / 1000);
        return res;
    }
    if (terminal_approval_.valid && terminal_approval_.request_id == req.request_id &&
        terminal_approval_.peer_id == req.peer_id) {
        res.reply.status = terminal_approval_.status;
        if (terminal_approval_.status == ApprovalStatus::Approved) {
            res.reply.tv_id = tv_id_;
            res.reply.label = label_;
            res.reply.caps = terminal_approval_.caps;
            res.reply.tv_proof = terminal_approval_.tv_proof_hex;
        }
        return res;
    }

    res.reply.status = ApprovalStatus::Expired;
    return res;
}

bool CompanionReceiverState::handle_approval_cancel(const CryptoOps &crypto, int64_t now_ms,
                                                    const PairCancelMessage &req,
                                                    std::string &cancelled_request_id_out) {
    cancelled_request_id_out.clear();
    if (req.version != kProtocolVersion || !is_valid_request_id(req.request_id) ||
        !is_valid_id(req.peer_id)) {
        return false;
    }
    tick(crypto, now_ms);
    if (!pending_approval_.active || pending_approval_.request_id != req.request_id ||
        pending_approval_.peer_id != req.peer_id) {
        return false;
    }
    cancelled_request_id_out = pending_approval_.request_id;
    record_approval_cancel(pending_approval_.peer_id, pending_approval_.peer_ip, now_ms);
    clear_terminal_approval(crypto);
    terminal_approval_.valid = true;
    terminal_approval_.status = ApprovalStatus::Cancelled;
    terminal_approval_.request_id = pending_approval_.request_id;
    terminal_approval_.peer_id = pending_approval_.peer_id;
    terminal_approval_.grace_until_ms = now_ms + kApprovalGraceMs;
    clear_pending_approval(crypto);
    return true;
}

ApprovalPromptInfo CompanionReceiverState::pending_approval_info(int64_t now_ms) const {
    ApprovalPromptInfo info;
    if (!pending_approval_.active || now_ms >= pending_approval_.expires_ms) return info;
    info.active = true;
    info.request_id = pending_approval_.request_id;
    info.peer_id = pending_approval_.peer_id;
    info.device_name = pending_approval_.device_name;
    info.match_code = pending_approval_.match_code;
    info.expires_in_ms = std::max<int64_t>(0, pending_approval_.expires_ms - now_ms);
    return info;
}

ApprovalDecisionResult CompanionReceiverState::approve_pending_approval(
    const CryptoOps &crypto, const std::string &request_id, int64_t now_ms, int64_t now_unix_s) {
    ApprovalDecisionResult res;
    tick(crypto, now_ms);
    if (!pending_approval_.active || pending_approval_.request_id != request_id ||
        now_ms >= pending_approval_.expires_ms || !crypto.hmac_sha256) {
        return res;
    }

    // Derive per-pair 32B pair_key and HMAC proof tag ONLY upon explicit TV Allow.
    std::array<uint8_t, kKeyBytes> pair_key{};
    std::array<uint8_t, kKeyBytes> tv_proof{};
    const bool derived =
        derive_approval_hmac(crypto, pending_approval_.dh.data(), pending_approval_.dh.size(),
                             "oxc-companion-v1:approval-key", tv_id_, pending_approval_.peer_id,
                             pending_approval_.request_id, pending_approval_.pk_t_hex,
                             pending_approval_.pk_p_hex, pair_key) &&
        derive_approval_hmac(crypto, pair_key.data(), pair_key.size(),
                             "oxc-companion-v1:approval-proof", tv_id_, pending_approval_.peer_id,
                             pending_approval_.request_id, pending_approval_.pk_t_hex,
                             pending_approval_.pk_p_hex, tv_proof);
    if (!derived) {
        cleanse_bytes(crypto, pair_key.data(), pair_key.size());
        cleanse_bytes(crypto, tv_proof.data(), tv_proof.size());
        clear_pending_approval(crypto);
        return res;
    }

    PairedPeer peer;
    peer.device_id = pending_approval_.peer_id;
    peer.label = sanitize_label(pending_approval_.device_name, "Phone");
    peer.shared_secret_hex = bytes_to_hex(pair_key.data(), pair_key.size());
    peer.last_seq = 0;
    peer.paired_at_s = std::max<int64_t>(0, now_unix_s);
    cleanse_bytes(crypto, pair_key.data(), pair_key.size());

    upsert_peer(crypto, std::move(peer));

    res.ok = true;
    res.store_dirty = true;
    res.device_name = pending_approval_.device_name;

    clear_terminal_approval(crypto);
    terminal_approval_.valid = true;
    terminal_approval_.status = ApprovalStatus::Approved;
    terminal_approval_.request_id = pending_approval_.request_id;
    terminal_approval_.peer_id = pending_approval_.peer_id;
    terminal_approval_.tv_proof_hex = bytes_to_hex(tv_proof.data(), tv_proof.size());
    terminal_approval_.caps = caps_;
    terminal_approval_.grace_until_ms = now_ms + kApprovalGraceMs;
    cleanse_bytes(crypto, tv_proof.data(), tv_proof.size());

    clear_pending_approval(crypto);
    return res;
}

bool CompanionReceiverState::decline_pending_approval(const CryptoOps &crypto,
                                                      const std::string &request_id,
                                                      int64_t now_ms) {
    tick(crypto, now_ms);
    if (!pending_approval_.active || pending_approval_.request_id != request_id) return false;
    arm_cooldown(pending_approval_.peer_id, pending_approval_.peer_ip, now_ms);
    clear_terminal_approval(crypto);
    terminal_approval_.valid = true;
    terminal_approval_.status = ApprovalStatus::Declined;
    terminal_approval_.request_id = pending_approval_.request_id;
    terminal_approval_.peer_id = pending_approval_.peer_id;
    terminal_approval_.grace_until_ms = now_ms + kApprovalGraceMs;
    clear_pending_approval(crypto);
    return true;
}

std::string CompanionReceiverState::cancel_pending_approval(const CryptoOps &crypto,
                                                            int64_t now_ms) {
    if (!pending_approval_.active) return {};
    const std::string cancelled_id = pending_approval_.request_id;
    clear_terminal_approval(crypto);
    terminal_approval_.valid = true;
    terminal_approval_.status = ApprovalStatus::Cancelled;
    terminal_approval_.request_id = pending_approval_.request_id;
    terminal_approval_.peer_id = pending_approval_.peer_id;
    terminal_approval_.grace_until_ms = now_ms + kApprovalGraceMs;
    clear_pending_approval(crypto);
    return cancelled_id;
}

VerifyCommandResult CompanionReceiverState::verify_command(const CryptoOps &crypto,
                                                           int64_t now_unix_s,
                                                           const AuthEnvelope &env) {
    VerifyCommandResult res;
    if (env.version != kProtocolVersion) {
        res.status = StatusCode::InvalidMessage;
        return res;
    }
    const bool known_v1 = env.type == MessageType::Status || env.type == MessageType::Unpair ||
                          env.type == MessageType::ControllerBind ||
                          env.type == MessageType::ControllerUnbind;
    const bool reserved = is_reserved_future_type(env.type);
    if (!known_v1 && !reserved) {
        res.status = StatusCode::InvalidMessage;
        return res;
    }
    if (!is_valid_id(env.device_id) || !is_valid_nonce(env.nonce) || !is_valid_key_hex(env.hmac)) {
        res.status = StatusCode::InvalidMessage;
        return res;
    }

    PeerSlot *slot = find_peer(env.device_id);
    if (!slot) {
        res.status = StatusCode::Unauthorized;
        return res;
    }

    // Fail-closed: verify HMAC before distinguishing reserved commands or mutating replay state.
    if (!verify_envelope_hmac(crypto, slot->peer.shared_secret_hex, env)) {
        res.status = StatusCode::Unauthorized;
        return res;
    }

    if (reserved) {
        res.status = StatusCode::Unsupported;
        return res;
    }

    if (now_unix_s >= kMinSyncedUnixSeconds) {
        if (env.ts < now_unix_s - kTimestampSkewSeconds ||
            env.ts > now_unix_s + kTimestampSkewSeconds) {
            res.status = StatusCode::ClockSkew;
            return res;
        }
    }

    if (env.seq == 0 || env.seq <= slot->peer.last_seq) {
        res.status = StatusCode::ReplayRejected;
        return res;
    }

    for (size_t i = 0; i < slot->nonce_count; ++i) {
        if (slot->seen_nonces[i] == env.nonce) {
            res.status = StatusCode::ReplayRejected;
            return res;
        }
    }

    slot->peer.last_seq = env.seq;
    slot->seen_nonces[slot->nonce_cursor] = env.nonce;
    slot->nonce_cursor = (slot->nonce_cursor + 1) % kNonceRingSize;
    if (slot->nonce_count < kNonceRingSize) ++slot->nonce_count;
    res.store_dirty = true;

    if (env.type == MessageType::Unpair) {
        cleanse_string(crypto, slot->peer.shared_secret_hex);
        const std::string target_id = env.device_id;
        peers_.erase(std::remove_if(peers_.begin(), peers_.end(),
                                    [&](const PeerSlot &s) {
                                        return s.peer.device_id == target_id;
                                    }),
                     peers_.end());
        res.peer_unpaired = true;
    }

    res.status = StatusCode::Ok;
    return res;
}

std::vector<PairedPeer> CompanionReceiverState::paired_peers() const {
    std::vector<PairedPeer> out;
    out.reserve(peers_.size());
    for (const auto &slot : peers_) out.push_back(slot.peer);
    return out;
}

bool CompanionReceiverState::get_peer_credentials(const std::string &device_id,
                                                  std::string &label_out,
                                                  std::string &shared_secret_hex_out) const {
    label_out.clear();
    shared_secret_hex_out.clear();
    for (const auto &slot : peers_) {
        if (slot.peer.device_id == device_id) {
            label_out = slot.peer.label;
            shared_secret_hex_out = slot.peer.shared_secret_hex;
            return true;
        }
    }
    return false;
}

bool CompanionReceiverState::unpair_peer(const CryptoOps &crypto, const std::string &device_id) {
    for (auto it = peers_.begin(); it != peers_.end(); ++it) {
        if (it->peer.device_id == device_id) {
            cleanse_string(crypto, it->peer.shared_secret_hex);
            peers_.erase(it);
            return true;
        }
    }
    return false;
}

void CompanionReceiverState::wipe_all(const CryptoOps &crypto, std::string replacement_tv_id) {
    for (auto &slot : peers_) cleanse_string(crypto, slot.peer.shared_secret_hex);
    peers_.clear();
    pairing_open_ = false;
    failed_pin_attempts_ = 0;
    lockout_until_ms_ = 0;
    clear_active_pin(crypto);
    clear_pending_approval(crypto);
    clear_terminal_approval(crypto);
    approval_cooldowns_.clear();
    approval_cancel_windows_.clear();
    if (is_valid_id(replacement_tv_id)) tv_id_ = std::move(replacement_tv_id);
}

}  // namespace xs::companion
