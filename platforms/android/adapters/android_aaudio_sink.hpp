// Runtime-loaded Android AAudio low-latency callback sink (API 27+, minSdk 21 safe).
// Loads libaaudio.so exclusively via dlopen/dlsym so libmain.so never carries DT_NEEDED libaaudio.so.
#pragma once

#if defined(__ANDROID__)

#include <aaudio/AAudio.h>

#include <atomic>
#include <cstdint>
#include <memory>

#include "feed_timing.hpp"
#include "adapters/android_audio_ring.hpp"

namespace xs::android {

struct AAudioPushOutcome {
    enum class Status : uint8_t {
        Pushed,
        BackoffSkip,
        FallbackToSdl,
        Error,
    };

    Status status = Status::FallbackToSdl;
    uint32_t frames_pushed = 0;
    uint32_t frames_dropped = 0;
    uint32_t total_queued_bytes = 0;
    bool has_buffer_sample = false;
};

// Thin NDK wrapper around AudioCallbackEngine. All public methods are serialized externally
// by MediaCodecMediaSink::audio_mutex_; AAudio's data/error callbacks never lock any mutex.
class AndroidAAudioSink {
public:
    static constexpr int kMinApiLevel = 27;
    static constexpr int64_t kXRunPollIntervalMs = 100;

    explicit AndroidAAudioSink(int api_level);
    ~AndroidAAudioSink();

    AndroidAAudioSink(const AndroidAAudioSink &) = delete;
    AndroidAAudioSink &operator=(const AndroidAAudioSink &) = delete;

    bool eligible() const;
    bool is_open() const { return stream_ != nullptr; }
    bool fallback_latched() const { return recovery_.fallback_latched(); }

    AAudioPushOutcome push_pcm(const int16_t *pcm, int frames_per_channel, int target_ms,
                               int64_t now_ms, FeedTimingCounter *buffer_query_timing = nullptr);

    // Stop and close AAudio on background without consuming recovery retries.
    void on_background();

    // Stop and close active stream and reset ring (e.g. post-resume audio reset).
    void reset_stream();

    // Full session close: always stops/closes AAudio before resetting ring and recovery state.
    void close();

    uint32_t underrun_count() const;

private:
    bool open_stream(int64_t now_ms);
    void stop_and_close_stream();
    void clear_stream_state();
    void poll_xrun_tuning(int64_t now_ms, FeedTimingCounter *buffer_query_timing);

    static aaudio_data_callback_result_t data_callback(AAudioStream *stream, void *user_data,
                                                       void *audio_data, int32_t num_frames);
    static void error_callback(AAudioStream *stream, void *user_data, aaudio_result_t error);

    int api_level_ = 21;
    bool api_unavailable_ = false;

    std::unique_ptr<AudioCallbackEngine> engine_;
    AAudioStream *stream_ = nullptr;

    BurstLatencyTuner tuner_;
    AAudioRecoveryPolicy recovery_;
    int32_t device_buffer_frames_ = 0;
    int64_t last_xrun_poll_ms_ = 0;

    std::atomic<bool> disconnect_pending_{false};
    std::atomic<int32_t> pending_error_{0};
};

}  // namespace xs::android

#endif  // defined(__ANDROID__)
