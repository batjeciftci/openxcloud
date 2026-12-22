// Pure TV-remote Guide-key policy for the streaming shell. The UI thread feeds key edges and
// the guide timer thread advances the pending hold at next_deadline_ms(); the caller serializes
// both (App shares them under guide_mutex_). While streaming with the menu closed a 650 ms
// hold opens the stream menu and a short press stays a gamepad Guide tap; on shell screens
// Guide keeps its app Menu/Guide action, and with the stream menu open Guide is ignored.
#pragma once

#include <cstdint>

#include "application/controller_input.hpp"

namespace xs::application {

class RemoteGuideKey {
public:
    static constexpr int64_t kHoldMs = HoldDetector::kHoldMs;

    struct Result {
        bool menu_requested = false;  // hold crossed on release before the timer fired
        bool guide_tap = false;       // short Guide while streaming: send a gamepad Guide tap
        bool guide_menu = false;      // Guide on shell screens: app Menu/Guide action
    };

    Result key(bool down, bool repeat, bool streaming, bool menu_open, int64_t now_ms) {
        Result r;
        if (down) {
            if (repeat) return r;
            hold_.reset();
            if (streaming && !menu_open) {
                held_ = true;
                hold_.update(true, now_ms);
                return r;
            }
            held_ = false;
            if (!streaming) r.guide_menu = true;
            return r;
        }
        if (!held_) return r;
        held_ = false;
        const bool fired = hold_.fired();
        const bool crossed = hold_.release(now_ms);
        if (fired) return r;
        if (crossed) {
            r.menu_requested = true;
            return r;
        }
        if (streaming && !menu_open) r.guide_tap = true;
        return r;
    }

    // Timer thread: advances the active hold at now_ms. True when it crossed the threshold.
    bool update_holds(int64_t now_ms) { return held_ && hold_.update(true, now_ms); }

    // Earliest absolute deadline at which update_holds() can trigger, -1 when none is pending.
    int64_t next_deadline_ms() const { return hold_.next_deadline_ms(); }

    void reset() {
        hold_.reset();
        held_ = false;
    }

private:
    HoldDetector hold_;
    bool held_ = false;
};

}  // namespace xs::application
