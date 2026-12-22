// Bounded single-thread media worker: receive callbacks only enqueue audio/video payloads; H.264
// inspection, video/audio statistics, sink feeds, keyframe requests and input gating run here,
// serialized with respect to NDL/SS4S calls. Pause/background clears the queue and advances the
// monotonic feed epoch without waiting for an in-flight sink feed; worker admission and the sink
// feed epoch both reject stale pre-pause video (including IDR) and audio feeds, and the sink
// background gate drops a feed already in flight. Stop joins the worker.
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
    uint64_t feed_epoch = 0;
    {
        std::lock_guard<std::mutex> lock(media_mutex_);
        media_stopping_.store(false, std::memory_order_release);
        media_keyframe_needed_ = false;
        feed_epoch = media_queue_.epoch();
    }
    // Sync the sink's epoch even when a long-lived sink object is reused by a new Stream.
    sink_.set_feed_epoch(feed_epoch);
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
        if (kind == application::MediaKind::Video &&
            application::media_result_starts_video_resync(result)) {
            if (result == application::MediaEnqueueResult::VideoOverflowCleared)
                media_video_overflows_.fetch_add(1, std::memory_order_relaxed);
            else
                media_video_oversize_.fetch_add(1, std::memory_order_relaxed);
            const application::VideoResyncState resync = media_queue_.video_resync();
            media_keyframe_needed_ = true;
            media_keyframe_needed_epoch_ = media_queue_.epoch();
            media_keyframe_needed_generation_ = resync.generation;
        } else if (kind == application::MediaKind::Audio &&
                   application::media_result_is_audio_drop(result)) {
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

void Stream::drain_sink_keyframe_request(bool immediate_request_pending) {
    bool notify = false;
    {
        std::lock_guard<std::mutex> pause_lock(pause_mutex_);
        // While paused, leave the sink keyframe need untouched: app resume calls
        // sink.set_background before Stream clears pause, and consuming the need here would
        // let the paused background loop clear the request before resume can arm it.
        if (!application::sink_keyframe_drain_allowed(
                pause_control_.paused(), media_stopping_.load(std::memory_order_acquire)))
            return;
        const bool sink_requested = sink_.take_keyframe_request();
        if (application::sink_keyframe_should_arm_retry(sink_requested,
                                                        immediate_request_pending)) {
            std::lock_guard<std::mutex> wake_lock(mutex_);
            keyframe_state_.arm_retry();
            notify = true;
        }
    }
    if (notify) cv_.notify_all();
}

void Stream::media_loop() {
    for (;;) {
        MediaJob job;
        bool has_job = false;
        bool request_key = false;
        uint64_t request_key_epoch = 0;
        uint64_t request_key_generation = 0;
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
                request_key_epoch = media_keyframe_needed_epoch_;
                request_key_generation = media_keyframe_needed_generation_;
            }
            if (!media_queue_.paused()) has_job = media_queue_.pop(job);
        }
        if (request_key) request_keyframe_for_resync(request_key_epoch, request_key_generation);
        if (has_job) {
            process_media_job(std::move(job));
            log_media_drops_if_needed();
        } else if (request_key) {
            log_media_drops_if_needed();
        }
    }
}

void Stream::process_media_job(MediaJob job) {
    const auto disposition = media_disposition(job.epoch);
    if (disposition != application::MediaJobDisposition::Process) {
        if (job.kind == application::MediaKind::Video &&
            disposition != application::MediaJobDisposition::Stop)
            drain_sink_keyframe_request(false);
        return;
    }
    if (job.kind == application::MediaKind::Video) process_video_frame(job);
    else process_audio_packet(job);
}

void Stream::process_video_frame(const MediaJob &job) {
    timed_debug_call(video_onframe_timing_, [&] {
        const auto frame_info = timed_debug_call(h264_inspect_timing_, [&] {
            return inspect_h264_access_unit(reinterpret_cast<const uint8_t *>(job.payload.data()),
                                             job.payload.size());
        });
        const bool key = frame_info.has_idr;
        bool feed = false;
        application::MediaJobDisposition disposition = application::MediaJobDisposition::DropStaleEpoch;
        {
            // Re-check admission after inspection so a pause/resume or stop that raced the
            // inspection cannot feed a stale or paused frame.
            std::lock_guard<std::mutex> lock(media_mutex_);
            disposition = application::media_job_disposition(
                media_stopping_.load(std::memory_order_acquire), media_queue_.paused(),
                media_queue_.epoch(), job.epoch);
            if (disposition == application::MediaJobDisposition::Process) {
                const application::VideoResyncState resync = media_queue_.video_resync();
                const auto decision = application::video_resync_decision(
                    resync.active, resync.generation, job.resync_active, job.resync_generation, key);
                if (decision != application::VideoResyncDecision::DropDelta) {
                    if (decision == application::VideoResyncDecision::ClearResyncAndFeed)
                        (void)media_queue_.clear_video_resync(job.resync_generation);
                    feed = true;
                }
            }
        }
        if (disposition != application::MediaJobDisposition::Process) {
            // Drain a pending sink keyframe state on paused/stale drops so a later fed frame
            // does not duplicate the request; stop leaves sink teardown to the session.
            if (disposition != application::MediaJobDisposition::Stop)
                drain_sink_keyframe_request(false);
            return;
        }
        if (!feed) {
            // Resync-dropped deltas are not counted as fed video frames or keyframes. The
            // overflow/oversize transition already requested a keyframe, so only drain the sink
            // flag to avoid arming a duplicate retry.
            media_resync_drops_.fetch_add(1, std::memory_order_relaxed);
            drain_sink_keyframe_request(true);
            if (cap_send_wanted_.load(std::memory_order_acquire) &&
                !cap_wake_.exchange(true, std::memory_order_acq_rel))
                cv_.notify_all();
            return;
        }
        if (!application::media_pipeline_allowed(pause_control_.paused())) {
            drain_sink_keyframe_request(false);
            return;
        }
        const bool accepted = sink_.video_frame(job.payload.data(), job.payload.size(), key,
                                                job.rtp_ts, job.epoch);
        // Game/session side services decoder keyframe needs; the shell loop never polls.
        drain_sink_keyframe_request(false);
        if (!accepted) return;
        if (frame_info.width != 0 && frame_info.height != 0)
            record_delivered_resolution(frame_info.width, frame_info.height, "H264 SPS");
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
}

void Stream::process_audio_packet(const MediaJob &job) {
    timed_debug_call(audio_onframe_timing_, [&] {
        if (media_disposition(job.epoch) != application::MediaJobDisposition::Process) return;
        if (!application::media_pipeline_allowed(pause_control_.paused())) return;
        if (sink_.audio_packet(job.payload.data(), job.payload.size(), job.rtp_ts, job.epoch)) {
            std::lock_guard<std::mutex> lock(stats_mutex_);
            stats_.audio_packets++;
        }
    });
}

void Stream::log_media_drops_if_needed() {
    const uint64_t overflows = media_video_overflows_.load(std::memory_order_relaxed);
    const uint64_t oversize = media_video_oversize_.load(std::memory_order_relaxed);
    const uint64_t audio = media_audio_drops_.load(std::memory_order_relaxed);
    const uint64_t resync = media_resync_drops_.load(std::memory_order_relaxed);
    const uint64_t requests = media_resync_keyframe_requests_.load(std::memory_order_relaxed);
    const uint64_t attempts =
        media_resync_keyframe_request_attempts_.load(std::memory_order_relaxed);
    if (overflows == logged_media_video_overflows_ &&
        oversize == logged_media_video_oversize_ && audio == logged_media_audio_drops_ &&
        resync == logged_media_resync_drops_ &&
        requests == logged_media_resync_keyframe_requests_ &&
        attempts == logged_media_resync_keyframe_request_attempts_)
        return;
    const int64_t now = steady_ms();
    if (last_media_drop_log_ms_ != 0 && now - last_media_drop_log_ms_ < 1000) return;
    LOGW("stream",
         "Media queue drops: %llu video overflow(s), %llu oversized video drop(s), "
         "%llu audio drop(s), %llu resync delta frame(s) dropped, %llu resync keyframe request(s) "
         "sent, %llu resync request attempt(s)",
         (unsigned long long)(overflows - logged_media_video_overflows_),
         (unsigned long long)(oversize - logged_media_video_oversize_),
         (unsigned long long)(audio - logged_media_audio_drops_),
         (unsigned long long)(resync - logged_media_resync_drops_),
         (unsigned long long)(requests - logged_media_resync_keyframe_requests_),
         (unsigned long long)(attempts - logged_media_resync_keyframe_request_attempts_));
    logged_media_video_overflows_ = overflows;
    logged_media_video_oversize_ = oversize;
    logged_media_audio_drops_ = audio;
    logged_media_resync_drops_ = resync;
    logged_media_resync_keyframe_requests_ = requests;
    logged_media_resync_keyframe_request_attempts_ = attempts;
    last_media_drop_log_ms_ = now;
}

}  // namespace xs
