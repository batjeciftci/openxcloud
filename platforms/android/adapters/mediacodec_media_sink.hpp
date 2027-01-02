// Android NDK AMediaCodec hardware H.264 decoder (API 21+), runtime-loaded AAudio (API 27+),
// and SDL2 AudioTrack/OpenSL ES PCM fallback.
#pragma once

#if defined(__ANDROID__)

#include <SDL2/SDL.h>
#include <media/NdkMediaCodec.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "feed_timing.hpp"
#include "adapters/android_aaudio_sink.hpp"
#include "adapters/mediacodec_media_sink_policy.hpp"
#include "ports/media_ports.hpp"

namespace xs::android {

class MediaCodecMediaSink : public ports::MediaSinkPort {
public:
    MediaCodecMediaSink(ports::AudioDecoderPort &audio, int api_level);
    ~MediaCodecMediaSink() override;

    MediaCodecMediaSink(const MediaCodecMediaSink &) = delete;
    MediaCodecMediaSink &operator=(const MediaCodecMediaSink &) = delete;

    void set_video_info(int width, int height, int fps) override;
    bool supports_video_resolution(int width, int height) const override;
    void set_audio_target_ms(int ms) override;
    void set_feed_epoch(uint64_t epoch) override;
    void set_background(bool bg) override;
    void set_display_area(int x, int y, int w, int h) override;
    void set_aspect_ratio(int mode) override;
    // Configures optional GLES 3.0 video upscaling (0=Off, 1=RCAS, 2=FSR 1.0, sharpness 0..100).
    void set_upscaling_config(int mode, int sharpness_pct);
    void set_video_upscaling(int mode, int sharpness_pct) override {
        set_upscaling_config(mode, sharpness_pct);
    }
    bool take_pip_failure() override;
    bool take_keyframe_request() override;
    bool failed() const override;
    uint64_t fed() const override;
    uint64_t errors() const override;
    uint64_t audio_feed_errors() const override;
    uint64_t audio_dropped() const override;
    uint64_t audio_decoded() const override;
    uint64_t audio_concealed() const override;
    uint64_t audio_decode_errors() const override;
    double audio_feed_rate() const override;
    std::pair<unsigned, unsigned> take_buffer_range() override;
    std::string video_backend() const override;
    void close() override;
    void set_wake_callback(std::function<void()> cb) override;
    bool video_flowing() const override;
    bool video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t rtp_ts,
                     uint64_t feed_epoch) override;
    bool audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts, uint64_t feed_epoch) override;
    void on_audio_device_removed(uint32_t device_id);
    FeedTimingStats video_feed_timing() const override;
    FeedTimingStats audio_feed_timing() const override;
    FeedTimingStats audio_buffer_query_timing() const override;

private:
    void on_surface_changed(bool ready, uint64_t generation);
    bool configure_decoder_locked(const H264Csd &csd);
    void stop_decoder_locked();
    void output_loop(AMediaCodec *codec);
    void handle_decoder_error_locked(const char *where);
    bool ensure_audio_open_locked();
    void close_audio_locked();
    void record_audio_buffer_bytes(uint32_t bytes);
    void notify_wake();

    ports::AudioDecoderPort &audio_;
    int api_level_ = 21;

    mutable std::mutex policy_mutex_;
    MediaCodecSinkPolicy policy_;

    std::mutex codec_mutex_;
    AMediaCodec *codec_ = nullptr;
    uint64_t configured_surface_gen_ = 0;
    std::thread output_thread_;
    // Mirrors policy_.background() so the feed thread, holding codec_mutex_, can abort promptly.
    std::atomic<bool> background_{false};
    std::atomic<bool> stop_output_{false};
    std::atomic<bool> output_error_{false};
    int video_width_ = 1920;
    int video_height_ = 1080;
    int video_fps_ = 60;

    std::mutex audio_mutex_;
    AndroidAAudioSink aaudio_;
    SDL_AudioDeviceID audio_dev_ = 0;
    // Device stays paused until the prefill threshold is queued; fade next block after any gap.
    bool audio_paused_ = true;
    bool audio_fade_pending_ = true;
    bool audio_subsystem_init_ = false;
    uint32_t audio_device_buffer_bytes_ = 0;  // SDL_AudioSpec.size of the open device
    std::vector<int16_t> audio_fade_buf_;     // reusable fade-in scratch (guarded by audio_mutex_)
    std::atomic<int> audio_target_ms_{40};
    std::atomic<uint64_t> audio_feed_errors_{0};
    std::atomic<uint64_t> audio_dropped_{0};
    std::atomic<uint64_t> audio_fed_samples_{0};
    std::atomic<int64_t> audio_start_us_{0};

    std::atomic<bool> failed_{false};
    std::atomic<bool> pip_failed_{false};
    std::atomic<bool> video_flowing_{false};

    std::mutex wake_mutex_;
    std::function<void()> wake_;

    mutable std::mutex buffer_range_mutex_;
    unsigned buffer_min_bytes_ = ~0u;
    unsigned buffer_max_bytes_ = 0u;

    FeedTimingCounter video_feed_timing_;
    FeedTimingCounter audio_feed_timing_;
    FeedTimingCounter audio_buffer_query_timing_;
};

}  // namespace xs::android

#endif  // defined(__ANDROID__)
