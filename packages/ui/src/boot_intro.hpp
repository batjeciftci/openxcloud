// Pure C++17 BootIntro timeline, gate state and phase math (zero SDL/OS headers, host-testable).
#pragma once

#include <algorithm>
#include <cmath>

namespace xs::ui {

constexpr double kBootIntroDuration = 3.40;
constexpr double kBootIntroSkipGraceSec = 0.40;
constexpr double kBootChimeMaxPrepWaitSec = 1.0;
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
// Exact Frame-0 match with render-preview-icon.py: y=184.0 baseline and 2.0px mark-space amp (3px @1080p).
constexpr float kBootPreviewBaseCrestFrac = (256.0f - 184.0f) / 256.0f;
constexpr float kBootPreviewBaseCrestSpan = 18.0f / 152.0f;  // (202 - 184) / (202 - 50)
constexpr float kBootPreviewLeadCrestSpan = 0.18f;           // Mid-fill wave crest ahead of lime fill line
constexpr float kBootPreviewWaveAmpFrac = 2.0f / 256.0f;     // 3.0px at 1920x1080 (scale 1.50)

struct BootIntroGate {
    bool played = false;         // set once on first startup arm/skip; prevents any replay/re-arm
    bool active = false;         // currently showing Screen::BootIntro
    bool started = false;        // Frame-0 hold released and 3.40s timeline running
    bool wait_started = false;
    bool background_pending = false;
    double background_since_s = 0.0;
    double wait_start_s = 0.0;
    double start_s = 0.0;

    bool arm(bool enabled = true) {
        if (played) return false;
        played = true;
        if (!enabled) return false;
        active = true;
        started = false;
        wait_started = false;
        background_pending = false;
        background_since_s = 0.0;
        wait_start_s = 0.0;
        start_s = 0.0;
        return true;
    }

    // Ignore transient launch HIDDEN->SHOWN bounces before Frame 0 or inside the grace window;
    // real backgrounding after the grace window (or lasting >= kBootIntroSkipGraceSec) finishes.
    bool should_finish_on_background(double now_s) const {
        return active && can_skip(now_s);
    }

    // Only silence the chime on background when BootIntro actually ended (or was already inactive);
    // transient bounces inside the grace window keep both intro video and audio alive.
    bool should_stop_chime_on_background(bool finished_boot, bool chime_started) const {
        return finished_boot || (!active && chime_started);
    }

    void note_background(double now_s) {
        if (!active || background_pending) return;
        background_pending = true;
        background_since_s = now_s;
    }

    bool long_background_expired(double now_s) const {
        return active && background_pending &&
               (now_s - background_since_s) >= kBootIntroSkipGraceSec;
    }

    bool consume_long_background(double now_s) {
        if (!background_pending) return false;
        const bool long_bg = long_background_expired(now_s);
        background_pending = false;
        background_since_s = 0.0;
        return long_bg;
    }

    void note_wait_start(double now_s) {
        if (!wait_started) {
            wait_started = true;
            wait_start_s = now_s;
        }
    }

    bool wait_timed_out(double now_s, double max_wait_s = kBootChimeMaxPrepWaitSec) const {
        return active && !started && wait_started && (now_s - wait_start_s) >= max_wait_s;
    }

    bool release_frame0(double now_s) {
        if (!active || started) return false;
        started = true;
        start_s = now_s;
        return true;
    }

    double elapsed(double now_s) const {
        if (!started) return 0.0;
        return std::max(0.0, now_s - start_s);
    }

    bool can_skip(double now_s) const {
        return active && started && elapsed(now_s) >= kBootIntroSkipGraceSec;
    }

    bool expired(double now_s) const {
        return active && started && elapsed(now_s) >= kBootIntroDuration;
    }

    bool finish() {
        if (!active) return false;
        active = false;
        started = false;
        wait_started = false;
        background_pending = false;
        background_since_s = 0.0;
        return true;
    }
};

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
        if (f.fill_progress <= 0.0f) f.crest_fill_frac = kBootPreviewBaseCrestFrac;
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
