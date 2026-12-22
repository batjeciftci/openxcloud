// Pure per-device evdev frame state for SYN_DROPPED recovery. The input thread owns kernel
// reads/ioctls; this policy decides when data is discarded and when a report needs a resync.
#pragma once

namespace xs::evdev {

// Healthy input polls block indefinitely; only a SYN_DROPPED awaits a bounded report deadline.
inline constexpr int kDroppedReportTimeoutMs = 20;

inline int input_poll_timeout_ms(bool any_slot_dropped) {
    return any_slot_dropped ? kDroppedReportTimeoutMs : -1;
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
