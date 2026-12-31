// Pure C++17 Android gamepad rumble normalization and fallback policy.
// Host-testable without SDL, JNI, or Android SDK headers.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "domain/input.hpp"
#include "ports/platform_port.hpp"

namespace xs::android {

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

}  // namespace xs::android
