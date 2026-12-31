// Pure C++17 auto-reconnect and remote-session preservation policy.
// Zero OS, thread, clock, SDL, JSON, or platform headers; strictly deterministic via now_ms.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace xs::application {

constexpr int kDefaultMaxAutoReconnectAttempts = 2;
constexpr int64_t kAutoReconnectAttempt1DelayMs = 1000;
constexpr int64_t kAutoReconnectAttempt2DelayMs = 3000;
constexpr int64_t kAutoReconnectHealthyResetMs = 15000;

enum class DisconnectReason {
    None,
    ConnectionLost,
    ConsoleDisconnected,
    KickByNewSession,
    KickForBeingIdle,
    KickForStopCommand,
    KickForServerShutdown,
    KickForOutOfStreamingTime,
    UserStop,
    SinkFailed,
    BackgroundPolicyStop,
};

inline DisconnectReason classify_disconnect_reason(bool connection_lost, bool console_disconnected,
                                                   std::string_view raw_detail = {}) {
    if (console_disconnected) {
        if (raw_detail.find("KickByNewSession") != std::string_view::npos)
            return DisconnectReason::KickByNewSession;
        if (raw_detail.find("KickForBeingIdle") != std::string_view::npos)
            return DisconnectReason::KickForBeingIdle;
        if (raw_detail.find("KickForStopCommand") != std::string_view::npos)
            return DisconnectReason::KickForStopCommand;
        if (raw_detail.find("KickForServerShutdown") != std::string_view::npos)
            return DisconnectReason::KickForServerShutdown;
        if (raw_detail.find("KickForOutOfStreamingTime") != std::string_view::npos)
            return DisconnectReason::KickForOutOfStreamingTime;
        return DisconnectReason::ConsoleDisconnected;
    }
    if (connection_lost) return DisconnectReason::ConnectionLost;
    return DisconnectReason::None;
}

inline bool is_transient_disconnect(DisconnectReason reason) {
    return reason == DisconnectReason::ConnectionLost;
}

// Preserves the remote Xbox cloud session (skips HTTP DELETE) only on transient drops when
// the platform allows background/seamless session preservation (never on explicit user stops,
// intentional console/service kicks, sink failures, or AAOS stop_stream_on_background).
inline bool should_delete_remote_session(DisconnectReason reason, bool user_requested,
                                         bool stop_stream_on_background) {
    if (user_requested || stop_stream_on_background) return true;
    return !is_transient_disconnect(reason);
}

inline bool should_auto_reconnect(DisconnectReason reason, bool stop_stream_on_background,
                                  int attempts_used,
                                  int max_attempts = kDefaultMaxAutoReconnectAttempts) {
    if (stop_stream_on_background) return false;
    if (!is_transient_disconnect(reason)) return false;
    if (attempts_used < 0 || max_attempts <= 0) return false;
    return attempts_used < max_attempts;
}

inline int64_t auto_reconnect_backoff_ms(int attempt_number, bool deferred_from_background = false) {
    if (deferred_from_background) return 0;
    if (attempt_number <= 1) return kAutoReconnectAttempt1DelayMs;
    return kAutoReconnectAttempt2DelayMs;
}

enum class ReconnectPhase {
    Idle,
    DeferredUntilForeground,
    WaitingBackoff,
    Connecting,
};

enum class DisconnectDisposition {
    ShowError,
    DeferUntilForeground,
    ScheduleForegroundRetry,
};

struct DisconnectDecision {
    DisconnectDisposition disposition = DisconnectDisposition::ShowError;
    bool delete_remote_session = true;
    int attempt_number = 0;  // 1-based attempt when ScheduleForegroundRetry
    int max_attempts = kDefaultMaxAutoReconnectAttempts;
    int64_t delay_ms = 0;
};

struct AutoReconnectState {
    ReconnectPhase phase = ReconnectPhase::Idle;
    int attempts_used = 0;
    int max_attempts = kDefaultMaxAutoReconnectAttempts;
    int64_t backoff_deadline_ms = 0;
    int64_t healthy_accumulated_ms = 0;
    int64_t healthy_segment_start_ms = 0;
    bool deferred_from_background = false;
    bool has_target = false;

    void reset() {
        phase = ReconnectPhase::Idle;
        attempts_used = 0;
        backoff_deadline_ms = 0;
        healthy_accumulated_ms = 0;
        healthy_segment_start_ms = 0;
        deferred_from_background = false;
        has_target = false;
    }

    void on_manual_launch() {
        reset();
        has_target = true;
    }

    void on_explicit_stop() { reset(); }

    void cancel() { reset(); }

    void on_stream_established(int64_t now_ms) {
        phase = ReconnectPhase::Idle;
        backoff_deadline_ms = 0;
        healthy_accumulated_ms = 0;
        healthy_segment_start_ms = now_ms > 0 ? now_ms : 1;
        deferred_from_background = false;
        has_target = true;
    }

    // Tracks foreground video playback duration; once >= 15s of clean video has flowed,
    // automatic retry budget resets cleanly to 0.
    bool note_healthy_playback(int64_t now_ms, bool video_flowing) {
        if (!video_flowing) return false;
        const int64_t ts = now_ms > 0 ? now_ms : 1;
        if (healthy_segment_start_ms <= 0) {
            healthy_segment_start_ms = ts;
            return false;
        }
        const int64_t delta = ts >= healthy_segment_start_ms ? (ts - healthy_segment_start_ms) : 0;
        if (healthy_accumulated_ms + delta >= kAutoReconnectHealthyResetMs) {
            healthy_accumulated_ms = kAutoReconnectHealthyResetMs;
            healthy_segment_start_ms = ts;
            if (attempts_used > 0) {
                attempts_used = 0;
                return true;
            }
        }
        return false;
    }

    void on_backgrounded(int64_t now_ms, bool video_flowing) {
        const int64_t ts = now_ms > 0 ? now_ms : 1;
        if (healthy_segment_start_ms > 0) {
            if (video_flowing && ts >= healthy_segment_start_ms) {
                healthy_accumulated_ms = std::min<int64_t>(
                    kAutoReconnectHealthyResetMs,
                    healthy_accumulated_ms + (ts - healthy_segment_start_ms));
                if (healthy_accumulated_ms >= kAutoReconnectHealthyResetMs) {
                    attempts_used = 0;
                }
            }
            healthy_segment_start_ms = 0;
        }
        // Never fire a foreground backoff retry while backgrounded; defer until foreground.
        if (phase == ReconnectPhase::WaitingBackoff) {
            if (attempts_used > 0) --attempts_used;
            phase = ReconnectPhase::DeferredUntilForeground;
            backoff_deadline_ms = 0;
            deferred_from_background = true;
        }
    }

    void on_foreground_stream_resumed(int64_t now_ms) {
        if (phase == ReconnectPhase::Idle && has_target && healthy_segment_start_ms <= 0) {
            healthy_segment_start_ms = now_ms > 0 ? now_ms : 1;
        }
    }

    DisconnectDecision on_disconnect(DisconnectReason reason, bool stop_stream_on_background,
                                     bool app_backgrounded, int64_t now_ms, bool video_flowing) {
        if (!app_backgrounded) {
            (void)note_healthy_playback(now_ms, video_flowing);
        }
        healthy_segment_start_ms = 0;
        const bool delete_remote =
            should_delete_remote_session(reason, false, stop_stream_on_background);
        DisconnectDecision out;
        out.delete_remote_session = delete_remote;
        out.max_attempts = max_attempts;
        if (!has_target ||
            !should_auto_reconnect(reason, stop_stream_on_background, attempts_used, max_attempts)) {
            phase = ReconnectPhase::Idle;
            backoff_deadline_ms = 0;
            deferred_from_background = false;
            out.disposition = DisconnectDisposition::ShowError;
            return out;
        }
        if (app_backgrounded) {
            // Preserve retry budget and stay out of Error while backgrounded.
            phase = ReconnectPhase::DeferredUntilForeground;
            backoff_deadline_ms = 0;
            deferred_from_background = true;
            out.disposition = DisconnectDisposition::DeferUntilForeground;
            out.attempt_number = attempts_used;
            out.delay_ms = 0;
            return out;
        }
        ++attempts_used;
        const int64_t delay = auto_reconnect_backoff_ms(attempts_used, false);
        phase = ReconnectPhase::WaitingBackoff;
        deferred_from_background = false;
        backoff_deadline_ms = now_ms + delay;
        out.disposition = DisconnectDisposition::ScheduleForegroundRetry;
        out.attempt_number = attempts_used;
        out.delay_ms = delay;
        return out;
    }

    // Called when returning to foreground. Returns true if an immediate (0ms) reconnect should start.
    bool on_foreground_resumed(bool stop_stream_on_background, int64_t now_ms) {
        if (phase != ReconnectPhase::DeferredUntilForeground) return false;
        if (stop_stream_on_background || !has_target || attempts_used >= max_attempts) {
            reset();
            return false;
        }
        ++attempts_used;
        phase = ReconnectPhase::Connecting;
        deferred_from_background = false;
        backoff_deadline_ms = now_ms;
        return true;
    }

    // Called if a reconnect launch fails on the worker thread.
    DisconnectDecision on_reconnect_launch_failed(bool stop_stream_on_background,
                                                  bool app_backgrounded, int64_t now_ms) {
        DisconnectDecision out;
        out.max_attempts = max_attempts;
        if (phase != ReconnectPhase::Connecting || stop_stream_on_background || !has_target) {
            phase = ReconnectPhase::Idle;
            backoff_deadline_ms = 0;
            deferred_from_background = false;
            out.disposition = DisconnectDisposition::ShowError;
            out.delete_remote_session = true;
            return out;
        }
        if (attempts_used >= max_attempts) {
            phase = ReconnectPhase::Idle;
            backoff_deadline_ms = 0;
            deferred_from_background = false;
            out.disposition = DisconnectDisposition::ShowError;
            out.delete_remote_session = true;
            out.attempt_number = attempts_used;
            return out;
        }
        if (app_backgrounded) {
            phase = ReconnectPhase::DeferredUntilForeground;
            backoff_deadline_ms = 0;
            deferred_from_background = true;
            out.disposition = DisconnectDisposition::DeferUntilForeground;
            out.delete_remote_session = false;
            out.attempt_number = attempts_used;
            return out;
        }
        ++attempts_used;
        const int64_t delay = auto_reconnect_backoff_ms(attempts_used, false);
        phase = ReconnectPhase::WaitingBackoff;
        deferred_from_background = false;
        backoff_deadline_ms = now_ms + delay;
        out.disposition = DisconnectDisposition::ScheduleForegroundRetry;
        out.delete_remote_session = false;
        out.attempt_number = attempts_used;
        out.delay_ms = delay;
        return out;
    }

    bool poll_backoff_ready(int64_t now_ms) {
        if (phase != ReconnectPhase::WaitingBackoff) return false;
        if (now_ms < backoff_deadline_ms) return false;
        phase = ReconnectPhase::Connecting;
        return true;
    }

    int64_t backoff_remaining_ms(int64_t now_ms) const {
        if (phase != ReconnectPhase::WaitingBackoff) return -1;
        return std::max<int64_t>(0, backoff_deadline_ms - now_ms);
    }

    bool pending() const {
        return phase == ReconnectPhase::DeferredUntilForeground ||
               phase == ReconnectPhase::WaitingBackoff ||
               phase == ReconnectPhase::Connecting;
    }
};

}  // namespace xs::application
