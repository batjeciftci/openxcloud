// Pure main-loop wait policy: keeps input and stream cadence responsive while bounding idle
// polling and waking for the next visible toast deadline.
#pragma once

#include <algorithm>
#include <cstdint>

namespace xs::application {

constexpr int kFrameWaitStreamMs = 16;    // live stream housekeeping/watch cadence
constexpr int kFrameWaitAnimatedMs = 16;  // spinner/countdown cadence
constexpr int kFrameWaitIdleMs = 100;     // static screens: housekeeping poll only

struct FrameWaitInputs {
    bool backgrounded = false;
    bool dirty = false;
    bool streaming = false;
    bool stream_menu_open = false;
    bool session_overlay = false;   // PiP browsing over a background stream
    bool animating = false;         // spinner or countdown on the active screen
    bool pending_input = false;     // queued controller/virtual input ready to drain now
    int64_t toast_remaining_ms = -1;    // visible toast lifetime, <0 when none/expired state unknown
    int64_t release_remaining_ms = -1;  // pending synthetic remote release, <0 when none
};

inline int frame_wait_ms(const FrameWaitInputs &in) {
    if (in.backgrounded) return kFrameWaitIdleMs;
    if (in.dirty || in.pending_input) return 0;
    int wait;
    if (in.streaming && !in.stream_menu_open) wait = kFrameWaitStreamMs;
    else if (in.stream_menu_open || in.session_overlay || in.animating) wait = kFrameWaitAnimatedMs;
    else wait = kFrameWaitIdleMs;
    auto clamp_deadline = [&](int64_t remaining_ms) {
        if (remaining_ms < 0) return;
        const int64_t deadline = std::max<int64_t>(1, remaining_ms);
        wait = static_cast<int>(std::min<int64_t>(wait, deadline));
    };
    clamp_deadline(in.toast_remaining_ms);
    clamp_deadline(in.release_remaining_ms);
    return wait;
}

}  // namespace xs::application
