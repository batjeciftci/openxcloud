// webOS hardware media sink: SS4S/NDL H.264 video + Opus->PCM audio, PiP area and buffer trim.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <utility>

#include "application/media_policy.hpp"
#include "application/media_worker_policy.hpp"
#include "ports/log_port.hpp"
#include "feed_timing.hpp"
#include "ports/media_ports.hpp"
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

    // Video decoder open hints (legacy webOS 3.5-4: 720p30/1080p30; modern: up to 2560x1440);
    // set before a stream starts. The NDL display area stays on the 1920x1080 logical contract.
    void set_video_info(int width, int height, int fps) override {
        video_width_ = width;
        video_height_ = height;
        video_fps_ = fps;
        LOGI("video", "Decoder hint %dx%d@%d", width, height, fps);
    }

    bool supports_video_resolution(int width, int height) const override {
        SS4S_VideoCapabilities caps = {};
        {
            std::lock_guard<std::mutex> lock(hardware_mutex_);
            if (!SS4S_GetVideoCapabilities(&caps)) return true;  // unknown: allow decoder-open attempt
        }
        return application::video_capability_supports_resolution(caps.maxWidth, caps.maxHeight, width, height);
    }

    // Target NDL audio buffer; set before a stream starts.
    void set_audio_target_ms(int ms) override {
        const unsigned bytes =
            static_cast<unsigned>(ms) * ports::AudioDecoderPort::kSampleRate / 1000 *
            ports::AudioDecoderPort::kChannels * sizeof(int16_t);
        audio_target_bytes_.store(bytes, std::memory_order_relaxed);
        LOGI("audio", "Target NDL audio buffer: %d ms", ms);
    }

    // Stream advances this monotonic background epoch on each pause transition; stale feeds
    // captured before the pause are rejected even if resume has already cleared background_.
    void set_feed_epoch(uint64_t epoch) override {
        feed_epoch_.store(epoch, std::memory_order_release);
    }

    // Suspend/resume hardware A/V while a session stays alive in the background (in-app menu/Home).
    void set_background(bool bg) override {
        const bool was_bg = background_.exchange(bg);
        await_keyframe_ = true;
        if (!bg) {
            // Entering background must not ask for keyframes; resuming requests one explicitly
            // and resets the audio decoder on the audio path before decoding resumes.
            need_keyframe_ = true;
            if (was_bg) audio_reset_pending_.store(true);
        }
    }

    // Move the hardware video plane (PiP while browsing / full-screen while playing). Applied on the
    // video feeder thread before the next frame, so NDL calls stay serialized with playback.
    // Coordinates use NDL's 1920x1080 reference plane; 2560x1440 source video scales into this
    // area without changing the 1080p SDL UI coordinate contract.
    void set_display_area(int x, int y, int w, int h) override {
        {
            std::lock_guard<std::mutex> lock(area_mutex_);
            area_x_ = x;
            area_y_ = y;
            area_w_ = w;
            area_h_ = h;
            custom_area_ = x != 0 || y != 0 || w != 1920 || h != 1080;
        }
        pip_failed_ = false;
        area_pending_ = true;
    }
    bool take_pip_failure() override { return pip_failed_.exchange(false); }
    void set_wake_callback(std::function<void()> cb) override { wake_ = std::move(cb); }

    bool video_flowing() const override { return opened_.load(std::memory_order_acquire) && fed_.load(std::memory_order_relaxed) > 0; }

    bool video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t,
                     uint64_t feed_epoch) override {
        if (!feed_epoch_current(feed_epoch)) return false;
        if (background_.load()) {
            await_keyframe_ = true;
            return false;
        }
        if (!opened_.load(std::memory_order_acquire)) {
            if (!keyframe) {
                need_keyframe_ = true;
                return false;
            }
            // Sink SS4S player and NDL calls share one hardware lock because bundled NDL
            // cross-stream feed/reload concurrency is not proven safe.
            bool open_failed = false;
            bool failed_wake = false;
            {
                std::lock_guard<std::mutex> hardware_lock(hardware_mutex_);
                if (!opened_.load(std::memory_order_acquire)) {
                    SS4S_VideoInfo info = {};
                    info.codec = SS4S_VIDEO_H264;
                    info.width = video_width_.load();
                    info.height = video_height_.load();
                    info.frameRateNumerator = video_fps_.load();
                    info.frameRateDenominator = 1;
                    int rc = SS4S_PlayerVideoOpen(player_, &info);
                    LOGI("video", "Decoder open %dx%d@%d -> %d", info.width, info.height,
                         info.frameRateNumerator, static_cast<int>(rc));
                    if (rc != SS4S_VIDEO_OPEN_OK && info.width > 1920 && info.height > 1080) {
                        LOGW("video",
                             "Decoder open %dx%d failed (%d); retrying NDL with 1920x1080 fallback hint",
                             info.width, info.height, static_cast<int>(rc));
                        info.width = 1920;
                        info.height = 1080;
                        video_width_.store(1920);
                        video_height_.store(1080);
                        rc = SS4S_PlayerVideoOpen(player_, &info);
                        LOGI("video", "Decoder fallback open 1920x1080 -> %d", static_cast<int>(rc));
                    }
                    if (rc != SS4S_VIDEO_OPEN_OK) {
                        open_failed = true;
                        failed_wake = !failed_.exchange(true);
                    } else {
                        opened_.store(true, std::memory_order_release);
                        bool custom = false;
                        {
                            std::lock_guard<std::mutex> lock(area_mutex_);
                            custom = custom_area_;
                        }
                        if (custom) area_pending_ = true;
                        not_ready_since_ = {};
                    }
                }
            }
            if (open_failed) {
                if (failed_wake) notify_wake();
                return false;
            }
        }
        if (area_pending_.exchange(false)) {
            int ax = 0, ay = 0, aw = 0, ah = 0;
            {
                std::lock_guard<std::mutex> lock(area_mutex_);
                ax = area_x_;
                ay = area_y_;
                aw = area_w_;
                ah = area_h_;
            }
            int rc = 0;
            {
                std::lock_guard<std::mutex> hardware_lock(hardware_mutex_);
                rc = ndl_video_set_area(ax, ay, aw, ah);
            }
            if (rc != 0) {
                if (!pip_failed_.exchange(true)) notify_wake();
                LOGW("video", "NDL SetArea(%d,%d %dx%d) failed (%d); falling back to paused PiP", ax, ay, aw, ah,
                     rc);
            }
        }
        if (await_keyframe_.load() && !keyframe) return false;
        if (!feed_epoch_current(feed_epoch)) return false;
        int flags = SS4S_VIDEO_FEED_DATA_FRAME_START | SS4S_VIDEO_FEED_DATA_FRAME_END;
        if (keyframe) flags |= SS4S_VIDEO_FEED_DATA_KEYFRAME;
        SS4S_VideoFeedResult rc = SS4S_VIDEO_FEED_ERROR;
        {
            std::lock_guard<std::mutex> hardware_lock(hardware_mutex_);
            rc = timed_debug_call(video_feed_timing_, [&] {
                return SS4S_PlayerVideoFeed(player_, reinterpret_cast<const unsigned char *>(data), size,
                                            static_cast<SS4S_VideoFeedFlags>(flags));
            });
            // A pause/resume racing the feed must not let a stale IDR clear the resume keyframe gate.
            if (!feed_epoch_current(feed_epoch)) return false;
            if (rc == SS4S_VIDEO_FEED_OK) {
                fed_++;
                await_keyframe_.store(false, std::memory_order_release);
                not_ready_since_ = {};
                return true;
            }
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
        return false;
    }

    // Opus -> PCM here (NDL v1 on webOS 3.5-4 takes PCM/AAC/AC3, not Opus), then to the TV's audio.
    bool audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts,
                      uint64_t feed_epoch) override {
        if (!feed_epoch_current(feed_epoch)) return false;
        if (background_.load(std::memory_order_acquire)) return false;
        if (audio_failed_.load(std::memory_order_acquire)) return false;
        if (audio_reset_pending_.load(std::memory_order_acquire) ||
            !audio_opened_.load(std::memory_order_acquire)) {
            std::lock_guard<std::mutex> hardware_lock(hardware_mutex_);
            if (audio_reset_pending_.exchange(false, std::memory_order_acq_rel)) audio_.reset();
            if (background_.load(std::memory_order_acquire)) return false;
            if (audio_failed_.load(std::memory_order_acquire)) return false;
            if (!open_audio_if_needed_locked()) return false;
        }
        bool accepted = true;
        bool fed_any = false;
        audio_.decode(data, size, rtp_ts, [this, feed_epoch, &accepted, &fed_any](const int16_t *pcm, int samples) {
            if (!feed_epoch_current(feed_epoch) || background_.load()) {
                accepted = false;
                return;
            }
            size_t bytes = static_cast<size_t>(samples) * ports::AudioDecoderPort::kChannels * sizeof(int16_t);
            std::lock_guard<std::mutex> hardware_lock(hardware_mutex_);
            if (!feed_epoch_current(feed_epoch) || background_.load()) {
                accepted = false;
                return;
            }
            // Keep NDL's buffer short. The console sends a burst of queued audio when the stream
            // connects, and NDL's "no delay" mode doesn't drain it (measured: a steady ~210 ms
            // backlog). Skip blocks while more than the target is buffered.
            unsigned int buffered = 0;
            const int buffered_rc = timed_debug_call(audio_buffer_query_timing_, [&] {
                return ndl_audio_buffered(&buffered);
            });
            if (buffered_rc == 0) {
                std::lock_guard<std::mutex> lock(level_mutex_);
                level_min_ = std::min(level_min_, buffered);
                level_max_ = std::max(level_max_, buffered);
            }
            if (buffered > audio_target_bytes_.load(std::memory_order_relaxed)) {
                audio_dropped_ += samples;
                return;
            }
            if (!feed_epoch_current(feed_epoch)) {
                accepted = false;
                return;
            }
            auto rc = timed_debug_call(audio_feed_timing_, [&] {
                return SS4S_PlayerAudioFeed(player_, reinterpret_cast<const unsigned char *>(pcm), bytes);
            });
            if (!feed_epoch_current(feed_epoch)) {
                accepted = false;
                return;
            }
            if (rc == SS4S_AUDIO_FEED_OK) {
                audio_fed_ += samples;
                fed_any = true;
            } else if (rc == SS4S_AUDIO_FEED_ERROR) {
                if (audio_feed_errors_++ < 10) LOGW("audio", "Feed result %d", static_cast<int>(rc));
            }
            // NOT_READY (combined NDL pipeline still loading) and OVERFLOW are transient: drop this block.
        });
        return accepted && fed_any;
    }

    // After the stream has stopped (no more callbacks): close the decoders and reset for a reconnect.
    void close() override {
        std::lock_guard<std::mutex> hardware_lock(hardware_mutex_);
        if (player_) SS4S_PlayerSetWaitAudioVideoReady(player_, true);
        if (opened_.load(std::memory_order_acquire)) SS4S_PlayerVideoClose(player_);
        if (audio_opened_.load()) SS4S_PlayerAudioClose(player_);
        opened_.store(false, std::memory_order_release);
        feed_epoch_.store(0, std::memory_order_release);
        audio_opened_ = false;
        audio_failed_ = false;
        failed_ = false;
        need_keyframe_ = false;
        background_ = false;
        await_keyframe_ = false;
        fed_ = errors_ = 0;
        audio_.reset();
        audio_reset_pending_ = false;
        audio_feed_errors_ = audio_fed_ = audio_dropped_ = 0;
        {
            std::lock_guard<std::mutex> lock(area_mutex_);
            area_x_ = 0;
            area_y_ = 0;
            area_w_ = 1920;
            area_h_ = 1080;
            custom_area_ = false;
        }
        area_pending_ = false;
        audio_start_us_.store(0, std::memory_order_release);
        pip_failed_ = false;
        not_ready_since_ = {};
        audio_fallback_done_ = false;
        video_feed_timing_.reset();
        audio_feed_timing_.reset();
        audio_buffer_query_timing_.reset();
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
        const int64_t start_us = audio_start_us_.load(std::memory_order_acquire);
        if (start_us <= 0) return 0.0;
        const int64_t now_us = std::chrono::duration_cast<std::chrono::microseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count();
        const double dt = static_cast<double>(now_us - start_us) / 1e6;
        return dt > 0 ? static_cast<double>(audio_fed_.load(std::memory_order_relaxed)) / dt : 0.0;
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
    FeedTimingStats video_feed_timing() const override { return video_feed_timing_.snapshot(); }
    FeedTimingStats audio_feed_timing() const override { return audio_feed_timing_.snapshot(); }
    FeedTimingStats audio_buffer_query_timing() const override { return audio_buffer_query_timing_.snapshot(); }

private:
    bool feed_epoch_current(uint64_t feed_epoch) const {
        return application::media_feed_epoch_allowed(feed_epoch, feed_epoch_.load(std::memory_order_acquire));
    }

    bool open_audio_if_needed_locked() {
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
        audio_start_us_.store(std::chrono::duration_cast<std::chrono::microseconds>(
                                  std::chrono::steady_clock::now().time_since_epoch())
                                  .count(),
                              std::memory_order_release);
        return true;
    }

    // NDL v2 may defer loading the combined pipeline until audio opens. Never wait forever:
    // open audio proactively, or disable the wait and load video alone if audio is unavailable.
    void handle_not_ready() {
        bool failed_wake = false;
        {
            std::lock_guard<std::mutex> hardware_lock(hardware_mutex_);
            auto now = std::chrono::steady_clock::now();
            if (not_ready_since_.time_since_epoch().count() == 0) not_ready_since_ = now;
            int elapsed_ms = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(now - not_ready_since_).count());
            auto action = application::audio_wait_step(elapsed_ms, audio_opened_.load(),
                                                       audio_failed_.load(), audio_fallback_done_);
            switch (action) {
                case application::AudioWaitAction::OpenAudioNow: {
                    audio_fallback_done_ = true;
                    if (open_audio_if_needed_locked()) {
                        need_keyframe_ = true;
                        await_keyframe_ = true;
                        return;
                    }
                    // Audio failed to open: fall through to video-only loading.
                    SS4S_PlayerSetWaitAudioVideoReady(player_, false);
                    if (opened_.load(std::memory_order_acquire) && player_) SS4S_PlayerVideoClose(player_);
                    opened_.store(false, std::memory_order_release);
                    not_ready_since_ = now;
                    need_keyframe_ = true;
                    await_keyframe_ = true;
                    LOGW("audio", "Audio unavailable; reloading video without audio");
                    return;
                }
                case application::AudioWaitAction::LoadVideoOnly: {
                    audio_fallback_done_ = true;
                    SS4S_PlayerSetWaitAudioVideoReady(player_, false);
                    if (opened_.load(std::memory_order_acquire) && player_) SS4S_PlayerVideoClose(player_);
                    opened_.store(false, std::memory_order_release);
                    not_ready_since_ = now;
                    need_keyframe_ = true;
                    await_keyframe_ = true;
                    LOGW("audio", "Audio unavailable; reloading video without audio");
                    return;
                }
                case application::AudioWaitAction::FailVideo:
                    failed_wake = !failed_.exchange(true);
                    break;
                case application::AudioWaitAction::Wait:
                default:
                    need_keyframe_ = true;
                    await_keyframe_ = true;
                    return;
            }
        }
        if (failed_wake) notify_wake();
        LOGW("video", "Combined/video pipeline never became ready; failing video");
    }

    SS4S_Player *player_;
    ports::AudioDecoderPort &audio_;
    std::function<void()> wake_;
    void notify_wake() {
        if (!wake_) return;
        try {
            wake_();
        } catch (...) {
        }
    }
    std::atomic<int> video_width_{1280}, video_height_{720}, video_fps_{30};
    std::atomic<uint64_t> feed_epoch_{0};
    std::atomic<bool> opened_{false};
    std::atomic<bool> failed_{false}, need_keyframe_{false};
    std::mutex area_mutex_;
    int area_x_ = 0, area_y_ = 0, area_w_ = 1920, area_h_ = 1080;
    bool custom_area_ = false;
    std::atomic<bool> area_pending_{false}, pip_failed_{false};
    std::atomic<bool> background_{false}, await_keyframe_{false};
    std::atomic<bool> audio_reset_pending_{false};
    std::atomic<uint64_t> fed_{0}, errors_{0};
    std::atomic<bool> audio_opened_{false}, audio_failed_{false};
    // Serializes the sink's stateful SS4S player and NDL calls (video/audio open, close,
    // fallback, audio reset, SetArea, audio buffer query and both feeds). Bundled SS4S only has
    // per-stream feed guards and NDL v1/v2 cross-stream feed/reload concurrency is not proven
    // safe. Static module-name lookup and UI diagnostics buffer queries remain outside this lock;
    // feed timings wrap the serialized SS4S call itself and exclude hardware-lock wait.
    mutable std::mutex hardware_mutex_;
    std::atomic<uint64_t> audio_feed_errors_{0}, audio_fed_{0}, audio_dropped_{0};
    std::atomic<unsigned> audio_target_bytes_{0};
    std::mutex level_mutex_;
    unsigned level_min_ = ~0u, level_max_ = 0;
    std::atomic<int64_t> audio_start_us_{0};
    std::chrono::steady_clock::time_point not_ready_since_{};
    bool audio_fallback_done_ = false;
    FeedTimingCounter video_feed_timing_;
    FeedTimingCounter audio_feed_timing_;
    FeedTimingCounter audio_buffer_query_timing_;
};

}  // namespace xs
