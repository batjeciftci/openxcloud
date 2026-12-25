#include "adapters/protocol/xbox/xbox_protocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace xs {
namespace {

void append_le16(std::vector<uint8_t> &b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v));
    b.push_back(static_cast<uint8_t>(v >> 8));
}

void append_le32(std::vector<uint8_t> &b, uint32_t v) {
    for (int i = 0; i < 4; i++) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

void append_double(std::vector<uint8_t> &b, double v) {
    uint64_t bits = 0;
    memcpy(&bits, &v, sizeof bits);
    for (int i = 0; i < 8; i++) b.push_back(static_cast<uint8_t>(bits >> (8 * i)));
}

struct ModernButtonCounter {
    uint16_t mask;
    uint8_t slot;
};

constexpr ModernButtonCounter kModernTransitionButtons[] = {
    {GamepadButton::kUp, 0},    {GamepadButton::kDown, 1}, {GamepadButton::kLeft, 2},
    {GamepadButton::kRight, 3}, {GamepadButton::kMenu, 4}, {GamepadButton::kView, 5},
    {GamepadButton::kLS, 6},    {GamepadButton::kRS, 7},   {GamepadButton::kLB, 8},
    {GamepadButton::kRB, 9},    {GamepadButton::kGuide, 10}, {GamepadButton::kA, 12},
    {GamepadButton::kB, 13},    {GamepadButton::kX, 14},   {GamepadButton::kY, 15},
};

uint32_t modern_physicality(const GamepadState &s, double stick_threshold) {
    uint32_t p = 0;
    for (const auto &btn : kModernTransitionButtons)
        if (s.buttons & btn.mask) p |= uint32_t(1) << btn.slot;
    if (s.lt) p |= uint32_t(1) << 16;
    if (s.rt) p |= uint32_t(1) << 17;
    if (std::hypot(s.lx / 32767.0, s.ly / 32767.0) > stick_threshold)
        p |= (uint32_t(1) << 18) | (uint32_t(1) << 19);
    if (std::hypot(s.rx / 32767.0, s.ry / 32767.0) > stick_threshold)
        p |= (uint32_t(1) << 20) | (uint32_t(1) << 21);
    return p;
}

}  // namespace

uint32_t gamepad_physicality(const GamepadState &state, double stick_threshold) {
    return modern_physicality(state, stick_threshold);
}

void ModernGamepadSlot::attach() {
    attached = true;
    state = {};
    physicality = 0;
    memset(transition_counters, 0, sizeof transition_counters);
}

void ModernGamepadSlot::detach() {
    attached = false;
    state = {};
    physicality = 0;
    memset(transition_counters, 0, sizeof transition_counters);
}

bool ModernGamepadSlot::record(const GamepadState &next) {
    if (!attached) return false;
    const bool changed = !gamepad_equal(state, next);
    if (changed) {
        for (const auto &btn : kModernTransitionButtons)
            if ((state.buttons & btn.mask) != (next.buttons & btn.mask)) transition_counters[btn.slot]++;
        state = next;
        physicality = modern_physicality(state, 0.0);
    }
    return changed;
}

bool ModernGamepadSlot::settle_physicality() {
    if (!attached) return false;
    const uint32_t settled = modern_physicality(state, 0.1);
    if (settled == physicality) return false;
    physicality = settled;
    return true;
}

bool ModernGamepadSlot::needs_physicality_settle() const {
    return attached && modern_physicality(state, 0.1) != physicality;
}

ModernInputPad ModernGamepadSlot::snapshot(uint8_t index) const {
    ModernInputPad pad;
    pad.index = index;
    memcpy(pad.transition_counters, transition_counters, sizeof pad.transition_counters);
    pad.left_trigger = state.lt;
    pad.right_trigger = state.rt;
    pad.left_x = state.lx;
    pad.left_y = state.ly;
    pad.right_x = state.rx;
    pad.right_y = state.ry;
    pad.physicality = physicality;
    return pad;
}

std::vector<uint8_t> make_modern_input_client_metadata(int version, uint32_t input_token, double timestamp_ms) {
    std::vector<uint8_t> b;
    if (version < 9 || version > 10) return b;
    b.reserve(15);
    append_le16(b, uint16_t(1u << 3));  // clientMetadata
    append_le32(b, input_token);
    append_double(b, timestamp_ms);
    b.push_back(0);  // maxTouchPoints
    return b;
}

std::vector<uint8_t> make_modern_input_report(int version, uint32_t input_token, double timestamp_ms,
                                              const ModernInputFrame &frame) {
    std::vector<uint8_t> b;
    if (version < 9 || version > 10 || frame.pad_count > 4) return b;
    b.reserve(24 + static_cast<size_t>(frame.pad_count) * 37 + (version >= 10 ? 1 : 0));
    append_le16(b, uint16_t(1u << 9));  // unreliableInputReport
    append_le32(b, input_token);
    append_double(b, timestamp_ms);
    append_le32(b, frame.frame_id);
    b.push_back(frame.pad_count);
    for (uint8_t i = 0; i < frame.pad_count; i++) {
        const ModernInputPad &pad = frame.pads[i];
        b.push_back(pad.index);
        for (uint8_t c : pad.transition_counters) b.push_back(c);
        append_le16(b, pad.left_trigger);
        append_le16(b, pad.right_trigger);
        append_le16(b, static_cast<uint16_t>(pad.left_x));
        append_le16(b, static_cast<uint16_t>(pad.left_y));
        append_le16(b, static_cast<uint16_t>(pad.right_x));
        append_le16(b, static_cast<uint16_t>(pad.right_y));
        append_le32(b, pad.physicality);
        append_le32(b, pad.virtual_physicality);
    }
    b.push_back(0);  // pointer frames
    b.push_back(0);  // keyboard reports
    b.push_back(0);  // mouse reports
    if (version >= 10) b.push_back(0);  // lock-key state
    b.push_back(0);  // sensors
    return b;
}

bool parse_modern_input_ack(const uint8_t *data, size_t size, uint32_t &frame_id) {
    if (!data || size != 6) return false;
    const uint16_t flags = static_cast<uint16_t>(data[0]) | (static_cast<uint16_t>(data[1]) << 8);
    if (!(flags & (1u << 10))) return false;
    frame_id = static_cast<uint32_t>(data[2]) | (static_cast<uint32_t>(data[3]) << 8) |
               (static_cast<uint32_t>(data[4]) << 16) | (static_cast<uint32_t>(data[5]) << 24);
    return true;
}

bool parse_input_rumble(const uint8_t *data, size_t size, int version, DecodedRumble &out) {
    out = {};
    if (!data || size == 0) return false;
    const bool wide_flags = version >= 8;
    const size_t flag_bytes = wide_flags ? 2u : 1u;
    if (size < flag_bytes) return false;
    const uint16_t flags = wide_flags ? (static_cast<uint16_t>(data[0]) | (static_cast<uint16_t>(data[1]) << 8))
                                      : static_cast<uint16_t>(data[0]);
    if (!(flags & 0x80u)) return false;
    size_t offset = flag_bytes;
    if (flags & 0x10u) {  // ServerMetadata precedes rumble when both flags appear in one frame
        if (size < offset + 8u) return false;
        offset += 8u;
    }
    static constexpr size_t kRumblePayloadBytes = 11u;
    if (size < offset + kRumblePayloadBytes) return false;
    const uint8_t rumble_type = data[offset + 0];
    const uint8_t gamepad_index = data[offset + 1];
    if (gamepad_index >= 4) return false;
    out.rumble_type = rumble_type;
    out.gamepad_index = gamepad_index;
    out.state.left_motor = std::min<uint8_t>(data[offset + 2], 100);
    out.state.right_motor = std::min<uint8_t>(data[offset + 3], 100);
    out.state.left_trigger = std::min<uint8_t>(data[offset + 4], 100);
    out.state.right_trigger = std::min<uint8_t>(data[offset + 5], 100);
    out.state.duration_ms = static_cast<uint16_t>(data[offset + 6]) |
                            (static_cast<uint16_t>(data[offset + 7]) << 8);
    out.state.delay_ms = static_cast<uint16_t>(data[offset + 8]) |
                         (static_cast<uint16_t>(data[offset + 9]) << 8);
    out.state.repeat = data[offset + 10];
    return true;
}

InputOfferConfig resolve_input_offer(const InputOfferConfig &server_config, bool allow_modern) {
    InputOfferConfig out = server_config;
    out.use_unreliable = server_config.use_unreliable && allow_modern;
    return out;
}

InputModeSelection select_input_mode(int input_version, int unreliable_version, int reliable_version,
                                     bool allow_modern) {
    InputModeSelection out;
    const bool modern_available = unreliable_version >= 9 && unreliable_version <= 10 &&
                                  reliable_version >= 9 && reliable_version <= 10;
    if (modern_available && (allow_modern || input_version < 1 || input_version > 10)) {
        out.modern = true;
        out.version = unreliable_version;
        out.reliable_version = reliable_version;
        return out;
    }
    if (input_version >= 1 && input_version <= 10) {
        out.modern = false;
        out.version = input_version;
        out.reliable_version = 0;
        return out;
    }
    if (modern_available) {
        out.modern = true;
        out.version = unreliable_version;
        out.reliable_version = reliable_version;
        return out;
    }
    out.modern = false;
    out.version = 9;
    out.reliable_version = 0;
    return out;
}

namespace {

void append_legacy_header(std::vector<uint8_t> &b, int version, uint16_t flags, uint32_t input_token,
                          double timestamp_ms) {
    if (version >= 8) append_le16(b, flags);
    else b.push_back(static_cast<uint8_t>(flags));
    append_le32(b, input_token);
    if (version >= 7) append_double(b, timestamp_ms);
}

}  // namespace

std::vector<uint8_t> make_legacy_input_report(int version, uint32_t input_token, double timestamp_ms,
                                              const LegacyGamepadEntry *pads, size_t pad_count) {
    if (version < 1 || version > 10 || pad_count > 4 || (pad_count && !pads)) return {};
    const size_t header_size = (version >= 8 ? 2u : 1u) + 4u + (version >= 7 ? 8u : 0u);
    const size_t pad_size = version >= 2 ? 23u : 15u;
    const bool has_gamepads = pad_count > 0;
    const uint16_t flags = has_gamepads ? uint16_t(1u << 1) : 0u;  // gamepadReport
    std::vector<uint8_t> b;
    b.reserve(header_size + (has_gamepads ? 1u + pad_count * pad_size : 0u));
    append_legacy_header(b, version, flags, input_token, timestamp_ms);
    if (!has_gamepads) return b;
    b.push_back(static_cast<uint8_t>(pad_count));
    for (size_t i = 0; i < pad_count; i++) {
        const GamepadState &s = pads[i].state;
        b.push_back(pads[i].index);
        append_le16(b, s.buttons);
        append_le16(b, static_cast<uint16_t>(s.lx));
        append_le16(b, static_cast<uint16_t>(s.ly));
        append_le16(b, static_cast<uint16_t>(s.rx));
        append_le16(b, static_cast<uint16_t>(s.ry));
        append_le16(b, s.lt);
        append_le16(b, s.rt);
        if (version >= 2) {
            append_le32(b, pads[i].physicality != LegacyGamepadEntry::kAutoPhysicality
                               ? pads[i].physicality
                               : gamepad_physicality(s));
            append_le32(b, 0u);  // virtualPhysicality
        }
    }
    return b;
}

std::vector<uint8_t> make_legacy_input_client_metadata(int version, uint32_t input_token, double timestamp_ms,
                                                       uint8_t max_touch_points) {
    if (version < 3 || version > 10) return {};
    std::vector<uint8_t> b;
    b.reserve((version >= 8 ? 2u : 1u) + 4u + (version >= 7 ? 8u : 0u) + 1u);
    append_legacy_header(b, version, uint16_t(1u << 3), input_token, timestamp_ms);  // clientMetadata
    b.push_back(max_touch_points);
    return b;
}

}  // namespace xs
