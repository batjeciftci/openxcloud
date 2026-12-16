// Thread-safe paused/background state for Stream and its media gates. While paused, incoming
// media/RTCP, keyframe requests, adaptive windows and REMB are suppressed; resuming arms exactly
// one bitrate-cap re-application. Header-only so host tests exercise the transition rules.
#pragma once

#include <atomic>

namespace xs {

class StreamPauseControl {
public:
    enum class Transition { None, Paused, Resumed };

    Transition set_background(bool enabled) {
        const bool was = paused_.exchange(enabled);
        if (was == enabled) return Transition::None;
        if (enabled) {
            cap_reapply_pending_.store(false);
            return Transition::Paused;
        }
        cap_reapply_pending_.store(true);
        return Transition::Resumed;
    }

    bool paused() const { return paused_.load(); }
    // Incoming RTP/RTCP gate and adaptive/keyframe/cap decisions are allowed only while active.
    bool media_allowed() const { return !paused_.load(); }
    bool cap_reapply_pending() const { return !paused_.load() && cap_reapply_pending_.load(); }
    bool take_cap_reapply() {
        if (paused_.load()) return false;
        return cap_reapply_pending_.exchange(false);
    }
    void note_cap_sent() { cap_reapply_pending_.store(false); }

private:
    std::atomic<bool> paused_{false};
    std::atomic<bool> cap_reapply_pending_{false};
};

}  // namespace xs
