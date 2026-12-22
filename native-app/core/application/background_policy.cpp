#include "application/background_policy.hpp"

namespace xs::application {

bool session_is_active(const SessionActivity &activity) {
    return activity.stream_present || activity.session_overlay || activity.pip_live ||
           activity.pip_paused || activity.session_use_case_active;
}

bool background_work_allowed(const BackgroundWorkGate &gate) {
    return !session_is_active(gate.session) && !gate.app_backgrounded;
}

bool background_resume_allowed(const BackgroundWorkGate &gate, bool shell_visible) {
    return background_work_allowed(gate) && shell_visible;
}

bool background_task_may_publish(bool cancelled, bool background_allowed) {
    return !cancelled && background_allowed;
}

DeferredRefreshTransition defer_startup_refresh_state(bool refreshing, bool deferred) {
    if (!refreshing) return {false, deferred, false, false};
    return {false, true, true, true};
}

bool update_check_blocked_during_session(const UpdateCheckGate &gate) {
    return gate.active_session || gate.streaming_or_busy || gate.app_backgrounded;
}

bool should_start_manual_update_check(const UpdateCheckGate &gate) {
    return !gate.check_in_flight && !update_check_blocked_during_session(gate);
}

}  // namespace xs::application
