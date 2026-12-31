// Pure gating policy for nonessential shell background work and update checks.
#pragma once

#include "ports/platform_port.hpp"

namespace xs::application {

enum class BackgroundStreamAction { None, Pause, Stop, CancelLaunch };

// Pure policy for active streams when the OS moves the app to the background.
// Platforms with `stop_stream_on_background` (e.g. Android Automotive OS driving safety) must
// cancel in-flight launches cooperatively (while the launch worker owns SessionUseCase/Stream)
// and tear down post-launch fullscreen/PiP sessions instead of pausing them.
inline BackgroundStreamAction resolve_background_stream_action(
    const ports::PlatformCapabilities &caps, bool have_stream, bool stream_running,
    bool pip_paused, bool launching_stream = false) {
    if (caps.stop_stream_on_background) {
        if (launching_stream) return BackgroundStreamAction::CancelLaunch;
        return have_stream ? BackgroundStreamAction::Stop : BackgroundStreamAction::None;
    }
    if (!launching_stream && have_stream && stream_running && !pip_paused) {
        return BackgroundStreamAction::Pause;
    }
    return BackgroundStreamAction::None;
}

// Active session state: connecting/running cloud or Remote Play stream, PiP browsing, or paused PiP.
struct SessionActivity {
    bool stream_present = false;
    bool session_overlay = false;
    bool pip_live = false;
    bool pip_paused = false;
    bool session_use_case_active = false;
};

bool session_is_active(const SessionActivity &activity);

struct BackgroundWorkGate {
    SessionActivity session;
    bool app_backgrounded = false;
};

// Gameplay/PiP (any active session) and a hidden app block nonessential shell work.
bool background_work_allowed(const BackgroundWorkGate &gate);
// After a session, nonessential shell work resumes only once the session is fully inactive,
// the app is foreground and an interactive shell screen is visible.
bool background_resume_allowed(const BackgroundWorkGate &gate, bool shell_visible);
// A cancelled background task must not publish shell state or write cache files.
bool background_task_may_publish(bool cancelled, bool background_allowed);

struct DeferredRefreshTransition {
    bool refreshing = false;
    bool deferred = false;
    bool dismiss_toast = false;
    bool changed = false;
};

// Cancels an in-flight startup refresh into a deferred/resumable state and dismisses its toast.
DeferredRefreshTransition defer_startup_refresh_state(bool refreshing, bool deferred);

// Manual update checks share the automatic check's active-session refusal.
struct UpdateCheckGate {
    bool check_in_flight = false;
    bool active_session = false;
    bool streaming_or_busy = false;
    bool app_backgrounded = false;
};

bool update_check_blocked_during_session(const UpdateCheckGate &gate);
bool should_start_manual_update_check(const UpdateCheckGate &gate);

// Orders background cancellation/blocks before joining a worker so a blocked refresh HTTP
// request is aborted before the UI waits on the join, and re-enables starts afterwards when
// requested by the caller.
template <typename BeginCancelFn, typename JoinFn, typename EndFn>
inline void cancel_background_and_join(BeginCancelFn &&begin_cancel, JoinFn &&join, EndFn &&end_cancel) {
    begin_cancel();
    join();
    end_cancel();
}

}  // namespace xs::application
