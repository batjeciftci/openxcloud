// Pure header-only state machines for controller pre-flight and mid-stream disconnect overlays.
// Zero SDL or OS headers; host-testable.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace xs::ui {

// Launch-screen backdrop metadata carried into run() so stop_stream() cannot wipe it.
struct BusyLaunchMeta {
    std::string hero_product_id;
    std::string display_name;
    std::string queue_detail;
    bool is_remote_play = false;
    std::string console_type;

    void clear() {
        hero_product_id.clear();
        display_name.clear();
        queue_detail.clear();
        is_remote_play = false;
        console_type.clear();
    }

    // Simulates run(): always clears stale metadata before applying the new launch metadata.
    void apply_for_run(const BusyLaunchMeta *next) {
        clear();
        if (next) *this = *next;
    }

    bool empty() const {
        return hero_product_id.empty() && display_name.empty() && queue_detail.empty() &&
               !is_remote_play && console_type.empty();
    }
};

// Deterministic 1:1 Xbox TV launch-stage progress derived from the live busy title/detail.
struct LaunchProgress {
    int step_index = 0;
    int step_count = 0;
    float progress = 0.0f;
    bool is_queued = false;
    bool is_cancelling = false;
};

namespace launch_detail {
inline std::string lower_text(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

inline bool contains(const std::string &text, const char *needle) {
    return text.find(needle) != std::string::npos;
}
}  // namespace launch_detail

inline LaunchProgress evaluate_launch_progress(bool is_remote_play, std::string_view title,
                                              std::string_view detail,
                                              std::string_view queue_detail) {
    LaunchProgress out;
    out.step_count = is_remote_play ? 4 : 5;
    const std::string text = launch_detail::lower_text(title) + " " + launch_detail::lower_text(detail) + " " +
                             launch_detail::lower_text(queue_detail);
    auto has = [&](const char *needle) { return launch_detail::contains(text, needle); };
    auto set = [&](int step, float progress) {
        out.step_index = step;
        out.progress = progress;
    };
    if (is_remote_play) {
        if (has("session ready") || has("negotiating"))
            set(4, 0.92f);
        else if (has("connecting to session"))
            set(3, 0.72f);
        else if (has("connecting to your xbox"))
            set(2, 0.45f);
        else if (has("connecting stream"))
            set(3, 0.72f);
        else
            set(1, 0.20f);
        if (has("waiting in queue") || has("queued")) out.is_queued = true;
    } else {
        if (has("session ready") || has("negotiating"))
            set(5, 0.90f);
        else if (has("connecting to session") || has("connecting stream"))
            set(4, 0.72f);
        else if (has("provisioning"))
            set(3, 0.48f);
        else if (has("waiting in queue") || has("queued") || has("in queue") ||
                 has("waiting for a cloud server"))
            set(2, 0.28f);
        else if (has("starting cloud session"))
            set(2, 0.22f);
        else
            set(1, 0.16f);
        out.is_queued = has("waiting in queue") || has("queued") || has("in queue") ||
                        has("waiting for a cloud server");
    }
    if (has("cancelling") || has("canceling")) out.is_cancelling = true;
    return out;
}

// Strictly monotonic, frame-smoothed progress tracker for Screen::Busy launch sessions.
// Reset only when a new Busy session starts; displayed progress can never move backwards.
struct LaunchProgressTracker {
    float high_water = 0.0f;
    float displayed = 0.0f;
    double last_t = -1.0;
    bool active = false;

    void reset() {
        high_water = 0.0f;
        displayed = 0.0f;
        last_t = -1.0;
        active = false;
    }

    float sample(const LaunchProgress &raw, double t, bool fluid) {
        const float target = std::clamp(raw.progress, 0.06f, 0.98f);
        if (!active) {
            active = true;
            high_water = target;
            displayed = target;
            last_t = t;
            return displayed;
        }
        if (target > high_water) high_water = target;
        const float creep_cap = std::min(0.96f, high_water + 0.08f);
        if (!fluid || t <= 0.0 || last_t < 0.0) {
            displayed = std::max(displayed, high_water);
            last_t = t;
            return std::clamp(displayed, 0.06f, 0.98f);
        }
        const double dt = std::clamp(t - last_t, 0.0, 0.25);
        last_t = t;
        if (displayed < high_water) {
            const float alpha = 1.0f - std::exp(-static_cast<float>(dt) * 6.0f);
            const float next = displayed + (high_water - displayed) * alpha;
            displayed = (high_water - next < 0.002f) ? high_water : std::max(displayed, next);
        } else if (!raw.is_cancelling && displayed < creep_cap) {
            displayed = std::min(creep_cap, displayed + static_cast<float>(dt) * 0.008f);
        }
        return std::clamp(displayed, 0.06f, 0.98f);
    }
};

// One-directional left-to-right sweep segment [start, end] in [0, 1] for non-launch Busy bars.
struct IndeterminateSweepSegment {
    float start = 0.0f;
    float end = 0.34f;
};

inline IndeterminateSweepSegment evaluate_indeterminate_sweep(double t, bool fluid) {
    constexpr float kWidth = 0.34f;
    if (!fluid) return {0.28f, 0.28f + kWidth};
    constexpr double kPeriodS = 1.5;
    const double phase = std::fmod(std::max(0.0, t) + 0.35, kPeriodS) / kPeriodS;
    const float u = static_cast<float>(phase);
    const float eased = u * u * (3.0f - 2.0f * u);
    const float raw_start = -kWidth + (1.0f + kWidth) * eased;
    const float start = std::clamp(raw_start, 0.0f, 1.0f);
    const float end = std::clamp(raw_start + kWidth, 0.0f, 1.0f);
    return {start, std::max(start, end)};
}

// Pure transition helper for the mid-stream controller-disconnected overlay draw state.
struct StreamPadLostDrawDecision {
    bool draw_overlay = false;
    bool clearing = false;
    bool next_drew_pad_lost = false;
    bool next_drew_transparent = true;
    bool next_drew_stream_hint = false;
};

inline StreamPadLostDrawDecision evaluate_pad_lost_draw(bool pad_lost, bool drew_pad_lost,
                                                        bool drew_stream_hint,
                                                        bool pending_screenshot,
                                                        bool toast_changed, bool pointer_changed) {
    StreamPadLostDrawDecision out;
    out.next_drew_pad_lost = drew_pad_lost;
    out.next_drew_transparent = true;
    out.next_drew_stream_hint = drew_stream_hint;
    if (pad_lost) {
        out.draw_overlay = !drew_pad_lost || pending_screenshot || toast_changed || pointer_changed;
        out.next_drew_pad_lost = true;
        out.next_drew_transparent = true;  // overlay stays static; never spin the transparent-clear loop
        out.next_drew_stream_hint = false;
        return out;
    }
    if (drew_pad_lost) {
        out.clearing = true;
        out.next_drew_pad_lost = false;
        out.next_drew_transparent = true;
        out.next_drew_stream_hint = false;
    }
    return out;
}

// Resets mutually exclusive stream overlay drawn flags when stream_menu (idle_s == 0) or
// idle_warning (idle_s > 0) paints over the full surface, so closing that higher-priority
// overlay always repaints an active controller-disconnected or transparent/HUD surface.
inline void note_stream_overlay_occluded(bool &drew_transparent, bool &drew_stream_hint,
                                         bool &drew_pad_lost, int &drew_idle,
                                         int &drawn_hud_mode, int64_t &last_hud_draw_ms,
                                         int idle_s) {
    drew_transparent = false;
    drew_stream_hint = false;
    drew_pad_lost = false;
    drew_idle = idle_s;
    drawn_hud_mode = 0;
    last_hud_draw_ms = 0;
}

// Pre-flight modal shown before cloud/console launch when no physical controller is connected.
struct ControllerPreflightState {
    enum class TargetKind { None, Cloud, Console };

    bool open = false;
    int focus = 0;  // 0 = Continue anyway, 1 = Cancel, 2 = Close (X)
    TargetKind target_kind = TargetKind::None;

    // Returns true when the modal opened (launch deferred); false when launch can proceed now.
    bool request_launch(bool pad_present, TargetKind kind) {
        if (pad_present) {
            close();
            return false;
        }
        open = true;
        focus = 0;
        target_kind = kind;
        return true;
    }

    // Returns true once when a physical controller connects or presses a button while open.
    bool on_pad_activity(bool pad_present) {
        if (!open || !pad_present) return false;
        open = false;
        focus = 0;
        return true;
    }

    void move_focus_2d(int dx, int dy) {
        if (!open) return;
        if (dy < 0) {
            if (focus == 1) focus = 0;
            else focus = 2;
        } else if (dy > 0) {
            if (focus == 2) focus = 0;
            else focus = 1;
        } else if (dx > 0) {
            focus = 2;
        } else if (dx < 0) {
            if (focus == 2) focus = 0;
        }
    }

    void move_focus(int dir) {
        if (!open || dir == 0) return;
        move_focus_2d(0, dir);
    }

    void close() {
        open = false;
        focus = 0;
        target_kind = TargetKind::None;
    }
};

// Tracks physical controller presence during active streaming to raise a non-destructive
// reconnect overlay only when a previously connected controller drops out.
struct StreamPadWatchState {
    bool had_pad = false;
    bool overlay_open = false;
    bool dismissed = false;

    void reset(bool pad_present) {
        had_pad = pad_present;
        overlay_open = false;
        dismissed = false;
    }

    // Returns true when overlay_open changed.
    bool update(bool pad_present) {
        if (pad_present) {
            had_pad = true;
            dismissed = false;
            if (!overlay_open) return false;
            overlay_open = false;
            return true;
        }
        if (had_pad && !dismissed && !overlay_open) {
            overlay_open = true;
            return true;
        }
        return false;
    }

    // Dismisses the overlay without ending the stream until a pad reconnects and drops again.
    bool dismiss() {
        if (!overlay_open) return false;
        overlay_open = false;
        dismissed = true;
        return true;
    }
};

}  // namespace xs::ui
