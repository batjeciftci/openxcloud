// Pure Stream media-worker and sink feed lifecycle policy: resync generation decisions,
// pause/stop/epoch job admission, feed-epoch stale rejection, sink keyframe-drain handling and
// condition-variable wake gating. Host-testable without threads, SDL or TV code.
#pragma once

#include <cstdint>

namespace xs::application {

enum class VideoResyncDecision : uint8_t {
    Feed,
    ClearResyncAndFeed,
    DropDeltaAndRequestKeyframe,
};

// A pre-overflow in-flight frame (resync_active false at enqueue) may still feed if it belongs
// to the contiguous pre-overflow chain, but it must not clear a newer resync generation. An old
// keyframe from an earlier resync generation may feed for the same reason; a delta from any
// active/older resync generation must be dropped. Only a keyframe enqueued in the current
// overflow generation clears resync.
inline VideoResyncDecision video_resync_decision(bool queue_resync, uint64_t queue_generation,
                                                 bool frame_resync_active, uint64_t frame_generation,
                                                 bool keyframe) {
    if (!queue_resync) return VideoResyncDecision::Feed;
    if (!frame_resync_active) return VideoResyncDecision::Feed;
    if (frame_generation != queue_generation)
        return keyframe ? VideoResyncDecision::Feed : VideoResyncDecision::DropDeltaAndRequestKeyframe;
    return keyframe ? VideoResyncDecision::ClearResyncAndFeed
                    : VideoResyncDecision::DropDeltaAndRequestKeyframe;
}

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

}  // namespace xs::application
