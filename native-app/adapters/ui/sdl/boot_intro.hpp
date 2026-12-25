// Pure C++17 BootIntro timeline and phase math (zero SDL/OS headers, host-testable).
#pragma once

#include <algorithm>
#include <cmath>

namespace xs::ui {

constexpr double kBootIntroDuration = 3.40;
constexpr double kBootFillStart = 0.08;
constexpr double kBootFillEnd = 1.54;
constexpr double kBootGlideStart = 1.20;
constexpr double kBootGlideEnd = 1.75;
constexpr double kBootWordmarkStart = 1.54;
constexpr double kBootWordmarkEnd = 2.20;
constexpr double kBootFadeOutStart = 3.15;

// Mark visible vertical bounds in 256x256 mark space (y=50..202 measured from top).
constexpr float kBootMarkBottomFrac = (256.0f - 202.0f) / 256.0f;  // 0.2109375
constexpr float kBootMarkTopFrac = (256.0f - 50.0f) / 256.0f;      // 0.8046875
constexpr float kBootMarkSpanFrac = kBootMarkTopFrac - kBootMarkBottomFrac;
constexpr float kBootPreviewBaseCrestSpan = 0.12f;  // Frame 0: y=184..202 matching preview splash
constexpr float kBootPreviewLeadCrestSpan = 0.18f;  // Mid-fill wave crest ahead of lime fill line

struct BootIntroFrame {
    float fill_progress = 0.0f;       // 0..1 across fill window
    float lime_fill_frac = 0.0f;      // bottom-anchored fraction in 256px mark texture
    float crest_fill_frac = 0.0f;     // preview blue leading crest bottom-anchored fraction
    float glide_progress = 0.0f;      // 0..1 upward mark glide
    float mark_offset_y = 0.0f;       // logical px delta from Frame 0 (0 -> -60)
    float wordmark_alpha = 0.0f;      // 0..1
    float wordmark_offset_y = 18.0f;  // logical px delta (+18 -> 0)
    float preview_pill_alpha = 0.0f;  // 0..1 (preview builds only)
    float preview_pill_offset_x = -12.0f;  // logical px delta (-12 -> 0)
    float fade_out = 0.0f;            // 0..1 final black fade-out
    double wave_phase = 0.0;          // animated sine wave phase for preview crest
    bool finished = false;
};

inline float boot_clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

inline float boot_ease_out_cubic(float u) {
    const float t = 1.0f - boot_clamp01(u);
    return 1.0f - t * t * t;
}

inline float boot_ease_in_out_cubic(float u) {
    const float c = boot_clamp01(u);
    if (c < 0.5f) return 4.0f * c * c * c;
    const float t = -2.0f * c + 2.0f;
    return 1.0f - (t * t * t) * 0.5f;
}

inline BootIntroFrame evaluate_boot_intro(double elapsed_s, bool preview, bool fluid_motion = true) {
    BootIntroFrame f;
    if (!fluid_motion || elapsed_s >= kBootIntroDuration) {
        f.fill_progress = 1.0f;
        f.lime_fill_frac = kBootMarkTopFrac;
        f.crest_fill_frac = kBootMarkTopFrac;
        f.glide_progress = 1.0f;
        f.mark_offset_y = -60.0f;
        f.wordmark_alpha = 1.0f;
        f.wordmark_offset_y = 0.0f;
        f.preview_pill_alpha = preview ? 1.0f : 0.0f;
        f.preview_pill_offset_x = 0.0f;
        f.fade_out = 1.0f;
        f.finished = true;
        return f;
    }

    const double t = std::max(0.0, elapsed_s);
    const float fill_u = boot_clamp01(static_cast<float>((t - kBootFillStart) / (kBootFillEnd - kBootFillStart)));
    f.fill_progress = boot_ease_in_out_cubic(fill_u);
    f.lime_fill_frac = (f.fill_progress <= 0.0f)
                           ? 0.0f
                           : (kBootMarkBottomFrac + kBootMarkSpanFrac * f.fill_progress);
    if (preview) {
        const float crest_lead_span =
            kBootPreviewBaseCrestSpan +
            (kBootPreviewLeadCrestSpan - kBootPreviewBaseCrestSpan) * std::sin(boot_clamp01(f.fill_progress) * 3.14159265f);
        const float crest_base = kBootMarkBottomFrac + kBootMarkSpanFrac * (f.fill_progress + crest_lead_span);
        f.crest_fill_frac = std::clamp(crest_base, f.lime_fill_frac, kBootMarkTopFrac);
        if (f.fill_progress >= 0.999f) f.crest_fill_frac = kBootMarkTopFrac;
    } else {
        f.crest_fill_frac = f.lime_fill_frac;
    }

    const float glide_u = boot_clamp01(static_cast<float>((t - kBootGlideStart) / (kBootGlideEnd - kBootGlideStart)));
    f.glide_progress = boot_ease_out_cubic(glide_u);
    f.mark_offset_y = -60.0f * f.glide_progress;

    const float wm_u = boot_clamp01(static_cast<float>((t - kBootWordmarkStart) / (kBootWordmarkEnd - kBootWordmarkStart)));
    const float wm_e = boot_ease_out_cubic(wm_u);
    f.wordmark_alpha = wm_e;
    f.wordmark_offset_y = 18.0f * (1.0f - wm_e);

    if (preview) {
        const float pill_u =
            boot_clamp01(static_cast<float>((t - (kBootWordmarkStart + 0.08)) / (kBootWordmarkEnd - kBootWordmarkStart)));
        const float pill_e = boot_ease_out_cubic(pill_u);
        f.preview_pill_alpha = pill_e;
        f.preview_pill_offset_x = -12.0f * (1.0f - pill_e);
    } else {
        f.preview_pill_alpha = 0.0f;
        f.preview_pill_offset_x = 0.0f;
    }

    if (t > kBootFadeOutStart) {
        const float fo_u = boot_clamp01(static_cast<float>((t - kBootFadeOutStart) / (kBootIntroDuration - kBootFadeOutStart)));
        f.fade_out = boot_ease_in_out_cubic(fo_u);
    }
    f.wave_phase = t * 5.2;
    return f;
}

}  // namespace xs::ui
