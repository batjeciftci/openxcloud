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

#include "feed_timing.hpp"
#include "atomic64.hpp"
#include "ports/media_ports.hpp"
#include "adapters/emss_media_sink_policy.hpp"

namespace xs::tizen {

class EmssMediaSink : public ports::MediaSinkPort {
public:
    explicit EmssMediaSink(ports::AudioDecoderPort &audio, std::string element_id = "xc-video",
                           bool supports_1440p = false);
    ~EmssMediaSink() override;

    // Main-thread pump: opens/closes the EMSS source and adds tracks once video info is known.
    void pump();

    void set_video_info(int width, int height, int fps) override;
    bool supports_video_resolution(int width, int height) const override;
    void set_audio_target_ms(int ms) override;
    void set_feed_epoch(uint64_t epoch) override;
    void set_background(bool bg) override;
    void set_display_area(int x, int y, int w, int h) override;
    void set_aspect_ratio(int mode) override;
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
    void rotate_alive_token();
    // Caller holds both track mutexes (video first).
    void retire_active_tracks_locked();
    void attach_listeners();
    void detach_listeners();
    void retire_current_listeners();
    void remove_retired_tracks(bool detach_from_source = true);
    bool create_source();
    void recycle_source();
    void begin_close_on_main_thread(bool for_reopen);
    void finish_close(samsung::wasm::OperationResult result);
    void on_source_open();
    void on_source_closed();
    void on_pipeline_error(const char *message);
    void on_session_id_changed(bool video, int32_t session_id);
    void on_track_open(bool video);
    void on_track_closed(bool video, int reason);
    void on_append_error(bool video, int error);
    void sync_track_state();
    bool callbacks_accepted() const;
    void log_track_open_fallback(const EmssTrackFallback &fallback);
    void drop_not_ready(int samples);
    void fail(const std::string &reason);
    void notify_wake();
    bool append_video_locked(const std::byte *data, size_t size, bool keyframe,
                             const EmssPacketTiming &timing,
                             const EmssPacketDimensions &dimensions);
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

    // media_ must outlive source_ (SDK contract). Every session gets a fresh source so the TV
    // decoder pipeline of the previous one is fully released. The main thread owns source_, the
    // close retry state and source_used_: pump(), EMSS callbacks and the ctor/dtor run there, and
    // feed workers only touch tracks.
    samsung::html::HTMLMediaElement media_;
    std::optional<samsung::wasm::ElementaryMediaStreamSource> source_;
    EmssCloseRetry close_retry_;
    EmssAttachRetry attach_retry_;
    bool source_used_ = false;  // Open() was requested on the current source
    bool reopen_close_retried_ = false;  // Pause+detach already ran for a mid-stream reopen close

    mutable std::mutex policy_mutex_;
    EmssMediaSinkPolicy policy_;
    EmssFailureSurfacePolicy failure_surface_;
    uint64_t audio_dropped_not_ready_ = 0;  // guarded by policy_mutex_
    const EmssVideoLimits video_limits_;

    std::mutex config_mutex_;
    int fallback_width_ = 1920;
    int fallback_height_ = 1080;
    int video_fps_ = 60;
    bool video_info_received_ = false;
    uint32_t cached_sps_width_ = 0;
    uint32_t cached_sps_height_ = 0;
    uint8_t cached_sps_level_idc_ = 0;
    uint32_t pending_open_width_ = 0;
    uint32_t pending_open_height_ = 0;
    uint8_t pending_open_level_idc_ = 0;
    bool pending_open_ = false;
    bool reopen_requested_ = false;

    // Per-track mutexes so a stalled append on one track can never block the other. Lock order:
    // video_track_mutex_ -> audio_track_mutex_ -> policy_mutex_.
    static constexpr size_t kMaxRetiredTracks = 8;
    struct AppendTrace {
        int calls = 0;
        int failures = 0;
    };
    std::mutex video_track_mutex_;
    std::optional<samsung::wasm::ElementaryMediaTrack> video_track_;
    std::vector<samsung::wasm::ElementaryMediaTrack> retired_video_tracks_;
    AppendTrace video_append_trace_;
    std::mutex audio_track_mutex_;
    std::optional<samsung::wasm::ElementaryMediaTrack> audio_track_;
    std::vector<samsung::wasm::ElementaryMediaTrack> retired_audio_tracks_;
    AppendTrace audio_append_trace_;
    bool tracks_added_ = false;  // guarded by both track mutexes
    std::atomic<int> video_append_error_logs_{0};
    std::atomic<int> audio_append_error_logs_{0};
    std::atomic<int> reopen_suppressed_logs_{0};
    std::atomic<int> unsupported_res_logs_{0};
    // Legacy firmware without appendPacketAsync: latched once, then AppendPacket is used.
    std::atomic<bool> use_sync_append_{false};
    std::atomic<bool> async_append_succeeded_{false};
    std::atomic<int32_t> video_session_id_{samsung::wasm::kIgnoreSessionId};
    std::atomic<int32_t> audio_session_id_{samsung::wasm::kIgnoreSessionId};

    std::atomic<bool> source_open_{false};
    std::atomic<bool> pipeline_started_{false};
    std::atomic<bool> close_requested_{false};
    std::atomic<bool> closing_{false};
    std::atomic<bool> reopen_closing_{false};
    std::atomic<bool> failed_{false};
    std::atomic<bool> failed_surface_ready_{false};
    std::atomic<bool> background_{false};
    std::atomic<bool> detach_pending_{false};
    std::atomic<bool> listeners_stale_{false};

    AtomicU64 audio_feed_errors_{0};
    AtomicU64 audio_fed_wall_{0};
    AtomicI64 audio_start_us_{0};
    std::atomic<int> aspect_ratio_{0};
    std::atomic<bool> pip_failed_{false};

    std::mutex wake_mutex_;
    std::function<void()> wake_;

    FeedTimingCounter video_feed_timing_;
    FeedTimingCounter audio_feed_timing_;
    FeedTimingCounter audio_buffer_query_timing_;
};

}  // namespace xs::tizen

#endif  // defined(__EMSCRIPTEN__)
