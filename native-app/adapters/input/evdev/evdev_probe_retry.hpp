// Bounded retry delays and pure state for transient evdev node open/probe/init failures.
// Attempt is 1-based and exhausted retries wait for an inotify/periodic reset or identity change.
#pragma once

#include <cstdint>

namespace xs::evdev {

class ProbeRetryPolicy {
public:
    static constexpr int kMaxAttempts = 6;
    static constexpr int kBaseDelayMs = 100;
    static constexpr int kMaxDelayMs = 1000;

    static constexpr int delay_ms(int attempt) {
        if (attempt < 1 || attempt >= kMaxAttempts) return -1;
        const int delay = kBaseDelayMs << (attempt - 1);
        return delay > kMaxDelayMs ? kMaxDelayMs : delay;
    }
};

// Pure per-node retry state driven by monotonic milliseconds from the caller.
class ProbeRetryState {
public:
    void reset() {
        attempts_ = 0;
        due_ms_ = 0;
    }

    void note_failure(int64_t now_ms) {
        attempts_++;
        const int delay = ProbeRetryPolicy::delay_ms(attempts_);
        due_ms_ = delay >= 0 ? now_ms + delay : 0;
    }

    bool exhausted() const { return attempts_ >= ProbeRetryPolicy::kMaxAttempts; }
    bool pending() const { return attempts_ > 0 && !exhausted(); }

    bool due(int64_t now_ms) const { return pending() && now_ms >= due_ms_; }

    int64_t due_ms() const { return due_ms_; }

    // Periodic fallback has no inotify event; give an exhausted node a fresh bounded round.
    bool reset_if_exhausted() {
        if (!exhausted()) return false;
        reset();
        return true;
    }

private:
    int attempts_ = 0;
    int64_t due_ms_ = 0;
};

}  // namespace xs::evdev
