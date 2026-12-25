// Samsung Tizen WASM Player (EMSS) media sink: low-latency H.264 and PCM S16 stereo audio.
#pragma once

#if defined(__EMSCRIPTEN__)

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <samsung/html/html_media_element.h>
#include <samsung/html/html_media_element_listener.h>
#include <samsung/wasm/elementary_audio_track_config.h>
#include <samsung/wasm/elementary_media_packet.h>
#include <samsung/wasm/elementary_media_stream_source.h>
#include <samsung/wasm/elementary_media_stream_source_listener.h>
#include <samsung/wasm/elementary_media_track_listener.h>
#include <samsung/wasm/elementary_video_track_config.h>
#include <samsung/wasm/session_id.h>

#include "adapters/media/timing/feed_timing.hpp"
#include "core/ports/media_ports.hpp"
#include "tizen/adapters/emss_media_sink_policy.hpp"

namespace xs::tizen {

class EmssMediaSink : public ports::MediaSinkPort {
public:
    explicit EmssMediaSink(ports::AudioDecoderPort &audio, std::string element_id = "xc-video");
    ~EmssMediaSink() override;

    // Main-thread pump: opens/closes the EMSS source and adds tracks once video info is known.
    void pump();

    void set_video_info(int width, int height, int fps) override;
    bool supports_video_resolution(int width, int height) const override;
    void set_audio_target_ms(int ms) override;
    void set_feed_epoch(uint64_t epoch) override;
    void set_background(bool bg) override;
    void set_display_area(int x, int y, int w, int h) override;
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
    FeedTimingStats video_feed_timing() const override;
    FeedTimingStats audio_feed_timing() const override;
    FeedTimingStats audio_buffer_query_timing() const override;

private:
    class SourceListener;
    class MediaListener;
    class TrackListener;

    std::shared_ptr<std::atomic<bool>> alive_token() const;
    bool is_alive_now() const;
    void retire_active_tracks_locked();
    void attach_listeners();
    void detach_listeners();
    void retire_current_listeners();
    void remove_retired_tracks();
    void finish_close(samsung::wasm::OperationResult result);
    void on_source_open();
    void on_source_closed();
    void on_pipeline_error(const char *message);
    void on_session_id_changed(bool video, int32_t session_id);
    void refresh_session_ids();
    void drop_not_ready(int samples);
    void fail(const std::string &reason);
    void notify_wake();
    bool append_video_locked(const std::byte *data, size_t size, bool keyframe,
                             const EmssPacketTiming &timing);
    bool append_audio_locked(const int16_t *pcm, int samples, const EmssPacketTiming &timing);

    ports::AudioDecoderPort &audio_;
    std::string element_id_;
    // Listeners carry the current generation token and outlive their EMSS objects so queued
    // callbacks from a closed generation cannot reach stale state or a destroyed sink.
    mutable std::mutex alive_mutex_;
    std::shared_ptr<std::atomic<bool>> alive_;
    std::shared_ptr<SourceListener> source_listener_;
    std::shared_ptr<MediaListener> media_listener_;
    std::shared_ptr<TrackListener> video_listener_;
    std::shared_ptr<TrackListener> audio_listener_;
    std::vector<std::shared_ptr<SourceListener>> retired_source_listeners_;
    std::vector<std::shared_ptr<MediaListener>> retired_media_listeners_;
    std::vector<std::shared_ptr<TrackListener>> retired_track_listeners_;

    samsung::html::HTMLMediaElement media_;
    samsung::wasm::ElementaryMediaStreamSource source_;

    mutable std::mutex policy_mutex_;
    EmssMediaSinkPolicy policy_;
    uint64_t audio_dropped_not_ready_ = 0;  // guarded by policy_mutex_

    std::mutex config_mutex_;
    int video_width_ = 1920;
    int video_height_ = 1080;
    int video_fps_ = 60;
    bool video_info_received_ = false;

    std::mutex tracks_mutex_;
    std::optional<samsung::wasm::ElementaryMediaTrack> video_track_;
    std::optional<samsung::wasm::ElementaryMediaTrack> audio_track_;
    std::optional<samsung::wasm::ElementaryMediaTrack> retired_video_track_;
    std::optional<samsung::wasm::ElementaryMediaTrack> retired_audio_track_;
    bool tracks_added_ = false;
    std::atomic<int32_t> video_session_id_{samsung::wasm::kIgnoreSessionId};
    std::atomic<int32_t> audio_session_id_{samsung::wasm::kIgnoreSessionId};

    std::atomic<bool> source_open_{false};
    std::atomic<bool> pipeline_started_{false};
    std::atomic<bool> close_requested_{false};
    std::atomic<bool> closing_{false};
    std::atomic<bool> failed_{false};
    std::atomic<bool> background_{false};
    std::atomic<bool> detach_pending_{false};
    std::atomic<bool> listeners_stale_{false};

    std::atomic<uint64_t> audio_feed_errors_{0};
    std::atomic<uint64_t> audio_fed_wall_{0};
    std::atomic<int64_t> audio_start_us_{0};
    std::atomic<int> audio_target_ms_{40};
    std::atomic<bool> pip_failed_{false};

    std::mutex wake_mutex_;
    std::function<void()> wake_;

    FeedTimingCounter video_feed_timing_;
    FeedTimingCounter audio_feed_timing_;
    FeedTimingCounter audio_buffer_query_timing_;
};

}  // namespace xs::tizen

#endif  // defined(__EMSCRIPTEN__)
