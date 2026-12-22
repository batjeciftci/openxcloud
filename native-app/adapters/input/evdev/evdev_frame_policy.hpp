// Pure per-device evdev frame state for SYN_DROPPED recovery. The input thread owns kernel
// reads/ioctls; this policy decides when data is discarded and when a report needs a resync.
#pragma once

namespace xs::evdev {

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

private:
    bool dropped_ = false;
    bool dirty_ = false;
};

}  // namespace xs::evdev
