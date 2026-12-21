#include "adapters/transport/webrtc/stream.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>

#include "adapters/protocol/xbox/xbox_protocol.hpp"
#include "adapters/transport/webrtc/stream_clock.hpp"
#include "core/ports/log_port.hpp"

namespace xs {

using stream_detail::steady_us;

void Stream::on_input_channel(const uint8_t *data, size_t size, const char *channel) {
    if (!data || size == 0) return;
    input_feedback_packets_.fetch_add(1, std::memory_order_relaxed);
    if (size < 2) return;
    uint16_t type = 0;
    memcpy(&type, data, 2);
    if (input_config_.modern && (type & 1024)) {  // unreliableInputAcknowledgement: u16 flags, u32 frameID
        input_ack_packets_.fetch_add(1, std::memory_order_relaxed);
        uint32_t frame_id = 0;
        if (parse_modern_input_ack(data, size, frame_id)) {
            const int64_t received_us = steady_us();
            {
                std::lock_guard<std::mutex> lock(input_wake_mutex_);
                if (pending_acks_.size() >= 128) pending_acks_.pop_front();
                pending_acks_.push_back({frame_id, received_us});
                input_wake_pending_ = true;
            }
            input_wake_cv_.notify_one();
        } else {
            input_malformed_ack_packets_.fetch_add(1, std::memory_order_relaxed);
            if (!logged_bad_feedback_.exchange(true, std::memory_order_relaxed))
                LOGW("input", "Malformed modern input acknowledgement on %s (%zu bytes, flags=0x%04x)",
                     channel ? channel : "?", size, type);
        }
    }
    const bool wide_flags = input_config_.version >= 8;
    const size_t flag_bytes = wide_flags ? 2 : 1;
    const uint16_t flags = wide_flags ? type : static_cast<uint16_t>(data[0]);
    const bool recognized = (flags & (1024 | 16 | 128)) != 0;
    if ((flags & 16) && size >= flag_bytes + 8) {  // ServerMetadata: flags, u32 height, u32 width
        uint32_t h = 0, w = 0;
        memcpy(&h, data + flag_bytes, 4);
        memcpy(&w, data + flag_bytes + 4, 4);
        LOGI("input", "ServerMetadata: %ux%u", w, h);
        record_delivered_resolution(w, h, "ServerMetadata");
    }
    if ((flags & 128) && size >= flag_bytes + 6) {  // Vibration: flags, type, index, 4 motor %
        const uint8_t *b = data;
        const size_t o = flag_bytes;
        LOGD("input", "Vibration: pad %d motors L=%d R=%d LT=%d RT=%d", static_cast<int>(b[o + 1]),
             static_cast<int>(b[o + 2]), static_cast<int>(b[o + 3]), static_cast<int>(b[o + 4]),
             static_cast<int>(b[o + 5]));
    }
    if (input_config_.modern && !recognized &&
        !logged_unrecognized_feedback_.exchange(true, std::memory_order_relaxed))
        LOGW("input", "Unrecognized modern input feedback on %s (%zu bytes, flags=0x%04x)",
             channel ? channel : "?", size, type);
}

// Single coalescing input entry point: the router gates paused/menu/PiP states to neutral and
// resumes live state directly, so the transport sees one canonical stream of pad snapshots.
void Stream::set_input_state(const GamepadState pads[4], uint8_t mask) {
    bool active = false;
    for (int i = 0; i < 4; i++) {
        if (!(mask & (1u << i))) continue;
        const GamepadState &p = pads[i];
        if (p.buttons || p.lx || p.ly || p.rx || p.ry || p.lt || p.rt) active = true;
    }
    if (active) idle_kick_at_ms_.store(0);
    InputSample sample;
    for (int i = 0; i < 4; i++) sample.pads[i] = pads[i];
    sample.mask = mask;
    sample.captured_us = steady_us();
    // Coalesce analog tail updates, compact analog-only history under backlog, and preserve
    // every button/mask edge up to the bounded hard edge capacity.
    const auto enqueued = input_handoff_.push(sample);
    if (enqueued == application::InputEnqueueResult::DroppedOldestEdge) {
        dropped_input_samples_.fetch_add(1, std::memory_order_relaxed);
        dropped_edge_input_samples_.fetch_add(1, std::memory_order_relaxed);
    }
    {
        std::lock_guard<std::mutex> lock(input_wake_mutex_);
        input_wake_pending_ = true;
    }
    input_wake_cv_.notify_one();
}

void Stream::wake_input() {
    {
        std::lock_guard<std::mutex> lock(input_wake_mutex_);
        input_wake_pending_ = true;
    }
    input_wake_cv_.notify_one();
}

InputSendDisposition Stream::send_input_bytes(InputChannel channel, const uint8_t *data, size_t size) {
    std::shared_ptr<rtc::DataChannel> dc;
    switch (channel) {
        case InputChannel::Control: dc = control_; break;
        case InputChannel::Input: dc = input_; break;
        case InputChannel::ReliableInput: dc = reliable_input_; break;
        case InputChannel::UnreliableInput: dc = unreliable_input_; break;
    }
    if (!dc || !dc->isOpen() || !data || size == 0) return InputSendDisposition::Closed;
    // V2 unreliable gamepad reports bypass the client buffer gate to match the official client
    // (libdatachannel/SCTP queues them); legacy input, reliable metadata and control keep the
    // bounded queued backlog.
    if (input_send_backpressured(channel, dc->bufferedAmount(), size))
        return InputSendDisposition::Backpressured;
    bool sent = false;
    try {
        if (channel == InputChannel::Control) {
            std::string text(reinterpret_cast<const char *>(data), size);
            sent = dc->send(std::move(text));
        } else {
            rtc::binary bytes(size);
            memcpy(bytes.data(), data, size);
            sent = dc->send(std::move(bytes));
        }
    } catch (const std::exception &e) {
        LOGD("input", "Input send failed: %s", e.what());
        return InputSendDisposition::Closed;
    }
    const bool open_after = dc->isOpen();
    const bool accepted = datachannel_send_accepted(sent, open_after, !open_after, dc->bufferedAmount());
    return accepted ? InputSendDisposition::Accepted : InputSendDisposition::Closed;
}

void Stream::input_loop() {
    int64_t next_deadline_us = InputTransport::kNoDeadline;
    int64_t control_auth_retry_us = 0;
    control_bootstrap_.configure(!options_.resolution_alias.empty());
    std::deque<InputSample> samples;
    std::deque<PendingAck> acks;
    while (true) {
        samples.clear();
        acks.clear();
        InputTransportChannels channels;
        bool handshake = false;
        bool media_ready = false;
        {
            std::unique_lock<std::mutex> lock(input_wake_mutex_);
            auto ready = [this] { return !running_.load() || ended_.load() || input_wake_pending_; };
            if (next_deadline_us == InputTransport::kNoDeadline) {
                input_wake_cv_.wait(lock, ready);
            } else {
                const auto deadline =
                    std::chrono::steady_clock::time_point(std::chrono::microseconds(next_deadline_us));
                input_wake_cv_.wait_until(lock, deadline, ready);
            }
            if (!running_.load() || ended_.load()) break;
            input_wake_pending_ = false;
            handshake = handshake_done_.load(std::memory_order_acquire);
            channels.control = control_channel_open_.load(std::memory_order_acquire);
            channels.input = input_channel_open_.load(std::memory_order_acquire);
            channels.reliable_input = reliable_channel_open_.load(std::memory_order_acquire);
            channels.unreliable_input = unreliable_channel_open_.load(std::memory_order_acquire);
            media_ready = media_ready_.load(std::memory_order_acquire);
            input_handoff_.drain(samples);
            acks.swap(pending_acks_);
        }
        if (!input_transport_) break;
        input_transport_->set_ready(handshake, channels, media_ready);
        for (const auto &sample : samples)
            input_transport_->set_input(sample.pads, sample.mask, sample.captured_us);
        for (const auto &ack : acks) {
            if (input_transport_->acknowledge(ack.frame_id, ack.received_us)) input_acks_matched_++;
        }

        if (control_open_prev_ != channels.control) {
            control_open_prev_ = channels.control;
            control_bootstrap_.channel_closed();
            control_resolution_retry_us_ = 0;
            control_auth_retry_us = 0;
        }
        const int64_t now_us = steady_us();
        const bool input_channels_open =
            input_config_.modern ? (channels.reliable_input && channels.unreliable_input) : channels.input;
        if (handshake && channels.control && input_channels_open) {
            if (control_bootstrap_.should_send_resolution() && now_us >= control_resolution_retry_us_) {
                const std::string msg = make_user_requested_resolution_update_message(options_.resolution_alias);
                const auto disposition = send_input_bytes(InputChannel::Control,
                                                          reinterpret_cast<const uint8_t *>(msg.data()), msg.size());
                if (disposition == InputSendDisposition::Accepted) {
                    control_bootstrap_.mark_resolution_sent();
                    control_resolution_retry_us_ = 0;
                    LOGI("input", "Preferred resolution update queued (alias=%s)",
                         options_.resolution_alias.c_str());
                } else if (disposition == InputSendDisposition::Backpressured) {
                    control_resolution_retry_us_ = now_us + InputTransport::kBackpressureRetryUs;
                } else {
                    control_resolution_retry_us_ = now_us + InputTransport::kClosedRetryUs;
                }
            }
            if (control_bootstrap_.should_send_authorization() && now_us >= control_auth_retry_us) {
                const std::string msg = make_authorization_request_message();
                const auto disposition = send_input_bytes(InputChannel::Control,
                                                          reinterpret_cast<const uint8_t *>(msg.data()), msg.size());
                if (disposition == InputSendDisposition::Accepted) {
                    control_bootstrap_.mark_authorization_sent();
                    control_auth_retry_us = 0;
                    LOGI("input", "Control authorization queued");
                } else if (disposition == InputSendDisposition::Backpressured) {
                    control_auth_retry_us = now_us + InputTransport::kBackpressureRetryUs;
                } else {
                    control_auth_retry_us = now_us + InputTransport::kClosedRetryUs;
                }
            }
        }

        input_transport_->tick(now_us);
        const auto &stats = input_transport_->stats();
        const bool modern = input_transport_->modern();
        const int version = input_transport_->config().version;
        if (stats.metadata_sent > logged_input_metadata_) {
            logged_input_metadata_ = stats.metadata_sent;
            LOGI("input", "Input client metadata sent (%s v%d)", modern ? "modern" : "legacy", version);
        }
        if (stats.reports_sent > logged_input_reports_) {
            if (logged_input_reports_ == 0)
                LOGI("input", "First input report sent (%s v%d)", modern ? "modern" : "legacy", version);
            logged_input_reports_ = stats.reports_sent;
        }
        if (stats.reports_acked > logged_input_acks_) {
            if (logged_input_acks_ == 0 && modern) {
                const long long rtt_ms =
                    stats.last_ack_rtt_us >= 0 ? stats.last_ack_rtt_us / 1000 : -1;
                LOGI("input", "First modern input acknowledgement received (frame %u, rtt %lld ms)",
                     stats.last_ack_frame_id, rtt_ms);
            }
            logged_input_acks_ = stats.reports_acked;
        }
        const uint64_t ack_packets = input_ack_packets_.load(std::memory_order_relaxed);
        if (ack_packets > 0 && !logged_first_ack_packet_) {
            logged_first_ack_packet_ = true;
            LOGI("input", "Modern input ack packet received (packets=%llu malformed=%llu matched=%llu)",
                 static_cast<unsigned long long>(ack_packets),
                 static_cast<unsigned long long>(input_malformed_ack_packets_.load(std::memory_order_relaxed)),
                 static_cast<unsigned long long>(input_acks_matched_));
        }
        const bool pending_unacked = input_transport_->modern_pending_unacked();
        const int64_t pending_since = input_transport_->modern_pending_since_us();
        const int64_t unacked_ms = (pending_unacked && pending_since > 0 && now_us > pending_since)
                                       ? (now_us - pending_since) / 1000
                                       : 0;
        {
            InputMetrics snapshot;
            snapshot.modern = modern;
            snapshot.metadata_sent = stats.metadata_sent;
            snapshot.gamepad_changed_sent = stats.gamepad_changed_sent;
            snapshot.reports_sent = stats.reports_sent;
            snapshot.reports_acked = stats.reports_acked;
            snapshot.retransmits = stats.retransmits;
            snapshot.frames_built = stats.frames_built;
            snapshot.backpressure_skips = stats.backpressure_skips;
            snapshot.last_sample_to_send_us = stats.last_sample_to_send_us;
            snapshot.max_sample_to_send_us = stats.max_sample_to_send_us;
            snapshot.sample_send_spikes = stats.sample_send_spikes;
            snapshot.last_ack_rtt_us = stats.last_ack_rtt_us;
            snapshot.max_ack_rtt_us = stats.max_ack_rtt_us;
            snapshot.ack_rtt_spikes = stats.ack_rtt_spikes;
            snapshot.pending_unacked = pending_unacked;
            snapshot.pending_since_us = pending_since;
            std::lock_guard<std::mutex> lock(input_stats_mutex_);
            input_stats_ = snapshot;
        }
        if (now_us - last_input_stall_log_us_ >= 1000000) {
            const bool backpressure = stats.backpressure_skips > logged_input_backpressure_;
            const bool sample_spike = stats.sample_send_spikes > logged_input_sample_spikes_;
            const bool ack_spike = stats.ack_rtt_spikes > logged_input_ack_spikes_;
            const uint64_t dropped_count = dropped_input_samples_.load(std::memory_order_relaxed);
            const bool dropped = dropped_count > logged_dropped_input_samples_;
            if (backpressure || sample_spike || ack_spike || dropped) {
                last_input_stall_log_us_ = now_us;
                if (backpressure) {
                    logged_input_backpressure_ = stats.backpressure_skips;
                    LOGW("input", "Input send backpressure (%llu skips, mode=%s, unacked=%lld ms)",
                         static_cast<unsigned long long>(stats.backpressure_skips), modern ? "modern" : "legacy",
                         static_cast<long long>(unacked_ms));
                }
                if (sample_spike) {
                    logged_input_sample_spikes_ = stats.sample_send_spikes;
                    LOGW("input",
                         "Input sample->send delay %lld ms (max %lld ms, spikes %llu, mode=%s, frame=%u, "
                         "unacked=%lld ms)",
                         static_cast<long long>(stats.last_sample_to_send_us / 1000),
                         static_cast<long long>(stats.max_sample_to_send_us / 1000),
                         static_cast<unsigned long long>(stats.sample_send_spikes), modern ? "modern" : "legacy",
                         input_transport_->modern_pending_frame_id(), static_cast<long long>(unacked_ms));
                }
                if (ack_spike) {
                    logged_input_ack_spikes_ = stats.ack_rtt_spikes;
                    LOGW("input",
                         "Modern input ack RTT %lld ms (frame %u, max %lld ms, spikes %llu, unacked=%lld ms)",
                         static_cast<long long>(stats.last_ack_rtt_us / 1000), stats.last_ack_frame_id,
                         static_cast<long long>(stats.max_ack_rtt_us / 1000),
                         static_cast<unsigned long long>(stats.ack_rtt_spikes), static_cast<long long>(unacked_ms));
                }
                if (dropped) {
                    logged_dropped_input_samples_ = dropped_count;
                    LOGW("input", "Input queue backlog dropped %llu oldest edge sample(s)",
                         static_cast<unsigned long long>(
                             dropped_edge_input_samples_.load(std::memory_order_relaxed)));
                }
            }
        }
        if (pending_unacked && pending_since > 0 && now_us - pending_since >= 1000000) {
            const long long rtt_ms = stats.last_ack_rtt_us >= 0 ? stats.last_ack_rtt_us / 1000 : -1;
            const bool no_ack_feedback = ack_packets == 0 && stats.reports_acked == 0;
            if (no_ack_feedback) {
                // A service that never sends V2 ack packets is an expected deployment mode; report
                // once instead of logging the same warning forever. Malformed, mismatched or
                // previously-working acks still repeat through the branch below.
                if (!logged_ack_absent_) {
                    logged_ack_absent_ = true;
                    last_unacked_log_us_ = now_us;
                    LOGW("input",
                         "Modern input frame %u unacknowledged for %lld ms; no V2 ack feedback received "
                         "(last ack rtt %lld ms, acks rx 0, matched 0, malformed %llu, feedback rx %llu, "
                         "retransmits %llu)",
                         input_transport_->modern_pending_frame_id(), static_cast<long long>(unacked_ms), rtt_ms,
                         static_cast<unsigned long long>(input_malformed_ack_packets_.load(std::memory_order_relaxed)),
                         static_cast<unsigned long long>(input_feedback_packets_.load(std::memory_order_relaxed)),
                         static_cast<unsigned long long>(stats.retransmits));
                }
            } else if (now_us - last_unacked_log_us_ >= 2000000) {
                last_unacked_log_us_ = now_us;
                LOGW("input",
                     "Modern input frame %u unacknowledged for %lld ms (last ack rtt %lld ms, acks rx %llu, "
                     "matched %llu, malformed %llu, feedback rx %llu, retransmits %llu)",
                     input_transport_->modern_pending_frame_id(), static_cast<long long>(unacked_ms), rtt_ms,
                     static_cast<unsigned long long>(ack_packets),
                     static_cast<unsigned long long>(input_acks_matched_),
                     static_cast<unsigned long long>(input_malformed_ack_packets_.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(input_feedback_packets_.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(stats.retransmits));
            }
        }

        int64_t deadline = input_transport_->next_wake_us(now_us);
        if (handshake && channels.control && input_channels_open) {
            if (control_bootstrap_.should_send_resolution()) {
                const int64_t due = control_resolution_retry_us_ > now_us ? control_resolution_retry_us_ : now_us;
                if (deadline == InputTransport::kNoDeadline || due < deadline) deadline = due;
            } else if (control_bootstrap_.should_send_authorization()) {
                const int64_t due = control_auth_retry_us > now_us ? control_auth_retry_us : now_us;
                if (deadline == InputTransport::kNoDeadline || due < deadline) deadline = due;
            }
        }
        next_deadline_us = deadline;
    }
}

}  // namespace xs
