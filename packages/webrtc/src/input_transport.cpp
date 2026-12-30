#include "input_transport.hpp"

#include <algorithm>
#include <string>

#include "ports/log_port.hpp"

namespace xs {

InputTransport::InputTransport(InputTransportConfig config, InputSendFn send)
    : config_(config), send_(std::move(send)) {}

uint32_t InputTransport::next_token() {
    token_ = token_ == 0xFFFFFFFFu ? 0 : token_ + 1;
    return token_;
}

uint32_t InputTransport::next_frame_id() {
    frame_id_counter_ = frame_id_counter_ == 0xFFFFFFFFu ? 0 : frame_id_counter_ + 1;
    return frame_id_counter_;
}

void InputTransport::record_sample_delay(int64_t delay_us) {
    if (delay_us < 0) delay_us = 0;
    stats_.last_sample_to_send_us = delay_us;
    if (delay_us > stats_.max_sample_to_send_us) stats_.max_sample_to_send_us = delay_us;
    if (delay_us >= kSampleSendSpikeThresholdUs) stats_.sample_send_spikes++;
}

// Wire timestamps are milliseconds since stream start (reference clients), not device uptime.
double InputTransport::wire_timestamp_ms(int64_t now_us) const {
    if (!wire_origin_set_ || now_us <= wire_origin_us_) return 0.0;
    return static_cast<double>(now_us - wire_origin_us_) / 1000.0;
}

InputTransport::PendingFrame &InputTransport::pending_at(size_t i) {
    return pending_frames_[(pending_head_ + i) % kMaxPendingFrames];
}

const InputTransport::PendingFrame &InputTransport::pending_at(size_t i) const {
    return pending_frames_[(pending_head_ + i) % kMaxPendingFrames];
}

void InputTransport::clear_pending_frames() {
    pending_head_ = 0;
    pending_count_ = 0;
}

void InputTransport::push_pending_frame(uint32_t frame_id) {
    if (pending_count_ == kMaxPendingFrames) {
        pending_head_ = (pending_head_ + 1) % kMaxPendingFrames;
        --pending_count_;
    }
    pending_at(pending_count_) = {frame_id, 0, 0};
    ++pending_count_;
}

bool InputTransport::mark_pending_frame_sent(uint32_t frame_id, int64_t now_us) {
    for (size_t i = pending_count_; i-- > 0;) {
        PendingFrame &entry = pending_at(i);
        if (entry.frame_id != frame_id) continue;
        const bool first_send = entry.first_sent_us == 0;
        if (first_send) entry.first_sent_us = now_us;
        entry.last_sent_us = now_us;
        return first_send;
    }
    return false;
}

void InputTransport::reset_modern_state() {
    for (auto &slot : slots_) slot.detach();
    has_latest_frame_ = false;
    latest_frame_ = {};
    pending_unacked_ = false;
    received_ack_ = false;
    unacked_repeats_ = 0;
    last_edge_send_us_ = 0;
    analog_pending_ = false;
    analog_due_us_ = 0;
    modern_dirty_ = false;
    modern_needs_sync_ = true;
    // Keep frame_id_counter_ monotonic across channel reconnects: a late ack from the old
    // channel epoch must never match the first frame of the new one.
    acknowledged_frame_id_ = frame_id_counter_;
    have_sent_report_ = false;
    last_sent_frame_id_ = 0;
    last_sent_us_ = 0;
    report_retry_at_us_ = 0;
    backpressured_ = false;
    pending_since_us_ = 0;
    pending_change_us_ = 0;
    latest_frame_change_us_ = 0;
    reset_physicality_settle_schedule();
    input_changed_since_settle_ = true;
    clear_pending_frames();
    pending_states_.clear();
    last_report_us_ = -1;
}

void InputTransport::reset_legacy_cache() {
    legacy_have_sent_ = false;
    legacy_last_sent_mask_ = 0;
    report_retry_at_us_ = 0;
    backpressured_ = false;
    legacy_backpressure_since_us_ = 0;
    pending_change_us_ = 0;
    for (auto &pad : legacy_last_sent_) pad = {};
    for (auto &phys : legacy_last_sent_phys_) phys = 0;
    pending_states_.clear();
    reset_physicality_settle_schedule();
    input_changed_since_settle_ = true;
    last_report_us_ = -1;
}

void InputTransport::note_backpressured(int64_t now_us) {
    backpressured_ = true;
    if (!config_.modern && legacy_backpressure_since_us_ == 0) legacy_backpressure_since_us_ = now_us;
}

void InputTransport::note_send_accepted() {
    backpressured_ = false;
    legacy_backpressure_since_us_ = 0;
}

void InputTransport::trim_legacy_stalled_queue(int64_t now_us) {
    if (legacy_backpressure_since_us_ == 0) return;
    if (now_us - legacy_backpressure_since_us_ < kLegacyStallTrimUs) return;
    while (pending_states_.size() > 1) {
        const int64_t captured = pending_states_.front().captured_us;
        if (captured > 0 && now_us >= captured && now_us - captured < kLegacyStallRecentUs) break;
        pending_states_.pop_front();
        stats_.stale_states_dropped++;
    }
}

void InputTransport::reset_physicality_settle_schedule() {
    physicality_settle_scheduled_ = false;
    physicality_settle_at_us_ = 0;
}

void InputTransport::set_ready(bool handshake_done, const InputTransportChannels &channels,
                               bool media_ready) {
    const bool handshake_was = handshake_done_;
    const InputTransportChannels prev = channels_;
    handshake_done_ = handshake_done;
    media_ready_ = media_ready;
    channels_ = channels;

    if (channels_.control != prev.control) {
        registered_mask_ = 0;
        registration_retry_at_us_ = 0;
        if (config_.modern) reset_modern_state();
        else reset_legacy_cache();
    }
    if (handshake_done_ && !handshake_was) {
        // Modern V2 metadata is tied to the reliable input channel opening, not the message
        // handshake (the web client sends it as soon as reliableinput opens); clearing it here
        // would send a second metadata packet with a new token after the first one.
        if (!config_.modern) {
            legacy_metadata_sent_ = false;
            legacy_metadata_retry_at_us_ = 0;
        }
        report_retry_at_us_ = 0;
        registered_mask_ = 0;
        registration_retry_at_us_ = 0;
        if (config_.modern) reset_modern_state();
        else reset_legacy_cache();
    }
    if (config_.modern) {
        if (!channels_.reliable_input || !prev.reliable_input) {
            metadata_sent_ = false;
            metadata_sent_us_ = 0;
            metadata_retry_at_us_ = 0;
            report_retry_at_us_ = 0;
            pending_states_.clear();
            backpressured_ = false;
        }
        if (channels_.unreliable_input != prev.unreliable_input) {
            reset_modern_state();
        }
    } else {
        if (!channels_.input || !prev.input) {
            legacy_metadata_sent_ = false;
            legacy_metadata_retry_at_us_ = 0;
            report_retry_at_us_ = 0;
            if (channels_.input != prev.input) reset_legacy_cache();
        }
    }
}

void InputTransport::normalize_input(const GamepadState pads[4], uint8_t mask) {
    uint8_t m = static_cast<uint8_t>(mask & 0x0f);
    if (!m) {
        m = 1;
        input_mask_ = m;
        for (auto &pad : pads_) pad = {};
        return;
    }
    input_mask_ = m;
    for (int i = 0; i < 4; i++) {
        if (m & (1u << i)) pads_[i] = pads[i];
        else pads_[i] = {};
    }
}

bool InputTransport::modern_trackable() const {
    return config_.modern && handshake_done_ && metadata_sent_ && channels_.unreliable_input && media_ready_;
}

bool InputTransport::input_state_changed(const GamepadState pads[4], uint8_t mask) const {
    uint8_t m = static_cast<uint8_t>(mask & 0x0f);
    if (!m) {
        if (input_mask_ != 1) return true;
        return !gamepad_equal(pads_[0], GamepadState{});
    }
    if (m != input_mask_) return true;
    for (int i = 0; i < 4; i++) {
        if (!(m & (1u << i))) continue;
        if (!gamepad_equal(pads[i], pads_[i])) return true;
    }
    return false;
}

void InputTransport::set_input(const GamepadState pads[4], uint8_t mask, int64_t captured_us) {
    if (!input_state_changed(pads, mask)) return;
    bool discrete_change = input_mask_ != static_cast<uint8_t>((mask & 0x0f) ? (mask & 0x0f) : 1);
    if (!discrete_change) {
        for (int i = 0; i < 4; i++) {
            if (!(input_mask_ & (1u << i))) continue;
            if (pads[i].buttons != pads_[i].buttons || (pads[i].lt != 0) != (pads_[i].lt != 0) ||
                (pads[i].rt != 0) != (pads_[i].rt != 0)) {
                discrete_change = true;
                break;
            }
        }
    }
    normalize_input(pads, mask);
    input_changed_since_settle_ = true;
    reset_physicality_settle_schedule();
    if (config_.modern) {
        if (modern_trackable()) {
            if (discrete_change || backpressured_ || !pending_states_.empty()) {
                if (enqueue_pending_state(pads_, input_mask_, captured_us)) stats_.stale_states_dropped++;
                analog_pending_ = false;
                analog_due_us_ = 0;
            } else {
                if (!analog_pending_) analog_due_us_ = 0;
                analog_pending_ = true;
                if (pending_change_us_ == 0 && captured_us > 0) pending_change_us_ = captured_us;
            }
        }
        return;
    }
    // Legacy reports are ordered state snapshots. Keep every changed state in arrival order so
    // quick press/release pairs reach the ordered channel without collapsing to neutral.
    enqueue_pending_state(pads_, input_mask_, captured_us);
}

bool InputTransport::same_pending_edge_key(const LegacyQueuedState &state, const GamepadState pads[4],
                                            uint8_t mask) const {
    if (state.mask != mask) return false;
    for (int i = 0; i < 4; i++) {
        if (!(mask & (1u << i))) continue;
        if (state.pads[i].buttons != pads[i].buttons) return false;
        if ((state.pads[i].lt != 0) != (pads[i].lt != 0)) return false;
        if ((state.pads[i].rt != 0) != (pads[i].rt != 0)) return false;
    }
    return true;
}

bool InputTransport::enqueue_pending_state(const GamepadState pads[4], uint8_t mask, int64_t captured_us) {
    LegacyQueuedState next;
    next.mask = mask;
    next.captured_us = captured_us;
    for (int i = 0; i < 4; i++) {
        if (mask & (1u << i)) {
            next.pads[i] = pads[i];
            next.physicality[i] = config_.version >= 2 ? gamepad_physicality(pads[i]) : 0;
        }
    }
    const bool coalesced =
        !pending_states_.empty() && same_pending_edge_key(pending_states_.back(), next.pads, next.mask);
    push_pending_state(std::move(next));
    return coalesced;
}

void InputTransport::push_pending_state(LegacyQueuedState next) {
    if (!pending_states_.empty() && same_pending_edge_key(pending_states_.back(), next.pads, next.mask)) {
        LegacyQueuedState &tail = pending_states_.back();
        if (tail.captured_us == 0) tail.captured_us = next.captured_us;
        for (int i = 0; i < 4; i++) {
            tail.pads[i] = next.pads[i];
            tail.physicality[i] = next.physicality[i];
        }
        return;
    }
    if (pending_states_.size() >= kMaxLegacyQueue) {
        // Preserve the dropped oldest edge's button transition counters before discarding it;
        // later queued states overwrite its stick/trigger/mask state when drained.
        if (config_.modern) sync_modern_slots_state(pending_states_.front().pads, pending_states_.front().mask);
        pending_states_.pop_front();
        stats_.stale_states_dropped++;
    }
    pending_states_.push_back(std::move(next));
}

void InputTransport::maybe_schedule_modern_settle(int64_t now_us) {
    if (!input_changed_since_settle_) return;
    bool needs = false;
    for (const auto &slot : slots_) {
        if (slot.needs_physicality_settle()) {
            needs = true;
            break;
        }
    }
    input_changed_since_settle_ = false;
    if (!needs) return;
    physicality_settle_scheduled_ = true;
    physicality_settle_at_us_ = now_us + kPhysicalitySettleUs;
}

void InputTransport::maybe_schedule_legacy_settle(int64_t now_us) {
    if (config_.version < 2) {
        input_changed_since_settle_ = false;
        return;
    }
    if (!input_changed_since_settle_) return;
    bool needs = false;
    for (int i = 0; i < 4; i++) {
        if (!(input_mask_ & (1u << i))) continue;
        const GamepadState &p = pads_[i];
        if (gamepad_physicality(p, 0.1) != gamepad_physicality(p)) {
            needs = true;
            break;
        }
    }
    input_changed_since_settle_ = false;
    if (!needs) return;
    physicality_settle_scheduled_ = true;
    physicality_settle_at_us_ = now_us + kPhysicalitySettleUs;
}

void InputTransport::apply_legacy_settle() {
    if (config_.version < 2) return;
    LegacyQueuedState settled;
    settled.mask = input_mask_;
    bool changed = false;
    for (int i = 0; i < 4; i++) {
        if (!(input_mask_ & (1u << i))) continue;
        settled.pads[i] = pads_[i];
        settled.physicality[i] = gamepad_physicality(pads_[i], 0.1);
        if (settled.physicality[i] != gamepad_physicality(pads_[i])) changed = true;
    }
    if (!changed) return;
    push_pending_state(std::move(settled));
}

void InputTransport::sync_modern_slots_state(const GamepadState pads[4], uint8_t mask) {
    bool changed = false;
    for (int i = 0; i < 4; i++) {
        const bool active = (mask & (1u << i)) != 0;
        ModernGamepadSlot &slot = slots_[i];
        if (active) {
            if (!slot.attached) {
                slot.attach();
                changed = true;
            }
            if (slot.record(pads[i])) changed = true;
        } else if (slot.attached) {
            slot.detach();
            changed = true;
        }
    }
    if (changed) modern_dirty_ = true;
}

void InputTransport::sync_modern_slots() {
    sync_modern_slots_state(pads_, input_mask_);
    modern_needs_sync_ = false;
}

void InputTransport::build_modern_frame() {
    ModernInputFrame frame{};
    frame.frame_id = next_frame_id();
    for (int i = 0; i < 4; i++)
        if (slots_[i].attached) frame.pads[frame.pad_count++] = slots_[i].snapshot(static_cast<uint8_t>(i));
    latest_frame_ = frame;
    has_latest_frame_ = true;
    pending_unacked_ = true;
    unacked_repeats_ = 0;
    stats_.last_report_pad_count = frame.pad_count;
    pending_since_us_ = 0;
    modern_dirty_ = false;
    latest_frame_change_us_ = pending_change_us_;
    pending_change_us_ = 0;
    push_pending_frame(frame.frame_id);
    stats_.frames_built++;
}

bool InputTransport::acknowledge(uint32_t frame_id, int64_t now_us) {
    if (!config_.modern || !has_latest_frame_) return false;
    if (frame_id <= acknowledged_frame_id_) return false;  // late/older ack below the floor
    if (pending_count_ == 0) return false;
    // Official ackFrame semantics: retire pending frames through the first id >= requested, or
    // the whole queue when the ack is beyond the newest pending frame.
    size_t retire = pending_count_;
    for (size_t i = 0; i < pending_count_; i++) {
        if (pending_at(i).frame_id >= frame_id) {
            retire = i + 1;
            break;
        }
    }
    const PendingFrame target = pending_at(retire - 1);
    if (target.first_sent_us == 0) return false;  // built but never transmitted: ignore stale ack
    if (now_us > 0 && now_us >= target.first_sent_us) {
        const int64_t rtt_us = now_us - target.first_sent_us;
        stats_.last_ack_rtt_us = rtt_us;
        if (rtt_us > stats_.max_ack_rtt_us) stats_.max_ack_rtt_us = rtt_us;
        if (rtt_us >= kAckRttSpikeThresholdUs) stats_.ack_rtt_spikes++;
    }
    stats_.last_ack_frame_id = target.frame_id;
    acknowledged_frame_id_ = target.frame_id;
    received_ack_ = true;
    unacked_repeats_ = 0;
    const bool acked_latest = target.frame_id >= latest_frame_.frame_id;
    pending_head_ = (pending_head_ + retire) % kMaxPendingFrames;
    pending_count_ -= retire;
    stats_.reports_acked++;
    if (acked_latest) {
        pending_unacked_ = false;
        report_retry_at_us_ = 0;
        pending_since_us_ = 0;
        backpressured_ = false;
    }
    return true;
}

bool InputTransport::registration_diff(uint8_t &diff) const {
    diff = static_cast<uint8_t>((input_mask_ ^ registered_mask_) & 0x0f);
    return diff != 0;
}

bool InputTransport::flush_registration(int64_t now_us) {
    for (int i = 0; i < 4; i++) {
        const uint8_t bit = static_cast<uint8_t>(1u << i);
        const bool want = (input_mask_ & bit) != 0;
        const bool have = (registered_mask_ & bit) != 0;
        if (want == have) continue;
        if (registration_retry_at_us_ != 0 && now_us < registration_retry_at_us_) return false;
        const std::string message = make_gamepad_changed_message(i, want);
        const auto disposition = send_(InputChannel::Control, reinterpret_cast<const uint8_t *>(message.data()),
                                       message.size());
        if (disposition == InputSendDisposition::Accepted || disposition == InputSendDisposition::Queued) {
            if (disposition == InputSendDisposition::Queued) stats_.queued_sends++;
            if (want) registered_mask_ |= bit;
            else registered_mask_ &= static_cast<uint8_t>(~bit);
            stats_.gamepad_changed_sent++;
            registration_retry_at_us_ = 0;
            continue;
        }
        if (disposition == InputSendDisposition::Backpressured) {
            stats_.backpressure_skips++;
            registration_retry_at_us_ = now_us + kBackpressureRetryUs;
        } else {
            registration_retry_at_us_ = now_us + kClosedRetryUs;
        }
        return false;
    }
    uint8_t diff = 0;
    if (registration_diff(diff)) {
        if (registration_retry_at_us_ == 0) registration_retry_at_us_ = now_us + kClosedRetryUs;
        return false;
    }
    registration_retry_at_us_ = 0;
    return true;
}

void InputTransport::drain_modern_backlog(int64_t now_us) {
    auto send_current = [&](int64_t now_us) -> InputSendDisposition {
        const bool retransmit = have_sent_report_ && latest_frame_.frame_id == last_sent_frame_id_;
        const auto report = make_modern_input_report(config_.version, next_token(), wire_timestamp_ms(now_us),
                                                     latest_frame_);
        if (report.empty()) return InputSendDisposition::Closed;
        const auto disposition = send_(InputChannel::UnreliableInput, report.data(), report.size());
        if (disposition != InputSendDisposition::Accepted && disposition != InputSendDisposition::Queued)
            return disposition;
        if (disposition == InputSendDisposition::Queued) stats_.queued_sends++;
        if (stats_.reports_sent == 0)
            LOGI("input", "V2 report stream started: %u logical pad slot(s) per frame, aggregation=%s",
                 latest_frame_.pad_count, config_.aggregate_pads ? "shared_slot0" : "per_controller_slots");
        stats_.reports_sent++;
        last_report_us_ = now_us;
        if (retransmit) stats_.retransmits++;
        const bool first_send = mark_pending_frame_sent(latest_frame_.frame_id, now_us);
        if (first_send && latest_frame_change_us_ > 0) {
            record_sample_delay(now_us - latest_frame_change_us_);
            latest_frame_change_us_ = 0;
        }
        if (retransmit) ++unacked_repeats_;
        have_sent_report_ = true;
        last_sent_frame_id_ = latest_frame_.frame_id;
        last_sent_us_ = now_us;
        if (pending_since_us_ == 0) pending_since_us_ = now_us;
        return disposition;
    };
    while (true) {
        const bool has_latest = has_latest_frame_ && pending_unacked_;
        const bool latest_sent = has_latest && have_sent_report_ && latest_frame_.frame_id == last_sent_frame_id_;
        if (has_latest && !latest_sent) {
            const auto disposition = send_current(now_us);
            if (disposition == InputSendDisposition::Accepted) {
                report_retry_at_us_ = 0;
                last_edge_send_us_ = now_us;
                if (pending_states_.empty()) {
                    note_send_accepted();
                    maybe_schedule_modern_settle(now_us);
                    return;
                }
                note_send_accepted();
                report_retry_at_us_ = now_us + kEdgeDrainIntervalUs;
                return;
            }
            if (disposition == InputSendDisposition::Queued) {
                note_backpressured(now_us);
                report_retry_at_us_ = now_us + kBackpressureRetryUs;
                return;
            }
            if (disposition == InputSendDisposition::Backpressured) {
                stats_.backpressure_skips++;
                note_backpressured(now_us);
                report_retry_at_us_ = now_us + kBackpressureRetryUs;
                return;
            }
            if (pending_states_.empty()) note_send_accepted();
            else note_backpressured(now_us);
            report_retry_at_us_ = now_us + kClosedRetryUs;
            return;
        }
        if (backpressured_) {
            if (has_latest) {
                // Probe the channel with the unchanged newest frame before building queued edge
                // frames, so a still-stalled channel never accumulates stale unsent frames.
                const auto disposition = send_current(now_us);
                if (disposition == InputSendDisposition::Accepted) {
                    report_retry_at_us_ = 0;
                    last_edge_send_us_ = now_us;
                    note_send_accepted();
                    if (pending_states_.empty()) maybe_schedule_modern_settle(now_us);
                    else report_retry_at_us_ = now_us + kEdgeDrainIntervalUs;
                    return;
                }
                if (disposition == InputSendDisposition::Queued) {
                    note_backpressured(now_us);
                    report_retry_at_us_ = now_us + kBackpressureRetryUs;
                    return;
                }
                if (disposition == InputSendDisposition::Backpressured) {
                    stats_.backpressure_skips++;
                    note_backpressured(now_us);
                    report_retry_at_us_ = now_us + kBackpressureRetryUs;
                    return;
                }
                note_send_accepted();
                report_retry_at_us_ = now_us + kClosedRetryUs;
                return;
            }
            note_send_accepted();
        }
        if (!pending_states_.empty()) {
            const LegacyQueuedState next = pending_states_.front();
            pending_states_.pop_front();
            sync_modern_slots_state(next.pads, next.mask);
            if (next.captured_us > 0) pending_change_us_ = next.captured_us;
            build_modern_frame();
            continue;
        }
        note_send_accepted();
        return;
    }
}

void InputTransport::tick(int64_t now_us) {
    if (!wire_origin_set_) {
        wire_origin_set_ = true;
        wire_origin_us_ = now_us;
    }
    // Match the xbox.com bootstrap: client metadata is sent as soon as its channel opens
    // (reliableinput for V2, input after the message handshake for legacy), then controller
    // registration and gameplay reports wait until video is actually decoded/flowing. Sending
    // metadata in the same wake as the first report lets the unreliable report (token 2) win
    // the cross-stream race and land before metadata (token 1), which the service drops.
    if (config_.modern) {
        if (!channels_.reliable_input) return;
        if (!metadata_sent_) {
            if (metadata_retry_at_us_ != 0 && now_us < metadata_retry_at_us_) return;
            const auto metadata = make_modern_input_client_metadata(config_.version, next_token(),
                                                                    wire_timestamp_ms(now_us));
            if (metadata.empty()) return;
            const auto disposition = send_(InputChannel::ReliableInput, metadata.data(), metadata.size());
            if (disposition == InputSendDisposition::Accepted || disposition == InputSendDisposition::Queued) {
                if (disposition == InputSendDisposition::Queued) stats_.queued_sends++;
                metadata_sent_ = true;
                metadata_sent_us_ = now_us;
                metadata_retry_at_us_ = 0;
                modern_needs_sync_ = true;
                stats_.metadata_sent++;
                LOGI("input", "V2 client metadata sent (version %d, aggregation=%s)", config_.version,
                     config_.aggregate_pads ? "shared_slot0" : "per_controller_slots");
                return;  // let metadata reach reliableinput before any unreliable report
            }
            if (disposition == InputSendDisposition::Backpressured) {
                stats_.backpressure_skips++;
                metadata_retry_at_us_ = now_us + kBackpressureRetryUs;
            } else {
                metadata_retry_at_us_ = now_us + kClosedRetryUs;
            }
            return;
        }
        if (!handshake_done_ || !channels_.unreliable_input || !media_ready_) return;
        if (metadata_sent_us_ > 0 && now_us < metadata_sent_us_ + kMetadataSettleUs) return;
        if (!backpressured_ && pending_states_.empty() && physicality_settle_scheduled_ &&
            now_us >= physicality_settle_at_us_) {
            physicality_settle_scheduled_ = false;
            physicality_settle_at_us_ = 0;
            input_changed_since_settle_ = false;
            bool changed = false;
            for (auto &slot : slots_)
                if (slot.settle_physicality()) changed = true;
            if (changed) modern_dirty_ = true;
        }
        if (channels_.control) {
            uint8_t diff = 0;
            if (registration_diff(diff) && !flush_registration(now_us)) return;
        }
        if (modern_needs_sync_) sync_modern_slots();
        if (analog_pending_) {
            if (analog_due_us_ == 0)
                analog_due_us_ = have_sent_report_ ? last_sent_us_ + kAnalogSendIntervalUs : now_us;
            if (now_us < analog_due_us_) return;
            analog_pending_ = false;
            analog_due_us_ = 0;
            if (pending_change_us_ == 0) pending_change_us_ = now_us;
            sync_modern_slots();
        }
        if (backpressured_ || !pending_states_.empty()) {
            if (report_retry_at_us_ != 0 && now_us < report_retry_at_us_) return;
            if (!pending_states_.empty() && last_edge_send_us_ > 0 &&
                now_us < last_edge_send_us_ + kEdgeDrainIntervalUs) {
                report_retry_at_us_ = last_edge_send_us_ + kEdgeDrainIntervalUs;
                return;
            }
            drain_modern_backlog(now_us);
            return;
        }
        if (modern_dirty_) {
            if (report_retry_at_us_ != 0 && now_us < report_retry_at_us_) return;
            build_modern_frame();
        } else {
            const bool keepalive_due =
                last_report_us_ >= 0 && now_us >= last_report_us_ + kKeepAliveIntervalUs;
            if (pending_unacked_ && has_latest_frame_) {
                if (report_retry_at_us_ != 0 && now_us < report_retry_at_us_) return;
                const bool retransmit = have_sent_report_ && latest_frame_.frame_id == last_sent_frame_id_;
                if (retransmit && now_us < last_sent_us_ + kRetransmitIntervalUs) return;
                if (retransmit && unacked_repeats_ >= repeat_limit()) {
                    if (!keepalive_due) return;
                    build_modern_frame();  // fresh keepalive frame supersedes the stalled retry budget
                }
            } else {
                if (!keepalive_due) return;
                if (report_retry_at_us_ != 0 && now_us < report_retry_at_us_) return;
                build_modern_frame();
            }
        }
        if (!pending_unacked_ || !has_latest_frame_) return;
        const bool retransmit = have_sent_report_ && latest_frame_.frame_id == last_sent_frame_id_;
        const auto report = make_modern_input_report(config_.version, next_token(), wire_timestamp_ms(now_us),
                                                     latest_frame_);
        if (report.empty()) return;
        const auto disposition = send_(InputChannel::UnreliableInput, report.data(), report.size());
        if (disposition == InputSendDisposition::Accepted || disposition == InputSendDisposition::Queued) {
            const bool queued = disposition == InputSendDisposition::Queued;
            if (queued) stats_.queued_sends++;
            if (stats_.reports_sent == 0)
                LOGI("input", "V2 report stream started: %u logical pad slot(s) per frame, aggregation=%s",
                     latest_frame_.pad_count, config_.aggregate_pads ? "shared_slot0" : "per_controller_slots");
            stats_.reports_sent++;
            last_report_us_ = now_us;
            if (retransmit) {
                stats_.retransmits++;
                ++unacked_repeats_;
            }
            const bool first_send = mark_pending_frame_sent(latest_frame_.frame_id, now_us);
            if (first_send) {
                if (latest_frame_change_us_ > 0) {
                    record_sample_delay(now_us - latest_frame_change_us_);
                    latest_frame_change_us_ = 0;
                }
            }
            have_sent_report_ = true;
            last_sent_frame_id_ = latest_frame_.frame_id;
            last_sent_us_ = now_us;
            if (queued) {
                note_backpressured(now_us);
                report_retry_at_us_ = now_us + kBackpressureRetryUs;
            } else {
                note_send_accepted();
                report_retry_at_us_ = 0;
            }
            if (pending_since_us_ == 0) pending_since_us_ = now_us;
            maybe_schedule_modern_settle(now_us);
        } else if (disposition == InputSendDisposition::Backpressured) {
            stats_.backpressure_skips++;
            note_backpressured(now_us);
            report_retry_at_us_ = now_us + kBackpressureRetryUs;
        } else {
            note_send_accepted();
            report_retry_at_us_ = now_us + kClosedRetryUs;
        }
        return;
    }

    if (!handshake_done_ || !channels_.input) return;
    if (config_.version >= 3) {
        if (!legacy_metadata_sent_) {
            if (legacy_metadata_retry_at_us_ != 0 && now_us < legacy_metadata_retry_at_us_) return;
            const auto metadata = make_legacy_input_client_metadata(config_.version, next_token(),
                                                                    wire_timestamp_ms(now_us));
            if (metadata.empty()) return;
            const auto disposition = send_(InputChannel::Input, metadata.data(), metadata.size());
            if (disposition == InputSendDisposition::Accepted || disposition == InputSendDisposition::Queued) {
                if (disposition == InputSendDisposition::Queued) stats_.queued_sends++;
                legacy_metadata_sent_ = true;
                legacy_metadata_retry_at_us_ = 0;
                stats_.metadata_sent++;
            } else if (disposition == InputSendDisposition::Backpressured) {
                stats_.backpressure_skips++;
                legacy_metadata_retry_at_us_ = now_us + kBackpressureRetryUs;
                return;
            } else {
                legacy_metadata_retry_at_us_ = now_us + kClosedRetryUs;
                return;
            }
        }
    } else {
        legacy_metadata_sent_ = true;
    }
    if (!legacy_metadata_sent_ || !media_ready_) return;

    if (channels_.control) {
        uint8_t diff = 0;
        if (registration_diff(diff) && !flush_registration(now_us)) return;
    }

    if (config_.version >= 2 && physicality_settle_scheduled_ && now_us >= physicality_settle_at_us_) {
        if (!pending_states_.empty()) {
            physicality_settle_at_us_ = now_us + kPhysicalitySettleUs;
        } else {
            physicality_settle_scheduled_ = false;
            physicality_settle_at_us_ = 0;
            input_changed_since_settle_ = false;
            apply_legacy_settle();
        }
    }

    if (report_retry_at_us_ != 0 && now_us < report_retry_at_us_) return;
    if (backpressured_) trim_legacy_stalled_queue(now_us);

    // Drain queued snapshots in arrival order on the ordered reliable channel. Discrete edges
    // are never held back for pacing; stop when the channel is closed, queued or backpressured.
    while (true) {
        LegacyQueuedState selected;
        bool have_selected = false;
        while (!pending_states_.empty()) {
            const LegacyQueuedState candidate = pending_states_.front();
            bool wire_change = false;
            for (int i = 0; i < 4 && !wire_change; i++) {
                const uint8_t bit = static_cast<uint8_t>(1u << i);
                if (!(candidate.mask & bit)) continue;
                if (!(legacy_last_sent_mask_ & bit) ||
                    !gamepad_equal(legacy_last_sent_[i], candidate.pads[i]) ||
                    (config_.version >= 2 && legacy_last_sent_phys_[i] != candidate.physicality[i]))
                    wire_change = true;
            }
            if (wire_change) {
                selected = candidate;
                have_selected = true;
                break;
            }
            // Only removals or duplicates already represented on the wire: drop them without a report.
            legacy_last_sent_mask_ = candidate.mask;
            pending_states_.pop_front();
        }
        const bool keepalive_due = !have_selected && legacy_have_sent_ && pending_states_.empty() &&
                                   !backpressured_ && last_report_us_ >= 0 &&
                                   now_us >= last_report_us_ + kKeepAliveIntervalUs;
        if (!have_selected && legacy_have_sent_ && !keepalive_due) break;

        LegacyGamepadEntry entries[4];
        size_t count = 0;
        if (have_selected) {
            for (int i = 0; i < 4; i++) {
                const uint8_t bit = static_cast<uint8_t>(1u << i);
                if (!(selected.mask & bit)) continue;
                if (!(legacy_last_sent_mask_ & bit) ||
                    !gamepad_equal(legacy_last_sent_[i], selected.pads[i]) ||
                    (config_.version >= 2 && legacy_last_sent_phys_[i] != selected.physicality[i]))
                    entries[count++] = {static_cast<uint8_t>(i), selected.pads[i],
                                        config_.version >= 2 ? selected.physicality[i] : 0u};
            }
        } else {
            const bool keepalive = legacy_have_sent_;
            for (int i = 0; i < 4; i++) {
                if (!(input_mask_ & (1u << i))) continue;
                uint32_t physicality = 0;
                if (config_.version >= 2)
                    physicality = keepalive ? legacy_last_sent_phys_[i] : gamepad_physicality(pads_[i]);
                entries[count++] = {static_cast<uint8_t>(i), pads_[i], physicality};
            }
        }
        if (count == 0) break;
        const auto report = make_legacy_input_report(config_.version, next_token(),
                                                     wire_timestamp_ms(now_us), entries, count);
        if (report.empty()) break;
        const auto disposition = send_(InputChannel::Input, report.data(), report.size());
        if (disposition == InputSendDisposition::Accepted || disposition == InputSendDisposition::Queued) {
            const bool queued = disposition == InputSendDisposition::Queued;
            if (queued) stats_.queued_sends++;
            stats_.reports_sent++;
            last_report_us_ = now_us;
            if (have_selected) {
                if (selected.captured_us > 0 && now_us >= selected.captured_us)
                    record_sample_delay(now_us - selected.captured_us);
                pending_states_.pop_front();
                legacy_last_sent_mask_ = selected.mask;
            } else {
                legacy_last_sent_mask_ = input_mask_;
            }
            legacy_have_sent_ = true;
            for (size_t i = 0; i < count; i++) {
                legacy_last_sent_[entries[i].index] = entries[i].state;
                legacy_last_sent_phys_[entries[i].index] = entries[i].physicality;
            }
            if (queued) {
                note_backpressured(now_us);
                report_retry_at_us_ = now_us + kBackpressureRetryUs;
                return;
            }
            note_send_accepted();
            report_retry_at_us_ = 0;
            continue;
        }
        if (disposition == InputSendDisposition::Backpressured) {
            stats_.backpressure_skips++;
            note_backpressured(now_us);
            report_retry_at_us_ = now_us + kBackpressureRetryUs;
        } else {
            report_retry_at_us_ = now_us + kClosedRetryUs;
        }
        return;
    }
    if (pending_states_.empty()) note_send_accepted();
    if (input_changed_since_settle_ && pending_states_.empty())
        maybe_schedule_legacy_settle(now_us);
}

int64_t InputTransport::next_wake_us(int64_t now_us) const {
    int64_t best = kNoDeadline;
    auto consider = [&best](int64_t t) {
        if (t < 0) t = 0;
        if (best == kNoDeadline || t < best) best = t;
    };
    if (config_.modern) {
        if (!channels_.reliable_input) return best;
        if (!metadata_sent_) {
            const int64_t due = metadata_retry_at_us_ == 0 ? now_us : std::max(now_us, metadata_retry_at_us_);
            consider(due);
            return best;
        }
        if (!handshake_done_ || !channels_.unreliable_input || !media_ready_) return best;
        const int64_t report_ready_us =
            metadata_sent_us_ > 0 ? std::max(now_us, metadata_sent_us_ + kMetadataSettleUs) : now_us;
        if (physicality_settle_scheduled_ && !backpressured_ && pending_states_.empty()) {
            int64_t due = std::max(now_us, physicality_settle_at_us_);
            if (due < report_ready_us) due = report_ready_us;
            consider(due);
        }
        if (channels_.control) {
            uint8_t diff = 0;
            if (registration_diff(diff)) {
                const int64_t due =
                    registration_retry_at_us_ == 0 ? report_ready_us : std::max(report_ready_us, registration_retry_at_us_);
                consider(due);
                return best;
            }
        }
        if (analog_pending_) {
            const int64_t due = analog_due_us_ == 0
                                    ? (have_sent_report_ ? last_sent_us_ + kAnalogSendIntervalUs : now_us)
                                    : analog_due_us_;
            consider(std::max(report_ready_us, due));
        }
        if (backpressured_ || !pending_states_.empty()) {
            int64_t due = report_ready_us;
            if (report_retry_at_us_ > 0) due = std::max(due, report_retry_at_us_);
            if (due < now_us) due = now_us;
            consider(due);
        } else if (modern_needs_sync_ || modern_dirty_) {
            int64_t due = report_ready_us;
            if (report_retry_at_us_ > due) due = report_retry_at_us_;
            if (due < now_us) due = now_us;
            consider(due);
        } else if (pending_unacked_) {
            int64_t due = report_ready_us;
            bool retransmit_due = true;
            if (have_sent_report_ && latest_frame_.frame_id == last_sent_frame_id_) {
                if (unacked_repeats_ >= repeat_limit()) retransmit_due = false;
                else due = std::max(due, last_sent_us_ + kRetransmitIntervalUs);
            }
            if (retransmit_due) {
                if (report_retry_at_us_ > due) due = report_retry_at_us_;
                if (due < now_us) due = now_us;
                consider(due);
            }
        }
        if (last_report_us_ >= 0) {
            int64_t due = last_report_us_ + kKeepAliveIntervalUs;
            if (report_retry_at_us_ > due) due = report_retry_at_us_;
            if (due < now_us) due = now_us;
            consider(due);
        }
        return best;
    }
    if (!handshake_done_ || !channels_.input) return best;
    if (config_.version >= 3 && !legacy_metadata_sent_) {
        const int64_t due = legacy_metadata_retry_at_us_ == 0 ? now_us
                                                              : std::max(now_us, legacy_metadata_retry_at_us_);
        consider(due);
        return best;
    }
    if (!legacy_metadata_sent_) {
        consider(now_us);
        return best;
    }
    if (!media_ready_) return best;
    if (physicality_settle_scheduled_) consider(std::max(now_us, physicality_settle_at_us_));
    if (channels_.control) {
        uint8_t diff = 0;
        if (registration_diff(diff)) {
            const int64_t due =
                registration_retry_at_us_ == 0 ? now_us : std::max(now_us, registration_retry_at_us_);
            consider(due);
            return best;
        }
    }
    if (!legacy_have_sent_ || !pending_states_.empty()) {
        int64_t due = now_us;
        if (report_retry_at_us_ > due) due = report_retry_at_us_;
        consider(due);
    }
    if (legacy_have_sent_ && pending_states_.empty() && last_report_us_ >= 0) {
        int64_t due = last_report_us_ + kKeepAliveIntervalUs;
        if (report_retry_at_us_ > due) due = report_retry_at_us_;
        if (due < now_us) due = now_us;
        consider(due);
    }
    return best;
}

}  // namespace xs
