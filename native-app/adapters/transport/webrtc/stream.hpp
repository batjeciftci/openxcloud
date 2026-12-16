// xCloud streaming session: cloud session lifecycle (play -> poll state -> LPT /connect ->
// configuration -> SDP/ICE exchange -> keepalive -> DELETE) + libdatachannel WebRTC + the
// data-channel handshake and 60 Hz input reports. Forked from xbStreamTV's xHome stream.
// Protocol: PROTOCOL.md §2-§4.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <rtc/rtc.hpp>

#include "adapters/protocol/xbox/http.hpp"
#include "core/application/media_policy.hpp"
#include "core/application/network_policy.hpp"
#include "core/ports/session_auth_port.hpp"
#include "adapters/transport/webrtc/rtp_recovery.hpp"
#include "adapters/transport/webrtc/stream_pause_control.hpp"
#include "core/domain/console.hpp"
#include "core/domain/input.hpp"
#include "core/domain/stats.hpp"
#include "core/ports/media_ports.hpp"

namespace xs {

struct StreamOptions {
    // Web/xbox.com device profile: "windows" = 1080p tier, "android" = 720p tier (PROTOCOL.md §2.1).
    std::string os_name = "android";
    unsigned max_kbps = 0;            // user video bitrate cap sent as REMB; 0 = Auto (policy ceiling)
    int width = 1280, height = 720;   // display size reported to the cloud service
    int max_fps = 30;                 // SDP max-fr hint (webOS 4 NDL API1 policy <= 30 fps); 0 = omit
    std::string locale = "en-US";     // UI language hint
    int tz_offset_minutes = 0;        // local time offset from UTC
    // 0 Auto (Main for 60 fps with Baseline fallback, Baseline otherwise), 1 Compatibility
    // (H.264 Baseline only), 2 Higher quality (Main profile first).
    int h264_profile = 0;
    // Prefer server ICE candidates with an IPv6 address (falls back to IPv4 candidates).
    bool prefer_ipv6 = false;
    // Platform hints for the adaptive network policy and HUD (labels never contain secrets/IPs).
    LinkHint link_hint = LinkHint::Unknown;
    std::string region;                 // region label only
    std::string backend;                // platform video module name
    uint32_t receive_buffer_kib = 0;    // startup UDP SO_RCVBUF probe result
    // Session progress text for the UI (called from the worker thread while start() blocks).
    std::function<void(const std::string &)> on_status;
};

class Stream {
public:
    Stream(ports::SessionAuthPort &auth, MediaSink &sink, StreamOptions options = {});
    ~Stream();

    // Starts a cloud session for title_id and connects. Blocks until media is flowing or throws.
    void start(const std::string &title_id);
    // Lists the account's Xbox consoles for Remote Play (xHome). Throws if unavailable.
    std::vector<Console> list_consoles();
    // Starts a Remote Play session on the console with server_id and connects.
    void start_console(const std::string &server_id);
    // Ends the session (also called by the destructor): stops threads, closes peer, DELETE session.
    void stop();

    // Abandons start() from another thread: its waits throw Cancelled soon after.
    struct Cancelled : std::runtime_error {
        Cancelled() : std::runtime_error("Connection cancelled") {}
    };
    void cancel() {
        cancelled_ = true;
        cv_.notify_all();
    }

    enum class EndReason { None, ConsoleDisconnected, ConnectionLost };
    EndReason end_reason() const { return end_reason_; }
    // Seconds left after the service's idle warning (WarningForBeingIdle), during the 10 s after it; else 0.
    int idle_kick_seconds() const;
    std::string end_detail() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return end_detail_;
    }

    bool running() const { return running_ && !ended_; }
    void request_keyframe();
    // Paused/background state: gates incoming media/RTCP before RTCP recovery/reception and
    // suppresses keyframe requests, adaptive windows, REMB and audio decode/feed while keepalive
    // and the session stay alive. Resume re-applies the cap once. Live PiP (picture_in_picture
    // without background) keeps media flowing.
    void set_background(bool enabled);
    void set_picture_in_picture(bool enabled);
    bool background() const { return pause_control_.paused(); }

    // TV remote virtual gamepad (gamepad 0 unless physical pads are connected).
    void send_gamepad(uint16_t buttons);
    // Physical pads 0..3 (local co-op) with an active bitmask; suppresses the remote virtual pad when non-empty.
    void set_gamepads(const GamepadState pads[4], uint8_t mask);
    void set_gamepad(const GamepadState &pad);
    void clear_gamepad();

    StreamStats stats() const;
    const RecoveryStats *recovery_stats() const;
    // Current effective video bitrate cap in kbit/s (Auto ceiling, user cap or adaptive reduction).
    unsigned bitrate_cap_kbps() const { return bitrate_cap_kbps_.load(); }
    bool network_trouble() const { return network_trouble_.load(); }
    // Negotiated H.264 profile/level parsed from the SDP answer (e.g. "H.264 Main L4.2").
    std::string video_codec_info() const;

private:
    Headers gssv_headers();
    Response api(const std::string &method, const std::string &path, const json &body = nullptr,
                 const Headers &extra = {});
    Response session_api(const std::string &method, const std::string &suffix, const json &body = nullptr,
                         const Headers &extra = {});
    json poll_exchange(const std::string &suffix, int timeout_s);
    void status(const std::string &text);
    void wait_provisioned();
    void fetch_configuration();
    void setup_peer();
    void negotiate();
    void on_message_channel(const std::string &msg);
    void on_input_channel(const rtc::binary &data);
    void after_handshake();
    void send_text(const std::shared_ptr<rtc::DataChannel> &dc, const std::string &s);
    void background_loop();
    void input_loop();
    void send_input_report();
    void queue_frame_metadata(uint32_t rtp_ts);
    void send_bitrate_cap();
    void send_bitrate_cap_locked();
    void sample_rtt();
    std::shared_ptr<RtpRecovery> recovery_shared() const;
    rtc::binary input_header(uint16_t report_type, size_t total);
    void end(EndReason why);
    void check_cancel() const {
        if (cancelled_) throw Cancelled();
    }

    ports::SessionAuthPort &auth_;
    MediaSink &sink_;
    StreamOptions options_;
    bool home_mode_ = false;  // false = xCloud session, true = xHome Remote Play session
    std::string base_, session_path_, transfer_uri_;

    // Declared before pc_ so media-handler gates referencing it cannot outlive it on teardown.
    StreamPauseControl pause_control_;
    std::shared_ptr<rtc::PeerConnection> pc_;
    std::shared_ptr<rtc::Track> audio_, video_;
    std::shared_ptr<rtc::DataChannel> chat_, control_, input_, message_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::mutex input_wake_mutex_;
    std::condition_variable input_wake_cv_;
    std::atomic<bool> input_dirty_{false};
    bool gathering_done_ = false;
    std::atomic<bool> handshake_done_{false}, keyframe_wanted_{false};
    std::mutex pause_mutex_;
    std::atomic<bool> picture_in_picture_{false};
    mutable std::mutex recovery_mutex_;
    std::shared_ptr<RtpRecovery> recovery_;
    std::atomic<bool> running_{false}, ended_{false}, cancelled_{false};
    std::atomic<uint32_t> input_seq_{1};
    std::atomic<int> keepalive_s_{20};
    std::atomic<unsigned> bitrate_cap_kbps_{0};
    application::NetworkPolicy network_policy_;
    std::atomic<CapReason> cap_reason_{CapReason::Auto};
    std::atomic<int> rtt_ms_{-1};
    std::atomic<int64_t> last_keyframe_ms_{0};
    std::atomic<bool> network_trouble_{false};
    mutable std::mutex codec_mutex_;
    std::string video_codec_info_;
    std::string end_detail_;
    std::atomic<int64_t> idle_kick_at_ms_{0}, idle_warned_at_ms_{0};  // steady-clock ms; 0 = no warning
    struct FrameMeta {
        uint32_t rtp_ts, arrival_ms;
    };
    std::vector<FrameMeta> frame_meta_;
    mutable std::mutex meta_mutex_;
    std::mutex pad_mutex_;
    GamepadState pads_[4];
    uint8_t pads_mask_ = 0;
    std::atomic<uint8_t> pending_add_{0}, pending_remove_{0};
    uint16_t remote_buttons_ = 0;
    std::atomic<EndReason> end_reason_{EndReason::None};
    std::thread background_, input_thread_;
    mutable std::mutex stats_mutex_;
    StreamStats stats_;
    bool auth_pinned_ = false;
};

}  // namespace xs
