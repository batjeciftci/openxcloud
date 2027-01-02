// Linux Desktop MediaSinkPort: FFmpeg HW/SW H.264 decoder + SDL2 streaming texture underlay +
// Opus -> low-latency SDL2 audio callback sink with lock-free SPSC ring and click-free ramps.
#pragma once

#include <SDL2/SDL.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

#include "adapters/desktop_media_sink_policy.hpp"
#include "adapters/ffmpeg_video_decoder.hpp"
#include "ports/media_ports.hpp"
#include "feed_timing.hpp"

namespace xs::desktop {

class DesktopMediaSink : public ports::MediaSinkPort {
public:
    explicit DesktopMediaSink(ports::AudioDecoderPort &audio_decoder);
    ~DesktopMediaSink() override;

    DesktopMediaSink(const DesktopMediaSink &) = delete;
    DesktopMediaSink &operator=(const DesktopMediaSink &) = delete;

    // MediaSink interface (called on WebRTC media worker threads).
    void set_feed_epoch(uint64_t epoch) override;
    bool video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t rtp_ts,
                     uint64_t feed_epoch) override;
    bool audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts,
                      uint64_t feed_epoch) override;
    bool video_flowing() const override { return video_flowing_.load(std::memory_order_acquire); }
    bool take_keyframe_request() override;
    FeedTimingStats video_feed_timing() const override { return video_timing_.snapshot(); }
    FeedTimingStats audio_feed_timing() const override { return audio_timing_.snapshot(); }
    FeedTimingStats audio_buffer_query_timing() const override { return {}; }

    // MediaSinkPort controls (called on UI/shell thread).
    void set_video_info(int width, int height, int fps) override;
    bool supports_video_resolution(int width, int height) const override;
    void set_audio_target_ms(int ms) override;
    void set_background(bool bg) override;
    void set_display_area(int x, int y, int w, int h) override;
    void set_aspect_ratio(int mode) override;
    void set_video_upscaling(int mode, int sharpness_pct) override;
    bool take_pip_failure() override { return false; }
    bool failed() const override { return failed_.load(std::memory_order_acquire); }
    uint64_t fed() const override;
    uint64_t errors() const override;
    uint64_t audio_feed_errors() const override {
        return audio_feed_errors_.load(std::memory_order_acquire);
    }
    uint64_t audio_dropped() const override {
        return audio_dropped_.load(std::memory_order_acquire);
    }
    uint64_t audio_decoded() const override { return audio_.decoded(); }
    uint64_t audio_concealed() const override { return audio_.concealed(); }
    uint64_t audio_decode_errors() const override { return audio_.errors(); }
    double audio_feed_rate() const override;
    std::pair<unsigned, unsigned> take_buffer_range() override;
    std::string video_backend() const override;
    void close() override;
    void set_wake_callback(std::function<void()> cb) override;

    // Desktop-specific main-thread rendering & lifecycle hooks.
    void set_frame_ready_callback(std::function<void()> cb);
    void render_video(SDL_Renderer *renderer, const SDL_Rect *dst);
    void reset_render_resources();
    void release_idle_video_frame();
    void on_audio_device_removed(uint32_t device_id);

private:
    static void SDLCALL sdl_audio_callback(void *userdata, Uint8 *stream, int len);
    bool ensure_audio_open_locked();
    void close_audio_locked();
    void notify_wake();
    void notify_frame_ready();

    ports::AudioDecoderPort &audio_;
    FfmpegVideoDecoder decoder_;

    // Lock ordering: video_mutex_ -> policy_mutex_;
    // audio_mutex_ -> SDL audio device lock / policy_mutex_ / buffer_range_mutex_
    // (sdl_audio_callback never locks any mutex).
    // wake_mutex_ and frame_ready_mutex_ are leaf locks; callbacks always fire outside all locks.
    mutable std::mutex policy_mutex_;
    DesktopMediaSinkPolicy policy_;

    std::mutex video_mutex_;
    std::mutex audio_mutex_;
    SDL_AudioDeviceID audio_dev_ = 0;
    uint32_t audio_device_buffer_bytes_ = 0;
    DesktopAudioEngine audio_engine_;

    std::mutex buffer_range_mutex_;
    unsigned buf_min_bytes_ = 0;
    unsigned buf_max_bytes_ = 0;
    bool buf_have_sample_ = false;

    std::mutex wake_mutex_;
    std::function<void()> wake_cb_;

    std::mutex frame_ready_mutex_;
    std::function<void()> frame_ready_cb_;

    std::atomic<bool> background_{false};
    std::atomic<bool> failed_{false};
    std::atomic<bool> video_flowing_{false};
    std::atomic<int> aspect_mode_{0};
    std::atomic<int> audio_target_ms_{40};
    std::atomic<uint64_t> audio_feed_errors_{0};
    std::atomic<uint64_t> audio_dropped_{0};
    std::atomic<uint64_t> audio_frames_fed_{0};
    std::atomic<int64_t> audio_first_feed_ms_{0};
    std::atomic<int64_t> audio_last_feed_ms_{0};

    FeedTimingCounter video_timing_;
    FeedTimingCounter audio_timing_;
};

}  // namespace xs::desktop
