// Pure header-only XDS-calibrated motion engine (zero SDL/OS headers, host-testable).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace xs::ui {

enum class MotionTier : uint8_t {
    Minimal = 0,  // Legacy hardware or Reduced setting: snap in 1 frame, zero extra wakeups.
    Fluid = 1,    // Modern hardware or Smooth setting: 60 fps ease/spring choreography.
};

namespace motion {

// XDS-calibrated durations (seconds).
constexpr double kDurImmediate = 0.065;  // micro feedback
constexpr double kDurSnappy = 0.210;     // focus scale lift, focus ring glide, button press
constexpr double kDurSheet = 0.260;      // Guide/Profile/Settings slide-in + backdrop scrim fade
constexpr double kDurPage = 0.280;       // screen fade/lift transition
constexpr double kDurHero = 0.450;       // Home hero backdrop crossfade
constexpr double kDurCoverFade = 0.180;  // newly decoded cover-art fade-in over OLED shimmer

constexpr float duration_scale(MotionTier tier) {
    return tier == MotionTier::Minimal ? 0.0f : 1.0f;
}

constexpr float clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

constexpr float lerp(float a, float b, float u) {
    return a + (b - a) * u;
}

constexpr float ease_out_cubic(float u) {
    const float t = 1.0f - clamp01(u);
    return 1.0f - t * t * t;
}

constexpr float ease_out_quint(float u) {
    const float t = 1.0f - clamp01(u);
    const float t2 = t * t;
    return 1.0f - t2 * t2 * t;
}

struct SpringState {
    float value = 0.0f;
    float velocity = 0.0f;
};

// Critically-damped spring integration step (exact semi-implicit clamped form).
inline SpringState spring_step(SpringState state, float target, float omega, float dt) {
    if (dt <= 0.0f) return state;
    if (omega <= 0.0f) {
        state.value = target;
        state.velocity = 0.0f;
        return state;
    }
    const float clamped_dt = std::min(dt, 0.05f);
    const float f = 1.0f + 2.0f * clamped_dt * omega;
    const float oo = omega * omega;
    const float hoo = clamped_dt * oo;
    const float hhoo = clamped_dt * hoo;
    const float det_inv = 1.0f / (f + hhoo);
    const float det_x = f * state.value + clamped_dt * state.velocity + hhoo * target;
    const float det_v = state.velocity + hoo * (target - state.value);
    state.value = det_x * det_inv;
    state.velocity = det_v * det_inv;
    if (std::fabs(target - state.value) < 0.0005f && std::fabs(state.velocity) < 0.005f) {
        state.value = target;
        state.velocity = 0.0f;
    }
    return state;
}

enum class Curve : uint8_t { OutCubic, OutQuint };

inline float eval_curve(Curve c, float u) {
    return c == Curve::OutQuint ? ease_out_quint(u) : ease_out_cubic(u);
}

template <typename T>
struct Tween {
    T start{};
    T target{};
    double start_t = 0.0;
    double duration = 0.0;
    Curve curve = Curve::OutCubic;

    void snap(T v) {
        start = v;
        target = v;
        start_t = 0.0;
        duration = 0.0;
    }

    void start_to(T next_target, double dur, double t, MotionTier tier, Curve c = Curve::OutCubic) {
        const double scaled_dur = dur * static_cast<double>(duration_scale(tier));
        if (tier == MotionTier::Minimal || scaled_dur <= 0.0 || t <= 0.0) {
            snap(next_target);
            return;
        }
        start = value(t, tier);
        target = next_target;
        start_t = t;
        duration = scaled_dur;
        curve = c;
    }

    void restart(T from, T next_target, double dur, double t, MotionTier tier, Curve c = Curve::OutCubic) {
        const double scaled_dur = dur * static_cast<double>(duration_scale(tier));
        if (tier == MotionTier::Minimal || scaled_dur <= 0.0 || t <= 0.0) {
            snap(next_target);
            return;
        }
        start = from;
        target = next_target;
        start_t = t;
        duration = scaled_dur;
        curve = c;
    }

    bool active(double t, MotionTier tier = MotionTier::Fluid) const {
        if (tier == MotionTier::Minimal || t <= 0.0 || duration <= 0.0) return false;
        return t < start_t + duration;
    }

    float progress(double t, MotionTier tier = MotionTier::Fluid) const {
        if (tier == MotionTier::Minimal || t <= 0.0 || duration <= 0.0) return 1.0f;
        const float u = clamp01(static_cast<float>((t - start_t) / duration));
        return eval_curve(curve, u);
    }

    T value(double t, MotionTier tier = MotionTier::Fluid) const {
        if (!active(t, tier)) return target;
        const float p = progress(t, tier);
        return static_cast<T>(start + (target - start) * p);
    }
};

struct RectF {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    bool valid() const { return w > 0.0f && h > 0.0f; }
    bool approx_eq(const RectF &o) const {
        return std::fabs(x - o.x) < 0.5f && std::fabs(y - o.y) < 0.5f &&
               std::fabs(w - o.w) < 0.5f && std::fabs(h - o.h) < 0.5f;
    }
};

struct RectTween {
    RectF start{};
    RectF target{};
    double start_t = 0.0;
    double duration = 0.0;

    void snap(const RectF &r) {
        start = r;
        target = r;
        start_t = 0.0;
        duration = 0.0;
    }

    void reset() {
        start = {};
        target = {};
        start_t = 0.0;
        duration = 0.0;
    }

    void retarget(const RectF &next, double dur, double t, MotionTier tier) {
        const double scaled_dur = dur * static_cast<double>(duration_scale(tier));
        if (!target.valid() || tier == MotionTier::Minimal || scaled_dur <= 0.0 || t <= 0.0) {
            snap(next);
            return;
        }
        if (target.approx_eq(next)) return;
        start = value(t, tier);
        target = next;
        start_t = t;
        duration = scaled_dur;
    }

    bool active(double t, MotionTier tier = MotionTier::Fluid) const {
        if (tier == MotionTier::Minimal || t <= 0.0 || duration <= 0.0 || !target.valid()) return false;
        return t < start_t + duration;
    }

    RectF value(double t, MotionTier tier = MotionTier::Fluid) const {
        if (!active(t, tier)) return target;
        const float p = ease_out_cubic(static_cast<float>((t - start_t) / duration));
        return {lerp(start.x, target.x, p), lerp(start.y, target.y, p),
                lerp(start.w, target.w, p), lerp(start.h, target.h, p)};
    }
};

// Bounded fixed-capacity tracker for newly decoded cover-art fade-in timestamps.
class ArtFadeRing {
public:
    static constexpr size_t kCapacity = 64;

    struct Entry {
        uintptr_t key = 0;
        double start_t = 0.0;
        uint64_t seq = 0;
        bool used = false;
    };

    void clear() {
        entries_ = {};
        seq_ = 0;
    }

    void erase(uintptr_t key) {
        if (key == 0) return;
        for (auto &e : entries_) {
            if (e.used && e.key == key) e = {};
        }
    }

    void begin(uintptr_t key, double t, MotionTier tier) {
        if (key == 0 || tier == MotionTier::Minimal || t <= 0.0) return;
        for (auto &e : entries_) {
            if (e.used && e.key == key) {
                e.start_t = t;
                e.seq = ++seq_;
                return;
            }
        }
        insert(key, t);
    }

    // Returns 0..1 eased alpha; inserts unseen keys when fluid so cover art fades in smoothly.
    float sample(uintptr_t key, double t, MotionTier tier) {
        if (key == 0 || tier == MotionTier::Minimal || t <= 0.0) return 1.0f;
        for (const auto &e : entries_) {
            if (e.used && e.key == key) {
                const float u = clamp01(static_cast<float>((t - e.start_t) / kDurCoverFade));
                return ease_out_cubic(u);
            }
        }
        insert(key, t);
        return 0.0f;
    }

    bool active(double t, MotionTier tier) const {
        if (tier == MotionTier::Minimal || t <= 0.0) return false;
        for (const auto &e : entries_) {
            if (e.used && t < e.start_t + kDurCoverFade) return true;
        }
        return false;
    }

    size_t size() const {
        size_t n = 0;
        for (const auto &e : entries_)
            if (e.used) ++n;
        return n;
    }

private:
    void insert(uintptr_t key, double t) {
        size_t victim = 0;
        uint64_t oldest_seq = UINT64_MAX;
        for (size_t i = 0; i < kCapacity; ++i) {
            if (!entries_[i].used) {
                victim = i;
                break;
            }
            if (entries_[i].seq < oldest_seq) {
                oldest_seq = entries_[i].seq;
                victim = i;
            }
        }
        entries_[victim] = {key, t, ++seq_, true};
    }

    std::array<Entry, kCapacity> entries_{};
    uint64_t seq_ = 0;
};

}  // namespace motion

struct MotionState {
    MotionTier tier = MotionTier::Fluid;

    // Active focus lift/ring progress (0 -> 1 on focus change).
    motion::Tween<float> focus_scale{1.0f, 1.0f, 0.0, 0.0, motion::Curve::OutCubic};
    // Smooth bounding-rect glide for the focused card highlight.
    motion::RectTween focus_rect;
    // Home hero backdrop crossfade (0 -> 1 from prev_hero_key to last_hero_key).
    motion::Tween<float> hero_fade{1.0f, 1.0f, 0.0, 0.0, motion::Curve::OutCubic};
    // Overlay slide/fade progress (0 = hidden, 1 = settled open).
    motion::Tween<float> overlay_slide{1.0f, 1.0f, 0.0, 0.0, motion::Curve::OutQuint};
    // Page enter fade/lift progress (0 -> 1 on screen change).
    motion::Tween<float> page_enter{1.0f, 1.0f, 0.0, 0.0, motion::Curve::OutCubic};

    int last_screen_id = -1;
    int last_focus_token = -1;
    int last_overlay_kind = 0;  // 0 None, 1 Guide, 2 Profile, 3 Settings
    uintptr_t last_hero_key = 0;
    uintptr_t prev_hero_key = 0;
    bool had_active = false;

    motion::ArtFadeRing art_fades;

    bool is_fluid(double t) const { return tier == MotionTier::Fluid && t > 0.0; }

    void set_tier(MotionTier next) {
        if (tier == next) return;
        tier = next;
        if (tier == MotionTier::Minimal) snap_all();
    }

    void snap_all() {
        focus_scale.snap(1.0f);
        focus_rect.reset();
        hero_fade.snap(1.0f);
        prev_hero_key = 0;
        overlay_slide.snap(1.0f);
        page_enter.snap(1.0f);
        art_fades.clear();
    }

    void reset_for_streaming() {
        snap_all();
        last_focus_token = -1;
        last_overlay_kind = 0;
        last_hero_key = 0;
        last_screen_id = -1;
        had_active = false;
    }

    void clear_hero_fade() {
        hero_fade.snap(1.0f);
        prev_hero_key = 0;
        last_hero_key = 0;
    }

    void note_screen(int screen_id, double t) {
        if (last_screen_id == screen_id) return;
        const bool first = (last_screen_id < 0);
        last_screen_id = screen_id;
        last_focus_token = -1;
        focus_rect.reset();
        if (first || !is_fluid(t)) {
            page_enter.snap(1.0f);
            focus_scale.snap(1.0f);
        } else {
            page_enter.restart(0.0f, 1.0f, motion::kDurPage, t, tier, motion::Curve::OutCubic);
            focus_scale.restart(0.0f, 1.0f, motion::kDurSnappy, t, tier, motion::Curve::OutCubic);
        }
    }

    void note_focus(int focus_token, const motion::RectF &rect, double t) {
        if (last_focus_token != focus_token) {
            const bool had_prev = (last_focus_token >= 0);
            last_focus_token = focus_token;
            if (had_prev && is_fluid(t)) {
                focus_scale.restart(0.0f, 1.0f, motion::kDurSnappy, t, tier, motion::Curve::OutCubic);
                if (rect.valid()) focus_rect.retarget(rect, motion::kDurSnappy, t, tier);
            } else {
                focus_scale.snap(1.0f);
                if (rect.valid()) focus_rect.snap(rect);
                else focus_rect.reset();
            }
        } else if (rect.valid() && !focus_rect.target.valid()) {
            focus_rect.snap(rect);
        }
    }

    void note_hero(uintptr_t hero_key, double t) {
        if (hero_key == last_hero_key) return;
        if (!is_fluid(t) || last_hero_key == 0 || hero_key == 0) {
            prev_hero_key = 0;
            last_hero_key = hero_key;
            hero_fade.snap(1.0f);
            return;
        }
        prev_hero_key = last_hero_key;
        last_hero_key = hero_key;
        hero_fade.restart(0.0f, 1.0f, motion::kDurHero, t, tier, motion::Curve::OutCubic);
    }

    void note_overlay(int overlay_kind, double t) {
        if (overlay_kind == last_overlay_kind) return;
        last_overlay_kind = overlay_kind;
        if (overlay_kind != 0 && is_fluid(t)) {
            overlay_slide.restart(0.0f, 1.0f, motion::kDurSheet, t, tier, motion::Curve::OutQuint);
        } else {
            overlay_slide.snap(1.0f);
        }
    }

    float focus_progress(double t) const {
        return is_fluid(t) ? focus_scale.value(t, tier) : 1.0f;
    }

    float overlay_progress(double t) const {
        return is_fluid(t) ? overlay_slide.value(t, tier) : 1.0f;
    }

    float page_progress(double t) const {
        return is_fluid(t) ? page_enter.value(t, tier) : 1.0f;
    }

    float hero_progress(double t) const {
        return is_fluid(t) ? hero_fade.value(t, tier) : 1.0f;
    }

    // Always false when Minimal or settled snapshot (t <= 0) so app_lifecycle sleeps at 0% CPU.
    bool active(double t) const {
        if (!is_fluid(t)) return false;
        return focus_scale.active(t, tier) || focus_rect.active(t, tier) ||
               hero_fade.active(t, tier) || overlay_slide.active(t, tier) ||
               page_enter.active(t, tier) || art_fades.active(t, tier);
    }

    // Returns true once on the frame where the last active tween finishes so the shell draws a
    // final settled frame before returning to idle sleep.
    bool consume_settled_edge(double t) {
        const bool now_active = active(t);
        const bool settled = had_active && !now_active;
        had_active = now_active;
        if (settled) prev_hero_key = 0;
        return settled;
    }
};

}  // namespace xs::ui
