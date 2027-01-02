// Pure C++17 Android video upscaling (AMD FSR 1.0 EASU + RCAS / RCAS-only) policy and routing.
// Host-testable without JNI, EGL, OpenGL ES, or Android SDK headers.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace xs::android {

enum class AndroidUpscalingMode : int {
    Off = 0,
    Sharpen = 1,
    Fsr1 = 2,
};

inline constexpr int kAndroidUpscalingModeOff = static_cast<int>(AndroidUpscalingMode::Off);
inline constexpr int kAndroidUpscalingModeSharpen = static_cast<int>(AndroidUpscalingMode::Sharpen);
inline constexpr int kAndroidUpscalingModeFsr1 = static_cast<int>(AndroidUpscalingMode::Fsr1);
inline constexpr int kAndroidSharpnessMinPct = 0;
inline constexpr int kAndroidSharpnessMaxPct = 100;
inline constexpr int kAndroidSharpnessDefaultPct = 50;
// Standard RCAS attenuation range for > 0%: 2.0 stops (softest) to 0.0 stops (sharpest).
// Sharpness 0% maps strictly to scale 0.0 (unsharpened identity pass, matching Desktop).
inline constexpr float kAndroidRcasMaxStops = 2.0f;
// Maximum transient runtime EGL recoveries before latching permanent FSR disable.
inline constexpr int kAndroidFsrMaxTransientRecoveries = 2;

// Normalizes upscaling mode fail-closed to Off (0) for any out-of-range value (< 0 or >= 3).
inline int clamp_android_upscaling_mode(int mode) {
    if (mode == kAndroidUpscalingModeSharpen || mode == kAndroidUpscalingModeFsr1) {
        return mode;
    }
    return kAndroidUpscalingModeOff;
}

inline int clamp_android_sharpness_pct(int pct) {
    return std::clamp(pct, kAndroidSharpnessMinPct, kAndroidSharpnessMaxPct);
}

// Routes MediaCodec through VideoFsrRenderer only when the user explicitly opted in (mode > 0),
// the device supports OpenGL ES 3.0, FSR is not disabled/suspended due to failure, and no
// external Presentation display is active (external displays always keep direct SurfaceView).
inline bool android_should_use_fsr_surface(int mode, bool gles30_supported, bool fsr_disabled,
                                           bool external_display_active) {
    if (clamp_android_upscaling_mode(mode) == kAndroidUpscalingModeOff) return false;
    if (!gles30_supported) return false;
    if (fsr_disabled) return false;
    if (external_display_active) return false;
    return true;
}

// Maps user sharpness percentage [0..100] to RCAS attenuation stops [2.0..0.0].
inline float android_rcas_sharpness_stops(int sharpness_pct) {
    const int clamped = clamp_android_sharpness_pct(sharpness_pct);
    return kAndroidRcasMaxStops * (1.0f - static_cast<float>(clamped) / 100.0f);
}

// Linear RCAS sharpness multiplier: 0.0 at 0% (unsharpened), exp2(-stops) in (0.25..1.0] for 1..100%.
inline float android_rcas_sharpness_scale(int sharpness_pct) {
    const int clamped = clamp_android_sharpness_pct(sharpness_pct);
    if (clamped <= 0) return 0.0f;
    return std::exp2(-android_rcas_sharpness_stops(clamped));
}

// EASU spatial upsampling pass is eligible only for FSR 1.0 when destination strictly exceeds
// source in at least one dimension (1:1 or downscale bypasses EASU and runs RCAS only).
inline bool android_should_run_easu_pass(int mode, int src_w, int src_h, int dst_w, int dst_h) {
    if (clamp_android_upscaling_mode(mode) != kAndroidUpscalingModeFsr1) return false;
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return false;
    return dst_w > src_w || dst_h > src_h;
}

enum class AndroidUpscalingRouteAction : uint8_t {
    NoChange,
    UpdateParametersLive,
    SwitchToFsrSurface,
    SwitchToDirectSurface,
};

struct AndroidUpscalingDecision {
    AndroidUpscalingRouteAction action = AndroidUpscalingRouteAction::NoChange;
    int mode = kAndroidUpscalingModeOff;
    int sharpness_pct = kAndroidSharpnessDefaultPct;
    bool use_fsr_surface = false;

    bool requires_surface_rebind() const {
        return action == AndroidUpscalingRouteAction::SwitchToFsrSurface ||
               action == AndroidUpscalingRouteAction::SwitchToDirectSurface;
    }
};

// Stateful surface-routing tracker mirrored by OpenXCloudActivity:
//  - Distinguishes Off <-> active FSR transitions (surface hot-swap / decoder rebind) from
//    in-place RCAS <-> FSR 1.0 or sharpness updates (live parameter update, zero decoder restart).
//  - Automatically yields back to direct SurfaceView when an external Presentation display is
//    active.
//  - Separates permanent capability/shader/init failures (sticky for process lifetime) from
//    transient runtime EGL surface/context losses (bounded recovery budget, retried on next
//    surfaceCreated or explicit user upscaling change, permanently latched once cap is exceeded).
class AndroidUpscalingPolicy {
public:
    explicit AndroidUpscalingPolicy(bool gles30_supported = false)
        : gles30_supported_(gles30_supported) {}

    AndroidUpscalingDecision apply_config(int mode, int sharpness_pct) {
        const int next_mode = clamp_android_upscaling_mode(mode);
        const int next_sharpness = clamp_android_sharpness_pct(sharpness_pct);
        const bool params_changed = (next_mode != mode_ || next_sharpness != sharpness_pct_);
        mode_ = next_mode;
        sharpness_pct_ = next_sharpness;
        if (!fsr_permanently_failed_) {
            fsr_transient_suspended_ = false;
        }
        return reconcile(params_changed);
    }

    AndroidUpscalingDecision set_gles30_supported(bool supported) {
        gles30_supported_ = supported;
        return reconcile(false);
    }

    AndroidUpscalingDecision set_external_display_active(bool active) {
        external_display_active_ = active;
        return reconcile(false);
    }

    // Permanent capability/shader/init failure: sticky for the process lifetime.
    AndroidUpscalingDecision note_fsr_init_failed() {
        fsr_permanently_failed_ = true;
        fsr_transient_suspended_ = false;
        return reconcile(false);
    }

    // Transient runtime EGL surface/context loss: falls back to direct SurfaceView immediately
    // and allows up to kAndroidFsrMaxTransientRecoveries retries before latching permanent failure.
    AndroidUpscalingDecision note_fsr_runtime_failure() {
        if (!fsr_permanently_failed_) {
            ++fsr_transient_failures_;
            if (fsr_transient_failures_ > kAndroidFsrMaxTransientRecoveries) {
                fsr_permanently_failed_ = true;
                fsr_transient_suspended_ = false;
            } else {
                fsr_transient_suspended_ = true;
            }
        }
        return reconcile(false);
    }

    // Called when SurfaceView recreates its backing Surface: allows recovery from a transient
    // runtime EGL loss while respecting permanent capability/budget failure latches.
    AndroidUpscalingDecision note_surface_created() {
        if (!fsr_permanently_failed_ && fsr_transient_suspended_) {
            fsr_transient_suspended_ = false;
        }
        return reconcile(false);
    }

    int mode() const { return mode_; }
    int sharpness_pct() const { return sharpness_pct_; }
    bool gles30_supported() const { return gles30_supported_; }
    bool fsr_init_failed() const { return fsr_permanently_failed_; }
    bool fsr_permanently_failed() const { return fsr_permanently_failed_; }
    bool fsr_transient_suspended() const { return fsr_transient_suspended_; }
    int fsr_transient_failures() const { return fsr_transient_failures_; }
    bool external_display_active() const { return external_display_active_; }
    bool using_fsr_surface() const { return using_fsr_surface_; }

private:
    AndroidUpscalingDecision reconcile(bool params_changed) {
        const bool prev_fsr = using_fsr_surface_;
        const bool fsr_disabled = fsr_permanently_failed_ || fsr_transient_suspended_;
        const bool next_fsr = android_should_use_fsr_surface(mode_, gles30_supported_,
                                                             fsr_disabled,
                                                             external_display_active_);
        using_fsr_surface_ = next_fsr;

        AndroidUpscalingDecision out;
        out.mode = mode_;
        out.sharpness_pct = sharpness_pct_;
        out.use_fsr_surface = next_fsr;

        if (!prev_fsr && next_fsr) {
            out.action = AndroidUpscalingRouteAction::SwitchToFsrSurface;
        } else if (prev_fsr && !next_fsr) {
            out.action = AndroidUpscalingRouteAction::SwitchToDirectSurface;
        } else if (next_fsr && params_changed) {
            out.action = AndroidUpscalingRouteAction::UpdateParametersLive;
        } else {
            out.action = AndroidUpscalingRouteAction::NoChange;
        }
        return out;
    }

    int mode_ = kAndroidUpscalingModeOff;
    int sharpness_pct_ = kAndroidSharpnessDefaultPct;
    bool gles30_supported_ = false;
    bool fsr_permanently_failed_ = false;
    bool fsr_transient_suspended_ = false;
    int fsr_transient_failures_ = 0;
    bool external_display_active_ = false;
    bool using_fsr_surface_ = false;
};

}  // namespace xs::android
