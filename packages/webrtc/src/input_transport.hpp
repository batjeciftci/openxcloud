// Negotiated Xbox Cloud input sender: V2 transition-counted frames on the unordered unreliable
// channel with reliable client metadata and frame acknowledgements, or the legacy ordered input
// channel fallback. Pure state machine (send callbacks + clock injected) so host tests exercise
// exact encoding, coalescing, retries, registration and acknowledgement behaviour.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <limits>

#include "xbox_protocol.hpp"
#include "domain/input.hpp"
#include "ports/log_port.hpp"

namespace xs {

struct InputTransportConfig {
    bool modern = false;
    int version = 0;           // legacy input version or V2 unreliable/report/metadata version
    int reliable_version = 0;  // V2 reliable channel version
    bool aggregate_pads = false;  // V2 single logical player: router folds all pads into slot 0
};

enum class InputChannel : uint8_t { Input, ReliableInput, UnreliableInput, Control };

enum class InputSendDisposition : uint8_t {
    Accepted,       // handed directly to libdatachannel/usrsctp
    Queued,         // accepted into libdatachannel's local send queue; channel now backpressured
    Backpressured,  // channel already has a queued backlog; message was not handed to it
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
// throw. A nonzero buffered amount after false identifies the accepted/queued case.
inline bool datachannel_send_accepted(bool send_result, bool channel_open, bool channel_closed,
                                      size_t buffered_after) {
    if (send_result) return true;
    if (channel_closed || !channel_open) return false;
    return buffered_after > 0;
}

// Hands one message to an open input channel. Any existing local queued backlog (bufferedAmount
// > 0) is real backpressure: refuse to append another message so callers keep only the newest
// state instead of growing a stale queue. There is no byte-size threshold. A message that
// libdatachannel itself queues (send() false with bufferedAmount > 0) is reported as Queued.
// libdatachannel exposes only its own send queue; bytes already accepted by usrsctp but still
// unacknowledged are invisible here, so that case has no reliable backpressure signal.
template <typename Channel, typename MakeText, typename MakeBinary>
InputSendDisposition send_input_channel_message(InputChannel channel, Channel &dc,
                                                const uint8_t *data, size_t size,
                                                MakeText &&make_text, MakeBinary &&make_binary) {
    if (!dc.isOpen() || !data || size == 0) return InputSendDisposition::Closed;
    if (dc.bufferedAmount() > 0) return InputSendDisposition::Backpressured;
    bool sent = false;
    try {
        if (channel == InputChannel::Control)
            sent = dc.send(make_text(data, size));
        else
            sent = dc.send(make_binary(data, size));
    } catch (const std::exception &e) {
        LOGD("input", "Input send failed: %s", e.what());
        return InputSendDisposition::Closed;
    }
    const bool open_after = dc.isOpen();
    if (!datachannel_send_accepted(sent, open_after, !open_after, dc.bufferedAmount()))
        return InputSendDisposition::Closed;
    return sent ? InputSendDisposition::Accepted : InputSendDisposition::Queued;
}

class InputTransport {
public:
    static constexpr int64_t kNoDeadline = std::numeric_limits<int64_t>::max();
    // V2 edges send immediately; analog-only updates coalesce for 8 ms and unchanged reports
    // retry every 16 ms, bounded when the server never acknowledges.
    static constexpr int64_t kRetransmitIntervalUs = 16000;
    static constexpr int64_t kAnalogSendIntervalUs = 8000;
    static constexpr int64_t kEdgeDrainIntervalUs = 8000;
    static constexpr uint8_t kUnackedRepeatLimit = 3;
    static constexpr uint8_t kAckStallRepeatLimit = 8;
    static constexpr int64_t kPhysicalitySettleUs = 16000;   // idle settle after the last input change
    static constexpr int64_t kMetadataSettleUs = 8000;       // metadata must precede first report
    static constexpr int64_t kBackpressureRetryUs = 8000;    // queued send backlog retry/poll
    static constexpr int64_t kClosedRetryUs = 50000;
    // Unchanged-state refresh: the console ends Remote Play with KickForNoClientConnection
    // when no input report arrives for about a minute, and reference clients resend the
    // current slot state continuously (unchanged slot every 50 ms). 2 Hz keeps that
    // liveness contract without the removed 60 Hz idle traffic.
    static constexpr int64_t kKeepAliveIntervalUs = 500000;
    static constexpr int64_t kLegacyStallTrimUs = 100000;    // sustained backpressure before trim
    static constexpr int64_t kLegacyStallRecentUs = 100000;  // keep snapshots captured this recently
    static constexpr int64_t kSampleSendSpikeThresholdUs = 50000;  // 50 ms sample->send
    static constexpr int64_t kAckRttSpikeThresholdUs = 250000;     // 250 ms ack RTT

    struct Stats {
        uint64_t metadata_sent = 0;
        uint64_t gamepad_changed_sent = 0;
        uint64_t reports_sent = 0;
        uint64_t reports_acked = 0;
        uint64_t retransmits = 0;
        uint64_t frames_built = 0;
        uint64_t queued_sends = 0;          // accepted into libdatachannel's local queue
        uint64_t backpressure_skips = 0;    // deferred while the channel already had a queue
        uint64_t stale_states_dropped = 0;  // coalesced/trimmed stale intermediate input states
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
    void note_channel_writable() {
        if (backpressured_) report_retry_at_us_ = 0;
    }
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
        uint32_t physicality[4] = {};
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
    void sync_modern_slots_state(const GamepadState pads[4], uint8_t mask);
    void drain_modern_backlog(int64_t now_us);
    bool modern_trackable() const;
    bool registration_diff(uint8_t &diff) const;
    bool flush_registration(int64_t now_us);
    bool same_pending_edge_key(const LegacyQueuedState &state, const GamepadState pads[4], uint8_t mask) const;
    bool enqueue_pending_state(const GamepadState pads[4], uint8_t mask, int64_t captured_us);
    void push_pending_state(LegacyQueuedState next);
    void reset_physicality_settle_schedule();
    void note_backpressured(int64_t now_us);
    void note_send_accepted();
    void trim_legacy_stalled_queue(int64_t now_us);
    void maybe_schedule_modern_settle(int64_t now_us);
    void maybe_schedule_legacy_settle(int64_t now_us);
    void apply_legacy_settle();
    void record_sample_delay(int64_t delay_us);
    double wire_timestamp_ms(int64_t now_us) const;
    PendingFrame &pending_at(size_t i);
    const PendingFrame &pending_at(size_t i) const;
    void clear_pending_frames();
    void push_pending_frame(uint32_t frame_id);
    bool mark_pending_frame_sent(uint32_t frame_id, int64_t now_us);
    void build_modern_frame();
    uint8_t repeat_limit() const {
        return received_ack_ ? kAckStallRepeatLimit : kUnackedRepeatLimit;
    }

    InputTransportConfig config_;
    InputSendFn send_;
    Stats stats_;

    bool handshake_done_ = false;
    bool media_ready_ = true;
    bool backpressured_ = false;  // gameplay channel last reported Queued/Backpressured
    InputTransportChannels channels_;

    // Registration is part of the control-channel bootstrap.
    uint8_t input_mask_ = 1;
    uint8_t registered_mask_ = 0;
    int64_t registration_retry_at_us_ = 0;

    // Shared monotonic token sequence.
    uint32_t token_ = 0;
    int64_t wire_origin_us_ = 0;
    bool wire_origin_set_ = false;
    int64_t last_report_us_ = -1;

    GamepadState pads_[4] = {};

    // Modern V2 state.
    ModernGamepadSlot slots_[4];
    uint32_t frame_id_counter_ = 0;
    ModernInputFrame latest_frame_{};
    bool has_latest_frame_ = false;
    bool pending_unacked_ = false;
    bool received_ack_ = false;
    uint8_t unacked_repeats_ = 0;
    int64_t last_edge_send_us_ = 0;
    bool analog_pending_ = false;
    int64_t analog_due_us_ = 0;
    bool modern_dirty_ = false;
    bool modern_needs_sync_ = true;
    bool metadata_sent_ = false;
    int64_t metadata_sent_us_ = 0;
    bool have_sent_report_ = false;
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

    // Official idle physicality settle for both modes (shared timer, per-mode emission).
    bool input_changed_since_settle_ = false;
    bool physicality_settle_scheduled_ = false;
    int64_t physicality_settle_at_us_ = 0;

    // Legacy v1 state.
    bool legacy_metadata_sent_ = false;
    bool legacy_have_sent_ = false;
    int64_t legacy_backpressure_since_us_ = 0;
    GamepadState legacy_last_sent_[4] = {};
    uint32_t legacy_last_sent_phys_[4] = {};
    uint8_t legacy_last_sent_mask_ = 0;
    int64_t legacy_metadata_retry_at_us_ = 0;
    std::deque<LegacyQueuedState> pending_states_;  // legacy history or V2 edges during backpressure
    uint32_t acknowledged_frame_id_ = 0;
};

}  // namespace xs
