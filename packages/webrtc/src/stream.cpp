#include "stream.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "xbox_protocol.hpp"
#include "rtp_recovery.hpp"
#include "stream_clock.hpp"
#include "application/stream_debug_format.hpp"
#include "ports/log_port.hpp"

namespace xs {

using stream_detail::steady_ms;

namespace {

using namespace std::chrono_literals;

constexpr int64_t kKeyframeMinIntervalMs = 250;

}  // namespace

Stream::Stream(ports::SessionAuthPort &auth, MediaSink &sink, StreamOptions options)
    : auth_(auth),
      sink_(sink),
      options_(std::move(options)),
      audio_jitter_policy_(options_.audio_target_ms > 0 ? options_.audio_target_ms
                                                        : AudioJitterPolicy::kDefaultFloorMs),
      audio_jitter_floor_configured_(options_.audio_target_ms > 0),
      audio_jitter_applied_ms_(audio_jitter_policy_.effective_target_ms()),
      effective_audio_target_ms_(audio_jitter_policy_.effective_target_ms()),
      rumble_cb_(options_.on_rumble) {
    auth_.begin_session();
    auth_pinned_ = true;
    const bool high_resolution_1440p = options_.width >= 2560 && options_.height >= 1440;
    const bool hq_profile = options_.os_name == "tizen";
    capable_1080p60_ =
        high_resolution_1440p || (options_.width >= 1920 && options_.height >= 1080 && options_.max_fps >= 60);
    const unsigned initial_ceiling = application::resolve_bitrate_ceiling_kbps(
        options_.adaptive_bitrate_mode, options_.max_kbps, options_.width, options_.height, hq_profile);
    bitrate_controller_.configure(options_.adaptive_bitrate_mode, initial_ceiling);
    bitrate_cap_kbps_.store(bitrate_controller_.target_kbps());
    cap_reason_.store(options_.max_kbps ? CapReason::User : CapReason::Auto);
    const char *link_name = options_.link_hint == LinkHint::Wifi   ? "wifi"
                            : options_.link_hint == LinkHint::Ethernet ? "ethernet"
                                                                       : "unknown";
    const char *cap_source = options_.max_kbps ? "user" : "auto";
    LOGI("stream", "Initial bitrate cap %u kbit/s (mode %s, target %s %s)", bitrate_cap_kbps_.load(),
         adaptive_bitrate_mode_name(options_.adaptive_bitrate_mode), link_name, cap_source);
}

Stream::~Stream() { stop(); }

StreamStats Stream::stats() const {
    StreamStats out;
    out.video_bytes = video_bytes_.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        out.video_frames = stats_.video_frames;
        out.keyframes = stats_.keyframes;
        out.audio_packets = stats_.audio_packets;
        if (video_segment_first_ms_ > 0 && video_segment_last_ms_ > video_segment_first_ms_) {
            const int64_t span = video_segment_last_ms_ - video_segment_first_ms_;
            out.video_flowing_ms = span > static_cast<int64_t>(UINT32_MAX)
                                       ? UINT32_MAX
                                       : static_cast<uint32_t>(span);
        }
    }
    out.video_queue_overflows = media_video_overflows_.load(std::memory_order_relaxed);
    out.video_queue_oversize = media_video_oversize_.load(std::memory_order_relaxed);
    out.audio_queue_drops = media_audio_drops_.load(std::memory_order_relaxed);
    out.resync_dropped_frames = media_resync_drops_.load(std::memory_order_relaxed);
    out.resync_keyframe_requests = media_resync_keyframe_requests_.load(std::memory_order_relaxed);
    out.resync_keyframe_request_attempts =
        media_resync_keyframe_request_attempts_.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(codec_mutex_);
        out.video_codec = video_codec_info_;
    }
    out.region = options_.region;
    out.backend = options_.backend;
    out.receive_buffer_kib = options_.receive_buffer_kib;
    out.link_hint = options_.link_hint;
    out.effective_cap_kbps = bitrate_cap_kbps_.load();
    out.cap_reason = cap_reason_.load();
    out.requested_width = options_.width > 0 ? static_cast<uint32_t>(options_.width) : 0;
    out.requested_height = options_.height > 0 ? static_cast<uint32_t>(options_.height) : 0;
    const uint64_t delivered = delivered_resolution_.load(std::memory_order_relaxed);
    if (delivered != 0) {
        out.delivered_resolution_valid = true;
        out.delivered_width = static_cast<uint32_t>(delivered >> 32);
        out.delivered_height = static_cast<uint32_t>(delivered & 0xffffffffu);
    }
    const int rtt = rtt_ms_.load(std::memory_order_acquire);
    if (rtt >= 0) {
        out.rtt_valid = true;
        out.rtt_from_ice = rtt_from_ice_.load(std::memory_order_acquire);
        out.rtt_ms = static_cast<uint32_t>(rtt);
    }
    out.path_type = path_type_.load(std::memory_order_acquire);
    if (auto recovery = recovery_shared()) {
        RecoverySnapshot rs = recovery->snapshot(steady_ms());
        out.recovery = rs.counters;
        out.recovery_holds = rs.holds;
        out.window = rs.window;
        out.reorder_buffer = rs.reorder_buffer;
        out.pending_missing = rs.pending_missing;
    }
    {
        std::lock_guard<std::mutex> lock(input_stats_mutex_);
        out.input = input_stats_;
    }
    out.input.pending_unacked_ms = application::pending_unacked_age_ms(
        out.input.pending_unacked, out.input.pending_since_us, stream_detail::steady_us());
    out.video_feed = sink_.video_feed_timing();
    out.audio_feed = sink_.audio_feed_timing();
    out.audio_buffer_query = sink_.audio_buffer_query_timing();
    out.video_onframe = video_onframe_timing_.snapshot();
    out.audio_onframe = audio_onframe_timing_.snapshot();
    out.h264_inspect = h264_inspect_timing_.snapshot();
    // Legacy video/input metadata frame queue was removed; keep the HUD field neutral rather
    // than reporting the coalescing input queue under a decode-queue label.
    out.frame_queue = 0;
    const int64_t key_at = last_keyframe_ms_.load();
    if (key_at > 0) {
        const int64_t age = steady_ms() - key_at;
        out.keyframe_age_valid = true;
        out.keyframe_age_ms = age > 0 ? static_cast<uint32_t>(age) : 0;
    }
    return out;
}

const RecoveryStats *Stream::recovery_stats() const {
    auto recovery = recovery_shared();
    return recovery ? &recovery->stats() : nullptr;
}

std::shared_ptr<RtpRecovery> Stream::recovery_shared() const {
    std::lock_guard<std::mutex> lock(recovery_mutex_);
    return recovery_;
}

std::shared_ptr<RtpReceivePipeline> Stream::video_pipeline_shared() const {
    std::lock_guard<std::mutex> lock(recovery_mutex_);
    return video_pipeline_;
}

void Stream::stop_video_pipeline() {
    std::shared_ptr<RtpReceivePipeline> pipeline;
    {
        std::lock_guard<std::mutex> lock(recovery_mutex_);
        pipeline = std::move(video_pipeline_);
    }
    if (pipeline) pipeline->stop();
}

std::string Stream::video_codec_info() const {
    std::lock_guard<std::mutex> lock(codec_mutex_);
    return video_codec_info_;
}

void Stream::status(const std::string &text) {
    if (options_.on_status) {
        try {
            options_.on_status(text);
        } catch (...) {
        }
    }
}

void Stream::notify_wake() {
    if (!options_.on_wake) return;
    try {
        options_.on_wake();
    } catch (...) {
    }
}


// REMB to the service: the receiver's estimate of the bandwidth available, which the encoder keeps under.
// Wait for video RTP/RTX so libdatachannel's receiving session has learned the media SSRC.
// Called with zero Stream mutexes held so video_->requestBitrate() never blocks under a lock.
bool Stream::send_bitrate_cap(unsigned kbps, uint32_t expected_pause_gen) {
    if (!kbps || !pause_control_.media_allowed() ||
        pause_control_.pause_generation() != expected_pause_gen)
        return false;
    if (!video_ || !video_->isOpen()) return false;
    auto recovery = recovery_shared();
    if (!recovery || (recovery->stats().packets.load() == 0 && recovery->stats().rtx.load() == 0)) return false;
    bool sent = false;
    try {
        sent = video_->requestBitrate(kbps * 1000);
    } catch (const std::exception &e) {
        LOGW("stream", "REMB send failed: %s", e.what());
        return false;
    }
    if (!sent) return false;
    if (pause_control_.pause_generation() == expected_pause_gen) {
        pause_control_.note_cap_sent();
    }
    return true;
}

void Stream::arm_cap_send() {
    cap_send_wanted_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> wake_lock(mutex_);
        cap_wake_.store(true, std::memory_order_release);
    }
    cv_.notify_all();
}

void Stream::sample_rtt() {
    if (!pc_) return;
    int ice_ms = -1;
    int sctp_ms = -1;
    try {
        auto ice = pc_->iceRtt();
        if (ice && ice->count() >= 0) ice_ms = static_cast<int>(ice->count());
    } catch (...) {
    }
    if (ice_ms < 0) {
        try {
            auto sctp = pc_->rtt();
            if (sctp && sctp->count() >= 0) sctp_ms = static_cast<int>(sctp->count());
        } catch (...) {
        }
    }
    const application::EffectiveRtt selected = application::select_effective_rtt_ms(
        ice_ms, sctp_ms, is_direct_lan_.load(std::memory_order_acquire),
        modern_input_selected_.load(std::memory_order_acquire));
    rtt_from_ice_.store(selected.from_ice, std::memory_order_release);
    rtt_ms_.store(selected.hud_ms, std::memory_order_release);
    if (auto recovery = recovery_shared()) {
        recovery->set_rtt_ms(selected.recovery_ms);
    }
}

void Stream::after_handshake() {
    LOGI("stream", "Handshake acknowledged; authorising control channel (os %s, %dx%d, max %d fps, cap %u kbit/s)",
         options_.os_name.c_str(), options_.width, options_.height, options_.max_fps, bitrate_cap_kbps_.load());
    arm_cap_send();
    for (const auto &msg : make_handshake_ack_messages(options_.width, options_.height, uuid4()))
        send_text(message_, msg);
    handshake_done_.store(true, std::memory_order_release);
    wake_input();
    request_keyframe();
}

Stream::KeyframeRequestResult Stream::try_request_keyframe() {
    std::lock_guard<std::mutex> lock(pause_mutex_);
    return try_request_keyframe_locked();
}

Stream::KeyframeRequestResult Stream::try_request_keyframe_locked() {
    if (!application::keyframe_request_allowed(pause_control_.paused()))
        return KeyframeRequestResult::Paused;
    const int64_t now = steady_ms();
    const int64_t last = last_keyframe_request_ms_.load();
    if (last != 0 && now - last < kKeyframeMinIntervalMs) return KeyframeRequestResult::RateLimited;
    bool sent = false;
    if (handshake_done_) {
        sent = send_text(control_, json{{"message", "videoKeyframeRequested"}, {"ifrRequested", true}}.dump());
    }
    if (video_ && video_->isOpen()) {
        try {
            if (video_->requestKeyframe()) sent = true;
        } catch (const std::exception &e) {
            LOGW("stream", "Keyframe RTCP request failed: %s", e.what());
        }
    }
    if (!sent) return KeyframeRequestResult::Deferred;
    last_keyframe_request_ms_.store(now);
    keyframe_state_.note_sent();
    return KeyframeRequestResult::Sent;
}

void Stream::request_keyframe() { request_keyframe_impl(false, 0, 0); }

void Stream::request_keyframe_for_resync(uint64_t item_epoch, uint64_t resync_generation) {
    request_keyframe_impl(true, item_epoch, resync_generation);
}

void Stream::service_pending_resync_keyframe() {
    bool pending = false;
    uint64_t item_epoch = 0;
    uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(media_mutex_);
        if (media_keyframe_needed_) {
            media_keyframe_needed_ = false;
            pending = true;
            item_epoch = media_keyframe_needed_epoch_;
            generation = media_keyframe_needed_generation_;
        }
    }
    if (pending) request_keyframe_for_resync(item_epoch, generation);
}

void Stream::request_keyframe_impl(bool require_item_epoch, uint64_t item_epoch,
                                   uint64_t resync_generation) {
    bool notify = false;
    {
        // Hold pause_mutex_ across the epoch check, request send, outcome classification and
        // keyframe wanted update so pause/resume cannot interleave and a stale pre-pause item
        // cannot arm or clear state after resume.
        std::lock_guard<std::mutex> pause_lock(pause_mutex_);
        const uint64_t admit_generation = pause_generation_.load(std::memory_order_acquire);
        application::MediaJobDisposition disposition = application::MediaJobDisposition::Process;
        bool claimed_resync = false;
        if (require_item_epoch) {
            std::lock_guard<std::mutex> media_lock(media_mutex_);
            disposition = application::media_job_disposition(
                media_stopping_.load(std::memory_order_acquire), pause_control_.paused(),
                video_queue_.epoch(), item_epoch);
            if (!application::keyframe_immediate_request_allowed(disposition)) return;
            if (resync_generation != 0) {
                const application::VideoResyncState resync = video_queue_.video_resync();
                if (!resync_keyframe_requests_.claim(resync.active, resync.generation,
                                                     resync_generation))
                    return;
                claimed_resync = true;
            }
        }
        const KeyframeRequestResult result = try_request_keyframe_locked();
        bool apply_outcome = true;
        if (claimed_resync) {
            std::lock_guard<std::mutex> media_lock(media_mutex_);
            media_resync_keyframe_request_attempts_.fetch_add(1, std::memory_order_relaxed);
            if (result == application::KeyframeSendOutcome::Sent)
                media_resync_keyframe_requests_.fetch_add(1, std::memory_order_relaxed);
            const application::VideoResyncState resync = video_queue_.video_resync();
            apply_outcome = resync_keyframe_requests_.outcome_applies(
                resync.active, resync.generation, resync_generation);
        }
        if (apply_outcome) {
            std::lock_guard<std::mutex> wake_lock(mutex_);
            const uint64_t retry_resync_generation =
                claimed_resync && resync_generation != 0 ? resync_generation : 0;
            const auto action = keyframe_state_.finish_request(
                require_item_epoch, disposition, result,
                application::keyframe_request_allowed(pause_control_.paused()), admit_generation,
                pause_generation_.load(std::memory_order_acquire), retry_resync_generation);
            notify = action == application::KeyframeRetryAction::Arm;
        }
    }
    if (notify) cv_.notify_all();
}

void Stream::set_background(bool enabled) {
    bool changed = false;
    bool resumed = false;
    bool resume_notify = false;
    {
        std::lock_guard<std::mutex> pause_lock(pause_mutex_);
        if (pause_control_.paused() == enabled) return;
        const int64_t now_ms = steady_ms();
        // Pause the RTP receive pipeline/recovery before opening/closing the media queues so no
        // queued packet sees a mixed state. Pipeline pause does not wait on the worker.
        if (auto pipeline = video_pipeline_shared()) {
            pipeline->set_paused(enabled, now_ms);
        } else if (auto recovery = recovery_shared()) {
            recovery->set_paused(enabled, now_ms);
        }
        // Clear queued media and advance the pause epoch without waiting for an in-flight sink
        // feed; both workers and the sink reject feeds carrying the stale epoch, and the sink
        // background gate drops a feed already in flight.
        uint64_t feed_epoch = 0;
        {
            std::lock_guard<std::mutex> media_lock(media_mutex_);
            video_queue_.set_paused(enabled);
            audio_queue_.set_paused(enabled);
            media_keyframe_needed_ = false;
            resync_keyframe_wake_.store(false, std::memory_order_release);
            feed_epoch = video_queue_.epoch();
        }
        sink_.set_feed_epoch(feed_epoch);
        video_media_cv_.notify_all();
        audio_media_cv_.notify_all();
        {
            std::lock_guard<std::mutex> wake_lock(mutex_);
            const auto transition = pause_control_.set_background(enabled);
            changed = transition != StreamPauseControl::Transition::None;
            if (changed) pause_generation_.fetch_add(1, std::memory_order_acq_rel);
            if (transition == StreamPauseControl::Transition::Paused) {
                keyframe_state_.clear();
                cap_send_wanted_.store(false, std::memory_order_release);
                bitrate_controller_.on_pause();
            }
            if (transition == StreamPauseControl::Transition::Resumed) {
                last_keyframe_request_ms_.store(0);
                cap_send_wanted_.store(true, std::memory_order_release);
                cap_wake_.store(true, std::memory_order_release);
                resumed = true;
            }
        }
        if (changed) {
            reset_audio_jitter(false, enabled ? "pause" : "resume");
            std::lock_guard<std::mutex> stats_lock(stats_mutex_);
            video_segment_first_ms_ = 0;
            video_segment_last_ms_ = 0;
        }
        if (resumed) {
            // Stay under pause_mutex_ for the resume consume/arm transaction: a post-resume
            // immediate Sent cannot interleave between sink consume and the coalesced arm.
            std::lock_guard<std::mutex> wake_lock(mutex_);
            resume_notify = keyframe_state_.arm_resume(
                resumed, pause_control_.paused(), media_stopping_.load(std::memory_order_acquire),
                [this] { (void)sink_.take_keyframe_request(); });
        }
    }
    if (resume_notify || changed) {
        std::lock_guard<std::mutex> wake_lock(mutex_);
        cv_.notify_all();
    }
}

void Stream::set_picture_in_picture(bool enabled) { picture_in_picture_.store(enabled); }

void Stream::set_audio_target_ms(int ms) {
    if (ms <= 0) return;
    std::lock_guard<std::mutex> lock(audio_jitter_mutex_);
    const bool newly_configured = !audio_jitter_floor_configured_;
    audio_jitter_floor_configured_ = true;
    audio_jitter_policy_.set_floor_ms(ms);
    const int target_ms = audio_jitter_policy_.effective_target_ms();
    if (newly_configured || audio_jitter_applied_ms_ != target_ms) {
        apply_audio_target_ms_locked(target_ms, "floor", audio_jitter_policy_.jitter_ms(), 0);
    }
}

// Event-driven keyframe servicing, 1 s active-window adaptive REMB updates, cap retries and RTP
// diagnostics window rotation. Blocking keepalive runs on its own thread so slow HTTP never
// delays them. Paused/background: adaptive evaluation, diagnostics rotation and cap sends stay
// idle; resume realigns the window and re-applies the current cap once.
void Stream::background_loop() {
    // Align the first window with the RtpRecovery metrics baseline established during setup.
    if (auto recovery = recovery_shared()) (void)recovery->take_window_metrics(steady_ms());
    const bool adaptive_enabled = options_.adaptive_bitrate_mode != AdaptiveBitrateMode::Quality;
    const auto abr_interval = adaptive_enabled ? 500ms : 1000ms;
    const int64_t rtt_interval_ms = adaptive_enabled ? 500 : application::kRttSampleIntervalMs;
    auto last_window = std::chrono::steady_clock::now();
    auto last_abr = last_window;
    auto keyframe_retry_at = std::chrono::steady_clock::time_point{};
    auto cap_retry_at = std::chrono::steady_clock::time_point{};
    application::BackgroundKeyframeRetry keyframe_retry;
    uint64_t keyframe_pending_sent_seq = 0;
    auto last_stats_at = std::chrono::steady_clock::now();
    uint64_t last_stats_frames = 0, last_stats_bytes = 0;
    bool stats_baseline_valid = false;
    bool abr_baseline_valid = false;
    RecoveryCounters prev_abr_counters{};
    uint64_t prev_abr_video_bytes = 0;
    int64_t prev_abr_ms = 0;
    bool rtt_sampled = false;
    int64_t last_rtt_sample_ms = 0;
    if (ports::log_debug_enabled()) {
        const StreamStats initial = stats();
        last_stats_frames = initial.video_frames;
        last_stats_bytes = initial.video_bytes;
        stats_baseline_valid = true;
    }
    while (running_ && !ended_) {
        try {
            auto wait_until = last_window + 1s;
            if (adaptive_enabled && !pause_control_.paused() && last_abr + abr_interval < wait_until)
                wait_until = last_abr + abr_interval;
            if (keyframe_retry.pending && keyframe_retry_at < wait_until)
                wait_until = keyframe_retry_at;
            if (cap_retry_at.time_since_epoch().count() != 0 && cap_retry_at < wait_until)
                wait_until = cap_retry_at;
            if (auto recovery = recovery_shared()) {
                const int64_t due_ms = recovery->next_deadline_ms(steady_ms());
                if (due_ms >= 0) {
                    const auto due = std::chrono::steady_clock::time_point(std::chrono::milliseconds(due_ms));
                    if (due < wait_until) wait_until = due;
                }
            }
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait_until(lock, wait_until, [this] {
                    return !running_ || ended_.load() || keyframe_state_.armed() ||
                           cap_wake_.load(std::memory_order_acquire) ||
                           recovery_wake_pending_.load(std::memory_order_acquire) ||
                           resync_keyframe_wake_.load(std::memory_order_acquire);
                });
            }
            recovery_wake_pending_.store(false, std::memory_order_release);
            cap_wake_.store(false, std::memory_order_release);
            const bool resync_wake = resync_keyframe_wake_.exchange(false, std::memory_order_acq_rel);
            if (!running_ || ended_) break;
            const int64_t rtt_now_ms = steady_ms();
            const int64_t active_rtt_interval_ms =
                pause_control_.paused() ? application::kRttSampleIntervalMs : rtt_interval_ms;
            if (application::should_sample_rtt(rtt_now_ms, last_rtt_sample_ms, rtt_sampled,
                                               rtt_ms_.load(std::memory_order_acquire) >= 0,
                                               active_rtt_interval_ms)) {
                sample_rtt();
                rtt_sampled = true;
                last_rtt_sample_ms = rtt_now_ms;
            }
            auto now = std::chrono::steady_clock::now();
            // Serialize the paused clear with set_background transitions: the resume transition
            // arms the keyframe state after clearing pause_control_, and a background tick that
            // acquires pause_mutex_ afterwards must observe active rather than clearing it.
            const bool paused_before_lock = pause_control_.paused();
            bool paused_now = false;
            {
                std::lock_guard<std::mutex> pause_lock(pause_mutex_);
                paused_now = pause_control_.paused();
                if (paused_now) {
                    if (application::background_paused_keyframe_clear(
                            paused_before_lock, paused_now, keyframe_state_.armed()))
                        keyframe_state_.clear();
                    keyframe_retry.clear();
                    keyframe_retry_at = {};
                    cap_retry_at = {};
                    cap_send_wanted_.store(false, std::memory_order_release);
                    last_window = now;
                    last_abr = now;
                    abr_baseline_valid = false;
                    if (ports::log_debug_enabled()) {
                        last_stats_at = now;
                        stats_baseline_valid = false;
                    }
                }
            }
            if (!paused_now) {
                if (auto recovery = recovery_shared()) recovery->tick(steady_ms());
                {
                    // Serialize background wanted snapshot/try/superseded decision under
                    // pause_mutex_ with resume arm and Sent updates.
                    std::lock_guard<std::mutex> pause_lock(pause_mutex_);
                    uint64_t taken_resync_generation = 0;
                    if (keyframe_state_.take_background(keyframe_pending_sent_seq,
                                                        &taken_resync_generation))
                        keyframe_retry.note_taken(taken_resync_generation);
                    if (keyframe_retry.pending) {
                        if (keyframe_state_.superseded(keyframe_pending_sent_seq)) {
                            keyframe_retry.clear();
                            keyframe_retry_at = {};
                        } else {
                            application::VideoResyncState resync = {};
                            {
                                std::lock_guard<std::mutex> media_lock(media_mutex_);
                                resync = video_queue_.video_resync();
                            }
                            if (keyframe_retry.stale_for(resync.active, resync.generation)) {
                                // The keyframe that cleared this resync generation superseded
                                // its pending retry; do not send a stale request later.
                                keyframe_retry.clear();
                                keyframe_retry_at = {};
                            } else {
                                const auto result = try_request_keyframe_locked();
                                if (result == KeyframeRequestResult::Sent &&
                                    keyframe_retry.resync_generation != 0)
                                    media_resync_keyframe_requests_.fetch_add(
                                        1, std::memory_order_relaxed);
                                if (result == KeyframeRequestResult::Sent ||
                                    result == KeyframeRequestResult::Paused) {
                                    keyframe_retry.clear();
                                    keyframe_retry_at = {};
                                } else if (keyframe_state_.superseded(keyframe_pending_sent_seq)) {
                                    keyframe_retry.clear();
                                    keyframe_retry_at = {};
                                } else if (result == KeyframeRequestResult::RateLimited) {
                                    const int64_t retry_ms =
                                        last_keyframe_request_ms_.load() + kKeyframeMinIntervalMs;
                                    keyframe_retry_at = std::chrono::steady_clock::time_point(
                                        std::chrono::milliseconds(retry_ms));
                                    if (keyframe_retry_at <= now) keyframe_retry_at = now + 20ms;
                                } else {
                                    keyframe_retry_at = now + 20ms;
                                }
                            }
                        }
                    }
                }
                // Resync overflow keyframe requests run here instead of on the video feed worker
                // so a slow control/RTCP send cannot stall video inspection/feed.
                if (resync_wake) service_pending_resync_keyframe();
                const bool window_reset = pause_control_.window_reset_pending();
                const bool window_due = now - last_window >= 1s;
                const bool abr_due = adaptive_enabled ? (now - last_abr >= abr_interval) : window_due;
                const bool reapply = pause_control_.cap_reapply_pending();
                const bool cap_wanted = reapply || cap_send_wanted_.load(std::memory_order_acquire);
                if (window_reset || window_due || abr_due || cap_wanted) {
                    bool do_send_cap = false;
                    unsigned kbps_to_send = 0;
                    uint32_t send_pause_gen = 0;
                    bool media_allowed = false;
                    {
                        std::lock_guard<std::mutex> pause_lock(pause_mutex_);
                        media_allowed = pause_control_.media_allowed();
                        if (media_allowed) {
                            send_pause_gen = pause_control_.pause_generation();
                            bool cap_changed = false;
                            if (pause_control_.take_window_reset()) {
                                if (auto recovery = recovery_shared())
                                    (void)recovery->take_window_metrics(steady_ms());
                                last_window = std::chrono::steady_clock::now();
                                last_abr = last_window;
                                abr_baseline_valid = false;
                            } else {
                                WindowMetrics window{};
                                bool have_window = false;
                                auto recovery = recovery_shared();
                                if (window_due) {
                                    if (recovery) {
                                        window = recovery->take_window_metrics(steady_ms());
                                        have_window = true;
                                    }
                                    last_window = now;
                                }
                                if (abr_due) {
                                    const int64_t now_ms = steady_ms();
                                    if (recovery) {
                                        const RecoveryCounters cur = recovery->counters_snapshot();
                                        const uint64_t cur_bytes =
                                            video_bytes_.load(std::memory_order_relaxed);
                                        if (cur.packets > 0 || cur.rtx > 0) {
                                            if (!abr_baseline_valid) {
                                                prev_abr_counters = cur;
                                                prev_abr_video_bytes = cur_bytes;
                                                prev_abr_ms = now_ms;
                                                abr_baseline_valid = true;
                                            } else {
                                                const uint64_t dp = cur.packets >= prev_abr_counters.packets
                                                                        ? cur.packets - prev_abr_counters.packets
                                                                        : 0;
                                                const uint64_t dl = cur.lost >= prev_abr_counters.lost
                                                                        ? cur.lost - prev_abr_counters.lost
                                                                        : 0;
                                                const uint64_t dn = cur.nacks >= prev_abr_counters.nacks
                                                                        ? cur.nacks - prev_abr_counters.nacks
                                                                        : 0;
                                                const uint64_t db = cur_bytes >= prev_abr_video_bytes
                                                                        ? cur_bytes - prev_abr_video_bytes
                                                                        : 0;
                                                const int64_t dt_ms =
                                                    now_ms > prev_abr_ms ? now_ms - prev_abr_ms : 0;
                                                const unsigned rx_kbps =
                                                    dt_ms > 0
                                                        ? static_cast<unsigned>(std::min<uint64_t>(
                                                              1000000ull,
                                                              (db * 8ull) / static_cast<uint64_t>(dt_ms)))
                                                        : 0u;
                                                application::BitrateSample sample;
                                                sample.now_ms = now_ms;
                                                sample.rtt_ms = rtt_ms_.load(std::memory_order_acquire);
                                                sample.packets =
                                                    static_cast<uint32_t>(std::min<uint64_t>(dp, UINT32_MAX));
                                                sample.lost =
                                                    static_cast<uint32_t>(std::min<uint64_t>(dl, UINT32_MAX));
                                                sample.nacks =
                                                    static_cast<uint32_t>(std::min<uint64_t>(dn, UINT32_MAX));
                                                if (have_window) {
                                                    sample.max_gap_ms = window.max_gap_ms;
                                                    sample.p95_gap_ms = window.p95_gap_ms;
                                                }
                                                sample.received_kbps = rx_kbps;
                                                const application::BitrateDecision decision =
                                                    bitrate_controller_.update(sample);
                                                prev_abr_counters = cur;
                                                prev_abr_video_bytes = cur_bytes;
                                                prev_abr_ms = now_ms;
                                                if (decision.should_emit) {
                                                    bitrate_cap_kbps_.store(decision.target_kbps);
                                                    cap_reason_.store(options_.max_kbps ? CapReason::User
                                                                                        : CapReason::Auto);
                                                    cap_changed = true;
                                                    LOGI("stream",
                                                         "Adaptive REMB: %u -> %u kbit/s (rtt=%d ms, "
                                                         "base=%d ms, loss=%.1f%%)",
                                                         decision.previous_emitted_kbps,
                                                         decision.target_kbps, sample.rtt_ms,
                                                         decision.baseline_rtt_ms, decision.loss_pct);
                                                }
                                            }
                                        }
                                    }
                                    last_abr = now;
                                }
                            }
                            if (cap_wanted || cap_changed) {
                                kbps_to_send = bitrate_cap_kbps_.load();
                                if (kbps_to_send == 0) {
                                    cap_send_wanted_.store(false, std::memory_order_release);
                                    pause_control_.note_cap_sent();
                                    cap_retry_at = {};
                                } else {
                                    do_send_cap = true;
                                }
                            }
                        }
                    }
                    // Send RTCP REMB outside all mutexes so transportSend never blocks under lock.
                    if (do_send_cap) {
                        if (send_bitrate_cap(kbps_to_send, send_pause_gen)) {
                            if (pause_control_.pause_generation() == send_pause_gen) {
                                cap_send_wanted_.store(false, std::memory_order_release);
                                cap_retry_at = {};
                            }
                        } else if (pause_control_.pause_generation() == send_pause_gen) {
                            cap_send_wanted_.store(true, std::memory_order_release);
                            cap_retry_at = now + std::chrono::milliseconds(250);
                        }
                    } else if (!media_allowed) {
                        if (cap_wanted) cap_retry_at = now + std::chrono::milliseconds(250);
                        if (window_due) last_window = now;
                        if (abr_due) last_abr = now;
                    }
                }
                if (ports::log_debug_enabled()) {
                    if (!stats_baseline_valid) {
                        const StreamStats snap = stats();
                        last_stats_frames = snap.video_frames;
                        last_stats_bytes = snap.video_bytes;
                        last_stats_at = now;
                        stats_baseline_valid = true;
                    } else if (now - last_stats_at >= 1s) {
                        const StreamStats snap = stats();
                        const auto elapsed = now - last_stats_at;
                        const double dt = std::chrono::duration<double>(elapsed).count();
                        const uint64_t df = snap.video_frames >= last_stats_frames
                                                ? snap.video_frames - last_stats_frames
                                                : 0;
                        const uint64_t db = snap.video_bytes >= last_stats_bytes
                                                ? snap.video_bytes - last_stats_bytes
                                                : 0;
                        application::StreamDebugInterval iv;
                        const auto elapsed_ms =
                            std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
                        iv.window_ms = elapsed_ms <= 0
                                           ? 0
                                           : elapsed_ms > static_cast<int64_t>(UINT32_MAX)
                                                 ? UINT32_MAX
                                                 : static_cast<uint32_t>(elapsed_ms);
                        iv.fps_tenths =
                            dt > 0.0 ? static_cast<uint32_t>(std::min(6000.0, df / dt * 10.0 + 0.5)) : 0;
                        iv.kbps = dt > 0.0
                                      ? static_cast<uint32_t>(
                                            std::min(1000000.0, static_cast<double>(db) * 8.0 / dt / 1000.0 + 0.5))
                                      : 0;
                        last_stats_at = now;
                        last_stats_frames = snap.video_frames;
                        last_stats_bytes = snap.video_bytes;
                        LOGD("stats", "%s", application::format_stream_debug_stats(snap, iv).c_str());
                    }
                }
            }
        } catch (const std::exception &e) {
            LOGW("stream", "Background loop failed: %s", e.what());
            end(EndReason::ConnectionLost);
            break;
        }
    }
}

void Stream::keepalive_loop() {
    http::CancelScope cancel_scope([this] {
        return cancelled_.load(std::memory_order_acquire) || !running_.load(std::memory_order_acquire) ||
               ended_.load(std::memory_order_acquire);
    });
    auto last_keepalive = std::chrono::steady_clock::now();
    while (running_ && !ended_) {
        const auto keepalive_at = last_keepalive + std::chrono::seconds(keepalive_s_.load());
        auto wake_at = keepalive_at;
        if (ice_late_pending_.load(std::memory_order_acquire)) {
            const int64_t retry = ice_retry_after_ms_;
            if (retry <= 0) {
                wake_at = std::chrono::steady_clock::now();
            } else {
                const auto retry_at = std::chrono::steady_clock::time_point(std::chrono::milliseconds(retry));
                if (retry_at < wake_at) wake_at = retry_at;
            }
        }
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait_until(lock, wake_at, [this] {
                if (!running_ || ended_.load()) return true;
                if (!ice_late_pending_.load(std::memory_order_acquire)) return false;
                const int64_t retry = ice_retry_after_ms_;
                return retry <= 0 || steady_ms() >= retry;
            });
        }
        if (!running_ || ended_) break;
        const int64_t now_ms = steady_ms();
        if (ice_late_pending_.load(std::memory_order_acquire) &&
            (ice_retry_after_ms_ <= 0 || now_ms >= ice_retry_after_ms_)) {
            try {
                post_late_ice_candidates(now_ms);
            } catch (const std::exception &e) {
                if (!running_ || ended_) break;
                ++ice_late_attempts_;
                ice_retry_after_ms_ = now_ms + 1000;
                if (ice_late_attempts_ >= 3) {
                    ice_late_pending_.store(false, std::memory_order_release);
                    LOGW("webrtc", "Late ICE candidate update failed: %s; giving up after %d attempts", e.what(),
                         ice_late_attempts_);
                } else {
                    LOGW("webrtc", "Late ICE candidate update failed: %s; retrying", e.what());
                }
            }
        }
        if (std::chrono::steady_clock::now() < keepalive_at) continue;
        try {
            Response r = session_api("POST", endpoints::kKeepAlive, json::object());
            if (!running_ || ended_) break;
            LOGI("stream", "Keepalive -> %ld", r.status);
            if (keepalive_reports_session_ended(r.status, r.body)) {
                LOGW("stream", "Keepalive reports session ended (%ld)", r.status);
                end(EndReason::ConnectionLost);
                break;
            }
        } catch (const std::exception &e) {
            LOGW("stream", "Keepalive failed: %s", e.what());
            end(EndReason::ConnectionLost);
            break;
        }
        last_keepalive = std::chrono::steady_clock::now();
    }
}

void Stream::end(EndReason why) {
    EndReason none = EndReason::None;
    end_reason_.compare_exchange_strong(none, why);  // first reason wins
    bool first_end = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        first_end = !ended_.exchange(true);
    }
    cv_.notify_all();
    {
        std::lock_guard<std::mutex> lock(input_wake_mutex_);
    }
    input_wake_cv_.notify_all();
    if (first_end) notify_wake();
}

void Stream::stop(bool delete_session) {
    const bool active = running_.exchange(false);
    if (active) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
        }
        cv_.notify_all();
        {
            std::lock_guard<std::mutex> lock(input_wake_mutex_);
        }
        input_wake_cv_.notify_all();
    }
    // Stop and join the media workers before closing the peer connection so no callback can feed
    // the sink into destroyed state. This stop path intentionally waits for at most one in-flight
    // sink feed/packet per worker; set_background never waits on worker processing.
    stop_media_worker();
    stop_video_pipeline();
    if (audio_) audio_->setMediaHandler(nullptr);
    audio_handoff_.reset();
    if (video_) video_->setMediaHandler(nullptr);
    if (background_.joinable()) background_.join();
    if (input_thread_.joinable()) input_thread_.join();
    if (keepalive_thread_.joinable()) keepalive_thread_.join();
    // Detach and destroy libdatachannel handles while Stream's mutexes are still alive so
    // PeerConnection teardown cannot invoke onStateChange/data-channel lambdas during ~Stream().
    auto detach_channel = [](auto &ch) {
        if (!ch) return;
        try {
            ch->resetCallbacks();
        } catch (...) {
        }
        ch.reset();
    };
    if (pc_) {
        try {
            pc_->resetCallbacks();
            pc_->close();
        } catch (...) {
        }
    }
    detach_channel(chat_);
    detach_channel(control_);
    detach_channel(input_);
    detach_channel(message_);
    detach_channel(unreliable_input_);
    detach_channel(reliable_input_);
    detach_channel(audio_);
    detach_channel(video_);
    pc_.reset();
    if (active) {
        if (!session_path_.empty()) {
            SessionDeleteRequest request;
            request.url = resolve_session_url(base_, session_path_, transfer_uri_, "");
            GssvCloudHeaders gh = gssv_headers(false);
            request.headers = std::move(gh.headers);
            request.prefer_system_tls = gh.prefer_system_tls;
            if (gh.prefer_system_tls) request.fallback_headers = std::move(gh.native_headers);
            request.home = home_mode_;
            session_path_.clear();
            std::lock_guard<std::mutex> lock(mutex_);
            if (delete_session) {
                pending_session_delete_ = std::move(request);
                preserved_session_delete_.reset();
            } else {
                LOGI("stream", "Preserving remote %s session on local teardown (skipping DELETE)",
                     home_mode_ ? "Remote Play" : "Cloud");
                pending_session_delete_.reset();
                preserved_session_delete_ = std::move(request);
            }
        }
    }
    if (auth_pinned_) {
        auth_pinned_ = false;
        auth_.end_session();
    }
}

std::optional<SessionDeleteRequest> Stream::take_session_delete() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!pending_session_delete_) return std::nullopt;
    SessionDeleteRequest request = std::move(*pending_session_delete_);
    pending_session_delete_.reset();
    return request;
}

std::optional<SessionDeleteRequest> Stream::take_preserved_session_delete() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!preserved_session_delete_) return std::nullopt;
    SessionDeleteRequest request = std::move(*preserved_session_delete_);
    preserved_session_delete_.reset();
    return request;
}

}  // namespace xs
