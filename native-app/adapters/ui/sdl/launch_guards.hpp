// Pure header-only state machines for controller pre-flight and mid-stream disconnect overlays.
// Zero SDL or OS headers; host-testable.
#pragma once

#include <cstdint>
#include <string>

namespace xs::ui {

// Launch-screen backdrop metadata carried into run() so stop_stream() cannot wipe it.
struct BusyLaunchMeta {
    std::string hero_product_id;
    std::string display_name;
    std::string queue_detail;

    void clear() {
        hero_product_id.clear();
        display_name.clear();
        queue_detail.clear();
    }

    // Simulates run(): always clears stale metadata before applying the new launch metadata.
    void apply_for_run(const BusyLaunchMeta *next) {
        clear();
        if (next) *this = *next;
    }

    bool empty() const {
        return hero_product_id.empty() && display_name.empty() && queue_detail.empty();
    }
};

// Pure transition helper for the mid-stream controller-disconnected overlay draw state.
struct StreamPadLostDrawDecision {
    bool draw_overlay = false;
    bool clearing = false;
    bool next_drew_pad_lost = false;
    bool next_drew_transparent = true;
    bool next_drew_stream_hint = false;
};

inline StreamPadLostDrawDecision evaluate_pad_lost_draw(bool pad_lost, bool drew_pad_lost,
                                                        bool drew_stream_hint,
                                                        bool pending_screenshot,
                                                        bool toast_changed, bool pointer_changed) {
    StreamPadLostDrawDecision out;
    out.next_drew_pad_lost = drew_pad_lost;
    out.next_drew_transparent = true;
    out.next_drew_stream_hint = drew_stream_hint;
    if (pad_lost) {
        out.draw_overlay = !drew_pad_lost || pending_screenshot || toast_changed || pointer_changed;
        out.next_drew_pad_lost = true;
        out.next_drew_transparent = true;  // overlay stays static; never spin the transparent-clear loop
        out.next_drew_stream_hint = false;
        return out;
    }
    if (drew_pad_lost) {
        out.clearing = true;
        out.next_drew_pad_lost = false;
        out.next_drew_transparent = true;
        out.next_drew_stream_hint = false;
    }
    return out;
}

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
