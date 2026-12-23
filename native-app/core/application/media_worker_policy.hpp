// Pure Stream media-worker and sink feed lifecycle policy: resync generation decisions,
// pause/stop/epoch job admission, feed-epoch stale rejection, sink keyframe-drain handling and
// condition-variable wake gating. Host-testable without threads, SDL or TV code.
#pragma once

#include <cstdint>

namespace xs::application {

enum class VideoResyncDecision : uint8_t {
    Feed,
    ClearResyncAndFeed,
    DropDelta,
};

// A pre-overflow in-flight frame (resync_active false at enqueue) may still feed if it belongs
// to the contiguous pre-overflow chain, but it must not clear a newer resync generation. An old
// keyframe from an earlier resync generation may feed for the same reason; a delta from any
// active/older resync generation must be dropped. Only a keyframe enqueued in the current
// overflow generation clears resync. Keyframe requests are driven by overflow/oversize
// generation transitions, not by dropped deltas.
inline VideoResyncDecision video_resync_decision(bool queue_resync, uint64_t queue_generation,
                                                 bool frame_resync_active, uint64_t frame_generation,
                                                 bool keyframe) {
    if (!queue_resync) return VideoResyncDecision::Feed;
    if (!frame_resync_active) return VideoResyncDecision::Feed;
    if (frame_generation != queue_generation)
        return keyframe ? VideoResyncDecision::Feed : VideoResyncDecision::DropDelta;
    return keyframe ? VideoResyncDecision::ClearResyncAndFeed : VideoResyncDecision::DropDelta;
}

// Transition-based resync keyframe requests: each overflow/oversize resync generation requests
// once. Claim validates and marks the candidate under the same queue generation guard before the
// wire send so a stale generation cannot be admitted or retried. A rate-limited/deferred first
// attempt stays covered by the background retry path only while its claimed generation remains
// the active resync generation; a newer overflow/oversize or keyframe clear supersedes it.
class VideoResyncKeyframeRequests {
public:
    bool claim(bool resync_active, uint64_t current_generation, uint64_t candidate_generation) {
        if (!resync_active || candidate_generation == 0 ||
            candidate_generation != current_generation ||
            candidate_generation <= requested_generation_)
            return false;
        requested_generation_ = candidate_generation;
        return true;
    }

    bool outcome_applies(bool resync_active, uint64_t current_generation,
                         uint64_t claimed_generation) const {
        return resync_active && claimed_generation != 0 &&
               current_generation == claimed_generation;
    }

    uint64_t requested_generation() const { return requested_generation_; }

private:
    uint64_t requested_generation_ = 0;
};

enum class MediaJobDisposition : uint8_t { Process, DropStaleEpoch, DropPaused, Stop };

inline MediaJobDisposition media_job_disposition(bool stopping, bool paused, uint64_t queue_epoch,
                                                 uint64_t item_epoch) {
    if (stopping) return MediaJobDisposition::Stop;
    if (paused) return MediaJobDisposition::DropPaused;
    if (queue_epoch != item_epoch) return MediaJobDisposition::DropStaleEpoch;
    return MediaJobDisposition::Process;
}

inline bool media_worker_wake_ready(bool stopping, bool paused, bool keyframe_needed,
                                    bool queue_has_items) {
    if (stopping) return true;
    if (paused) return false;
    return keyframe_needed || queue_has_items;
}

// Sink feeds carry the monotonic background epoch captured with the queued media item. A fresh
// pause epoch rejects any pre-pause video (including IDR) or audio reaching the sink after a
// pause/resume race, without making set_background wait for In-flight sink work.
inline bool media_feed_epoch_allowed(uint64_t feed_epoch, uint64_t current_epoch) {
    return feed_epoch == current_epoch;
}

// Draining sink decoder keyframe requests is only valid while the stream is active; while
// paused, leave the sink need untouched so resume can consume and arm it once. A resync or
// immediate request already pending must consume the sink flag without arming a duplicate
// background retry.
inline bool sink_keyframe_drain_allowed(bool paused, bool stopping) {
    return !paused && !stopping;
}

inline bool sink_keyframe_should_arm_retry(bool sink_requested, bool immediate_request_pending) {
    return sink_requested && !immediate_request_pending;
}

// Stream resume transition: consume any sink resume keyframe need and arm one coalesced
// background request even if the sink was not armed first. Only valid for an actual active
// resume transition.
struct ResumeKeyframePlan {
    bool consume_sink_need = false;
    bool arm_request = false;
};

inline ResumeKeyframePlan plan_resume_keyframe_request(bool resumed_transition, bool paused_after,
                                                       bool stopping) {
    if (!resumed_transition || paused_after || stopping) return {};
    return {true, true};
}

// A worker-initiated immediate keyframe request (resync drop or oversized video drop) is only
// valid while its item's pause epoch is still the active processing epoch. A stale item after
// pause/resume must not bypass the resume request and send a duplicate immediate request.
inline bool keyframe_immediate_request_allowed(MediaJobDisposition disposition) {
    return disposition == MediaJobDisposition::Process;
}

// Background-loop paused tick: clear a pending keyframe request only when the loop was already
// paused before acquiring pause_mutex_ and is still paused under that lock. A resume transition
// racing the tick makes the under-lock state active and preserves the freshly armed request.
inline bool background_paused_keyframe_clear(bool paused_before_lock, bool paused_under_lock,
                                             bool keyframe_armed) {
    return paused_before_lock && paused_under_lock && keyframe_armed;
}

enum class KeyframeSendOutcome : uint8_t { Sent, Paused, RateLimited, Deferred };
enum class KeyframeRetryAction : uint8_t { None, Arm, Clear };

// Apply an immediate keyframe request outcome while the same pause_mutex_ guard that admitted
// the request is still held. Any interleaved pause/resume (generation mismatch) or stale item
// cannot arm or clear wanted state; a successfully sent current request clears an already-armed
// retry, while rate-limited/deferred active requests preserve/arm the retry.
inline KeyframeRetryAction keyframe_retry_action(bool require_item_epoch,
                                                 MediaJobDisposition disposition,
                                                 KeyframeSendOutcome outcome,
                                                 bool active_allowed,
                                                 uint64_t admit_pause_generation,
                                                 uint64_t commit_pause_generation) {
    if (admit_pause_generation != commit_pause_generation) return KeyframeRetryAction::None;
    if (require_item_epoch && !keyframe_immediate_request_allowed(disposition))
        return KeyframeRetryAction::None;
    if (!active_allowed) return KeyframeRetryAction::None;
    if (outcome == KeyframeSendOutcome::Sent) return KeyframeRetryAction::Clear;
    if (outcome == KeyframeSendOutcome::RateLimited ||
        outcome == KeyframeSendOutcome::Deferred)
        return KeyframeRetryAction::Arm;
    return KeyframeRetryAction::None;
}

// A background retry armed for an earlier request state is superseded when any request has
// been sent since it was armed, so a fresh immediate Sent does not leave a rate-limited retry.
inline bool keyframe_retry_superseded(uint64_t pending_sent_seq, uint64_t current_sent_seq) {
    return pending_sent_seq != current_sent_seq;
}

// Background-loop keyframe retry state. A freshly taken untagged arm (sink/resume need) replaces
// a previously taken resync generation tag so it is still serviced if resync clears meanwhile.
struct BackgroundKeyframeRetry {
    bool pending = false;
    uint64_t resync_generation = 0;

    void clear() {
        pending = false;
        resync_generation = 0;
    }

    void note_taken(uint64_t taken_resync_generation) {
        pending = true;
        resync_generation = taken_resync_generation;
    }

    bool stale_for(bool resync_active, uint64_t current_generation) const {
        return resync_generation != 0 &&
               (!resync_active || current_generation != resync_generation);
    }
};

}  // namespace xs::application
