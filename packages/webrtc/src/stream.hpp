// xCloud streaming session: cloud session lifecycle (play -> poll state -> LPT /connect ->
// configuration -> SDP/ICE exchange -> keepalive -> DELETE) + libdatachannel WebRTC + the
// data-channel handshake and coalesced ordered input reports.
// Forked from xbStreamTV's xHome stream.
// Protocol: PROTOCOL.md §2-§4.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <rtc/rtc.hpp>

#include "feed_timing.hpp"
#include "atomic64.hpp"
#include "http.hpp"
#include "xbox_protocol.hpp"
#include "audio_jitter_policy.hpp"
#include "audio_rtp_handoff.hpp"
#include "input_handoff.hpp"
#include "session_teardown.hpp"
#include "input_transport.hpp"
#include "rtp_receive_pipeline.hpp"
#include "rtp_recovery.hpp"
#include "stream_keyframe_state.hpp"
#include "stream_pause_control.hpp"
#include "application/bitrate_controller.hpp"
#include "application/control_bootstrap.hpp"
#include "application/input_queue.hpp"
#include "application/media_policy.hpp"
#include "application/media_queue.hpp"
#include "application/media_worker_policy.hpp"
#include "application/network_policy.hpp"
#include "ports/input_port.hpp"
#include "ports/session_auth_port.hpp"
#include "domain/console.hpp"
#include "domain/input.hpp"
#include "domain/stats.hpp"
#include "ports/media_ports.hpp"

namespace xs {

struct StreamOptions {
    // Web/xbox.com device profile: "windows" = 1080p tier, "android" = 720p tier, "tizen" =
    // 1080p HQ; the 1440p path uses the validated modern Microsoft web identity ("macOS").
    std::string os_name = "android";
    // Non-empty on the modern 1440p profile ("1440") and on 1080p-capped Cloud sinks ("1080",
    // "1080HQ", "720"): userRequestedResolutionUpdate alias sent on control before authorization.
    std::string resolution_alias;
    bool modern_web_profile = false;
    unsigned max_kbps = 0;            // user video bitrate cap sent as REMB; 0 = Auto (policy ceiling)
    int audio_target_ms = 0;          // user audio playout floor in ms (0 = default 40, else [20, 100])
    AdaptiveBitrateMode adaptive_bitrate_mode = AdaptiveBitrateMode::Balanced;
    int width = 1280, height = 720;   // display size reported to the cloud service
    int max_fps = 30;                 // SDP max-fr hint (webOS 4 NDL API1 policy <= 30 fps); 0 = omit
    std::string locale = "en-US";     // UI language hint
    int tz_offset_minutes = 0;        // local time offset from UTC
    // 0 Auto (Main for 60 fps with Baseline fallback, Baseline otherwise), 1 Compatibility
    // (H.264 Baseline only), 2 Higher quality (Main profile first).
    int h264_profile = 0;
    // Prefer server ICE candidates with an IPv6 address (falls back to IPv4 candidates).
    bool prefer_ipv6 = false;
    // Local co-op off (default) offers service-advertised V2 and aggregates all controllers into
    // wire slot 0; local co-op on disables V2 to keep ordered legacy per-controller slots.
    bool allow_modern_input = true;
    // Platform hints for the adaptive network policy and HUD (labels never contain secrets/IPs).
    LinkHint link_hint = LinkHint::Unknown;
    std::string region;                 // region label only
    std::string backend;                // platform video module name
    uint32_t receive_buffer_kib = 0;    // startup UDP SO_RCVBUF probe result
    // Invoked on the stream worker if an internal 1440p request falls back to 1080p.
    std::function<void(int, int)> on_resolution_changed;
    // Session progress text for the UI (called from the worker thread while start() blocks).
    std::function<void(const std::string &)> on_status;
    // Thread-safe event-only wake for session-visible state changes (ended, idle warning).
    // Never called per frame or per input sample.
    std::function<void()> on_wake;
    // Optional callback invoked when the remote peer sends a gamepad rumble report.
    std::function<void(int gamepad_index, const RumbleState &)> on_rumble;
};

class Stream : public ports::GamepadInputPort {
public:
    Stream(ports::SessionAuthPort &auth, MediaSink &sink, StreamOptions options = {});
    ~Stream();

    // Starts a cloud session for title_id and connects. Blocks until media is flowing or throws.
    void start(const std::string &title_id);
    // Lists the account's Xbox consoles for Remote Play (xHome). Throws if unavailable.
    std::vector<Console> list_consoles();
    // Starts a Remote Play session on the console with server_id and connects.
    void start_console(const std::string &server_id);
    // Ends the session (also called by the destructor): stops threads and closes the peer, and
    // records the session DELETE request for the owning adapter's tracked teardown worker when
    // delete_session is true (set false on transient drops to preserve the remote cloud session).
    void stop(bool delete_session = true);
    // Returns the pending session DELETE recorded by stop(true) so the adapter can dispatch it.
    std::optional<SessionDeleteRequest> take_session_delete();
    // Returns the deferred session DELETE stashed by stop(false) so the adapter can dispatch it
    // only if the user explicitly cancels reconnect or switches targets.
    std::optional<SessionDeleteRequest> take_preserved_session_delete();

    // Abandons start() from another thread: its waits throw Cancelled soon after.
    struct Cancelled : std::runtime_error {
        Cancelled() : std::runtime_error("Connection cancelled") {}
    };
    void cancel() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cancelled_ = true;
        }
        cv_.notify_all();
    }

    enum class EndReason { None, ConsoleDisconnected, ConnectionLost };
    EndReason end_reason() const { return end_reason_; }
    // Seconds left after the service's idle warning (WarningForBeingIdle), during the 10 s after it; else 0.
    int idle_kick_seconds() const;
    // Remaining cloud session playtime reported by the service (0 when unknown/unlimited).
    int remaining_playtime_seconds() const { return remaining_playtime_seconds_.load(std::memory_order_acquire); }
    std::string end_detail() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return end_detail_;
    }

    bool running() const { return running_ && !ended_; }
    bool modern_input() const { return modern_input_selected_.load(std::memory_order_acquire); }
    void request_keyframe();
    // Paused/background state: gates incoming media/RTCP before RTCP recovery/reception and
    // suppresses keyframe requests, adaptive windows, REMB cap sends and audio decode/feed while
    // keepalive and the session stay alive. Resume realigns the adaptive window and re-applies
    // the current cap once. Live PiP (picture_in_picture without background) keeps media flowing.
    void set_background(bool enabled);
    void set_picture_in_picture(bool enabled);
    bool background() const { return pause_control_.paused(); }

    // Single input update path from the controller router to the negotiated input transport.
    // The router already gates paused/menu/PiP states to neutral and resumes live state directly.
    void set_input_state(const GamepadState pads[4], uint8_t mask) override;
    void set_rumble_callback(std::function<void(int gamepad_index, const RumbleState &)> cb);

    StreamStats stats() const;
    const RecoveryStats *recovery_stats() const;
    // Current effective video bitrate cap in kbit/s (Auto ceiling/user cap after feedback).
    unsigned bitrate_cap_kbps() const { return bitrate_cap_kbps_.load(); }
    // Updates the adaptive audio jitter floor in ms (clamped to [20, 100]).
    void set_audio_target_ms(int ms);
    // Current effective adaptive audio playout target in ms.
    int effective_audio_target_ms() const {
        return effective_audio_target_ms_.load(std::memory_order_acquire);
    }
    // Negotiated H.264 profile/level parsed from the SDP answer (e.g. "H.264 Main L4.2").
    std::string video_codec_info() const;

private:
    GssvCloudHeaders gssv_headers(bool play_request);
    Response api(const std::string &method, const std::string &path, const json &body = nullptr,
                 const Headers &extra = {});
    Response session_api(const std::string &method, const std::string &suffix, const json &body = nullptr,
                         const Headers &extra = {});
    json poll_exchange(const std::string &suffix, int timeout_s);
    void status(const std::string &text);
    void notify_wake();
    void wait_provisioned();
    void fetch_configuration();
    void setup_peer();
    void negotiate();
    void on_message_channel(const std::string &msg);
    void on_input_channel(const uint8_t *data, size_t size, const char *channel);
    void after_handshake();
    bool send_text(const std::shared_ptr<rtc::DataChannel> &dc, const std::string &s);
    void background_loop();
    void keepalive_loop();
    void input_loop();
    using VideoQueue = application::BoundedMediaQueue<rtc::binary>;
    using AudioQueue = application::BoundedMediaQueue<AudioIncomingPacket>;
    using VideoJob = VideoQueue::Item;
    using AudioJob = AudioQueue::Item;
    void start_media_worker();
    void stop_media_worker();
    void video_media_loop();
    void audio_media_loop();
    application::MediaEnqueueResult enqueue_video_frame(rtc::binary data, uint32_t rtp_ts);
    void enqueue_audio_rtp(AudioIncomingPacket packet);
    void process_video_job(VideoJob job);
    void process_audio_job(AudioJob job);
    void process_video_frame(const VideoJob &job);
    void reset_audio_jitter(bool force_apply, const char *reason);
    void observe_audio_jitter(int64_t arrival_us, uint32_t rtp_ts, uint16_t seq,
                              uint32_t packet_pause_gen);
    void apply_audio_target_ms_locked(int target_ms, const char *reason, double jitter_ms,
                                      int lost_packets);
    application::MediaJobDisposition media_disposition(application::MediaKind kind, uint64_t item_epoch);
    void service_pending_resync_keyframe();
    void drain_sink_keyframe_request(bool immediate_request_pending);
    void log_media_drops_if_needed();
    void wake_input();
    InputSendDisposition send_input_bytes(InputChannel channel, const uint8_t *data, size_t size);
    void wait_cancelable(std::chrono::milliseconds d);
    using KeyframeRequestResult = application::KeyframeSendOutcome;
    KeyframeRequestResult try_request_keyframe();
    KeyframeRequestResult try_request_keyframe_locked();
    void request_keyframe_for_resync(uint64_t item_epoch, uint64_t resync_generation);
    void request_keyframe_impl(bool require_item_epoch, uint64_t item_epoch,
                               uint64_t resync_generation);
    void arm_cap_send();
    bool send_bitrate_cap(unsigned kbps, uint32_t expected_pause_gen);
    void sample_rtt();
    void update_selected_candidate_pair(const std::shared_ptr<rtc::PeerConnection> &pc);
    std::shared_ptr<RtpRecovery> recovery_shared() const;
    std::shared_ptr<RtpReceivePipeline> video_pipeline_shared() const;
    void stop_video_pipeline();
    http::RequestOptions http_options(bool abort_on_stop) const;
    void record_delivered_resolution(uint32_t width, uint32_t height, const char *source);
    void fallback_to_1080p();
    void post_late_ice_candidates(int64_t now_ms);
    void end(EndReason why);
    void check_cancel() const {
        if (cancelled_) throw Cancelled();
    }

    ports::SessionAuthPort &auth_;
    MediaSink &sink_;
    StreamOptions options_;
    bool home_mode_ = false;  // false = xCloud session, true = xHome Remote Play session
    bool capable_1080p60_ = false;
    std::string base_, session_path_, transfer_uri_;
    std::vector<std::string> console_candidates_;  // Remote Play /configuration serverDetails hosts
    std::optional<SessionDeleteRequest> pending_session_delete_;
    std::optional<SessionDeleteRequest> preserved_session_delete_;

    // Declared before pc_ so media-handler gates referencing it cannot outlive it on teardown.
    StreamPauseControl pause_control_;
    std::shared_ptr<rtc::PeerConnection> pc_;
    std::shared_ptr<rtc::Track> audio_, video_;
    std::shared_ptr<rtc::DataChannel> chat_, control_, input_, message_;
    std::shared_ptr<rtc::DataChannel> unreliable_input_, reliable_input_;
    InputTransportConfig input_config_;
    std::atomic<bool> modern_input_selected_{false};
    InputOfferConfig input_offer_;
    std::unique_ptr<InputTransport> input_transport_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    mutable std::mutex input_wake_mutex_;
    std::condition_variable input_wake_cv_;
    bool input_wake_pending_ = false;
    using InputSample = InputHandoff::Sample;
    struct PendingAck {
        uint32_t frame_id = 0;
        int64_t received_us = 0;
    };
    InputHandoff input_handoff_;
    std::deque<PendingAck> pending_acks_;
    application::ControlBootstrapState control_bootstrap_;
    int64_t control_resolution_retry_us_ = 0;
    bool control_open_prev_ = false;
    uint64_t logged_input_metadata_ = 0;
    uint64_t logged_input_reports_ = 0;
    uint64_t logged_input_acks_ = 0;
    bool logged_ack_absent_ = false;
    uint64_t logged_input_sample_spikes_ = 0;
    uint64_t logged_input_ack_spikes_ = 0;
    AtomicU64 input_feedback_packets_{0};
    AtomicU64 input_ack_packets_{0};
    AtomicU64 input_malformed_ack_packets_{0};
    uint64_t input_acks_matched_ = 0;
    bool logged_first_ack_packet_ = false;
    std::atomic<bool> logged_bad_feedback_{false};
    std::atomic<bool> logged_unrecognized_feedback_{false};
    AtomicU64 dropped_input_samples_{0};
    AtomicU64 dropped_edge_input_samples_{0};
    uint64_t logged_dropped_input_samples_ = 0;
    int64_t last_input_stall_log_us_ = 0;
    int64_t last_unacked_log_us_ = 0;
    bool gathering_done_ = false;
    struct LocalIce {
        std::string candidate;
        std::string mid;
    };
    std::mutex ice_mutex_;
    std::vector<LocalIce> local_ice_;
    std::vector<std::string> posted_ice_keys_;
    std::string ice_ufrag_;
    std::string selected_pair_summary_;
    bool ice_trickle_enabled_ = false;
    int ice_late_attempts_ = 0;
    std::atomic<bool> is_direct_lan_{false};
    std::atomic<StreamPathType> path_type_{StreamPathType::Unknown};
    AtomicI64 ice_retry_after_ms_{0};
    std::atomic<bool> ice_candidate_seen_{false};
    std::atomic<bool> ice_late_pending_{false};
    std::atomic<bool> recovery_wake_pending_{false};
    AtomicU64 delivered_resolution_{0};  // width << 32 | height, 0 = unknown
    std::atomic<bool> handshake_done_{false};
    StreamKeyframeState keyframe_state_;
    std::atomic<bool> input_channel_open_{false}, reliable_channel_open_{false};
    std::atomic<bool> unreliable_channel_open_{false}, control_channel_open_{false};
    std::atomic<bool> media_ready_{false};  // first decoded video frame reached the sink
    std::mutex pause_mutex_;
    std::atomic<bool> picture_in_picture_{false};
    mutable std::mutex recovery_mutex_;
    std::shared_ptr<RtpRecovery> recovery_;
    std::shared_ptr<RtpReceivePipeline> video_pipeline_;
    std::shared_ptr<AudioRtpHandoff> audio_handoff_;
    std::shared_ptr<rtc::OpusRtpDepacketizer> audio_depacketizer_;
    // Leaf mutex serializing adaptive Opus jitter state and MediaSinkPort::set_audio_target_ms
    // updates (never acquires another Stream mutex; set_background locks pause_mutex_ first).
    std::mutex audio_jitter_mutex_;
    AudioJitterPolicy audio_jitter_policy_;
    bool audio_jitter_floor_configured_ = false;
    uint32_t audio_jitter_pause_gen_ = 0;
    int audio_jitter_applied_ms_ = AudioJitterPolicy::kDefaultFloorMs;
    int64_t audio_jitter_last_log_us_ = 0;
    std::atomic<int> effective_audio_target_ms_{AudioJitterPolicy::kDefaultFloorMs};
    std::atomic<bool> running_{false}, ended_{false}, cancelled_{false};
    std::atomic<int> keepalive_s_{20};
    std::atomic<unsigned> bitrate_cap_kbps_{0};
    application::BitrateController bitrate_controller_;
    std::atomic<CapReason> cap_reason_{CapReason::Auto};
    std::atomic<int> rtt_ms_{-1};
    std::atomic<bool> rtt_from_ice_{false};
    AtomicI64 last_keyframe_ms_{0};
    AtomicI64 last_keyframe_request_ms_{0};
    AtomicU64 pause_generation_{0};
    AtomicU64 video_bytes_{0};
    std::atomic<bool> cap_send_wanted_{false};
    std::atomic<bool> cap_wake_{false};
    mutable std::mutex codec_mutex_;
    std::string video_codec_info_;
    std::string end_detail_;
    AtomicI64 idle_kick_at_ms_{0}, idle_warned_at_ms_{0};  // steady-clock ms; 0 = no warning
    std::atomic<int> remaining_playtime_seconds_{0};
    std::atomic<EndReason> end_reason_{EndReason::None};
    std::thread background_, keepalive_thread_, input_thread_, video_media_thread_, audio_media_thread_;
    // Video and audio have separate bounded queues, workers and condition variables so audio
    // backlog cannot starve video behind video-overflow clearing and video/audio queue work is
    // isolated (SS4S/NDL hardware calls are serialized inside the sink). Callback enqueue and
    // pause/stop transitions lock media_mutex_; workers check admission/resync under that lock
    // immediately before feeding and never hold it across sink calls. set_background locks
    // pause_mutex_ -> media_mutex_ -> mutex_ without waiting for an in-flight sink feed. Only
    // stop joins the workers and waits for at most one in-flight sink feed/packet per worker.
    std::mutex media_mutex_;
    std::condition_variable video_media_cv_;
    std::condition_variable audio_media_cv_;
    VideoQueue video_queue_;
    AudioQueue audio_queue_;
    std::atomic<bool> media_stopping_{false};
    bool media_keyframe_needed_ = false;  // guarded by media_mutex_
    uint64_t media_keyframe_needed_epoch_ = 0;  // guarded by media_mutex_
    uint64_t media_keyframe_needed_generation_ = 0;  // guarded by media_mutex_
    std::atomic<bool> resync_keyframe_wake_{false};
    application::VideoResyncKeyframeRequests resync_keyframe_requests_;  // guarded by media_mutex_
    AtomicU64 media_video_overflows_{0};
    AtomicU64 media_video_oversize_{0};
    AtomicU64 media_audio_drops_{0};
    AtomicU64 media_resync_drops_{0};
    AtomicU64 media_resync_keyframe_requests_{0};
    AtomicU64 media_resync_keyframe_request_attempts_{0};
    uint64_t logged_media_video_overflows_ = 0;
    uint64_t logged_media_video_oversize_ = 0;
    uint64_t logged_media_audio_drops_ = 0;
    uint64_t logged_media_resync_drops_ = 0;
    uint64_t logged_media_resync_keyframe_requests_ = 0;
    uint64_t logged_media_resync_keyframe_request_attempts_ = 0;
    int64_t last_media_drop_log_ms_ = 0;
    std::mutex media_log_mutex_;
    mutable std::mutex stats_mutex_;
    StreamStats stats_;
    int64_t video_segment_first_ms_ = 0;
    int64_t video_segment_last_ms_ = 0;
    // Per-frame/packet processing on the media worker (not the bounded DTLS receive enqueue):
    // video_onframe covers H.264 inspection + sink feed; audio_onframe covers Opus decode/feed.
    FeedTimingCounter video_onframe_timing_;
    FeedTimingCounter audio_onframe_timing_;
    FeedTimingCounter h264_inspect_timing_;
    mutable std::mutex input_stats_mutex_;
    InputMetrics input_stats_;
    mutable std::mutex rumble_mutex_;
    std::function<void(int gamepad_index, const RumbleState &)> rumble_cb_;
    bool auth_pinned_ = false;
    friend struct StreamStopTestAccess;
    friend struct StreamAudioJitterTestAccess;
};

}  // namespace xs
