// Negotiated Xbox Cloud input sender: V2 transition-counted frames on the unordered unreliable
// channel with reliable client metadata and frame acknowledgements, or the legacy ordered input
// channel fallback. Pure state machine (send callbacks + clock injected) so host tests exercise
// exact encoding, coalescing, backpressure, registration and acknowledgement behaviour.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>

#include "adapters/protocol/xbox/xbox_protocol.hpp"
#include "core/domain/input.hpp"

namespace xs {

struct InputTransportConfig {
    bool modern = false;
    int version = 0;           // legacy input version or V2 unreliable/report/metadata version
    int reliable_version = 0;  // V2 reliable channel version
    bool aggregate_pads = false;  // V2 single logical player: router folds all pads into slot 0
    int64_t legacy_edge_dwell_us = 50000;  // minimum wire dwell between discrete legacy edges
};

enum class InputChannel : uint8_t { Input, ReliableInput, UnreliableInput, Control };

enum class InputSendDisposition : uint8_t {
    Accepted,       // handed to libdatachannel/usrsctp or queued inside its bounded send queue
    Backpressured,  // local channel queue is above the input cap; retry soon
    Closed,         // channel missing/closed or send rejected
};

struct InputTransportChannels {
    bool input = false;
    bool reliable_input = false;
    bool unreliable_input = false;
    bool control = false;
};

using InputSendFn = std::function<InputSendDisposition(InputChannel, const uint8_t *, size_t)>;

// rtc::DataChannel::send(binary) returns false when the message was queued behind a full SCTP
// send buffer (bufferedAmount grew) or dropped because SCTP is not connected; closed channels
// throw. Callers drain the local queue first, so a nonzero buffered amount after false identifies
// the accepted/queued case.
inline bool datachannel_send_accepted(bool send_result, bool channel_open, bool channel_closed,
                                      size_t buffered_after) {
    if (send_result) return true;
    if (channel_closed || !channel_open) return false;
    return buffered_after > 0;
}

class InputTransport {
public:
    static constexpr int64_t kNoDeadline = std::numeric_limits<int64_t>::max();
    static constexpr int64_t kMinSendIntervalUs = 8000;      // modern changed-frame cadence
    static constexpr int64_t kLegacyStateDwellUs = 50000;    // keep queued legacy edges visible at 30 fps
    static constexpr int64_t kLegacy60FpsDwellUs = 40000;    // 60 fps stream: >2x 60 fps, >1x 30 Hz UI frame
    static constexpr int64_t kLegacyStallCoalesceUs = 100000;  // backpressure duration that counts as a stall
    static constexpr int64_t kLegacyStallRecentUs = 100000;    // keep only recent edges when recovering from a stall
    // Ack-silent / no-known-RTT fast burst is 5 x 16 ms (8 x 16 ms for a frame that releases
    // an active button, trigger or stick), then 32/64/100 ms latest-state refreshes. Worst-case
    // recovery after a whole fast burst is lost is 112 ms for ordinary state and 160 ms for a
    // release (<= 200 ms), bounded at 100 ms idle refresh afterwards. With a known ack RTT the
    // burst scales to 2x RTT capped at 500 ms / 32 retries, then the same 32/64/100 ms ramp:
    // worst-case recovery after the whole fast burst is lost is 32 * 16 + 32 = 544 ms.
    static constexpr int64_t kRetransmitIntervalUs = 16000;  // 16 ms V2 fast retry until acked
    static constexpr uint32_t kInitialFastRetransmits = 5;   // 16 ms retries without a known ack RTT
    static constexpr uint32_t kReleaseFastRetransmits = 8;   // release frames get a longer fast burst
    static constexpr uint32_t kMaxFastRetransmits = 32;      // cap for RTT-scaled fast retry burst
    static constexpr int64_t kMaxFastRetransmitWindowUs = 500000;  // cap for RTT-scaled fast retries
    static constexpr int64_t kSlowRampShortUs = 32000;       // first post-burst latest-state refresh
    static constexpr int64_t kSlowRampMidUs = 64000;         // second post-burst latest-state refresh
    static constexpr int64_t kSlowRetransmitIntervalUs = 100000;  // steady 10 Hz idle refresh
    static constexpr int64_t kMetadataSettleUs = 8000;       // metadata must precede first report
    static constexpr int64_t kBackpressureRetryUs = 8000;
    static constexpr int64_t kClosedRetryUs = 50000;
    static constexpr int64_t kLegacyHeartbeatUs = 500000;  // 2 Hz state refresh
    static constexpr int64_t kSampleSendSpikeThresholdUs = 50000;  // 50 ms sample->send
    static constexpr int64_t kAckRttSpikeThresholdUs = 250000;     // 250 ms ack RTT

    struct Stats {
        uint64_t metadata_sent = 0;
        uint64_t gamepad_changed_sent = 0;
        uint64_t reports_sent = 0;
        uint64_t reports_acked = 0;
        uint64_t retransmits = 0;
        uint64_t retransmits_backed_off = 0;
        uint64_t frames_built = 0;
        uint64_t release_frames = 0;
        uint64_t release_immediate_sends = 0;
        uint64_t legacy_reports_sent = 0;
        uint64_t backpressure_skips = 0;
        int64_t last_sample_to_send_us = -1;  // capture -> accepted report, latest sample
        int64_t max_sample_to_send_us = 0;
        uint64_t sample_send_spikes = 0;
        int64_t last_ack_rtt_us = -1;         // latest ack from last accepted send
        int64_t max_ack_rtt_us = 0;
        uint64_t ack_rtt_spikes = 0;
        uint32_t last_ack_frame_id = 0;
        uint8_t last_report_pad_count = 0;
    };

    InputTransport(InputTransportConfig config, InputSendFn send);

    // Called with the latest channel/handshake/transport snapshot on every input-loop wake.
    // Transitions reset per-channel metadata/state exactly like the reference input worker.
    // Client metadata is sent as soon as its input channel opens; media_ready gates controller
    // registration and reports until decoded video is flowing (callers without media keep true).
    void set_ready(bool handshake_done, const InputTransportChannels &channels, bool media_ready = true);
    // Effective pads/mask from the controller router. Mask is normalized to include pad 0.
    // captured_us is when the source snapshot was sampled (0 = unknown, e.g. host tests).
    void set_input(const GamepadState pads[4], uint8_t mask, int64_t captured_us = 0);
    // Accepts an ack for any unacknowledged frame (reference semantics); now_us times ack RTT.
    bool acknowledge(uint32_t frame_id, int64_t now_us = 0);
    void tick(int64_t now_us);
    int64_t next_wake_us(int64_t now_us) const;

    const InputTransportConfig &config() const { return config_; }
    bool modern() const { return config_.modern; }
    const Stats &stats() const { return stats_; }
    bool modern_pending_unacked() const { return config_.modern && pending_unacked_; }
    uint32_t modern_pending_frame_id() const { return latest_frame_.frame_id; }
    int64_t modern_pending_since_us() const { return pending_since_us_; }
    uint8_t registered_mask() const { return registered_mask_; }
    uint8_t desired_mask() const { return input_mask_; }
    bool metadata_sent() const { return config_.modern ? metadata_sent_ : legacy_metadata_sent_; }

private:
    static constexpr size_t kMaxPendingFrames = 120;
    static constexpr size_t kMaxLegacyQueue = 64;

    struct PendingFrame {
        uint32_t frame_id = 0;
        int64_t first_sent_us = 0;
        int64_t last_sent_us = 0;
    };
    struct LegacyQueuedState {
        GamepadState pads[4] = {};
        uint8_t mask = 1;
        int64_t captured_us = 0;
    };

    uint32_t next_token();
    uint32_t next_frame_id();
    void reset_modern_state();
    void reset_legacy_cache();
    bool input_state_changed(const GamepadState pads[4], uint8_t mask) const;
    void normalize_input(const GamepadState pads[4], uint8_t mask);
    void sync_modern_slots();
    bool modern_trackable() const;
    bool registration_diff(uint8_t &diff) const;
    bool flush_registration(int64_t now_us);
    bool legacy_dirty() const;
    bool legacy_edge_changed(const GamepadState pads[4], uint8_t mask, uint8_t previous_mask) const;
    bool legacy_state_has_discrete_input(const GamepadState pads[4], uint8_t mask) const;
    int64_t legacy_edge_dwell_us() const;
    GamepadState legacy_wire_pad(const GamepadState &state, int index) const;
    size_t legacy_held_analog_entries(LegacyGamepadEntry out[4]) const;
    bool legacy_next_wire_state(LegacyQueuedState &selected, uint8_t &previous_mask) const;
    bool same_legacy_edge_key(const LegacyQueuedState &state, const GamepadState pads[4], uint8_t mask) const;
    void enqueue_legacy_state(const GamepadState pads[4], uint8_t mask, int64_t captured_us);
    void note_legacy_backpressure(int64_t now_us);
    void trim_legacy_stalled_queue(int64_t now_us);
    void record_sample_delay(int64_t delay_us);
    PendingFrame &pending_at(size_t i);
    const PendingFrame &pending_at(size_t i) const;
    void clear_pending_frames();
    void push_pending_frame(uint32_t frame_id);
    bool mark_pending_frame_sent(uint32_t frame_id, int64_t now_us);
    uint32_t fast_retransmit_limit() const;
    uint32_t frame_fast_retransmit_limit() const;
    int64_t retransmit_interval_us() const;
    void build_modern_frame();
    bool legacy_selected_releases(const GamepadState pads[4], uint8_t mask) const;

    InputTransportConfig config_;
    InputSendFn send_;
    Stats stats_;

    bool handshake_done_ = false;
    bool media_ready_ = true;
    InputTransportChannels channels_;

    // Registration is part of the control-channel bootstrap.
    uint8_t input_mask_ = 1;
    uint8_t registered_mask_ = 0;
    int64_t registration_retry_at_us_ = 0;

    // Shared monotonic token sequence.
    uint32_t token_ = 0;

    GamepadState pads_[4] = {};

    // Modern V2 state.
    ModernGamepadSlot slots_[4];
    uint32_t frame_id_counter_ = 0;
    ModernInputFrame latest_frame_{};
    bool has_latest_frame_ = false;
    bool pending_unacked_ = false;
    uint32_t latest_frame_retransmits_ = 0;
    uint32_t latest_frame_slow_retransmits_ = 0;
    bool latest_frame_release_ = false;
    bool modern_dirty_ = false;
    bool modern_pending_release_ = false;
    bool modern_needs_sync_ = true;
    bool metadata_sent_ = false;
    int64_t metadata_sent_us_ = 0;
    bool have_sent_report_ = false;
    bool have_sent_frame_ = false;
    ModernInputFrame last_sent_frame_{};
    uint32_t last_sent_frame_id_ = 0;
    int64_t last_sent_us_ = 0;
    int64_t metadata_retry_at_us_ = 0;
    int64_t report_retry_at_us_ = 0;
    int64_t pending_since_us_ = 0;
    int64_t pending_change_us_ = 0;       // oldest unbuilt source change
    int64_t latest_frame_change_us_ = 0;  // source change included in the newest built frame
    std::array<PendingFrame, kMaxPendingFrames> pending_frames_{};
    size_t pending_head_ = 0;
    size_t pending_count_ = 0;

    // Legacy v1 state.
    bool legacy_metadata_sent_ = false;
    bool legacy_have_sent_ = false;
    GamepadState legacy_last_sent_[4] = {};
    uint8_t legacy_last_sent_mask_ = 0;
    int64_t legacy_last_sent_us_ = 0;
    bool legacy_edge_sent_ = false;
    int64_t legacy_last_edge_sent_us_ = 0;
    int64_t legacy_backpressure_since_us_ = 0;
    int64_t legacy_metadata_retry_at_us_ = 0;
    std::deque<LegacyQueuedState> legacy_queue_;
};

}  // namespace xs
