// Pure View + Menu hold chord detector for opening OpenXCloud's In-Stream Guide without
// triggering the Xbox console's own Guide during Remote Play.
// No OS, SDL, threading or platform headers.
#pragma once

#include <cstdint>

namespace xs::application {

class GuideChordDetector {
public:
    static constexpr int64_t kGuideChordHoldMs = 350;

    // Monitors whether both View and Menu stay continuously held for >= kGuideChordHoldMs.
    // Fires true once per hold and stays latched until at least one button is released.
    bool update(bool view_held, bool menu_held, int64_t now_ms) {
        if (!view_held || !menu_held) {
            active_ = false;
            latched_ = false;
            start_ms_ = 0;
            return false;
        }
        if (latched_) return false;
        if (!active_) {
            active_ = true;
            start_ms_ = now_ms;
            return false;
        }
        if (now_ms - start_ms_ >= kGuideChordHoldMs) {
            latched_ = true;
            return true;
        }
        return false;
    }

    // Earliest absolute timestamp at which update() can fire, or -1 when idle/latched.
    int64_t next_deadline_ms() const {
        if (!active_ || latched_) return -1;
        return start_ms_ + kGuideChordHoldMs;
    }

    void reset() {
        active_ = false;
        latched_ = false;
        start_ms_ = 0;
    }

private:
    bool active_ = false;
    bool latched_ = false;
    int64_t start_ms_ = 0;
};

}  // namespace xs::application
