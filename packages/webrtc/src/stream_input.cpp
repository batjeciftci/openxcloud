#include "stream.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>

#include "xbox_protocol.hpp"
#include "stream_clock.hpp"
#include "ports/log_port.hpp"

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
        record_delivered_resolution(w, h, "ServerMetadata");
    }
    if (flags & 0x80u) {
        DecodedRumble rumble;
        if (parse_input_rumble(data, size, input_config_.version, rumble)) {
            std::function<void(int, const RumbleState &)> cb;
            {
                std::lock_guard<std::mutex> lock(rumble_mutex_);
                cb = rumble_cb_;
            }
            if (cb) cb(static_cast<int>(rumble.gamepad_index), rumble.state);
        } else if (!logged_bad_feedback_.exchange(true, std::memory_order_relaxed)) {
            LOGW("input", "Malformed rumble report on %s (%zu bytes, flags=0x%04x)",
                 channel ? channel : "?", size, flags);
        }
    }
    if (input_config_.modern && !recognized &&
        !logged_unrecognized_feedback_.exchange(true, std::memory_order_relaxed))
        LOGW("input", "Unrecognized modern input feedback on %s (%zu bytes, flags=0x%04x)",
             channel ? channel : "?", size, type);
}

void Stream::set_rumble_callback(std::function<void(int gamepad_index, const RumbleState &)> cb) {
    std::lock_guard<std::mutex> lock(rumble_mutex_);
    rumble_cb_ = std::move(cb);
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
    if (!dc) return InputSendDisposition::Closed;
    return send_input_channel_message(
        channel, *dc, data, size,
        [](const uint8_t *src, size_t n) { return std::string(reinterpret_cast<const char *>(src), n); },
        [](const uint8_t *src, size_t n) {
            rtc::binary bytes(n);
            if (n) memcpy(bytes.data(), src, n);
            return bytes;
        });
}

void Stream::input_loop() {
    int64_t next_deadline_us = InputTransport::kNoDeadline;
    int64_t control_auth_retry_us = 0;
    uint64_t logged_input_queued = 0;
    uint64_t logged_input_backpressure = 0;
    uint64_t logged_input_stale_drops = 0;
    control_bootstrap_.configure(!home_mode_ && !options_.resolution_alias.empty(), home_mode_);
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
        const bool active_input_open = input_config_.modern ? channels.unreliable_input : channels.input;
        const auto &active_input_channel = input_config_.modern ? unreliable_input_ : input_;
        if (active_input_open && active_input_channel && active_input_channel->bufferedAmount() == 0)
            input_transport_->note_channel_writable();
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
                if (disposition == InputSendDisposition::Accepted || disposition == InputSendDisposition::Queued) {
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
                if (disposition == InputSendDisposition::Accepted || disposition == InputSendDisposition::Queued) {
                    control_bootstrap_.mark_authorization_sent();
                    control_auth_retry_us = 0;
                    LOGI("input", "Control authorization queued");
                } else if (disposition == InputSendDisposition::Backpressured) {
                    control_auth_retry_us = now_us + InputTransport::kBackpressureRetryUs;
                } else {
                    control_auth_retry_us = now_us + InputTransport::kClosedRetryUs;
                }
            }
            if (control_bootstrap_.should_send_video_preference() && now_us >= control_resolution_retry_us_) {
                const std::string msg =
                    make_video_preference_message(options_.width, options_.height, options_.max_fps);
                const auto disposition = send_input_bytes(InputChannel::Control,
                                                          reinterpret_cast<const uint8_t *>(msg.data()), msg.size());
                if (disposition == InputSendDisposition::Accepted || disposition == InputSendDisposition::Queued) {
                    control_bootstrap_.mark_video_preference_sent();
                    control_resolution_retry_us_ = 0;
                    LOGI("input", "Video preference queued (%dx%d @ %d fps)", options_.width, options_.height,
                         options_.max_fps);
                } else if (disposition == InputSendDisposition::Backpressured) {
                    control_resolution_retry_us_ = now_us + InputTransport::kBackpressureRetryUs;
                } else {
                    control_resolution_retry_us_ = now_us + InputTransport::kClosedRetryUs;
                }
            }
            if (control_bootstrap_.should_send_preferred_resolution() && now_us >= control_resolution_retry_us_) {
                const std::string alias = std::to_string(options_.height);
                const std::string msg = make_user_requested_resolution_update_message(alias);
                const auto disposition = send_input_bytes(InputChannel::Control,
                                                          reinterpret_cast<const uint8_t *>(msg.data()), msg.size());
                if (disposition == InputSendDisposition::Accepted || disposition == InputSendDisposition::Queued) {
                    control_bootstrap_.mark_preferred_resolution_sent();
                    control_resolution_retry_us_ = 0;
                    LOGI("input", "Requested stream resolution queued (%s)", alias.c_str());
                } else if (disposition == InputSendDisposition::Backpressured) {
                    control_resolution_retry_us_ = now_us + InputTransport::kBackpressureRetryUs;
                } else {
                    control_resolution_retry_us_ = now_us + InputTransport::kClosedRetryUs;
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
            snapshot.queued_sends = stats.queued_sends;
            snapshot.backpressure_skips = stats.backpressure_skips;
            snapshot.stale_states_dropped = stats.stale_states_dropped;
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
            const bool sample_spike = stats.sample_send_spikes > logged_input_sample_spikes_;
            const bool ack_spike = stats.ack_rtt_spikes > logged_input_ack_spikes_;
            const uint64_t dropped_count = dropped_input_samples_.load(std::memory_order_relaxed);
            const bool dropped = dropped_count > logged_dropped_input_samples_;
            const bool backpressure = stats.queued_sends > logged_input_queued ||
                                      stats.backpressure_skips > logged_input_backpressure;
            const bool stale_dropped = stats.stale_states_dropped > logged_input_stale_drops;
            if (sample_spike || ack_spike || dropped || backpressure || stale_dropped) {
                last_input_stall_log_us_ = now_us;
                if (backpressure || stale_dropped) {
                    logged_input_queued = stats.queued_sends;
                    logged_input_backpressure = stats.backpressure_skips;
                    logged_input_stale_drops = stats.stale_states_dropped;
                    LOGW("input",
                         "Input send backpressure (queued %llu, skips %llu, stale dropped %llu, mode=%s, "
                         "frame=%u, unacked=%lld ms)",
                         static_cast<unsigned long long>(stats.queued_sends),
                         static_cast<unsigned long long>(stats.backpressure_skips),
                         static_cast<unsigned long long>(stats.stale_states_dropped),
                         modern ? "modern" : "legacy", input_transport_->modern_pending_frame_id(),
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
            } else if (control_bootstrap_.should_send_video_preference() ||
                       control_bootstrap_.should_send_preferred_resolution()) {
                const int64_t due = control_resolution_retry_us_ > now_us ? control_resolution_retry_us_ : now_us;
                if (deadline == InputTransport::kNoDeadline || due < deadline) deadline = due;
            }
        }
        next_deadline_us = deadline;
    }
}

}  // namespace xs
