// Pure per-device evdev frame state for SYN_DROPPED recovery. The input thread owns kernel
// reads/ioctls; this policy decides when data is discarded and when a report needs a resync.
#pragma once

namespace xs::evdev {

// Healthy input polls block indefinitely; only a SYN_DROPPED awaits a bounded report deadline.
inline constexpr int kDroppedReportTimeoutMs = 20;
inline constexpr int kWakeFallbackPollMs = 50;

// Returns the poll timeout from the earliest dropped-slot deadline and optional wake-fd
// fallback cap: -1 stays fully blocking when healthy and woken by a channel.
inline int input_poll_timeout_ms(bool has_deadline, long long remaining_ms, int wake_fallback_ms = -1) {
    int timeout = -1;
    if (has_deadline) {
        if (remaining_ms <= 0)
            timeout = 0;
        else
            timeout = remaining_ms > kDroppedReportTimeoutMs ? kDroppedReportTimeoutMs
                                                             : static_cast<int>(remaining_ms);
    }
    if (wake_fallback_ms >= 0 && (timeout < 0 || timeout > wake_fallback_ms)) timeout = wake_fallback_ms;
    return timeout;
}

enum class SynAction {
    None,
    Emit,
    ResyncAndEmit,
};

class FramePolicy {
public:
    // SYN_DROPPED means events are lost until the next SYN_REPORT; ignore data in between.
    void note_dropped() {
        dropped_ = true;
        dirty_ = true;
    }

    bool drops_events() const { return dropped_; }

    void note_data() {
        if (!dropped_) dirty_ = true;
    }

    SynAction note_report() {
        if (dropped_) {
            dropped_ = false;
            dirty_ = false;
            return SynAction::ResyncAndEmit;
        }
        if (dirty_) {
            dirty_ = false;
            return SynAction::Emit;
        }
        return SynAction::None;
    }

    // Deadline recovery when SYN_DROPPED is not followed by SYN_REPORT; healthy dirty frames
    // still wait for the kernel report.
    SynAction recover_dropped() {
        if (!dropped_) return SynAction::None;
        dropped_ = false;
        dirty_ = false;
        return SynAction::ResyncAndEmit;
    }

private:
    bool dropped_ = false;
    bool dirty_ = false;
};

}  // namespace xs::evdev
