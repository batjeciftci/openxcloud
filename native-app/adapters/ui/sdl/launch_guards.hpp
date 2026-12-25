// Pure header-only state machines for controller pre-flight and mid-stream disconnect overlays.
// Zero SDL or OS headers; host-testable.
#pragma once

namespace xs::ui {

// Pre-flight modal shown before cloud/console launch when no physical controller is connected.
struct ControllerPreflightState {
    enum class TargetKind { None, Cloud, Console };

    bool open = false;
    int focus = 0;  // 0 = Connect controller, 1 = Continue anyway
    TargetKind target_kind = TargetKind::None;

    // Returns true when the modal opened (launch deferred); false when launch can proceed now.
    bool request_launch(bool pad_present, TargetKind kind) {
        if (pad_present) {
            close();
            return false;
        }
        open = true;
        focus = 0;
        target_kind = kind;
        return true;
    }

    // Returns true once when a physical controller connects or presses a button while open.
    bool on_pad_activity(bool pad_present) {
        if (!open || !pad_present) return false;
        open = false;
        focus = 0;
        return true;
    }

    void move_focus(int dir) {
        if (!open) return;
        if (dir != 0) focus ^= 1;
    }

    void close() {
        open = false;
        focus = 0;
        target_kind = TargetKind::None;
    }
};

// Tracks physical controller presence during active streaming to raise a non-destructive
// reconnect overlay only when a previously connected controller drops out.
struct StreamPadWatchState {
    bool had_pad = false;
    bool overlay_open = false;
    bool dismissed = false;

    void reset(bool pad_present) {
        had_pad = pad_present;
        overlay_open = false;
        dismissed = false;
    }

    // Returns true when overlay_open changed.
    bool update(bool pad_present) {
        if (pad_present) {
            had_pad = true;
            dismissed = false;
            if (!overlay_open) return false;
            overlay_open = false;
            return true;
        }
        if (had_pad && !dismissed && !overlay_open) {
            overlay_open = true;
            return true;
        }
        return false;
    }

    // Dismisses the overlay without ending the stream until a pad reconnects and drops again.
    bool dismiss() {
        if (!overlay_open) return false;
        overlay_open = false;
        dismissed = true;
        return true;
    }
};

}  // namespace xs::ui
