// Pure Stream media-worker lifecycle policy: resync generation decisions, pause/stop/epoch job
// admission and condition-variable wake gating. Host-testable without threads or SDL.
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

}  // namespace xs::application
