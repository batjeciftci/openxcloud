// Thread-safe paused/background state for Stream and its media gates. While paused, incoming
// media/RTCP, keyframe requests and REMB cap sends are suppressed; resuming arms exactly one
// bitrate-cap re-application and one metrics-window realignment. Header-only so host tests
// exercise the transition rules.
#pragma once

#include <atomic>
#include <cstdint>

namespace xs {

class StreamPauseControl {
public:
    enum class Transition { None, Paused, Resumed };

    Transition set_background(bool enabled) {
        const bool was = paused_.exchange(enabled);
        if (was == enabled) return Transition::None;
        if (enabled) {
            pause_generation_.fetch_add(1, std::memory_order_acq_rel);
            cap_reapply_pending_.store(false);
            window_reset_pending_.store(false);
            return Transition::Paused;
        }
        cap_reapply_pending_.store(true);
        window_reset_pending_.store(true);
        return Transition::Resumed;
    }

    bool paused() const { return paused_.load(); }
    // Monotonic 32-bit pause counter (Tizen 5.5 WASM safe) so media handlers reset RTCP state
    // even when zero packets arrive while paused.
    uint32_t pause_generation() const { return pause_generation_.load(std::memory_order_acquire); }
    // Incoming RTP/RTCP gate and keyframe/cap decisions are allowed only while active.
    bool media_allowed() const { return !paused_.load(); }
    bool cap_reapply_pending() const { return !paused_.load() && cap_reapply_pending_.load(); }
    bool take_cap_reapply() {
        if (paused_.load()) return false;
        return cap_reapply_pending_.exchange(false);
    }
    void note_cap_sent() { cap_reapply_pending_.store(false); }
    // One pending adaptive/diagnostics window realignment after resume.
    bool window_reset_pending() const { return !paused_.load() && window_reset_pending_.load(); }
    bool take_window_reset() {
        if (paused_.load()) return false;
        return window_reset_pending_.exchange(false);
    }

private:
    std::atomic<bool> paused_{false};
    std::atomic<uint32_t> pause_generation_{0};
    std::atomic<bool> cap_reapply_pending_{false};
    std::atomic<bool> window_reset_pending_{false};
};

}  // namespace xs
