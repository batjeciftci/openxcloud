// Pure C++17 auto-reconnect and remote-session preservation policy.
// Zero OS, thread, clock, SDL, JSON, or platform headers; strictly deterministic via now_ms.
#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>

#include "application/session_use_case.hpp"

namespace xs::application {

constexpr int kDefaultMaxAutoReconnectAttempts = 2;
constexpr int64_t kAutoReconnectAttempt1DelayMs = 1000;
constexpr int64_t kAutoReconnectAttempt2DelayMs = 3000;
constexpr int64_t kAutoReconnectHealthyResetMs = 15000;

enum class DisconnectReason {
    None,
    ConnectionLost,
    RemoteEnded,
    KickedByNewSession,
    KickedForIdle,
    KickedForStop,
    KickedForServerShutdown,
    KickedForPlaytimeLimit,
};

inline bool is_transient_disconnect(DisconnectReason reason) {
    return reason == DisconnectReason::ConnectionLost;
}

// Preserves the remote session only on transient drops when the platform allows background
// session preservation (never on explicit user stops, remote kicks, or background-teardown platforms).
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

inline int64_t auto_reconnect_backoff_ms(int attempt_number) {
    if (attempt_number <= 1) return kAutoReconnectAttempt1DelayMs;
    return kAutoReconnectAttempt2DelayMs;
}

// Preserves a stashed remote DELETE when manually reconnecting to the exact same target;
// flushes it whenever switching to a different game or console.
inline bool should_flush_preserved_session(const std::optional<SessionTarget> &preserved,
                                           const SessionTarget &requested) {
    if (!preserved || preserved->id.empty()) return false;
    return *preserved != requested;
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
    int64_t last_video_progress_ms = 0;
    uint64_t last_video_frames = 0;
    bool has_target = false;

    void reset() {
        phase = ReconnectPhase::Idle;
        attempts_used = 0;
        backoff_deadline_ms = 0;
        healthy_accumulated_ms = 0;
        healthy_segment_start_ms = 0;
        last_video_progress_ms = 0;
        last_video_frames = 0;
        has_target = false;
    }

    void cancel() { reset(); }

    void on_stream_established(int64_t now_ms) {
        (void)now_ms;
        phase = ReconnectPhase::Idle;
        backoff_deadline_ms = 0;
        healthy_accumulated_ms = 0;
        healthy_segment_start_ms = 0;
        last_video_progress_ms = 0;
        last_video_frames = 0;
        has_target = true;
    }

    // Tracks foreground advancing video playback duration. Only time between advancing frame
    // observations (or active-frame segment duration reported by the media pipeline) counts;
    // stalled/frozen links and background time never reset attempts_used.
    bool note_healthy_playback(int64_t now_ms, uint64_t video_frames,
                               int64_t media_flowing_segment_ms = 0) {
        const int64_t ts = now_ms > 0 ? now_ms : 1;
        int64_t segment_ms = 0;
        if (video_frames > last_video_frames) {
            if (healthy_segment_start_ms <= 0) {
                healthy_segment_start_ms = ts;
            }
            last_video_frames = video_frames;
            last_video_progress_ms = ts;
            segment_ms = ts >= healthy_segment_start_ms ? (ts - healthy_segment_start_ms) : 0;
        } else if (healthy_segment_start_ms > 0 && last_video_progress_ms >= healthy_segment_start_ms) {
            segment_ms = last_video_progress_ms - healthy_segment_start_ms;
        }
        if (media_flowing_segment_ms > segment_ms) {
            segment_ms = media_flowing_segment_ms;
        }
        if (healthy_accumulated_ms + segment_ms >= kAutoReconnectHealthyResetMs) {
            healthy_accumulated_ms = kAutoReconnectHealthyResetMs;
            if (attempts_used > 0) {
                attempts_used = 0;
                return true;
            }
        }
        return false;
    }

    void on_backgrounded(int64_t now_ms, uint64_t video_frames,
                         int64_t media_flowing_segment_ms = 0) {
        (void)note_healthy_playback(now_ms, video_frames, media_flowing_segment_ms);
        int64_t segment_ms = 0;
        if (healthy_segment_start_ms > 0 && last_video_progress_ms >= healthy_segment_start_ms) {
            segment_ms = last_video_progress_ms - healthy_segment_start_ms;
        }
        if (media_flowing_segment_ms > segment_ms) {
            segment_ms = media_flowing_segment_ms;
        }
        if (segment_ms > 0) {
            healthy_accumulated_ms = std::min<int64_t>(
                kAutoReconnectHealthyResetMs, healthy_accumulated_ms + segment_ms);
            if (healthy_accumulated_ms >= kAutoReconnectHealthyResetMs) {
                attempts_used = 0;
            }
        }
        healthy_segment_start_ms = 0;
        last_video_progress_ms = 0;
        if (video_frames > last_video_frames) {
            last_video_frames = video_frames;
        }
        // Never fire a foreground backoff retry while backgrounded; defer until foreground.
        if (phase == ReconnectPhase::WaitingBackoff) {
            if (attempts_used > 0) --attempts_used;
            phase = ReconnectPhase::DeferredUntilForeground;
            backoff_deadline_ms = 0;
        }
    }

    void on_foreground_stream_resumed(uint64_t current_video_frames) {
        if (phase == ReconnectPhase::Idle && has_target) {
            healthy_segment_start_ms = 0;
            last_video_progress_ms = 0;
            last_video_frames = current_video_frames;
        }
    }

    DisconnectDecision on_disconnect(DisconnectReason reason, bool stop_stream_on_background,
                                     bool app_backgrounded, int64_t now_ms,
                                     uint64_t video_frames,
                                     int64_t media_flowing_segment_ms = 0) {
        if (!app_backgrounded) {
            (void)note_healthy_playback(now_ms, video_frames, media_flowing_segment_ms);
        }
        healthy_segment_start_ms = 0;
        last_video_progress_ms = 0;
        const bool delete_remote =
            should_delete_remote_session(reason, false, stop_stream_on_background);
        DisconnectDecision out;
        out.delete_remote_session = delete_remote;
        out.max_attempts = max_attempts;
        if (!has_target ||
            !should_auto_reconnect(reason, stop_stream_on_background, attempts_used, max_attempts)) {
            phase = ReconnectPhase::Idle;
            backoff_deadline_ms = 0;
            out.disposition = DisconnectDisposition::ShowError;
            return out;
        }
        if (app_backgrounded) {
            // Preserve retry budget and stay out of Error while backgrounded.
            phase = ReconnectPhase::DeferredUntilForeground;
            backoff_deadline_ms = 0;
            out.disposition = DisconnectDisposition::DeferUntilForeground;
            out.attempt_number = attempts_used;
            out.delay_ms = 0;
            return out;
        }
        ++attempts_used;
        const int64_t delay = auto_reconnect_backoff_ms(attempts_used);
        phase = ReconnectPhase::WaitingBackoff;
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
            out.disposition = DisconnectDisposition::ShowError;
            out.delete_remote_session = true;
            return out;
        }
        if (attempts_used >= max_attempts) {
            phase = ReconnectPhase::Idle;
            backoff_deadline_ms = 0;
            out.disposition = DisconnectDisposition::ShowError;
            out.delete_remote_session = true;
            out.attempt_number = attempts_used;
            return out;
        }
        if (app_backgrounded) {
            phase = ReconnectPhase::DeferredUntilForeground;
            backoff_deadline_ms = 0;
            out.disposition = DisconnectDisposition::DeferUntilForeground;
            out.delete_remote_session = false;
            out.attempt_number = attempts_used;
            return out;
        }
        ++attempts_used;
        const int64_t delay = auto_reconnect_backoff_ms(attempts_used);
        phase = ReconnectPhase::WaitingBackoff;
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
};

}  // namespace xs::application
