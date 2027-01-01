// Pure C++17 Android gamepad rumble normalization, multi-slot fallback state, and InputDevice matching.
// Host-testable without SDL, JNI, or Android SDK headers.
#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "domain/input.hpp"
#include "ports/platform_port.hpp"

namespace xs::android {

inline constexpr int kAndroidRumbleMaxSlots = 4;
inline constexpr uint8_t kAndroidRumbleAllSlotsMask = 0x0Fu;
inline constexpr uint32_t kAndroidRumbleDefaultDurationMs = 250;
inline constexpr uint32_t kAndroidRumbleMaxDurationMs = 5000;
inline constexpr int kAndroidRumbleMaxAmplitude = 255;

struct AndroidRumbleCommand {
    int low_pct = 0;            // 0..100 heavy/low-frequency motor
    int high_pct = 0;           // 0..100 light/high-frequency motor
    int low_amp = 0;            // 0..255 Android VibrationEffect amplitude
    int high_amp = 0;           // 0..255 Android VibrationEffect amplitude
    int combined_amp = 0;       // 0..255 single-motor amplitude
    uint32_t duration_ms = 0;   // 0 on cancel, else 1..kAndroidRumbleMaxDurationMs
    bool cancel = true;
};

struct AndroidRumbleDeviceIdentity {
    std::string name;
    uint16_t vendor_id = 0;
    uint16_t product_id = 0;
    uint16_t descriptor_crc16 = 0;

    bool has_identity() const {
        return descriptor_crc16 != 0 || (vendor_id != 0 && product_id != 0) || !name.empty();
    }
};

// Populates rumble identity only from real SDL joystick/controller names (never synthetic
// "Controller N" display labels) so unidentified devices keep name empty and can match via
// the !has_identity() fallback.
inline AndroidRumbleDeviceIdentity make_android_rumble_identity(const char *joystick_name,
                                                                const char *controller_name,
                                                                uint16_t vendor_id,
                                                                uint16_t product_id,
                                                                uint16_t descriptor_crc16) {
    AndroidRumbleDeviceIdentity id;
    if (joystick_name && joystick_name[0] != '\0') {
        id.name = joystick_name;
    } else if (controller_name && controller_name[0] != '\0') {
        id.name = controller_name;
    }
    id.vendor_id = vendor_id;
    id.product_id = product_id;
    id.descriptor_crc16 = descriptor_crc16;
    return id;
}

struct AndroidRumbleInputCandidate {
    int device_id = -1;
    std::string name;
    uint16_t vendor_id = 0;
    uint16_t product_id = 0;
    uint16_t descriptor_crc16 = 0;
};

inline int clamp_rumble_percent(int pct) { return std::clamp(pct, 0, 100); }

// Map 0..100 motor percentage to Android VibrationEffect amplitude 0..255.
// Non-zero intensities clamp to >= 1 because VibrationEffect.createOneShot rejects 0.
inline int rumble_percent_to_amplitude(int pct) {
    const int clamped = clamp_rumble_percent(pct);
    if (clamped == 0) return 0;
    const int amp = static_cast<int>(std::lround((static_cast<double>(clamped) / 100.0) * 255.0));
    return std::clamp(amp, 1, kAndroidRumbleMaxAmplitude);
}

inline int combined_rumble_amplitude(int low_pct, int high_pct) {
    return std::max(rumble_percent_to_amplitude(low_pct), rumble_percent_to_amplitude(high_pct));
}

inline uint32_t clamp_rumble_duration_ms(uint32_t duration_ms) {
    const uint32_t effective = duration_ms > 0 ? duration_ms : kAndroidRumbleDefaultDurationMs;
    return std::clamp(effective, 1u, kAndroidRumbleMaxDurationMs);
}

inline AndroidRumbleCommand normalize_android_rumble(const RumbleState &rumble) {
    AndroidRumbleCommand cmd;
    cmd.low_pct = clamp_rumble_percent(static_cast<int>(rumble.left_motor));
    cmd.high_pct = clamp_rumble_percent(static_cast<int>(rumble.right_motor));
    if (cmd.low_pct == 0 && cmd.high_pct == 0) {
        cmd.cancel = true;
        cmd.duration_ms = 0;
        return cmd;
    }
    cmd.low_amp = rumble_percent_to_amplitude(cmd.low_pct);
    cmd.high_amp = rumble_percent_to_amplitude(cmd.high_pct);
    cmd.combined_amp = std::max(cmd.low_amp, cmd.high_amp);
    cmd.duration_ms = clamp_rumble_duration_ms(rumble.duration_ms);
    cmd.cancel = false;
    return cmd;
}

// System device vibrator fallback is only allowed on portable phones, tablets, and handhelds.
// Never vibrate Android TV boxes or Android Automotive OS (AAOS) head units.
inline bool android_allows_device_vibrator(ports::FormFactor form_factor, bool is_automotive) {
    return form_factor != ports::FormFactor::Tv && !is_automotive;
}

// Only player slot 0 may fall back to the handheld system device vibrator.
inline bool android_slot_allows_device_vibrator(int slot, bool allow_device_vibrator) {
    return allow_device_vibrator && slot == 0;
}

// Matches SDL2 SDL_crc16 (reflected polynomial 0xA001, init 0) used in SDL_CreateJoystickGUID
// to hash Android InputDevice.getDescriptor() (or getName() when empty) into guid bytes 2..3.
inline uint16_t android_rumble_descriptor_crc16(std::string_view text) {
    uint16_t crc = 0;
    for (unsigned char b : text) {
        uint8_t r = static_cast<uint8_t>(crc ^ b);
        uint16_t entry = 0;
        for (int bit = 0; bit < 8; ++bit) {
            entry = static_cast<uint16_t>((((entry ^ r) & 1u) ? 0xA001u : 0u) ^ (entry >> 1));
            r >>= 1;
        }
        crc = static_cast<uint16_t>(entry ^ (crc >> 8));
    }
    return crc;
}

inline bool android_rumble_iequals_ascii(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        if (std::tolower(ca) != std::tolower(cb)) return false;
    }
    return true;
}

// Deterministic InputDevice selector mirrored by OpenXCloudActivity.findTargetGamepadDeviceLocked().
// Prefers exact descriptor CRC-16 match (disambiguates identical multi-controller pairs), then
// unclaimed VID+PID+name, name, VID+PID, and only falls back to an unclaimed device when the
// target carries no identity at all so a non-vibrating pad never hijacks another player's motor.
inline int select_android_rumble_device(
    int slot, const AndroidRumbleDeviceIdentity &target,
    const std::vector<AndroidRumbleInputCandidate> &candidates,
    const std::array<int, kAndroidRumbleMaxSlots> &slot_device_ids) {
    if (slot < 0 || slot >= kAndroidRumbleMaxSlots) return -1;
    const bool has_identity = target.has_identity();
    int best_device_id = -1;
    int best_score = 0;

    for (const auto &cand : candidates) {
        if (cand.device_id < 0) continue;
        bool claimed_by_other = false;
        for (int s = 0; s < kAndroidRumbleMaxSlots; ++s) {
            if (s != slot && slot_device_ids[static_cast<size_t>(s)] == cand.device_id) {
                claimed_by_other = true;
                break;
            }
        }
        const bool bound_to_self = (slot_device_ids[static_cast<size_t>(slot)] == cand.device_id);
        const bool crc_match =
            target.descriptor_crc16 != 0 && cand.descriptor_crc16 == target.descriptor_crc16;
        const bool vid_pid_match = target.vendor_id != 0 && target.product_id != 0 &&
                                   cand.vendor_id == target.vendor_id &&
                                   cand.product_id == target.product_id;
        const bool name_match =
            !target.name.empty() && android_rumble_iequals_ascii(target.name, cand.name);

        int score = 0;
        if (crc_match && (vid_pid_match || target.vendor_id == 0 || target.product_id == 0)) {
            score = claimed_by_other ? 450 : 500;
        } else if (!claimed_by_other && vid_pid_match && name_match) {
            score = 400;
        } else if (!claimed_by_other && name_match) {
            score = 300;
        } else if (!claimed_by_other && vid_pid_match) {
            score = 200;
        } else if (!claimed_by_other && !has_identity) {
            score = 100;
        }
        if (score > 0 && bound_to_self) score += 10;
        if (score > best_score) {
            best_score = score;
            best_device_id = cand.device_id;
        }
    }
    return best_device_id;
}

enum class AndroidRumbleFallbackAction : uint8_t {
    None,
    VibrateSlot,
    CancelSlot,
};

struct AndroidRumbleFallbackDecision {
    AndroidRumbleFallbackAction action = AndroidRumbleFallbackAction::None;
    int slot = -1;
    bool allow_device_vibrator = false;
};

// Per-slot (0..3) JNI rumble fallback tracker so canceling or disconnecting one controller
// never silences another active player's pad.
class AndroidRumbleFallbackTracker {
public:
    static bool valid_slot(int slot) { return slot >= 0 && slot < kAndroidRumbleMaxSlots; }
    static uint8_t slot_bit(int slot) {
        return valid_slot(slot) ? static_cast<uint8_t>(1u << slot) : uint8_t{0};
    }

    bool is_active(int slot) const {
        return valid_slot(slot) && active_[static_cast<size_t>(slot)];
    }

    bool any_active() const { return active_mask() != 0; }

    uint8_t active_mask() const {
        uint8_t mask = 0;
        for (int i = 0; i < kAndroidRumbleMaxSlots; ++i) {
            if (active_[static_cast<size_t>(i)]) mask |= static_cast<uint8_t>(1u << i);
        }
        return mask;
    }

    void mark_active(int slot) {
        if (!valid_slot(slot)) return;
        active_[static_cast<size_t>(slot)] = true;
    }

    bool clear_active(int slot) {
        if (!valid_slot(slot)) return false;
        const bool was_active = active_[static_cast<size_t>(slot)];
        active_[static_cast<size_t>(slot)] = false;
        return was_active;
    }

    uint8_t take_cancel_mask(uint8_t slots_mask) {
        uint8_t to_cancel = 0;
        for (int i = 0; i < kAndroidRumbleMaxSlots; ++i) {
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            if ((slots_mask & bit) != 0 && active_[static_cast<size_t>(i)]) {
                active_[static_cast<size_t>(i)] = false;
                to_cancel |= bit;
            }
        }
        return to_cancel;
    }

    uint8_t take_all_active() { return take_cancel_mask(kAndroidRumbleAllSlotsMask); }

    AndroidRumbleFallbackDecision plan_sdl_rumble(int slot, bool sdl_succeeded,
                                                  const AndroidRumbleCommand &cmd,
                                                  bool allow_device_vibrator) const {
        AndroidRumbleFallbackDecision out;
        if (!valid_slot(slot)) return out;
        out.slot = slot;
        if (sdl_succeeded || cmd.cancel) {
            if (is_active(slot)) {
                out.action = AndroidRumbleFallbackAction::CancelSlot;
            }
            return out;
        }
        out.action = AndroidRumbleFallbackAction::VibrateSlot;
        out.allow_device_vibrator = android_slot_allows_device_vibrator(slot, allow_device_vibrator);
        return out;
    }

private:
    std::array<bool, kAndroidRumbleMaxSlots> active_{};
};

}  // namespace xs::android
