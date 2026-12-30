// Pure header-only XDS-calibrated motion engine (zero SDL/OS headers, host-testable).
// Implements the 7 measured play.xbox.com XDS spring curves and Full / Reduced / Minimal motion tiers.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace xs::ui {

enum class MotionTier : uint8_t {
    Minimal = 0,  // Instant snaps on all spatial/fade transitions; zero extra wakeups.
    Fluid = 1,    // Full: matches play.xbox.com XDS spring curves, scale, slide, shimmer, loaders.
    Reduced = 2,  // Fast opacity fades (<= 120ms), zero scale/overshoot/slide displacement.
    Full = Fluid,
};

enum class SpringPreset : uint8_t {
    Default = 0,    // 0.320s smooth settle
    Smooth = 1,     // 0.600s cinematic reveal / ambient wash
    Snappy = 2,     // 0.235s focus ring glide & card focus
    Immediate = 3,  // 0.080s immediate response
    Playful = 4,    // 0.520s subtle overshoot (1.0729 peak)
    Menu = 5,       // 0.440s menu / pill transition (1.0278 peak)
    Sheet = 6,      // 0.355s Guide drawer / Profile sheet / Modal slide
};

namespace motion {

// XDS-calibrated durations (seconds).
constexpr double kDurImmediate = 0.080;  // SpringPreset::Immediate
constexpr double kDurSnappy = 0.235;     // SpringPreset::Snappy (focus lift/ring)
constexpr double kDurSheet = 0.355;      // SpringPreset::Sheet (Guide/Profile/Modal slide)
constexpr double kDurPage = 0.320;       // SpringPreset::Default (screen transition)
constexpr double kDurHero = 0.600;       // SpringPreset::Smooth (ambient wash / hero crossfade)
constexpr double kDurCoverFade = 0.180;  // newly decoded cover-art fade-in over shimmer
constexpr double kDurReduced = 0.110;    // Reduced tier fast fade cap (<= 120ms)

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

struct SpringPoint {
    float t;
    float v;
};

// Exact piecewise-linear spring tables measured from play.xbox.com CSS --xds-spring-*-easing.
inline constexpr SpringPoint kSpringDefault[] = {
    {0.000f, 0.0000f}, {0.010f, 0.0029f}, {0.025f, 0.0168f}, {0.040f, 0.0398f},
    {0.060f, 0.0809f}, {0.090f, 0.1565f}, {0.160f, 0.3530f}, {0.195f, 0.4464f},
    {0.235f, 0.5428f}, {0.270f, 0.6168f}, {0.305f, 0.6810f}, {0.340f, 0.7360f},
    {0.375f, 0.7825f}, {0.415f, 0.8265f}, {0.465f, 0.8700f}, {0.515f, 0.9032f},
    {0.570f, 0.9303f}, {0.630f, 0.9515f}, {0.695f, 0.9674f}, {0.765f, 0.9789f},
    {0.865f, 0.9887f}, {0.995f, 0.9950f}, {1.000f, 1.0000f},
};

inline constexpr SpringPoint kSpringSmooth[] = {
    {0.0000f, 0.0000f}, {0.0100f, 0.0034f}, {0.0233f, 0.0171f}, {0.0367f, 0.0390f},
    {0.0533f, 0.0750f}, {0.0833f, 0.1548f}, {0.1467f, 0.3425f}, {0.1800f, 0.4361f},
    {0.2167f, 0.5292f}, {0.2500f, 0.6035f}, {0.2833f, 0.6680f}, {0.3200f, 0.7283f},
    {0.3567f, 0.7785f}, {0.3967f, 0.8235f}, {0.4433f, 0.8650f}, {0.4933f, 0.8990f},
    {0.5500f, 0.9276f}, {0.6133f, 0.9502f}, {0.6800f, 0.9665f}, {0.7533f, 0.9783f},
    {0.8600f, 0.9885f}, {0.9967f, 0.9949f}, {1.0000f, 1.0000f},
};

inline constexpr SpringPoint kSpringSnappy[] = {
    {0.000f, 0.0000f}, {0.010f, 0.0031f}, {0.025f, 0.0180f}, {0.040f, 0.0425f},
    {0.055f, 0.0740f}, {0.085f, 0.1509f}, {0.155f, 0.3523f}, {0.190f, 0.4476f},
    {0.225f, 0.5339f}, {0.260f, 0.6100f}, {0.295f, 0.6759f}, {0.330f, 0.7320f},
    {0.365f, 0.7794f}, {0.405f, 0.8241f}, {0.455f, 0.8681f}, {0.505f, 0.9015f},
    {0.560f, 0.9289f}, {0.620f, 0.9503f}, {0.685f, 0.9664f}, {0.760f, 0.9787f},
    {0.865f, 0.9888f}, {0.995f, 0.9949f}, {1.000f, 1.0000f},
};

inline constexpr SpringPoint kSpringImmediate[] = {
    {0.000f, 0.0000f}, {0.010f, 0.0033f}, {0.025f, 0.0190f}, {0.040f, 0.0447f},
    {0.055f, 0.0778f}, {0.085f, 0.1576f}, {0.150f, 0.3494f}, {0.185f, 0.4469f},
    {0.220f, 0.5350f}, {0.255f, 0.6122f}, {0.290f, 0.6788f}, {0.325f, 0.7352f},
    {0.360f, 0.7827f}, {0.400f, 0.8272f}, {0.445f, 0.8671f}, {0.495f, 0.9010f},
    {0.550f, 0.9287f}, {0.615f, 0.9518f}, {0.680f, 0.9675f}, {0.755f, 0.9794f},
    {0.860f, 0.9891f}, {0.995f, 0.9952f}, {1.000f, 1.0000f},
};

inline constexpr SpringPoint kSpringPlayful[] = {
    {0.0000f, 0.0000f}, {0.0115f, 0.0077f}, {0.0231f, 0.0293f}, {0.0346f, 0.0622f},
    {0.0500f, 0.1200f}, {0.0615f, 0.1712f}, {0.0769f, 0.2466f}, {0.1269f, 0.5104f},
    {0.1500f, 0.6254f}, {0.1654f, 0.6961f}, {0.1769f, 0.7452f}, {0.2000f, 0.8326f},
    {0.2231f, 0.9049f}, {0.2462f, 0.9623f}, {0.2692f, 1.0057f}, {0.2962f, 1.0408f},
    {0.3154f, 1.0571f}, {0.3346f, 1.0672f}, {0.3538f, 1.0722f}, {0.3769f, 1.0729f},
    {0.4231f, 1.0631f}, {0.5538f, 1.0162f}, {0.6385f, 0.9995f}, {0.7385f, 0.9946f},
    {1.0000f, 1.0000f},
};

inline constexpr SpringPoint kSpringMenu[] = {
    {0.0000f, 0.0000f}, {0.0136f, 0.0068f}, {0.0273f, 0.0255f}, {0.0409f, 0.0540f},
    {0.0591f, 0.1037f}, {0.0727f, 0.1476f}, {0.0909f, 0.2121f}, {0.1545f, 0.4556f},
    {0.1818f, 0.5547f}, {0.2136f, 0.6594f}, {0.2455f, 0.7498f}, {0.2727f, 0.8153f},
    {0.3045f, 0.8780f}, {0.3364f, 0.9270f}, {0.3682f, 0.9638f}, {0.4000f, 0.9902f},
    {0.4364f, 1.0102f}, {0.4727f, 1.0218f}, {0.5182f, 1.0278f}, {0.5864f, 1.0264f},
    {0.8227f, 1.0046f}, {1.0000f, 1.0000f},
};

inline constexpr SpringPoint kSpringSheet[] = {
    {0.000f, 0.0000f}, {0.015f, 0.0040f}, {0.035f, 0.0205f}, {0.055f, 0.0470f},
    {0.080f, 0.0911f}, {0.100f, 0.1326f}, {0.125f, 0.1898f}, {0.210f, 0.3983f},
    {0.250f, 0.4921f}, {0.290f, 0.5782f}, {0.330f, 0.6551f}, {0.365f, 0.7144f},
    {0.400f, 0.7663f}, {0.435f, 0.8110f}, {0.470f, 0.8491f}, {0.515f, 0.8892f},
    {0.565f, 0.9239f}, {0.620f, 0.9519f}, {0.680f, 0.9731f}, {0.750f, 0.9887f},
    {0.830f, 0.9984f}, {0.975f, 1.0041f}, {0.995f, 1.0043f}, {1.000f, 1.0000f},
};

inline float sample_spring_table(const SpringPoint *pts, std::size_t count, float t01) noexcept {
    if (t01 <= 0.0f) return 0.0f;
    if (t01 >= 1.0f) return 1.0f;
    for (std::size_t i = 1; i < count; ++i) {
        if (t01 <= pts[i].t) {
            const float span = pts[i].t - pts[i - 1].t;
            const float u = span > 1e-6f ? (t01 - pts[i - 1].t) / span : 1.0f;
            return pts[i - 1].v + (pts[i].v - pts[i - 1].v) * u;
        }
    }
    return 1.0f;
}

inline float spring_duration(SpringPreset preset) noexcept {
    switch (preset) {
        case SpringPreset::Default:   return 0.320f;
        case SpringPreset::Smooth:    return 0.600f;
        case SpringPreset::Snappy:    return 0.235f;
        case SpringPreset::Immediate: return 0.080f;
        case SpringPreset::Playful:   return 0.520f;
        case SpringPreset::Menu:      return 0.440f;
        case SpringPreset::Sheet:     return 0.355f;
    }
    return 0.320f;
}

inline float evaluate_spring(SpringPreset preset, float t01) noexcept {
    switch (preset) {
        case SpringPreset::Default:
            return sample_spring_table(kSpringDefault, sizeof(kSpringDefault) / sizeof(kSpringDefault[0]), t01);
        case SpringPreset::Smooth:
            return sample_spring_table(kSpringSmooth, sizeof(kSpringSmooth) / sizeof(kSpringSmooth[0]), t01);
        case SpringPreset::Snappy:
            return sample_spring_table(kSpringSnappy, sizeof(kSpringSnappy) / sizeof(kSpringSnappy[0]), t01);
        case SpringPreset::Immediate:
            return sample_spring_table(kSpringImmediate, sizeof(kSpringImmediate) / sizeof(kSpringImmediate[0]), t01);
        case SpringPreset::Playful:
            return sample_spring_table(kSpringPlayful, sizeof(kSpringPlayful) / sizeof(kSpringPlayful[0]), t01);
        case SpringPreset::Menu:
            return sample_spring_table(kSpringMenu, sizeof(kSpringMenu) / sizeof(kSpringMenu[0]), t01);
        case SpringPreset::Sheet:
            return sample_spring_table(kSpringSheet, sizeof(kSpringSheet) / sizeof(kSpringSheet[0]), t01);
    }
    return clamp01(t01);
}

inline float shimmer_phase(double t, MotionTier tier) noexcept {
    if (tier == MotionTier::Minimal || t <= 0.0) return 0.5f;
    const double period = (tier == MotionTier::Reduced) ? 2.6 : 1.55;
    const double cycle = std::fmod(std::max(0.0, t), period) / period;
    return static_cast<float>(-0.35 + cycle * 1.70);
}

inline float pulse_factor(double t, MotionTier tier) noexcept {
    if (tier == MotionTier::Minimal || t <= 0.0) return 0.5f;
    const double omega = (tier == MotionTier::Reduced) ? 1.8 : 3.4;
    return static_cast<float>(0.5 + 0.5 * std::sin(t * omega));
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

enum class Curve : uint8_t {
    OutCubic,
    OutQuint,
    SpringDefault,
    SpringSmooth,
    SpringSnappy,
    SpringImmediate,
    SpringPlayful,
    SpringMenu,
    SpringSheet,
};

inline float eval_curve(Curve c, float u) {
    switch (c) {
        case Curve::OutQuint:        return ease_out_quint(u);
        case Curve::SpringDefault:   return evaluate_spring(SpringPreset::Default, u);
        case Curve::SpringSmooth:    return evaluate_spring(SpringPreset::Smooth, u);
        case Curve::SpringSnappy:    return evaluate_spring(SpringPreset::Snappy, u);
        case Curve::SpringImmediate: return evaluate_spring(SpringPreset::Immediate, u);
        case Curve::SpringPlayful:   return evaluate_spring(SpringPreset::Playful, u);
        case Curve::SpringMenu:      return evaluate_spring(SpringPreset::Menu, u);
        case Curve::SpringSheet:     return evaluate_spring(SpringPreset::Sheet, u);
        case Curve::OutCubic:
        default:                     return ease_out_cubic(u);
    }
}

template <typename T>
struct Tween {
    T start{};
    T target{};
    double start_t = 0.0;
    double duration = 0.0;
    Curve curve = Curve::SpringSnappy;

    void snap(T v) {
        start = v;
        target = v;
        start_t = 0.0;
        duration = 0.0;
    }

    void start_to(T next_target, double dur, double t, MotionTier tier, Curve c = Curve::SpringSnappy) {
        const double scaled_dur =
            (tier == MotionTier::Reduced) ? std::min(dur, kDurReduced)
                                          : dur * static_cast<double>(duration_scale(tier));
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

    void restart(T from, T next_target, double dur, double t, MotionTier tier, Curve c = Curve::SpringSnappy) {
        const double scaled_dur =
            (tier == MotionTier::Reduced) ? std::min(dur, kDurReduced)
                                          : dur * static_cast<double>(duration_scale(tier));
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
        return tier == MotionTier::Reduced ? u : eval_curve(curve, u);
    }

    T value(double t, MotionTier tier = MotionTier::Fluid) const {
        if (!active(t, tier)) return target;
        const float p = progress(t, tier);
        return static_cast<T>(start + (target - start) * p);
    }
};

struct ShimmerSpan {
    int x = 0;
    int w = 0;
};

struct ShimmerHalves {
    ShimmerSpan left;
    ShimmerSpan right;
};

constexpr double kShimmerPeriod = 1.55;
constexpr uint8_t kShimmerAlphaPeak = 58;

inline ShimmerHalves shimmer_halves(int x, int w, double t) {
    ShimmerHalves out;
    if (w <= 0 || t <= 0.0) return out;
    const double wrapped = std::fmod(t, kShimmerPeriod);
    const double phase = (wrapped < 0.0 ? wrapped + kShimmerPeriod : wrapped) / kShimmerPeriod;
    const int band_w = std::max(36, w * 48 / 100);
    const int start_x = x - band_w;
    const int bx = start_x + static_cast<int>(std::lround((w + band_w * 2) * phase));
    const int mid = bx + band_w / 2;
    const int lx0 = std::max(x, bx);
    const int lx1 = std::min(x + w, mid);
    if (lx1 > lx0) out.left = {lx0, lx1 - lx0};
    const int rx0 = std::max(x, mid);
    const int rx1 = std::min(x + w, bx + band_w);
    if (rx1 > rx0) out.right = {rx0, rx1 - rx0};
    return out;
}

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

    float sample(uintptr_t key, double t, MotionTier tier) {
        if (key == 0 || tier == MotionTier::Minimal || t <= 0.0) return 1.0f;
        const double dur = tier == MotionTier::Reduced ? kDurReduced : kDurCoverFade;
        for (const auto &e : entries_) {
            if (e.used && e.key == key) {
                const float u = clamp01(static_cast<float>((t - e.start_t) / dur));
                return tier == MotionTier::Reduced ? u : ease_out_cubic(u);
            }
        }
        insert(key, t);
        return 0.0f;
    }

    bool active(double t, MotionTier tier) const {
        if (tier == MotionTier::Minimal || t <= 0.0) return false;
        const double dur = tier == MotionTier::Reduced ? kDurReduced : kDurCoverFade;
        for (const auto &e : entries_) {
            if (e.used && t < e.start_t + dur) return true;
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

    // Active focus lift/ring progress (0 -> 1 on focus change, XDS Snappy spring).
    motion::Tween<float> focus_scale{1.0f, 1.0f, 0.0, 0.0, motion::Curve::SpringSnappy};
    // Home hero backdrop crossfade (0 -> 1, XDS Smooth spring).
    motion::Tween<float> hero_fade{1.0f, 1.0f, 0.0, 0.0, motion::Curve::SpringSmooth};
    // Overlay slide/fade progress (0 = hidden, 1 = settled open, XDS Sheet spring).
    motion::Tween<float> overlay_slide{1.0f, 1.0f, 0.0, 0.0, motion::Curve::SpringSheet};
    // Detail page enter fade (used strictly by Screen::GameDetail, XDS Default spring).
    motion::Tween<float> detail_enter{1.0f, 1.0f, 0.0, 0.0, motion::Curve::SpringDefault};

    int last_screen_id = -1;
    int last_focus_token = -1;
    int last_overlay_kind = 0;  // 0 None, 1 Guide, 2 Profile, 3 Settings
    uintptr_t last_hero_key = 0;
    uintptr_t prev_hero_key = 0;
    bool had_active = false;

    motion::ArtFadeRing art_fades;

    bool is_fluid(double t) const { return tier == MotionTier::Fluid && t > 0.0; }
    bool allows_displacement(double t) const { return tier == MotionTier::Fluid && t > 0.0; }
    bool allows_fade(double t) const { return tier != MotionTier::Minimal && t > 0.0; }

    void set_tier(MotionTier next) {
        if (tier == next) return;
        tier = next;
        if (tier == MotionTier::Minimal) snap_all();
    }

    void snap_all() {
        focus_scale.snap(1.0f);
        hero_fade.snap(1.0f);
        prev_hero_key = 0;
        overlay_slide.snap(1.0f);
        detail_enter.snap(1.0f);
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

    void note_screen(int screen_id) {
        if (last_screen_id == screen_id) return;
        last_screen_id = screen_id;
        last_focus_token = -1;
        focus_scale.snap(1.0f);
    }

    void note_focus(int focus_token, double t) {
        if (last_focus_token == focus_token) return;
        const bool had_prev = (last_focus_token >= 0);
        last_focus_token = focus_token;
        if (had_prev && allows_fade(t)) {
            focus_scale.restart(0.0f, 1.0f, motion::kDurSnappy, t, tier, motion::Curve::SpringSnappy);
        } else {
            focus_scale.snap(1.0f);
        }
    }

    void note_hero(uintptr_t hero_key, double t) {
        if (hero_key == last_hero_key) return;
        if (!allows_fade(t) || last_hero_key == 0 || hero_key == 0) {
            prev_hero_key = 0;
            last_hero_key = hero_key;
            hero_fade.snap(1.0f);
            return;
        }
        prev_hero_key = last_hero_key;
        last_hero_key = hero_key;
        hero_fade.restart(0.0f, 1.0f, motion::kDurHero, t, tier, motion::Curve::SpringSmooth);
    }

    void note_detail_enter(double t) {
        if (allows_fade(t)) {
            detail_enter.restart(0.0f, 1.0f, motion::kDurPage, t, tier, motion::Curve::SpringDefault);
        } else {
            detail_enter.snap(1.0f);
        }
    }

    float detail_enter_progress(double t) const {
        return allows_fade(t) ? detail_enter.value(t, tier) : 1.0f;
    }

    void note_overlay(int overlay_kind, double t) {
        if (overlay_kind == last_overlay_kind) return;
        last_overlay_kind = overlay_kind;
        if (overlay_kind != 0 && allows_fade(t)) {
            overlay_slide.restart(0.0f, 1.0f, motion::kDurSheet, t, tier, motion::Curve::SpringSheet);
        } else {
            overlay_slide.snap(1.0f);
        }
    }

    float focus_progress(double t) const {
        return allows_fade(t) ? focus_scale.value(t, tier) : 1.0f;
    }

    float overlay_progress(double t) const {
        return allows_fade(t) ? overlay_slide.value(t, tier) : 1.0f;
    }

    float hero_progress(double t) const {
        return allows_fade(t) ? hero_fade.value(t, tier) : 1.0f;
    }

    bool active(double t) const {
        if (!allows_fade(t)) return false;
        return focus_scale.active(t, tier) || hero_fade.active(t, tier) ||
               overlay_slide.active(t, tier) || detail_enter.active(t, tier) ||
               art_fades.active(t, tier);
    }

    bool consume_settled_edge(double t) {
        const bool now_active = active(t);
        const bool settled = had_active && !now_active;
        had_active = now_active;
        if (settled) prev_hero_key = 0;
        return settled;
    }
};

}  // namespace xs::ui
