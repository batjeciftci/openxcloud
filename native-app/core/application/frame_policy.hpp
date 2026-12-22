// Pure main-loop wait policy. Active gameplay with the shell closed sleeps until an input or
// session event; visible shell overlays only wake for their real deadlines. Shell input keeps
// a bounded wake interval when a physical controller is present so a delayed SDL wake cannot
// stall menu navigation.
#pragma once

#include <algorithm>
#include <cstdint>

namespace xs::application {

constexpr int kFrameWaitDormantMs = 3600000;  // event-driven backstop (gameplay or static overlays)
constexpr int kFrameWaitStreamMs = 250;       // visible idle-warning countdown refresh over a stream
constexpr int kFrameWaitAnimatedMs = 16;      // spinner/countdown cadence
constexpr int kFrameWaitIdleMs = 100;         // static shell screen housekeeping
// Physical controller UI actions are queued off-thread. Cap the wait while shell input is
// captured so a delayed SDL/user-event wake cannot add tens of milliseconds to every press.
constexpr int kFrameWaitControllerWakeMs = 8;

struct FrameWaitInputs {
    bool backgrounded = false;
    bool dirty = false;
    bool streaming = false;         // full-screen stream active
    bool shell_active = false;      // shell UI or stream overlay needs the main loop
    bool stream_menu_open = false;
    bool session_overlay = false;   // PiP browsing over a background stream
    bool animating = false;         // spinner or countdown on the active screen
    bool pending_input = false;     // queued controller/virtual input ready now
    bool controller_present = false;
    int64_t toast_remaining_ms = -1;
    int64_t release_remaining_ms = -1;  // pending synthetic remote release, <0 when none
    int64_t guide_remaining_ms = -1;    // pending guide long-hold deadline, <0 when none
    int64_t hud_remaining_ms = -1;
    int64_t logs_remaining_ms = -1;
    int64_t stream_hint_remaining_ms = -1;
    int64_t idle_warning_remaining_ms = -1;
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
    bool drew_transparent = true;
};

// True only when the shell has real visible work over an active stream (explicit event, menu,
// HUD/log/idle warning, hint/toast, screenshot or an initial/cleared transparent frame).
inline bool stream_shell_active(const StreamShellOverlayState &state) {
    return state.shell_events_pending || state.menu_open || state.stream_confirm || state.hud ||
           state.logs || state.idle_warning || state.hint_active || state.toasts ||
           state.pending_screenshot || state.dirty || !state.drew_transparent;
}

// True when the stream shell has queued work that needs an immediate main-loop turn. A
// full-screen overlay already drawn (menu, confirm dialog or idle warning) is not queued work:
// only the closed shell awaits its cleared transparent frame.
inline bool stream_shell_needs_wake(const StreamShellOverlayState &state) {
    if (state.shell_events_pending || state.dirty || state.pending_screenshot) return true;
    return !state.drew_transparent && !state.menu_open && !state.stream_confirm && !state.idle_warning;
}

// Visible overlay refresh state while the stream menu is closed. The idle warning replaces
// the HUD/log overlays, so their refresh timers do not run while it is showing.
struct StreamOverlayRefresh {
    bool idle_warning = false;  // countdown wake at kFrameWaitStreamMs
    bool hud = false;           // HUD refresh timer applies
    bool logs = false;          // log refresh timer applies
};

inline StreamOverlayRefresh stream_overlay_refresh(const StreamShellOverlayState &state) {
    if (state.menu_open) return {};
    if (state.idle_warning) return {true, false, false};
    return {false, state.hud, state.logs};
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

inline int frame_wait_ms(const FrameWaitInputs &in) {
    if (in.backgrounded) return kFrameWaitIdleMs;
    if (in.dirty || in.pending_input) return 0;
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
    if (in.controller_present && (!in.streaming || in.stream_menu_open))
        wait = std::min(wait, kFrameWaitControllerWakeMs);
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
    return wait;
}

}  // namespace xs::application
