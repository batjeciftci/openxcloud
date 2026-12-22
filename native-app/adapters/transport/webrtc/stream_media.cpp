// Bounded single-thread media worker: receive callbacks only enqueue audio/video payloads; H.264
// inspection, video/audio statistics, sink feeds, keyframe requests and input gating run here,
// serialized with respect to NDL/SS4S calls. Pause/background clears the queue and advances the
// epoch without waiting for an in-flight sink feed; the sink's background gate drops a feed
// already in flight, and stale epochs are rejected before the next feed. Stop joins the worker.
#include "adapters/transport/webrtc/stream.hpp"

#include <utility>

#include "adapters/protocol/xbox/xbox_protocol.hpp"
#include "adapters/transport/webrtc/stream_clock.hpp"
#include "core/application/media_policy.hpp"
#include "core/application/media_worker_policy.hpp"
#include "core/ports/log_port.hpp"

namespace xs {

using stream_detail::steady_ms;

void Stream::start_media_worker() {
    {
        std::lock_guard<std::mutex> lock(media_mutex_);
        media_stopping_.store(false, std::memory_order_release);
        media_keyframe_needed_ = false;
    }
    if (!media_thread_.joinable()) media_thread_ = std::thread([this] { media_loop(); });
}

void Stream::stop_media_worker() {
    {
        std::lock_guard<std::mutex> lock(media_mutex_);
        media_stopping_.store(true, std::memory_order_release);
        media_keyframe_needed_ = false;
        media_queue_.set_paused(true);
    }
    media_cv_.notify_all();
    if (media_thread_.joinable()) media_thread_.join();
}

application::MediaEnqueueResult Stream::enqueue_media(application::MediaKind kind, rtc::binary data,
                                                     uint32_t rtp_ts) {
    application::MediaEnqueueResult result;
    {
        std::lock_guard<std::mutex> lock(media_mutex_);
        if (media_stopping_.load(std::memory_order_acquire))
            return application::MediaEnqueueResult::RejectedPaused;
        result = media_queue_.push(kind, std::move(data), rtp_ts);
        if (kind == application::MediaKind::Video) {
            if (result == application::MediaEnqueueResult::VideoOverflowCleared ||
                result == application::MediaEnqueueResult::VideoDroppedOversize) {
                media_video_drops_.fetch_add(1, std::memory_order_relaxed);
                if (result == application::MediaEnqueueResult::VideoDroppedOversize)
                    media_keyframe_needed_ = true;
            }
        } else if (result == application::MediaEnqueueResult::AudioDroppedOldest ||
                   result == application::MediaEnqueueResult::AudioDroppedOversize) {
            media_audio_drops_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (result != application::MediaEnqueueResult::RejectedPaused) media_cv_.notify_one();
    return result;
}

application::MediaJobDisposition Stream::media_disposition(uint64_t item_epoch) {
    std::lock_guard<std::mutex> lock(media_mutex_);
    return application::media_job_disposition(media_stopping_.load(std::memory_order_acquire),
                                              media_queue_.paused(), media_queue_.epoch(), item_epoch);
}

void Stream::media_loop() {
    for (;;) {
        MediaJob job;
        bool has_job = false;
        bool request_key = false;
        {
            std::unique_lock<std::mutex> lock(media_mutex_);
            media_cv_.wait(lock, [this] {
                return application::media_worker_wake_ready(
                    media_stopping_.load(std::memory_order_acquire), media_queue_.paused(),
                    media_keyframe_needed_, !media_queue_.empty());
            });
            if (media_stopping_.load(std::memory_order_acquire)) break;
            if (media_keyframe_needed_) {
                media_keyframe_needed_ = false;
                request_key = true;
            }
            if (!media_queue_.paused()) has_job = media_queue_.pop(job);
        }
        if (request_key && !media_stopping_.load(std::memory_order_acquire)) request_keyframe();
        if (has_job) {
            process_media_job(std::move(job));
            log_media_drops_if_needed();
        } else if (request_key) {
            log_media_drops_if_needed();
        }
    }
}

void Stream::process_media_job(MediaJob job) {
    if (media_disposition(job.epoch) != application::MediaJobDisposition::Process) return;
    bool request_key = false;
    if (job.kind == application::MediaKind::Video) request_key = process_video_frame(job);
    else process_audio_packet(job);
    if (request_key && !media_stopping_.load(std::memory_order_acquire)) request_keyframe();
}

bool Stream::process_video_frame(const MediaJob &job) {
    bool request_key = false;
    timed_debug_call(video_onframe_timing_, [&] {
        const auto frame_info = timed_debug_call(h264_inspect_timing_, [&] {
            return inspect_h264_access_unit(reinterpret_cast<const uint8_t *>(job.payload.data()),
                                             job.payload.size());
        });
        const bool key = frame_info.has_idr;
        bool feed = false;
        {
            // Re-check admission after inspection so a pause/resume or stop that raced the
            // inspection cannot feed a stale or paused frame.
            std::lock_guard<std::mutex> lock(media_mutex_);
            const auto disposition = application::media_job_disposition(
                media_stopping_.load(std::memory_order_acquire), media_queue_.paused(),
                media_queue_.epoch(), job.epoch);
            if (disposition != application::MediaJobDisposition::Process) return;
            const application::VideoResyncState resync = media_queue_.video_resync();
            const auto decision = application::video_resync_decision(
                resync.active, resync.generation, job.resync_active, job.resync_generation, key);
            if (decision == application::VideoResyncDecision::DropDeltaAndRequestKeyframe) {
                request_key = true;
            } else {
                if (decision == application::VideoResyncDecision::ClearResyncAndFeed)
                    (void)media_queue_.clear_video_resync(job.resync_generation);
                feed = true;
            }
        }
        if (frame_info.width != 0 && frame_info.height != 0)
            record_delivered_resolution(frame_info.width, frame_info.height, "H264 SPS");
        if (!feed) {
            // Resync-dropped deltas are not counted as fed video frames or keyframes.
            media_resync_drops_.fetch_add(1, std::memory_order_relaxed);
            if (cap_send_wanted_.load(std::memory_order_acquire) &&
                !cap_wake_.exchange(true, std::memory_order_acq_rel))
                cv_.notify_all();
            return;
        }
        if (!application::media_pipeline_allowed(pause_control_.paused())) return;
        bool first = false;
        video_bytes_.fetch_add(job.payload.size(), std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(stats_mutex_);
            first = stats_.video_frames++ == 0;
            if (key) {
                stats_.keyframes++;
                last_keyframe_ms_.store(steady_ms());
            }
        }
        if (first) LOGI("stream", "First video frame (%zu bytes, key=%d)", job.payload.size(), key);
        sink_.video_frame(job.payload.data(), job.payload.size(), key, job.rtp_ts);
        if (sink_.take_keyframe_request()) {
            // Game/session side services decoder keyframe needs; the shell loop never polls.
            keyframe_wanted_.store(true, std::memory_order_release);
            cv_.notify_all();
        }
        if (cap_send_wanted_.load(std::memory_order_acquire) &&
            !cap_wake_.exchange(true, std::memory_order_acq_rel))
            cv_.notify_all();
        // Gate input until the sink is actually decoding video (first keyframe fed), not merely
        // when the first RTP access unit arrives (which may be a dropped delta frame).
        if (!media_ready_.load(std::memory_order_acquire) && sink_.video_flowing()) {
            if (!media_ready_.exchange(true, std::memory_order_acq_rel)) {
                LOGI("stream", "Video flowing; enabling input");
                wake_input();
            }
        }
    });
    return request_key;
}

void Stream::process_audio_packet(const MediaJob &job) {
    timed_debug_call(audio_onframe_timing_, [&] {
        if (media_disposition(job.epoch) != application::MediaJobDisposition::Process) return;
        if (!application::media_pipeline_allowed(pause_control_.paused())) return;
        {
            std::lock_guard<std::mutex> lock(stats_mutex_);
            stats_.audio_packets++;
        }
        sink_.audio_packet(job.payload.data(), job.payload.size(), job.rtp_ts);
    });
}

void Stream::log_media_drops_if_needed() {
    const uint64_t video = media_video_drops_.load(std::memory_order_relaxed);
    const uint64_t audio = media_audio_drops_.load(std::memory_order_relaxed);
    const uint64_t resync = media_resync_drops_.load(std::memory_order_relaxed);
    if (video == logged_media_video_drops_ && audio == logged_media_audio_drops_ &&
        resync == logged_media_resync_drops_)
        return;
    const int64_t now = steady_ms();
    if (last_media_drop_log_ms_ != 0 && now - last_media_drop_log_ms_ < 1000) return;
    const uint64_t video_delta = video - logged_media_video_drops_;
    const uint64_t audio_delta = audio - logged_media_audio_drops_;
    const uint64_t resync_delta = resync - logged_media_resync_drops_;
    LOGW("stream",
         "Media queue drops: %llu video overflow event(s), %llu audio overflow event(s), "
         "%llu resync delta frame(s) dropped while awaiting keyframe",
         (unsigned long long)video_delta, (unsigned long long)audio_delta,
         (unsigned long long)resync_delta);
    logged_media_video_drops_ = video;
    logged_media_audio_drops_ = audio;
    logged_media_resync_drops_ = resync;
    last_media_drop_log_ms_ = now;
}

}  // namespace xs
