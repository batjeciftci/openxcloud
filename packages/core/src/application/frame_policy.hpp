// Pure main-loop wait policy. Active gameplay with the shell closed sleeps until an input or
// session event; visible shell overlays only wake for their real deadlines.
#pragma once

#include <algorithm>
#include <cstdint>

namespace xs::application {

constexpr int kFrameWaitDormantMs = 3600000;  // event-driven backstop (gameplay or static overlays)
constexpr int kFrameWaitStreamMs = 250;       // visible idle-warning countdown refresh over a stream
constexpr int kFrameWaitHudMs = 1000;         // periodic live performance HUD refresh (1 Hz)
constexpr int kFrameWaitAnimatedMs = 16;      // spinner/countdown cadence
constexpr int kFrameWaitIdleMs = 100;         // static shell screen housekeeping

struct FrameWaitInputs {
    bool backgrounded = false;
    bool dirty = false;
    bool streaming = false;         // full-screen stream active
    bool shell_active = false;      // shell UI or stream overlay needs the main loop
    bool stream_menu_open = false;
    bool session_overlay = false;   // PiP browsing over a background stream
    bool animating = false;         // spinner or countdown on the active screen
    bool pending_input = false;     // queued controller/virtual input ready now
    bool video_frame_dirty = false; // single-surface decoded video frame ready to present
    bool controller_present = false;
    int64_t toast_remaining_ms = -1;
    int64_t release_remaining_ms = -1;  // pending synthetic remote release, <0 when none
    int64_t guide_remaining_ms = -1;    // pending guide long-hold deadline, <0 when none
    int64_t hud_remaining_ms = -1;
    int64_t logs_remaining_ms = -1;
    int64_t stream_hint_remaining_ms = -1;
    int64_t idle_warning_remaining_ms = -1;
    int64_t overlay_anim_remaining_ms = -1;
    int64_t reconnect_remaining_ms = -1;
};

struct StreamShellOverlayState {
    bool shell_events_pending = false;
    bool menu_open = false;
    bool stream_confirm = false;
    bool hud = false;
    bool logs = false;
    bool idle_warning = false;
    bool hint_active = false;
    bool toasts = false;
    bool pending_screenshot = false;
    bool dirty = false;
    bool video_frame_dirty = false;
    bool drew_transparent = true;
};

// True only when the shell has real visible work over an active stream (explicit event, menu,
// HUD/log/idle warning, hint/toast, screenshot, a new single-surface video frame or an
// initial/cleared transparent frame).
inline bool stream_shell_active(const StreamShellOverlayState &state) {
    return state.shell_events_pending || state.menu_open || state.stream_confirm || state.hud ||
           state.logs || state.idle_warning || state.hint_active || state.toasts ||
           state.pending_screenshot || state.dirty || state.video_frame_dirty ||
           !state.drew_transparent;
}

// Opaque stream overlays (menu, idle warning) leave drew_transparent false on purpose; only
// gameplay needs the one-time transparent clear after they close.
inline bool stream_shell_needs_transparent_clear(bool menu_open, bool idle_warning,
                                                 bool drew_transparent) {
    return !menu_open && !idle_warning && !drew_transparent;
}

// One main-loop turn after waiting: drain queued shell input, service the frame, and stop as
// soon as either step sets quit, before the next blocking wait can start.
template <typename QuitFn, typename DrainFn, typename FrameFn>
inline bool service_frame_turn(const QuitFn &quit, DrainFn &&drain, FrameFn &&frame) {
    if (quit()) return false;
    drain();
    if (quit()) return false;
    const bool keep_running = frame();
    return keep_running && !quit();
}

// Remaining ms until the next 1 Hz HUD refresh; <0 when HUD is off or suppressed.
inline int64_t hud_next_deadline_ms(bool hud_visible, int64_t now_ms, int64_t last_draw_ms) {
    if (!hud_visible) return -1;
    if (last_draw_ms <= 0 || now_ms < last_draw_ms) return 0;
    const int64_t elapsed = now_ms - last_draw_ms;
    if (elapsed >= kFrameWaitHudMs) return 0;
    return kFrameWaitHudMs - elapsed;
}

inline int frame_wait_ms(const FrameWaitInputs &in) {
    if (in.backgrounded) return kFrameWaitIdleMs;
    if (in.dirty || in.pending_input || in.video_frame_dirty) return 0;
    int wait;
    if (in.streaming) {
        // Gameplay and stream overlays are event/deadline driven: no periodic stream tick or
        // menu repaint timer. Explicit HUD/log/hint/toast/idle-warning deadlines clamp below.
        wait = kFrameWaitDormantMs;
    } else {
        // Shell screens include paused/live PiP browsing: static unless an animation or
        // overlay deadline asks for a redraw.
        wait = in.animating ? kFrameWaitAnimatedMs : kFrameWaitIdleMs;
    }
    auto clamp_deadline = [&](int64_t remaining_ms) {
        if (remaining_ms < 0) return;
        const int64_t deadline = std::max<int64_t>(1, remaining_ms);
        wait = static_cast<int>(std::min<int64_t>(wait, deadline));
    };
    clamp_deadline(in.toast_remaining_ms);
    clamp_deadline(in.release_remaining_ms);
    clamp_deadline(in.guide_remaining_ms);
    clamp_deadline(in.hud_remaining_ms);
    clamp_deadline(in.logs_remaining_ms);
    clamp_deadline(in.stream_hint_remaining_ms);
    clamp_deadline(in.idle_warning_remaining_ms);
    clamp_deadline(in.overlay_anim_remaining_ms);
    clamp_deadline(in.reconnect_remaining_ms);
    return wait;
}

}  // namespace xs::application
