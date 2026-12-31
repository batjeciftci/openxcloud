// Stream statistics snapshot exposed by the transport to the HUD. Plain values: core is pure and
// deterministic; thread-safe counters live in the transport adapter and are copied into this snapshot.
#pragma once

#include <cstdint>
#include <string>

namespace xs {

enum class LinkHint : uint8_t { Unknown = 0, Ethernet = 1, Wifi = 2 };

enum class CapReason : uint8_t { Auto = 0, User = 1 };

enum class StreamPathType : uint8_t { Unknown = 0, Lan = 1, Wan = 2, Relay = 3 };

inline const char *stream_path_label(StreamPathType path) {
    switch (path) {
        case StreamPathType::Lan: return "LAN";
        case StreamPathType::Wan: return "WAN";
        case StreamPathType::Relay: return "Relay";
        case StreamPathType::Unknown:
        default: return "";
    }
}

// Cumulative receive-side RTP recovery counters (mirrors RtpRecovery::RecoveryStats).
struct RecoveryCounters {
    uint64_t packets = 0;    // media packets received (first copy)
    uint64_t missing = 0;    // sequence numbers detected missing
    uint64_t recovered = 0;  // missing packets that arrived later (RTX or reordered)
    uint64_t rtx = 0;        // RTX packets received
    uint64_t lost = 0;       // given up on (frame damaged, keyframe requested)
    uint64_t nacks = 0;      // NACK packets sent
    uint64_t plis = 0;       // keyframe requests sent
};

// Fixed-window delivery and recovery metrics. All values are deltas for one window.
struct WindowMetrics {
    uint32_t window_ms = 0;
    uint32_t arrival_packets = 0;  // media arrivals timestamped by the estimator
    uint32_t packets = 0;          // distinct media packets delivered (counter delta)
    uint32_t missing = 0;
    uint32_t recovered = 0;
    uint32_t rtx = 0;
    uint32_t lost = 0;
    uint32_t nacks = 0;
    uint32_t plis = 0;
    uint32_t max_gap_ms = 0;   // max inter-arrival gap
    uint32_t p95_gap_ms = 0;   // 95th percentile inter-arrival gap
    uint32_t jitter_ms = 0;    // arrival-based RTP interarrival jitter (RFC 3550 style)
    uint32_t loss_permille = 0;  // lost / (delivered + lost), per mille
};

// In-order recovery hold episodes: video packets buffered behind a missing sequence gap.
struct RecoveryHoldStats {
    uint64_t holds = 0;           // completed hold episodes
    uint64_t recovered = 0;       // missing packet arrived before the wait expired
    uint64_t wait_expired = 0;    // wait elapsed before NACK retries were exhausted
    uint64_t nack_exhausted = 0;  // all NACK retries were used before the wait expired
    uint64_t memory_bound = 0;    // reorder buffer or missing-map bound forced a drop
    uint64_t overdue = 0;         // missing packet arrived after the wait deadline
    uint32_t max_hold_ms = 0;
    uint32_t last_hold_ms = 0;
};

struct RecoverySnapshot {
    RecoveryCounters counters;
    RecoveryHoldStats holds;
    WindowMetrics window;
    uint32_t reorder_buffer = 0;   // packets held waiting for an earlier sequence number
    uint32_t pending_missing = 0;  // sequence gaps still tracked for NACK/RTX
};

// Input sender diagnostics mirrored from the negotiated InputTransport.
struct InputMetrics {
    bool modern = false;
    uint64_t metadata_sent = 0;
    uint64_t gamepad_changed_sent = 0;
    uint64_t reports_sent = 0;
    uint64_t reports_acked = 0;
    uint64_t retransmits = 0;
    uint64_t frames_built = 0;
    uint64_t queued_sends = 0;          // accepted into libdatachannel's local queue
    uint64_t backpressure_skips = 0;    // deferred while the channel already had a queue
    uint64_t stale_states_dropped = 0;  // coalesced/trimmed stale intermediate input states
    int64_t last_sample_to_send_us = -1;
    int64_t max_sample_to_send_us = 0;
    uint64_t sample_send_spikes = 0;
    int64_t last_ack_rtt_us = -1;
    int64_t max_ack_rtt_us = 0;
    uint64_t ack_rtt_spikes = 0;
    bool pending_unacked = false;
    int64_t pending_since_us = 0;
    uint32_t pending_unacked_ms = 0;
};

// Media-path call timings (sink feeds, transport callbacks, H.264 inspection, buffer query).
struct FeedTimingStats {
    uint64_t calls = 0;
    uint64_t slow_calls = 0;
    int64_t last_us = -1;
    int64_t max_us = 0;
};

struct StreamStats {
    // Video access units handed to the media sink (queue overflow/resync drops excluded), their
    // bytes and IDR count; dropped frames are logged separately. Audio is Opus packets handed to
    // the audio sink after queue drops.
    uint64_t video_frames = 0;
    uint64_t video_bytes = 0;
    uint64_t keyframes = 0;
    uint64_t audio_packets = 0;
    // Active span (ms) between the first and latest decoded video frame in the current
    // foreground segment (0 until at least two frames advance; reset across pause/resume).
    uint32_t video_flowing_ms = 0;

    // Bounded media queue and resync counters (cumulative, receive-side enqueue/worker events).
    uint64_t video_queue_overflows = 0;       // video overflow events clearing queued video
    uint64_t video_queue_oversize = 0;        // oversized video access units dropped at enqueue
    uint64_t audio_queue_drops = 0;           // audio drop events (oldest-dropped/oversize)
    uint64_t resync_dropped_frames = 0;       // deltas dropped while awaiting a resync keyframe
    uint64_t resync_keyframe_requests = 0;    // actual wire keyframe requests sent for resync
    uint64_t resync_keyframe_request_attempts = 0;  // resync generation request attempts

    // Transport / session labels (plain, non-secret; formatter sanitizes before display).
    bool rtt_valid = false;             // network RTT (direct connectivity RTT preferred; data-channel fallback)
    bool rtt_from_ice = false;          // true when rtt_ms came from direct connectivity probe rather than fallback
    uint32_t rtt_ms = 0;
    StreamPathType path_type = StreamPathType::Unknown;
    uint32_t effective_cap_kbps = 0;    // current Auto/user REMB cap after feedback
    CapReason cap_reason = CapReason::Auto;
    LinkHint link_hint = LinkHint::Unknown;
    std::string video_codec;            // e.g. "H.264 Main L4.2"; empty if not negotiated yet
    std::string region;                 // region label only; never a hostname/URI/IP
    std::string backend;                // platform video module name, e.g. "ndl-webos5"
    uint32_t receive_buffer_kib = 0;    // startup UDP SO_RCVBUF probe (0 = not probed)
    uint32_t requested_width = 0;
    uint32_t requested_height = 0;
    bool delivered_resolution_valid = false;
    uint32_t delivered_width = 0;       // from ServerMetadata or H.264 SPS
    uint32_t delivered_height = 0;

    RecoveryCounters recovery;  // cumulative
    RecoveryHoldStats recovery_holds;
    WindowMetrics window;       // latest estimator window
    InputMetrics input;
    FeedTimingStats video_feed;
    FeedTimingStats audio_feed;
    // Media worker per-frame/packet processing (not the bounded DTLS receive enqueue).
    FeedTimingStats video_onframe;
    FeedTimingStats audio_onframe;
    FeedTimingStats h264_inspect;
    FeedTimingStats audio_buffer_query;

    // Queue / keyframe state.
    uint32_t reorder_buffer = 0;
    uint32_t pending_missing = 0;
    uint32_t frame_queue = 0;
    bool keyframe_age_valid = false;
    uint32_t keyframe_age_ms = 0;
};

}  // namespace xs
