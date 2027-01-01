// Bounded split media workers: receive callbacks only enqueue video frames or raw audio RTP;
// H.264 inspection and Opus depacketization/decode run on separate threads and queues, so
// audio backlog cannot starve video and per-kind queue/depacketization/decode work is isolated
// (SS4S/NDL hardware calls are serialized inside the sink). Pause/background clears both queues
// and advances their feed epoch without waiting for an in-flight sink feed; worker admission
// and the sink feed epoch both reject stale pre-pause video (including IDR) and audio feeds.
// Stop joins both workers after draining at most one in-flight sink feed/packet per worker.
#include "stream.hpp"

#include <exception>
#include <utility>

#if defined(__ANDROID__)
#include <cerrno>
#include <sys/resource.h>
#endif

#include "xbox_protocol.hpp"
#include "rtcp_receiver_tracker.hpp"
#include "stream_clock.hpp"
#include "application/media_policy.hpp"
#include "application/media_worker_policy.hpp"
#include "ports/log_port.hpp"

namespace xs {

using stream_detail::steady_ms;

void Stream::start_media_worker() {
    uint64_t feed_epoch = 0;
    {
        std::lock_guard<std::mutex> lock(media_mutex_);
        media_stopping_.store(false, std::memory_order_release);
        media_keyframe_needed_ = false;
        resync_keyframe_wake_.store(false, std::memory_order_release);
        feed_epoch = video_queue_.epoch();
    }
    // Sync the sink's epoch even when a long-lived sink object is reused by a new Stream.
    sink_.set_feed_epoch(feed_epoch);
    reset_audio_jitter(options_.audio_target_ms > 0, "start");
    if (!video_media_thread_.joinable())
        video_media_thread_ = std::thread([this] { video_media_loop(); });
    if (!audio_media_thread_.joinable())
        audio_media_thread_ = std::thread([this] { audio_media_loop(); });
}

void Stream::stop_media_worker() {
    {
        std::lock_guard<std::mutex> lock(media_mutex_);
        media_stopping_.store(true, std::memory_order_release);
        media_keyframe_needed_ = false;
        resync_keyframe_wake_.store(false, std::memory_order_release);
        video_queue_.set_paused(true);
        audio_queue_.set_paused(true);
    }
    video_media_cv_.notify_all();
    audio_media_cv_.notify_all();
    if (video_media_thread_.joinable()) video_media_thread_.join();
    if (audio_media_thread_.joinable()) audio_media_thread_.join();
    reset_audio_jitter(false, "stop");
}

void Stream::apply_audio_target_ms_locked(int target_ms, const char *reason, double jitter_ms,
                                          int lost_packets) {
    const int prev_ms = audio_jitter_applied_ms_;
    audio_jitter_applied_ms_ = target_ms;
    effective_audio_target_ms_.store(target_ms, std::memory_order_release);
    if (auto *sink_port = dynamic_cast<ports::MediaSinkPort *>(&sink_)) {
        sink_port->set_audio_target_ms(target_ms);
    }
    const int64_t now_us = stream_detail::steady_us();
    if (audio_jitter_last_log_us_ == 0 || now_us - audio_jitter_last_log_us_ >= 1000000) {
        LOGI("audio",
             "Adaptive audio target %d -> %d ms (floor=%d, ceil=%d, jitter=%.1f ms, lost=%d, %s)",
             prev_ms, target_ms, audio_jitter_policy_.floor_ms(), audio_jitter_policy_.ceil_ms(),
             jitter_ms, lost_packets, reason ? reason : "adapt");
        audio_jitter_last_log_us_ = now_us;
    } else {
        LOGD("audio",
             "Adaptive audio target %d -> %d ms (floor=%d, ceil=%d, jitter=%.1f ms, lost=%d, %s)",
             prev_ms, target_ms, audio_jitter_policy_.floor_ms(), audio_jitter_policy_.ceil_ms(),
             jitter_ms, lost_packets, reason ? reason : "adapt");
    }
}

void Stream::reset_audio_jitter(bool force_apply, const char *reason) {
    std::lock_guard<std::mutex> lock(audio_jitter_mutex_);
    audio_jitter_policy_.reset();
    audio_jitter_pause_gen_ = pause_control_.pause_generation();
    const int floor_ms = audio_jitter_policy_.effective_target_ms();
    if (!audio_jitter_floor_configured_) {
        audio_jitter_applied_ms_ = floor_ms;
        effective_audio_target_ms_.store(floor_ms, std::memory_order_release);
        return;
    }
    if (force_apply || audio_jitter_applied_ms_ != floor_ms) {
        apply_audio_target_ms_locked(floor_ms, reason, 0.0, 0);
    } else {
        effective_audio_target_ms_.store(floor_ms, std::memory_order_release);
    }
}

void Stream::observe_audio_jitter(int64_t arrival_us, uint32_t rtp_ts, uint16_t seq,
                                  uint32_t packet_pause_gen) {
    std::lock_guard<std::mutex> lock(audio_jitter_mutex_);
    if (!audio_jitter_floor_configured_) return;
    const uint32_t current_gen = pause_control_.pause_generation();
    if (audio_jitter_pause_gen_ != current_gen) {
        audio_jitter_policy_.reset();
        audio_jitter_pause_gen_ = current_gen;
        const int floor_ms = audio_jitter_policy_.effective_target_ms();
        if (audio_jitter_applied_ms_ != floor_ms) {
            apply_audio_target_ms_locked(floor_ms, "pause_gen", 0.0, 0);
        }
    }
    if (!application::media_pipeline_allowed(pause_control_.paused()) ||
        packet_pause_gen != current_gen)
        return;
    const AudioJitterUpdate update = audio_jitter_policy_.on_packet(arrival_us, rtp_ts, seq);
    if (update.effective_target_ms != audio_jitter_applied_ms_) {
        const char *reason = update.effective_target_ms > audio_jitter_applied_ms_
                                 ? (update.lost_packets > 0 ? "loss" : "jitter")
                                 : "decay";
        apply_audio_target_ms_locked(update.effective_target_ms, reason,
                                     audio_jitter_policy_.jitter_ms(), update.lost_packets);
    }
}

application::MediaEnqueueResult Stream::enqueue_video_frame(rtc::binary data, uint32_t rtp_ts) {
    application::MediaEnqueueResult result;
    bool starts_resync = false;
    {
        std::lock_guard<std::mutex> lock(media_mutex_);
        if (media_stopping_.load(std::memory_order_acquire))
            return application::MediaEnqueueResult::RejectedPaused;
        result = video_queue_.push(application::MediaKind::Video, std::move(data), rtp_ts);
        if (application::media_result_starts_video_resync(result)) {
            starts_resync = true;
            if (result == application::MediaEnqueueResult::VideoOverflowCleared)
                media_video_overflows_.fetch_add(1, std::memory_order_relaxed);
            else
                media_video_oversize_.fetch_add(1, std::memory_order_relaxed);
            const application::VideoResyncState resync = video_queue_.video_resync();
            media_keyframe_needed_ = true;
            media_keyframe_needed_epoch_ = video_queue_.epoch();
            media_keyframe_needed_generation_ = resync.generation;
        }
    }
    if (result != application::MediaEnqueueResult::RejectedPaused)
        video_media_cv_.notify_one();
    if (starts_resync) {
        {
            std::lock_guard<std::mutex> wake_lock(mutex_);
            resync_keyframe_wake_.store(true, std::memory_order_release);
        }
        cv_.notify_all();
    }
    return result;
}

void Stream::enqueue_audio_rtp(AudioIncomingPacket packet) {
    if (!packet.message) return;
    application::MediaEnqueueResult result;
    {
        std::lock_guard<std::mutex> lock(media_mutex_);
        if (media_stopping_.load(std::memory_order_acquire)) return;
        result = audio_queue_.push(application::MediaKind::Audio, std::move(packet), 0);
        if (application::media_result_is_audio_drop(result))
            media_audio_drops_.fetch_add(1, std::memory_order_relaxed);
    }
    if (result != application::MediaEnqueueResult::RejectedPaused) audio_media_cv_.notify_one();
}

application::MediaJobDisposition Stream::media_disposition(application::MediaKind kind,
                                                           uint64_t item_epoch) {
    std::lock_guard<std::mutex> lock(media_mutex_);
    if (kind == application::MediaKind::Video)
        return application::media_job_disposition(media_stopping_.load(std::memory_order_acquire),
                                                  video_queue_.paused(), video_queue_.epoch(),
                                                  item_epoch);
    return application::media_job_disposition(media_stopping_.load(std::memory_order_acquire),
                                              audio_queue_.paused(), audio_queue_.epoch(),
                                              item_epoch);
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

void Stream::video_media_loop() {
#if defined(__ANDROID__)
    errno = 0;
    if (::setpriority(PRIO_PROCESS, 0, -6) != 0 && errno != EACCES && errno != EPERM) {
        LOGD("stream", "setpriority(video_media, -6) failed: errno=%d", errno);
    }
#endif
    LOGI("stream", "Video media worker started");
    for (;;) {
        VideoJob job;
        bool has_job = false;
        {
            std::unique_lock<std::mutex> lock(media_mutex_);
            video_media_cv_.wait(lock, [this] {
                return application::media_worker_wake_ready(
                    media_stopping_.load(std::memory_order_acquire), video_queue_.paused(),
                    false, !video_queue_.empty());
            });
            if (media_stopping_.load(std::memory_order_acquire)) break;
            if (!video_queue_.paused()) has_job = video_queue_.pop(job);
        }
        if (has_job) {
            process_video_job(std::move(job));
            log_media_drops_if_needed();
        }
    }
}

void Stream::audio_media_loop() {
#if defined(__ANDROID__)
    errno = 0;
    if (::setpriority(PRIO_PROCESS, 0, -14) != 0 && errno != EACCES && errno != EPERM) {
        LOGD("stream", "setpriority(audio_media, -14) failed: errno=%d", errno);
    }
#endif
    LOGI("stream", "Audio media worker started");
    for (;;) {
        AudioJob job;
        bool has_job = false;
        {
            std::unique_lock<std::mutex> lock(media_mutex_);
            audio_media_cv_.wait(lock, [this] {
                return application::media_worker_wake_ready(
                    media_stopping_.load(std::memory_order_acquire), audio_queue_.paused(),
                    false, !audio_queue_.empty());
            });
            if (media_stopping_.load(std::memory_order_acquire)) break;
            if (!audio_queue_.paused()) has_job = audio_queue_.pop(job);
        }
        if (has_job) {
            process_audio_job(std::move(job));
            log_media_drops_if_needed();
        }
    }
}

void Stream::process_video_job(VideoJob job) {
    const auto disposition =
        media_disposition(application::MediaKind::Video, job.epoch);
    if (disposition != application::MediaJobDisposition::Process) {
        if (disposition != application::MediaJobDisposition::Stop)
            drain_sink_keyframe_request(false);
        return;
    }
    process_video_frame(job);
}

void Stream::process_video_frame(const VideoJob &job) {
    timed_debug_call(video_onframe_timing_, [&] {
        const auto frame_info = timed_debug_call(h264_inspect_timing_, [&] {
            return inspect_h264_access_unit(reinterpret_cast<const uint8_t *>(job.payload.data()),
                                             job.payload.size());
        });
        const bool key = frame_info.has_idr;
        bool feed = false;
        bool cleared_resync = false;
        application::MediaJobDisposition disposition = application::MediaJobDisposition::DropStaleEpoch;
        {
            // Re-check admission after inspection so a pause/resume or stop that raced the
            // inspection cannot feed a stale or paused frame.
            std::lock_guard<std::mutex> lock(media_mutex_);
            disposition = application::media_job_disposition(
                media_stopping_.load(std::memory_order_acquire), video_queue_.paused(),
                video_queue_.epoch(), job.epoch);
            if (disposition == application::MediaJobDisposition::Process) {
                const application::VideoResyncState resync = video_queue_.video_resync();
                const auto decision = application::video_resync_decision(
                    resync.active, resync.generation, job.resync_active, job.resync_generation, key);
                if (decision != application::VideoResyncDecision::DropDelta) {
                    if (decision == application::VideoResyncDecision::ClearResyncAndFeed)
                        cleared_resync = video_queue_.clear_video_resync(job.resync_generation);
                    feed = true;
                }
            }
        }
        if (cleared_resync) keyframe_state_.clear_resync_retry(job.resync_generation);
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
            if (cap_send_wanted_.load(std::memory_order_acquire)) {
                bool wake = false;
                {
                    std::lock_guard<std::mutex> wake_lock(mutex_);
                    wake = !cap_wake_.exchange(true, std::memory_order_acq_rel);
                }
                if (wake) cv_.notify_all();
            }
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
            const int64_t frame_ms = steady_ms();
            first = stats_.video_frames++ == 0;
            if (video_segment_first_ms_ == 0) video_segment_first_ms_ = frame_ms;
            video_segment_last_ms_ = frame_ms;
            if (key) {
                stats_.keyframes++;
                last_keyframe_ms_.store(frame_ms);
            }
        }
        if (first) LOGI("stream", "First video frame (%zu bytes, key=%d)", job.payload.size(), key);
        if (cap_send_wanted_.load(std::memory_order_acquire)) {
            bool wake = false;
            {
                std::lock_guard<std::mutex> wake_lock(mutex_);
                wake = !cap_wake_.exchange(true, std::memory_order_acq_rel);
            }
            if (wake) cv_.notify_all();
        }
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

void Stream::process_audio_job(AudioJob job) {
    if (media_disposition(application::MediaKind::Audio, job.epoch) !=
        application::MediaJobDisposition::Process)
        return;
    if (!application::media_pipeline_allowed(pause_control_.paused())) return;
    if (!job.payload.message) return;
    const int64_t arrival_us = job.payload.arrival_us;
    const uint32_t packet_pause_gen = job.payload.pause_gen;
    rtc::message_ptr rtp_message;
    if (audio_handoff_) {
        rtp_message = audio_handoff_->process_packet(job.payload);
    } else if (job.payload.message->type == rtc::Message::Binary) {
        rtp_message = std::move(job.payload.message);
    }
    if (!rtp_message) return;
    ParsedRtpHeader rtp_hdr{};
    if (parse_rtp_header(reinterpret_cast<const uint8_t *>(rtp_message->data()),
                         rtp_message->size(), rtp_hdr)) {
        observe_audio_jitter(arrival_us, rtp_hdr.timestamp, rtp_hdr.seq, packet_pause_gen);
    }
    timed_debug_call(audio_onframe_timing_, [&] {
        if (media_disposition(application::MediaKind::Audio, job.epoch) !=
            application::MediaJobDisposition::Process)
            return;
        if (!application::media_pipeline_allowed(pause_control_.paused())) return;
        if (!audio_depacketizer_) return;
        rtc::message_vector messages;
        messages.push_back(std::move(rtp_message));
        try {
            audio_depacketizer_->incoming(messages, rtc::message_callback{});
        } catch (const std::exception &e) {
            LOGW("audio", "Opus depacketizer failed: %s", e.what());
            return;
        }
        for (auto &frame : messages) {
            if (!frame || !frame->frameInfo) continue;
            if (media_disposition(application::MediaKind::Audio, job.epoch) !=
                application::MediaJobDisposition::Process)
                return;
            if (!application::media_pipeline_allowed(pause_control_.paused())) return;
            if (sink_.audio_packet(reinterpret_cast<const std::byte *>(frame->data()),
                                   frame->size(), frame->frameInfo->timestamp, job.epoch)) {
                std::lock_guard<std::mutex> lock(stats_mutex_);
                stats_.audio_packets++;
            }
        }
    });
}

void Stream::log_media_drops_if_needed() {
    std::lock_guard<std::mutex> log_lock(media_log_mutex_);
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
