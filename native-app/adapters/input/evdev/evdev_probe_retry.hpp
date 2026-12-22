// Bounded retry delays for transient evdev node open/probe/init failures. Attempt is 1-based
// and a negative delay means retries are exhausted until a new inotify event or node identity.
#pragma once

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

}  // namespace xs::evdev
