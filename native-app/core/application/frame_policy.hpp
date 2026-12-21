// Pure main-loop wait policy: keeps input and stream cadence responsive while bounding idle
// polling and waking for the next visible toast deadline.
#pragma once

#include <algorithm>
#include <cstdint>

namespace xs::application {

constexpr int kFrameWaitStreamMs = 4;     // live stream input/watch cadence
constexpr int kFrameWaitAnimatedMs = 16;  // spinner/countdown cadence
constexpr int kFrameWaitIdleMs = 100;     // static screens: housekeeping poll only

struct FrameWaitInputs {
    bool backgrounded = false;
    bool dirty = false;
    bool streaming = false;
    bool stream_menu_open = false;
    bool session_overlay = false;   // PiP browsing over a background stream
    bool animating = false;         // spinner or countdown on the active screen
    bool pending_input = false;     // queued remote/virtual input
    int64_t toast_remaining_ms = -1;  // visible toast lifetime, <0 when none/expired state unknown
};

inline int frame_wait_ms(const FrameWaitInputs &in) {
    if (in.backgrounded) return kFrameWaitIdleMs;
    if (in.dirty) return 0;
    int wait;
    if ((in.streaming && !in.stream_menu_open) || in.pending_input) wait = kFrameWaitStreamMs;
    else if (in.stream_menu_open || in.session_overlay || in.animating) wait = kFrameWaitAnimatedMs;
    else wait = kFrameWaitIdleMs;
    if (in.toast_remaining_ms >= 0) {
        const int64_t deadline = std::max<int64_t>(1, in.toast_remaining_ms);
        wait = static_cast<int>(std::min<int64_t>(wait, deadline));
    }
    return wait;
}

}  // namespace xs::application
