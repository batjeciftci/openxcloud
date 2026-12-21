#include "adapters/protocol/xbox/xbox_protocol.hpp"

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

uint32_t modern_physicality(const GamepadState &s) {
    uint32_t p = 0;
    for (const auto &btn : kModernTransitionButtons)
        if (s.buttons & btn.mask) p |= uint32_t(1) << btn.slot;
    if (s.lt) p |= uint32_t(1) << 16;
    if (s.rt) p |= uint32_t(1) << 17;
    if (s.lx || s.ly) p |= (uint32_t(1) << 18) | (uint32_t(1) << 19);
    if (s.rx || s.ry) p |= (uint32_t(1) << 20) | (uint32_t(1) << 21);
    return p;
}

}  // namespace

uint32_t gamepad_physicality(const GamepadState &state) { return modern_physicality(state); }

void ModernGamepadSlot::attach() {
    attached = true;
    state = {};
    memset(transition_counters, 0, sizeof transition_counters);
}

void ModernGamepadSlot::detach() {
    attached = false;
    state = {};
    memset(transition_counters, 0, sizeof transition_counters);
}

bool ModernGamepadSlot::record(const GamepadState &next) {
    if (!attached) return false;
    const bool changed = !gamepad_equal(state, next);
    if (changed) {
        for (const auto &btn : kModernTransitionButtons)
            if ((state.buttons & btn.mask) != (next.buttons & btn.mask)) transition_counters[btn.slot]++;
        state = next;
    }
    return changed;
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
    pad.physicality = modern_physicality(state);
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

bool modern_frame_releases_input(const ModernInputFrame &before, const ModernInputFrame &after) {
    auto pad_releases = [](const ModernInputPad &b, const ModernInputPad &a) {
        if (((b.physicality & 0xffffu) & ~(a.physicality & 0xffffu)) != 0) return true;
        if (b.left_trigger && !a.left_trigger) return true;
        if (b.right_trigger && !a.right_trigger) return true;
        if ((b.left_x || b.left_y) && !(a.left_x || a.left_y)) return true;
        if ((b.right_x || b.right_y) && !(a.right_x || a.right_y)) return true;
        return false;
    };
    for (uint8_t bi = 0; bi < before.pad_count; bi++) {
        const ModernInputPad &b = before.pads[bi];
        const ModernInputPad *matched = nullptr;
        for (uint8_t ai = 0; ai < after.pad_count; ai++) {
            if (after.pads[ai].index == b.index) {
                matched = &after.pads[ai];
                break;
            }
        }
        if (!matched) {
            if ((b.physicality & 0xffffu) || b.left_trigger || b.right_trigger || b.left_x || b.left_y ||
                b.right_x || b.right_y)
                return true;
            continue;
        }
        if (pad_releases(b, *matched)) return true;
    }
    return false;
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
            append_le32(b, gamepad_physicality(s));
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
