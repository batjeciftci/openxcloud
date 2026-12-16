// webOS hardware media sink: SS4S/NDL H.264 video + Opus->PCM audio, PiP area and buffer trim.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>

#include "core/application/media_policy.hpp"
#include "core/ports/log_port.hpp"
#include "core/ports/media_ports.hpp"
#include "ss4s.h"

namespace xs {

// Runtime-resolved NDL helpers (available on both NDL v1 and v2 where exported).
int ndl_audio_buffered(unsigned int *remain);
int ndl_video_set_area(int x, int y, int w, int h);

// Feeds H.264 access units to the hardware decoder. Opens the decoder on the first keyframe.
class Ss4sSink : public ports::MediaSinkPort {
public:
    Ss4sSink(SS4S_Player *player, ports::AudioDecoderPort &audio) : player_(player), audio_(audio) {
        set_audio_target_ms(40);
    }

    // Video decoder open hints (webOS 4 policy: 720p30 or 1080p30); set before a stream starts.
    void set_video_info(int width, int height, int fps) override {
        video_width_ = width;
        video_height_ = height;
        video_fps_ = fps;
        LOGI("video", "Decoder hint %dx%d@%d", width, height, fps);
    }

    // Target NDL audio buffer; set before a stream starts.
    void set_audio_target_ms(int ms) override {
        audio_target_bytes_ = static_cast<unsigned>(ms) * ports::AudioDecoderPort::kSampleRate / 1000 *
                              ports::AudioDecoderPort::kChannels * sizeof(int16_t);
        LOGI("audio", "Target NDL audio buffer: %d ms", ms);
    }

    // Suspend/resume hardware A/V while a session stays alive in the background (in-app menu/Home).
    void set_background(bool bg) override {
        background_ = bg;
        await_keyframe_ = true;
        // Entering background must not ask for keyframes; resuming requests one explicitly.
        if (!bg) need_keyframe_ = true;
    }

    // Move the hardware video plane (PiP while browsing / full-screen while playing). Applied on the
    // video feeder thread before the next frame, so NDL calls stay serialized with playback.
    void set_display_area(int x, int y, int w, int h) override {
        area_x_ = x;
        area_y_ = y;
        area_w_ = w;
        area_h_ = h;
        pip_failed_ = false;
        area_pending_ = true;
    }
    bool take_pip_failure() override { return pip_failed_.exchange(false); }

    void video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t) override {
        if (background_.load()) {
            await_keyframe_ = true;
            return;
        }
        if (!opened_) {
            if (!keyframe) {
                need_keyframe_ = true;
                return;
            }
            SS4S_VideoInfo info = {};
            info.codec = SS4S_VIDEO_H264;
            info.width = video_width_.load();
            info.height = video_height_.load();
            info.frameRateNumerator = video_fps_.load();
            info.frameRateDenominator = 1;
            int rc = SS4S_PlayerVideoOpen(player_, &info);
            LOGI("video", "Decoder open %dx%d@%d -> %d", info.width, info.height, info.frameRateNumerator,
                 static_cast<int>(rc));
            if (rc != SS4S_VIDEO_OPEN_OK) {
                failed_ = true;
                return;
            }
            opened_ = true;
            not_ready_since_ = {};
        }
        if (area_pending_.exchange(false)) {
            int rc = ndl_video_set_area(area_x_.load(), area_y_.load(), area_w_.load(), area_h_.load());
            if (rc != 0) {
                pip_failed_ = true;
                LOGW("video", "NDL SetArea(%d,%d %dx%d) failed (%d); falling back to paused PiP",
                     area_x_.load(), area_y_.load(), area_w_.load(), area_h_.load(), rc);
            }
        }
        if (await_keyframe_.load() && !keyframe) return;
        int flags = SS4S_VIDEO_FEED_DATA_FRAME_START | SS4S_VIDEO_FEED_DATA_FRAME_END;
        if (keyframe) flags |= SS4S_VIDEO_FEED_DATA_KEYFRAME;
        auto rc = SS4S_PlayerVideoFeed(player_, reinterpret_cast<const unsigned char *>(data), size,
                                       static_cast<SS4S_VideoFeedFlags>(flags));
        if (rc == SS4S_VIDEO_FEED_OK) {
            fed_++;
            await_keyframe_ = false;
            not_ready_since_ = {};
            return;
        }
        errors_++;
        if (rc == SS4S_VIDEO_FEED_NOT_READY) {
            handle_not_ready();
        } else if (rc == SS4S_VIDEO_FEED_REQUEST_KEYFRAME || rc == SS4S_VIDEO_FEED_ERROR) {
            // NDL v2 may not have loaded the combined audio/video pipeline yet, or the decoder
            // lost sync: drop until the next IDR instead of feeding delta frames into it.
            need_keyframe_ = true;
            await_keyframe_ = true;
        }
        if (errors_ <= 10) LOGW("video", "Feed result %d (frame %llu)", static_cast<int>(rc), (unsigned long long) fed_);
    }

    // Opus -> PCM here (NDL on webOS 4 takes PCM/AAC/AC3, not Opus), then to the TV's audio.
    void audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts) override {
        if (audio_failed_.load()) return;
        if (background_.load() && !audio_opened_.load()) return;
        if (!open_audio_if_needed()) return;
        audio_.decode(data, size, rtp_ts, [this](const int16_t *pcm, int samples) {
            if (background_.load()) return;
            size_t bytes = static_cast<size_t>(samples) * ports::AudioDecoderPort::kChannels * sizeof(int16_t);
            // Keep NDL's buffer short. The console sends a burst of queued audio when the stream
            // connects, and NDL's "no delay" mode doesn't drain it (measured: a steady ~210 ms
            // backlog). Skip blocks while more than the target is buffered.
            unsigned int buffered = 0;
            if (ndl_audio_buffered(&buffered) == 0) {
                std::lock_guard<std::mutex> lock(level_mutex_);
                level_min_ = std::min(level_min_, buffered);
                level_max_ = std::max(level_max_, buffered);
            }
            if (buffered > audio_target_bytes_) {
                audio_dropped_ += samples;
                return;
            }
            auto rc = SS4S_PlayerAudioFeed(player_, reinterpret_cast<const unsigned char *>(pcm), bytes);
            if (rc == SS4S_AUDIO_FEED_OK) {
                audio_fed_ += samples;
            } else if (rc == SS4S_AUDIO_FEED_ERROR) {
                if (audio_feed_errors_++ < 10) LOGW("audio", "Feed result %d", static_cast<int>(rc));
            }
            // NOT_READY (combined NDL pipeline still loading) and OVERFLOW are transient: drop this block.
        });
    }

    // After the stream has stopped (no more callbacks): close the decoders and reset for a reconnect.
    void close() override {
        if (player_) SS4S_PlayerSetWaitAudioVideoReady(player_, true);
        if (opened_) SS4S_PlayerVideoClose(player_);
        if (audio_opened_.load()) SS4S_PlayerAudioClose(player_);
        opened_ = false;
        audio_opened_ = false;
        audio_failed_ = false;
        failed_ = false;
        need_keyframe_ = false;
        background_ = false;
        await_keyframe_ = false;
        fed_ = errors_ = 0;
        audio_.reset();
        audio_feed_errors_ = audio_fed_ = audio_dropped_ = 0;
        area_x_ = 0;
        area_y_ = 0;
        area_w_ = 1920;
        area_h_ = 1080;
        area_pending_ = false;
        pip_failed_ = false;
        not_ready_since_ = {};
        audio_fallback_done_ = false;
        take_buffer_range();
    }
    const ports::AudioDecoderPort &audio() const { return audio_; }
    uint64_t audio_feed_errors() const override { return audio_feed_errors_; }
    uint64_t audio_dropped() const override { return audio_dropped_; }
    uint64_t audio_decoded() const override { return audio_.decoded(); }
    uint64_t audio_concealed() const override { return audio_.concealed(); }
    uint64_t audio_decode_errors() const override { return audio_.errors(); }
    // Min/max NDL buffer level (bytes) seen before each feed since the last call; resets.
    std::pair<unsigned, unsigned> take_buffer_range() override {
        std::lock_guard<std::mutex> lock(level_mutex_);
        auto r = std::make_pair(level_min_, level_max_);
        level_min_ = ~0u;
        level_max_ = 0;
        return r;
    }
    // PCM samples fed per second of wall time since audio opened (48000 = real time).
    double audio_feed_rate() const override {
        double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - audio_start_).count();
        return dt > 0 ? audio_fed_ / dt : 0;
    }

    bool take_keyframe_request() override {
        if (!application::keyframe_request_allowed(background_.load())) {
            need_keyframe_ = false;
            return false;
        }
        return need_keyframe_.exchange(false);
    }
    bool failed() const override { return failed_; }
    uint64_t fed() const override { return fed_; }
    uint64_t errors() const override { return errors_; }
    std::string video_backend() const override {
        const char *name = SS4S_GetVideoModuleName();
        return name ? name : "";
    }
    // SS4S module-reported video lag (not glass-to-glass); queried only when the HUD samples.
    int64_t video_latency_us() const override {
        if (!player_) return -1;
        int latency_us = 0;
        if (!SS4S_PlayerGetVideoLatency(player_, 1000000, &latency_us)) return -1;
        return latency_us >= 0 ? static_cast<int64_t>(latency_us) : -1;
    }

private:
    bool open_audio_if_needed() {
        if (audio_opened_.load()) return true;
        if (audio_failed_.load()) return false;
        std::lock_guard<std::mutex> lock(audio_open_mutex_);
        if (audio_opened_.load()) return true;
        if (audio_failed_.load()) return false;
        SS4S_AudioInfo info = {};
        info.codec = SS4S_AUDIO_PCM_S16LE;
        info.sampleRate = ports::AudioDecoderPort::kSampleRate;
        info.numOfChannels = ports::AudioDecoderPort::kChannels;
        info.samplesPerFrame = 960;
        info.appName = "XCloudNative";
        info.streamName = "Xbox Cloud";
        int rc = SS4S_PlayerAudioOpen(player_, &info);
        LOGI("audio", "Audio open PCM 48k stereo -> %d", static_cast<int>(rc));
        if (rc != SS4S_AUDIO_OPEN_OK) {
            audio_failed_ = true;
            return false;
        }
        audio_opened_ = true;
        audio_start_ = std::chrono::steady_clock::now();
        return true;
    }

    // NDL v2 may defer loading the combined pipeline until audio opens. Never wait forever:
    // open audio proactively, or disable the wait and load video alone if audio is unavailable.
    void handle_not_ready() {
        auto now = std::chrono::steady_clock::now();
        if (not_ready_since_.time_since_epoch().count() == 0) not_ready_since_ = now;
        int elapsed_ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(now - not_ready_since_).count());
        auto action = application::audio_wait_step(elapsed_ms, audio_opened_.load(), audio_failed_.load(),
                                                   audio_fallback_done_);
        switch (action) {
            case application::AudioWaitAction::OpenAudioNow: {
                audio_fallback_done_ = true;
                if (open_audio_if_needed()) {
                    need_keyframe_ = true;
                    await_keyframe_ = true;
                    return;
                }
                // Audio failed to open: fall through to video-only loading.
                SS4S_PlayerSetWaitAudioVideoReady(player_, false);
                if (opened_ && player_) SS4S_PlayerVideoClose(player_);
                opened_ = false;
                not_ready_since_ = now;
                need_keyframe_ = true;
                await_keyframe_ = true;
                LOGW("audio", "Audio unavailable; reloading video without audio");
                return;
            }
            case application::AudioWaitAction::LoadVideoOnly: {
                audio_fallback_done_ = true;
                SS4S_PlayerSetWaitAudioVideoReady(player_, false);
                if (opened_ && player_) SS4S_PlayerVideoClose(player_);
                opened_ = false;
                not_ready_since_ = now;
                need_keyframe_ = true;
                await_keyframe_ = true;
                LOGW("audio", "Audio unavailable; reloading video without audio");
                return;
            }
            case application::AudioWaitAction::FailVideo:
                failed_ = true;
                LOGW("video", "Combined/video pipeline never became ready; failing video");
                return;
            case application::AudioWaitAction::Wait:
            default:
                need_keyframe_ = true;
                await_keyframe_ = true;
                return;
        }
    }

    SS4S_Player *player_;
    ports::AudioDecoderPort &audio_;
    std::atomic<int> video_width_{1280}, video_height_{720}, video_fps_{30};
    bool opened_ = false;
    std::atomic<bool> failed_{false}, need_keyframe_{false};
    std::atomic<int> area_x_{0}, area_y_{0}, area_w_{1920}, area_h_{1080};
    std::atomic<bool> area_pending_{false}, pip_failed_{false};
    std::atomic<bool> background_{false}, await_keyframe_{false};
    std::atomic<uint64_t> fed_{0}, errors_{0};
    std::atomic<bool> audio_opened_{false}, audio_failed_{false};
    std::mutex audio_open_mutex_;
    std::atomic<uint64_t> audio_feed_errors_{0}, audio_fed_{0}, audio_dropped_{0};
    unsigned audio_target_bytes_ = 0;
    std::mutex level_mutex_;
    unsigned level_min_ = ~0u, level_max_ = 0;
    std::chrono::steady_clock::time_point audio_start_{};
    std::chrono::steady_clock::time_point not_ready_since_{};
    bool audio_fallback_done_ = false;
};

}  // namespace xs
