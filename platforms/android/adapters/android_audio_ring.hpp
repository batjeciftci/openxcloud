// Pure host-testable SPSC audio ring, real-time callback engine, burst latency tuner,
// and disconnect recovery policy for Android AAudio low-latency playback.
// Zero Android/NDK/SDL2 headers; zero 64-bit atomics; zero TLS storage.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace xs::android {

// Lock-free single-producer, single-consumer stereo int16 PCM ring buffer.
// Strict ownership: only the producer writes write_pos_; producer sets trim_target_frames_
// and consumer atomically consumes/clears it; only the consumer writes read_pos_.
// All indices use 32-bit unsigned modular arithmetic.
class SpscAudioRing {
public:
    static constexpr uint32_t kSampleRate = 48000;
    static constexpr uint32_t kChannels = 2;
    static constexpr uint32_t kFramesPerMs = 48;
    // Power-of-two capacity: 16384 stereo frames (~341.3 ms at 48 kHz = 64 KiB).
    static constexpr uint32_t kRingCapacityFrames = 16384;
    static constexpr uint32_t kMask = kRingCapacityFrames - 1;

    static_assert((kRingCapacityFrames & (kRingCapacityFrames - 1)) == 0,
                  "kRingCapacityFrames must be a power of two");

    SpscAudioRing() = default;

    SpscAudioRing(const SpscAudioRing &) = delete;
    SpscAudioRing &operator=(const SpscAudioRing &) = delete;

    // Reset ring positions. Must only be called when the consumer callback is stopped.
    void reset(uint32_t initial_pos = 0);

    // Producer-side occupancy and free space (frames).
    uint32_t producer_available() const;
    uint32_t producer_free() const;

    // Consumer-side occupancy (frames).
    uint32_t consumer_available() const;

    // Producer-only: copy up to frames stereo frames into the ring. Returns frames written.
    uint32_t push(const int16_t *pcm, uint32_t frames);

    // Consumer-only: copy up to frames stereo frames out of the ring. Returns frames read.
    uint32_t pop(int16_t *out, uint32_t frames);

    // Producer-only: request consumer to skip oldest frames down to target_frames.
    void request_trim_to(uint32_t target_frames);

    // Consumer-only: apply any pending trim request by advancing read_pos_. Returns frames skipped.
    uint32_t consume_trim_request();

private:
    alignas(64) std::atomic<uint32_t> write_pos_{0};
    alignas(64) std::atomic<uint32_t> read_pos_{0};
    alignas(64) std::atomic<uint32_t> trim_target_frames_{0};
    std::array<int16_t, kRingCapacityFrames * kChannels> buffer_{};
};

struct AudioCallbackThresholds {
    uint32_t target_frames = 0;
    uint32_t prefill_frames = 0;
    uint32_t drift_low_frames = 0;
    uint32_t drift_high_frames = 0;
    uint32_t drop_frames = 0;
    uint32_t clear_backlog_frames = 0;
};

struct AudioPushResult {
    uint32_t frames_pushed = 0;
    uint32_t frames_dropped = 0;
    uint32_t queued_frames_before = 0;
    uint32_t queued_frames_after = 0;
    bool shed = false;
    bool trimmed = false;
    bool prefill_ready = false;
};

AudioCallbackThresholds audio_callback_thresholds(int target_ms);

// Producer + real-time consumer controller wrapping SpscAudioRing.
// render_callback() is strictly real-time safe: zero locks, allocations, logging, or I/O.
class AudioCallbackEngine {
public:
    static constexpr uint32_t kSampleRate = SpscAudioRing::kSampleRate;
    static constexpr uint32_t kChannels = SpscAudioRing::kChannels;
    static constexpr uint32_t kFramesPerMs = SpscAudioRing::kFramesPerMs;
    static constexpr uint32_t kFadeFrames = 144;  // 3 ms linear ramp at 48 kHz

    AudioCallbackEngine();

    AudioCallbackEngine(const AudioCallbackEngine &) = delete;
    AudioCallbackEngine &operator=(const AudioCallbackEngine &) = delete;

    // Reset ring and consumer ramp state. Must only be called when consumer callback is stopped.
    void reset(uint32_t initial_ring_pos = 0);

    // Producer path: drift-sheds, drops, requests non-pausing trims, and arms prefill_ready_.
    AudioPushResult push_pcm(const int16_t *pcm, int frames, int target_ms);

    // Real-time consumer callback path: strictly lock-free, allocation-free, click-free.
    void render_callback(int16_t *out, int32_t num_frames);

    uint32_t queued_frames() const { return ring_.producer_available(); }
    bool prefill_ready() const { return prefill_ready_.load(std::memory_order_acquire); }
    uint32_t underrun_count() const { return underrun_count_.load(std::memory_order_relaxed); }
    uint32_t take_trimmed_frames() { return trimmed_frames_.exchange(0u, std::memory_order_relaxed); }

private:
    SpscAudioRing ring_;
    std::vector<int16_t> producer_scratch_;

    alignas(64) std::atomic<bool> prefill_ready_{false};
    alignas(64) std::atomic<uint32_t> underrun_count_{0};
    alignas(64) std::atomic<uint32_t> trimmed_frames_{0};

    // Consumer-thread-only ramp state (never touched by producer while running).
    int16_t last_frame_[kChannels]{0, 0};
    int16_t fade_out_start_[kChannels]{0, 0};
    uint32_t fade_out_remaining_ = 0;
    int16_t fade_in_origin_[kChannels]{0, 0};
    uint32_t fade_in_pos_ = 0;
};

// Dynamic AAudio device buffer tuner (2*burst initial, +1*burst per XRun up to 4*burst,
// capped at buffer capacity, with 500 ms cooldown between bumps).
class BurstLatencyTuner {
public:
    static constexpr int32_t kMinBurstFrames = 48;
    static constexpr int32_t kMaxBurstFrames = 2048;
    static constexpr int32_t kInitialBursts = 2;
    static constexpr int32_t kMaxBursts = 4;
    static constexpr int64_t kCooldownMs = 500;

    void reset();

    // Configure from stream properties; returns initial target buffer size in frames.
    int32_t configure(int32_t raw_burst_frames, int32_t capacity_frames, int32_t initial_xruns = 0,
                      int64_t now_ms = 0);

    // Record the actual buffer size returned by AAudioStream_setBufferSizeInFrames().
    void note_actual_buffer_size(int32_t actual_frames);

    // Evaluate a new XRun count sample. Returns new target buffer size (> 0) if a bump
    // should be applied, or 0 if no change is needed.
    int32_t on_xrun_sample(int32_t xrun_count, int64_t now_ms);

    int32_t burst_frames() const { return burst_frames_; }
    int32_t capacity_frames() const { return capacity_frames_; }
    int32_t current_buffer_frames() const { return current_buffer_frames_; }
    int32_t max_buffer_frames() const { return max_buffer_frames_; }
    int32_t last_xrun_count() const { return last_xrun_count_; }

private:
    int32_t burst_frames_ = 192;
    int32_t capacity_frames_ = 768;
    int32_t current_buffer_frames_ = 384;
    int32_t max_buffer_frames_ = 768;
    int32_t last_xrun_count_ = 0;
    int64_t last_bump_ms_ = 0;
    bool has_bumped_ = false;
};

// Bounded reopen state machine for AAUDIO_ERROR_DISCONNECTED and open failures.
// Allows up to 3 reopen attempts with 150 ms backoff before latching permanent SDL2 fallback
// for the remainder of the session. Clean background close resets transient state.
class AAudioRecoveryPolicy {
public:
    static constexpr int kMaxReopenAttempts = 3;
    static constexpr int64_t kReopenBackoffMs = 150;
    static constexpr int64_t kStableResetMs = 2000;

    void reset();

    // Clean background close: resets transient retry/backoff state without counting as failure,
    // while preserving an already-latched permanent SDL2 fallback.
    void on_background_close();

    void on_open_success(int64_t now_ms);
    void on_stable_playback(int64_t now_ms);

    // Record an open failure or stream disconnect. Returns true if reopen may be retried after
    // backoff, or false once fallback to SDL2 is permanently latched.
    bool on_open_failure(int64_t now_ms);
    bool on_disconnect(int64_t now_ms);

    // Permanently latch fallback to SDL2 (e.g. missing libaaudio.so or unsupported format).
    void latch_fallback();

    bool can_attempt_open(int64_t now_ms) const;
    bool fallback_latched() const { return fallback_latched_; }
    int consecutive_failures() const { return consecutive_failures_; }

private:
    bool record_failure(int64_t now_ms);

    int consecutive_failures_ = 0;
    bool backoff_active_ = false;
    int64_t next_attempt_ms_ = 0;
    bool has_open_time_ = false;
    int64_t last_open_ms_ = 0;
    bool fallback_latched_ = false;
};

}  // namespace xs::android
