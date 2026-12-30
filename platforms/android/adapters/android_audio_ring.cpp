#include "adapters/android_audio_ring.hpp"

#include <algorithm>
#include <cstring>

#include "adapters/mediacodec_media_sink_policy.hpp"

namespace xs::android {

void SpscAudioRing::reset(uint32_t initial_pos) {
    write_pos_.store(initial_pos, std::memory_order_relaxed);
    read_pos_.store(initial_pos, std::memory_order_relaxed);
    trim_target_frames_.store(0u, std::memory_order_relaxed);
}

uint32_t SpscAudioRing::producer_available() const {
    const uint32_t w = write_pos_.load(std::memory_order_relaxed);
    const uint32_t r = read_pos_.load(std::memory_order_acquire);
    return w - r;
}

uint32_t SpscAudioRing::producer_free() const {
    const uint32_t used = producer_available();
    return used < kRingCapacityFrames ? (kRingCapacityFrames - used) : 0u;
}

uint32_t SpscAudioRing::consumer_available() const {
    const uint32_t r = read_pos_.load(std::memory_order_relaxed);
    const uint32_t w = write_pos_.load(std::memory_order_acquire);
    return w - r;
}

uint32_t SpscAudioRing::push(const int16_t *pcm, uint32_t frames) {
    if (!pcm || frames == 0) return 0u;
    const uint32_t w = write_pos_.load(std::memory_order_relaxed);
    const uint32_t r = read_pos_.load(std::memory_order_acquire);
    const uint32_t used = w - r;
    const uint32_t free_frames = used < kRingCapacityFrames ? (kRingCapacityFrames - used) : 0u;
    const uint32_t to_write = std::min(frames, free_frames);
    if (to_write == 0) return 0u;

    const uint32_t idx = w & kMask;
    const uint32_t first = std::min(to_write, kRingCapacityFrames - idx);
    std::memcpy(buffer_.data() + static_cast<size_t>(idx) * kChannels, pcm,
                static_cast<size_t>(first) * kChannels * sizeof(int16_t));
    const uint32_t second = to_write - first;
    if (second > 0) {
        std::memcpy(buffer_.data(), pcm + static_cast<size_t>(first) * kChannels,
                    static_cast<size_t>(second) * kChannels * sizeof(int16_t));
    }
    write_pos_.store(w + to_write, std::memory_order_release);
    return to_write;
}

uint32_t SpscAudioRing::pop(int16_t *out, uint32_t frames) {
    if (!out || frames == 0) return 0u;
    const uint32_t r = read_pos_.load(std::memory_order_relaxed);
    const uint32_t w = write_pos_.load(std::memory_order_acquire);
    const uint32_t avail = w - r;
    const uint32_t to_read = std::min(frames, avail);
    if (to_read == 0) return 0u;

    const uint32_t idx = r & kMask;
    const uint32_t first = std::min(to_read, kRingCapacityFrames - idx);
    std::memcpy(out, buffer_.data() + static_cast<size_t>(idx) * kChannels,
                static_cast<size_t>(first) * kChannels * sizeof(int16_t));
    const uint32_t second = to_read - first;
    if (second > 0) {
        std::memcpy(out + static_cast<size_t>(first) * kChannels, buffer_.data(),
                    static_cast<size_t>(second) * kChannels * sizeof(int16_t));
    }
    read_pos_.store(r + to_read, std::memory_order_release);
    return to_read;
}

void SpscAudioRing::request_trim_to(uint32_t target_frames) {
    const uint32_t clamped = std::clamp(target_frames, 1u, kRingCapacityFrames);
    trim_target_frames_.store(clamped, std::memory_order_release);
}

uint32_t SpscAudioRing::consume_trim_request() {
    const uint32_t target = trim_target_frames_.exchange(0u, std::memory_order_acq_rel);
    if (target == 0) return 0u;
    const uint32_t r = read_pos_.load(std::memory_order_relaxed);
    const uint32_t w = write_pos_.load(std::memory_order_acquire);
    const uint32_t avail = w - r;
    if (avail <= target) return 0u;
    const uint32_t skipped = avail - target;
    read_pos_.store(r + skipped, std::memory_order_release);
    return skipped;
}

AudioCallbackThresholds audio_callback_thresholds(int target_ms) {
    const int clamped_ms = clamp_audio_target_ms(target_ms);
    const uint32_t fpm = SpscAudioRing::kFramesPerMs;
    const uint32_t cap_ceiling = SpscAudioRing::kRingCapacityFrames - (20u * fpm);

    AudioCallbackThresholds th;
    th.target_frames = static_cast<uint32_t>(clamped_ms) * fpm;
    th.prefill_frames = static_cast<uint32_t>(std::clamp(clamped_ms, 20, 100)) * fpm;
    th.drift_low_frames = static_cast<uint32_t>(clamped_ms + 20) * fpm;
    th.drift_high_frames = static_cast<uint32_t>(clamped_ms + 80) * fpm;
    th.drop_frames = static_cast<uint32_t>(clamped_ms + 100) * fpm;
    const uint32_t raw_clear = static_cast<uint32_t>(std::max(clamped_ms + 180, 260)) * fpm;
    th.clear_backlog_frames = std::min(raw_clear, cap_ceiling);
    return th;
}

AudioCallbackEngine::AudioCallbackEngine() {
    // Pre-reserve 60 ms stereo scratch so drift-shedding never allocates during streaming.
    producer_scratch_.reserve(static_cast<size_t>(kFramesPerMs * 60u) * kChannels);
    reset();
}

void AudioCallbackEngine::reset(uint32_t initial_ring_pos) {
    ring_.reset(initial_ring_pos);
    prefill_ready_.store(false, std::memory_order_relaxed);
    underrun_count_.store(0u, std::memory_order_relaxed);
    trimmed_frames_.store(0u, std::memory_order_relaxed);
    last_frame_[0] = 0;
    last_frame_[1] = 0;
    fade_out_start_[0] = 0;
    fade_out_start_[1] = 0;
    fade_out_remaining_ = 0;
    fade_in_origin_[0] = 0;
    fade_in_origin_[1] = 0;
    fade_in_pos_ = 0;
}

AudioPushResult AudioCallbackEngine::push_pcm(const int16_t *pcm, int frames, int target_ms) {
    AudioPushResult res;
    if (!pcm || frames <= 0) return res;

    const AudioCallbackThresholds th = audio_callback_thresholds(target_ms);
    const uint32_t queued = ring_.producer_available();
    res.queued_frames_before = queued;

    const uint32_t in_frames = static_cast<uint32_t>(frames);

    if (queued > th.clear_backlog_frames) {
        // Signal the real-time consumer to skip oldest frames down to target without pausing.
        ring_.request_trim_to(th.target_frames);
        res.trimmed = true;
        const uint32_t pushed = ring_.push(pcm, in_frames);
        res.frames_pushed = pushed;
        res.frames_dropped = in_frames - pushed;
    } else if (queued > th.drop_frames) {
        res.frames_dropped = in_frames;
        res.queued_frames_after = queued;
        res.prefill_ready = prefill_ready_.load(std::memory_order_relaxed);
        return res;
    } else if (prefill_ready_.load(std::memory_order_relaxed) && queued >= th.drift_low_frames &&
               frames >= 64) {
        const int min_shed = std::max(1, frames / 64);
        const int max_shed = std::max(min_shed, frames / 32);
        const uint32_t span =
            th.drift_high_frames > th.drift_low_frames ? (th.drift_high_frames - th.drift_low_frames) : 1u;
        const uint32_t excess = std::min(queued - th.drift_low_frames, span);
        const int shed = min_shed + static_cast<int>((static_cast<uint64_t>(max_shed - min_shed) * excess) / span);
        const int clamped_shed = std::clamp(shed, min_shed, std::min(max_shed, frames - 1));
        const int target_out = frames - clamped_shed;

        const size_t needed = static_cast<size_t>(target_out) * kChannels;
        if (producer_scratch_.size() < needed) producer_scratch_.resize(needed);
        const int decimated =
            decimate_pcm_linear(pcm, frames, static_cast<int>(kChannels), target_out, producer_scratch_.data());
        const uint32_t dec_u = static_cast<uint32_t>(std::max(0, decimated));
        const uint32_t pushed = ring_.push(producer_scratch_.data(), dec_u);
        res.frames_pushed = pushed;
        res.frames_dropped = dec_u - pushed;
        res.shed = true;
    } else {
        const uint32_t pushed = ring_.push(pcm, in_frames);
        res.frames_pushed = pushed;
        res.frames_dropped = in_frames - pushed;
    }

    res.queued_frames_after = ring_.producer_available();
    if (!prefill_ready_.load(std::memory_order_relaxed) && res.queued_frames_after >= th.prefill_frames) {
        prefill_ready_.store(true, std::memory_order_release);
    }
    res.prefill_ready = prefill_ready_.load(std::memory_order_relaxed);
    return res;
}

void AudioCallbackEngine::render_callback(int16_t *out, int32_t num_frames) {
    if (!out || num_frames <= 0) return;

    const uint32_t want = static_cast<uint32_t>(num_frames);

    // Consume any producer-requested backlog trim on the consumer thread to keep strict SPSC ownership.
    const uint32_t skipped = ring_.consume_trim_request();
    if (skipped > 0) {
        trimmed_frames_.fetch_add(skipped, std::memory_order_relaxed);
        fade_out_remaining_ = 0;
        fade_in_origin_[0] = last_frame_[0];
        fade_in_origin_[1] = last_frame_[1];
        fade_in_pos_ = 0;
    }

    if (!prefill_ready_.load(std::memory_order_acquire)) {
        std::memset(out, 0, static_cast<size_t>(want) * kChannels * sizeof(int16_t));
        last_frame_[0] = 0;
        last_frame_[1] = 0;
        fade_out_remaining_ = 0;
        fade_in_origin_[0] = 0;
        fade_in_origin_[1] = 0;
        fade_in_pos_ = 0;
        return;
    }

    const uint32_t got = ring_.pop(out, want);

    if (got > 0) {
        if (fade_out_remaining_ > 0) {
            fade_out_remaining_ = 0;
            fade_in_origin_[0] = last_frame_[0];
            fade_in_origin_[1] = last_frame_[1];
            fade_in_pos_ = 0;
        }
        if (fade_in_pos_ < kFadeFrames) {
            uint32_t i = 0;
            while (i < got && fade_in_pos_ < kFadeFrames) {
                const int32_t w_new = static_cast<int32_t>(fade_in_pos_);
                const int32_t w_old = static_cast<int32_t>(kFadeFrames - fade_in_pos_);
                const size_t base = static_cast<size_t>(i) * kChannels;
                for (uint32_t c = 0; c < kChannels; ++c) {
                    const int32_t s = out[base + c];
                    const int32_t blended =
                        (static_cast<int32_t>(fade_in_origin_[c]) * w_old + s * w_new) /
                        static_cast<int32_t>(kFadeFrames);
                    out[base + c] = static_cast<int16_t>(blended);
                }
                ++fade_in_pos_;
                ++i;
            }
        }
        const size_t last_base = static_cast<size_t>(got - 1u) * kChannels;
        last_frame_[0] = out[last_base];
        last_frame_[1] = out[last_base + 1u];
    }

    if (got < want) {
        underrun_count_.fetch_add(1u, std::memory_order_relaxed);
        if (fade_out_remaining_ == 0 && (last_frame_[0] != 0 || last_frame_[1] != 0)) {
            fade_out_start_[0] = last_frame_[0];
            fade_out_start_[1] = last_frame_[1];
            fade_out_remaining_ = kFadeFrames;
        }

        uint32_t idx = got;
        while (idx < want && fade_out_remaining_ > 0) {
            --fade_out_remaining_;
            const int32_t scale = static_cast<int32_t>(fade_out_remaining_);
            const size_t base = static_cast<size_t>(idx) * kChannels;
            for (uint32_t c = 0; c < kChannels; ++c) {
                const int16_t v = static_cast<int16_t>(
                    (static_cast<int32_t>(fade_out_start_[c]) * scale) /
                    static_cast<int32_t>(kFadeFrames));
                out[base + c] = v;
                last_frame_[c] = v;
            }
            ++idx;
        }

        if (idx < want) {
            const uint32_t zeros = want - idx;
            std::memset(out + static_cast<size_t>(idx) * kChannels, 0,
                        static_cast<size_t>(zeros) * kChannels * sizeof(int16_t));
            last_frame_[0] = 0;
            last_frame_[1] = 0;
        }

        if (fade_out_remaining_ == 0) {
            fade_in_origin_[0] = 0;
            fade_in_origin_[1] = 0;
            fade_in_pos_ = 0;
        }
    }
}

void BurstLatencyTuner::reset() {
    burst_frames_ = 192;
    capacity_frames_ = 768;
    current_buffer_frames_ = 384;
    max_buffer_frames_ = 768;
    last_xrun_count_ = 0;
    last_bump_ms_ = 0;
    has_bumped_ = false;
}

int32_t BurstLatencyTuner::configure(int32_t raw_burst_frames, int32_t capacity_frames,
                                     int32_t initial_xruns, int64_t now_ms) {
    burst_frames_ = std::clamp(raw_burst_frames, kMinBurstFrames, kMaxBurstFrames);
    capacity_frames_ =
        capacity_frames > 0 ? capacity_frames : (burst_frames_ * kMaxBursts);
    current_buffer_frames_ = std::min(capacity_frames_, burst_frames_ * kInitialBursts);
    max_buffer_frames_ = std::min(capacity_frames_, burst_frames_ * kMaxBursts);
    last_xrun_count_ = std::max<int32_t>(0, initial_xruns);
    last_bump_ms_ = now_ms;
    has_bumped_ = false;
    return current_buffer_frames_;
}

void BurstLatencyTuner::note_actual_buffer_size(int32_t actual_frames) {
    if (actual_frames > 0) {
        current_buffer_frames_ = std::min(actual_frames, capacity_frames_);
    }
}

int32_t BurstLatencyTuner::on_xrun_sample(int32_t xrun_count, int64_t now_ms) {
    if (xrun_count < 0 || xrun_count <= last_xrun_count_) return 0;
    if (current_buffer_frames_ >= max_buffer_frames_) {
        last_xrun_count_ = xrun_count;
        return 0;
    }
    if (has_bumped_) {
        const int64_t elapsed = now_ms >= last_bump_ms_ ? (now_ms - last_bump_ms_) : 0;
        if (elapsed < kCooldownMs) return 0;
    }
    last_xrun_count_ = xrun_count;
    const int32_t next = std::min(max_buffer_frames_, current_buffer_frames_ + burst_frames_);
    if (next <= current_buffer_frames_) return 0;
    current_buffer_frames_ = next;
    last_bump_ms_ = now_ms;
    has_bumped_ = true;
    return current_buffer_frames_;
}

void AAudioRecoveryPolicy::reset() {
    consecutive_failures_ = 0;
    backoff_active_ = false;
    next_attempt_ms_ = 0;
    has_open_time_ = false;
    last_open_ms_ = 0;
    fallback_latched_ = false;
}

void AAudioRecoveryPolicy::on_background_close() {
    backoff_active_ = false;
    next_attempt_ms_ = 0;
    has_open_time_ = false;
    last_open_ms_ = 0;
    if (!fallback_latched_) {
        consecutive_failures_ = 0;
    }
}

void AAudioRecoveryPolicy::on_open_success(int64_t now_ms) {
    backoff_active_ = false;
    next_attempt_ms_ = 0;
    has_open_time_ = true;
    last_open_ms_ = now_ms;
}

void AAudioRecoveryPolicy::on_stable_playback(int64_t now_ms) {
    if (fallback_latched_ || consecutive_failures_ == 0 || !has_open_time_) return;
    if (now_ms >= last_open_ms_ && (now_ms - last_open_ms_) >= kStableResetMs) {
        consecutive_failures_ = 0;
    }
}

bool AAudioRecoveryPolicy::on_open_failure(int64_t now_ms) { return record_failure(now_ms); }

bool AAudioRecoveryPolicy::on_disconnect(int64_t now_ms) {
    has_open_time_ = false;
    return record_failure(now_ms);
}

void AAudioRecoveryPolicy::latch_fallback() {
    fallback_latched_ = true;
    backoff_active_ = false;
    next_attempt_ms_ = 0;
}

bool AAudioRecoveryPolicy::can_attempt_open(int64_t now_ms) const {
    if (fallback_latched_) return false;
    if (backoff_active_ && now_ms < next_attempt_ms_) return false;
    return true;
}

bool AAudioRecoveryPolicy::record_failure(int64_t now_ms) {
    if (fallback_latched_) return false;
    ++consecutive_failures_;
    if (consecutive_failures_ >= kMaxReopenAttempts) {
        latch_fallback();
        return false;
    }
    backoff_active_ = true;
    next_attempt_ms_ = now_ms + kReopenBackoffMs;
    return true;
}

}  // namespace xs::android
