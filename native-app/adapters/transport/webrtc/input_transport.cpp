#include "adapters/transport/webrtc/input_transport.hpp"

#include <algorithm>
#include <string>

#include "core/ports/log_port.hpp"

namespace xs {
namespace {

double timestamp_ms_from_us(int64_t now_us) { return static_cast<double>(now_us) / 1000.0; }

}  // namespace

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

// Known-RTT fast burst: 2x last ack RTT capped at 500 ms, rounded up to 16 ms intervals and
// capped at 32 retries. Ack-silent / no-known-RTT path: 5 fast retries. Release frames get a
// longer bounded burst (8 retries). After the fast burst the latest state refreshes at
// 32 ms -> 64 ms -> 100 ms, so a release lost through the whole ack-silent burst recovers at
// 8 * 16 + 32 = 160 ms (ordinary lost state at 5 * 16 + 32 = 112 ms), bounded thereafter at
// 100 ms. A known-RTT release lost through a 32-retry capped burst recovers at 512 + 32 = 544 ms.
uint32_t InputTransport::fast_retransmit_limit() const {
    if (stats_.reports_acked == 0 || stats_.last_ack_rtt_us <= 0) return kInitialFastRetransmits;
    const int64_t target_us = std::min<int64_t>(
        kMaxFastRetransmitWindowUs,
        std::max<int64_t>(stats_.last_ack_rtt_us * 2,
                          static_cast<int64_t>(kInitialFastRetransmits) * kRetransmitIntervalUs));
    const int64_t retries = (target_us + kRetransmitIntervalUs - 1) / kRetransmitIntervalUs;
    return static_cast<uint32_t>(std::min<int64_t>(retries, kMaxFastRetransmits));
}

uint32_t InputTransport::frame_fast_retransmit_limit() const {
    const uint32_t limit = fast_retransmit_limit();
    return latest_frame_release_ ? std::max(limit, kReleaseFastRetransmits) : limit;
}

int64_t InputTransport::retransmit_interval_us() const {
    if (latest_frame_retransmits_ < frame_fast_retransmit_limit()) return kRetransmitIntervalUs;
    if (latest_frame_slow_retransmits_ == 0) return kSlowRampShortUs;
    if (latest_frame_slow_retransmits_ == 1) return kSlowRampMidUs;
    return kSlowRetransmitIntervalUs;
}

void InputTransport::reset_modern_state() {
    for (auto &slot : slots_) slot.detach();
    has_latest_frame_ = false;
    latest_frame_ = {};
    pending_unacked_ = false;
    latest_frame_retransmits_ = 0;
    latest_frame_slow_retransmits_ = 0;
    latest_frame_release_ = false;
    modern_dirty_ = false;
    modern_pending_release_ = false;
    modern_needs_sync_ = true;
    // Keep frame_id_counter_ monotonic across channel reconnects: a late ack from the old
    // channel epoch must never match the first frame of the new one.
    have_sent_report_ = false;
    have_sent_frame_ = false;
    last_sent_frame_ = {};
    last_sent_frame_id_ = 0;
    last_sent_us_ = 0;
    report_retry_at_us_ = 0;
    pending_since_us_ = 0;
    pending_change_us_ = 0;
    latest_frame_change_us_ = 0;
    clear_pending_frames();
}

void InputTransport::reset_legacy_cache() {
    legacy_have_sent_ = false;
    legacy_last_sent_mask_ = 0;
    legacy_last_sent_us_ = 0;
    legacy_edge_sent_ = false;
    legacy_last_edge_sent_us_ = 0;
    legacy_backpressure_since_us_ = 0;
    report_retry_at_us_ = 0;
    pending_change_us_ = 0;
    for (auto &pad : legacy_last_sent_) pad = {};
    legacy_queue_.clear();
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
    normalize_input(pads, mask);
    if (config_.modern) {
        if (modern_trackable()) {
            if (pending_change_us_ == 0 && captured_us > 0) pending_change_us_ = captured_us;
            sync_modern_slots();
        }
        return;
    }
    // Legacy reports are state snapshots. Keep every button/mask/trigger edge in order so a
    // quick press+release pair arriving before the next input wake cannot collapse to neutral.
    enqueue_legacy_state(pads_, input_mask_, captured_us);
}

bool InputTransport::legacy_edge_changed(const GamepadState pads[4], uint8_t mask, uint8_t previous_mask) const {
    if (mask != previous_mask) return true;
    for (int i = 0; i < 4; i++) {
        if (!(mask & (1u << i))) continue;
        const GamepadState &prev = legacy_last_sent_[i];
        const GamepadState &next = pads[i];
        if (next.buttons != prev.buttons) return true;
        if ((next.lt != 0) != (prev.lt != 0)) return true;
        if ((next.rt != 0) != (prev.rt != 0)) return true;
    }
    return false;
}

GamepadState InputTransport::legacy_wire_pad(const GamepadState &state, int index) const {
    GamepadState p = state;
    const uint8_t bit = static_cast<uint8_t>(1u << index);
    if (!(input_mask_ & bit)) return p;
    const GamepadState &latest = pads_[index];
    p.lx = latest.lx;
    p.ly = latest.ly;
    p.rx = latest.rx;
    p.ry = latest.ry;
    if ((p.lt != 0) == (latest.lt != 0)) p.lt = latest.lt;
    if ((p.rt != 0) == (latest.rt != 0)) p.rt = latest.rt;
    return p;
}

size_t InputTransport::legacy_held_analog_entries(LegacyGamepadEntry out[4]) const {
    size_t count = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t bit = static_cast<uint8_t>(1u << i);
        if (!(legacy_last_sent_mask_ & bit)) continue;
        const GamepadState wire = legacy_wire_pad(legacy_last_sent_[i], i);
        if (!gamepad_equal(wire, legacy_last_sent_[i])) out[count++] = {static_cast<uint8_t>(i), wire};
    }
    return count;
}

bool InputTransport::legacy_next_wire_state(LegacyQueuedState &selected, uint8_t &previous_mask) const {
    uint8_t mask = legacy_last_sent_mask_;
    for (const auto &candidate : legacy_queue_) {
        bool wire_change = false;
        for (int i = 0; i < 4 && !wire_change; i++) {
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            if (!(candidate.mask & bit)) continue;
            if (!(mask & bit) || !gamepad_equal(legacy_last_sent_[i], candidate.pads[i])) wire_change = true;
        }
        if (wire_change) {
            selected = candidate;
            previous_mask = mask;
            return true;
        }
        mask = candidate.mask;
    }
    return false;
}

bool InputTransport::same_legacy_edge_key(const LegacyQueuedState &state, const GamepadState pads[4],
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

void InputTransport::enqueue_legacy_state(const GamepadState pads[4], uint8_t mask, int64_t captured_us) {
    LegacyQueuedState next;
    next.mask = mask;
    next.captured_us = captured_us;
    for (int i = 0; i < 4; i++)
        next.pads[i] = (mask & (1u << i)) ? pads[i] : GamepadState{};
    if (!legacy_queue_.empty() && same_legacy_edge_key(legacy_queue_.back(), next.pads, next.mask)) {
        LegacyQueuedState &tail = legacy_queue_.back();
        if (tail.captured_us == 0) tail.captured_us = captured_us;
        for (int i = 0; i < 4; i++) tail.pads[i] = next.pads[i];
        return;
    }
    if (legacy_queue_.size() >= kMaxLegacyQueue) legacy_queue_.pop_front();
    legacy_queue_.push_back(next);
}

bool InputTransport::legacy_state_has_discrete_input(const GamepadState pads[4], uint8_t mask) const {
    for (int i = 0; i < 4; i++) {
        if (!(mask & (1u << i))) continue;
        if (pads[i].buttons || pads[i].lt || pads[i].rt) return true;
    }
    return false;
}

int64_t InputTransport::legacy_edge_dwell_us() const {
    return std::max<int64_t>(kMinSendIntervalUs, config_.legacy_edge_dwell_us);
}

void InputTransport::note_legacy_backpressure(int64_t now_us) {
    if (legacy_backpressure_since_us_ == 0) legacy_backpressure_since_us_ = now_us;
}

// A long transport stall leaves stale snapshots queued. Drop old history on recovery so only
// recent button/mask edges and the newest analog state reach the wire; normal edge pacing stays
// intact because it never sets legacy_backpressure_since_us_.
void InputTransport::trim_legacy_stalled_queue(int64_t now_us) {
    if (legacy_backpressure_since_us_ == 0) return;
    if (now_us - legacy_backpressure_since_us_ < kLegacyStallCoalesceUs) return;
    while (legacy_queue_.size() > 1) {
        const int64_t captured = legacy_queue_.front().captured_us;
        if (captured > 0 && now_us >= captured && now_us - captured < kLegacyStallRecentUs) break;
        legacy_queue_.pop_front();
    }
}

void InputTransport::sync_modern_slots() {
    bool changed = false;
    for (int i = 0; i < 4; i++) {
        const bool active = (input_mask_ & (1u << i)) != 0;
        ModernGamepadSlot &slot = slots_[i];
        if (active) {
            if (!slot.attached) {
                slot.attach();
                changed = true;
            }
            const GamepadState before = slot.state;
            if (slot.record(pads_[i])) {
                if (gamepad_releases_active_input(before, pads_[i])) modern_pending_release_ = true;
                changed = true;
            }
        } else if (slot.attached) {
            if (gamepad_has_active_input(slot.state)) modern_pending_release_ = true;
            slot.detach();
            changed = true;
        }
    }
    if (changed) modern_dirty_ = true;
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
    latest_frame_retransmits_ = 0;
    latest_frame_slow_retransmits_ = 0;
    latest_frame_release_ = have_sent_frame_ && modern_frame_releases_input(last_sent_frame_, frame);
    if (latest_frame_release_) stats_.release_frames++;
    stats_.last_report_pad_count = frame.pad_count;
    pending_since_us_ = 0;
    modern_dirty_ = false;
    modern_pending_release_ = false;
    latest_frame_change_us_ = pending_change_us_;
    pending_change_us_ = 0;
    push_pending_frame(frame.frame_id);
    stats_.frames_built++;
}

bool InputTransport::acknowledge(uint32_t frame_id, int64_t now_us) {
    if (!config_.modern || !has_latest_frame_) return false;
    size_t found = pending_count_;
    for (size_t i = 0; i < pending_count_; i++) {
        if (pending_at(i).frame_id == frame_id) {
            found = i;
            break;
        }
    }
    if (found == pending_count_) return false;
    const PendingFrame acked = pending_at(found);
    if (acked.first_sent_us == 0) return false;  // built but never transmitted: ignore stale ack
    stats_.last_ack_frame_id = frame_id;
    if (now_us > 0 && now_us >= acked.first_sent_us) {
        const int64_t rtt_us = now_us - acked.first_sent_us;
        stats_.last_ack_rtt_us = rtt_us;
        if (rtt_us > stats_.max_ack_rtt_us) stats_.max_ack_rtt_us = rtt_us;
        if (rtt_us >= kAckRttSpikeThresholdUs) stats_.ack_rtt_spikes++;
    }
    const bool acked_latest = frame_id == latest_frame_.frame_id;
    // Reference semantics: retire every pending frame through the acknowledged id. An older ack
    // leaves the newer frame pending instead of letting it be dropped as unsent.
    pending_head_ = (pending_head_ + found + 1) % kMaxPendingFrames;
    pending_count_ -= found + 1;
    stats_.reports_acked++;
    if (acked_latest) {
        pending_unacked_ = false;
        latest_frame_retransmits_ = 0;
        latest_frame_slow_retransmits_ = 0;
        report_retry_at_us_ = 0;
        pending_since_us_ = 0;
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
        if (disposition == InputSendDisposition::Accepted) {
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

bool InputTransport::legacy_selected_releases(const GamepadState pads[4], uint8_t mask) const {
    if (!legacy_have_sent_) return false;
    for (int i = 0; i < 4; i++) {
        const uint8_t bit = static_cast<uint8_t>(1u << i);
        if (!(legacy_last_sent_mask_ & bit)) continue;
        if (!(mask & bit)) {
            if (gamepad_has_active_input(legacy_last_sent_[i])) return true;
        } else if (gamepad_releases_active_input(legacy_last_sent_[i], pads[i])) {
            return true;
        }
    }
    return false;
}

bool InputTransport::legacy_dirty() const {
    if (!legacy_queue_.empty()) return true;
    for (int i = 0; i < 4; i++) {
        if (!(input_mask_ & (1u << i))) continue;
        const uint8_t bit = static_cast<uint8_t>(1u << i);
        if (!(legacy_last_sent_mask_ & bit)) return true;
        if (!gamepad_equal(legacy_last_sent_[i], pads_[i])) return true;
    }
    return false;
}

void InputTransport::tick(int64_t now_us) {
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
                                                                    timestamp_ms_from_us(now_us));
            if (metadata.empty()) return;
            const auto disposition = send_(InputChannel::ReliableInput, metadata.data(), metadata.size());
            if (disposition == InputSendDisposition::Accepted) {
                metadata_sent_ = true;
                metadata_sent_us_ = now_us;
                metadata_retry_at_us_ = 0;
                modern_needs_sync_ = true;
                stats_.metadata_sent++;
                LOGI("input", "V2 client metadata sent (version %d, aggregation=%s)", config_.version,
                     config_.aggregate_pads ? "shared_slot0" : "per_controller_slots");
                return;  // let metadata reach reliableinput before any unreliable report
            } else if (disposition == InputSendDisposition::Backpressured) {
                stats_.backpressure_skips++;
                metadata_retry_at_us_ = now_us + kBackpressureRetryUs;
                return;
            } else {
                metadata_retry_at_us_ = now_us + kClosedRetryUs;
                return;
            }
        }
        if (!handshake_done_ || !channels_.unreliable_input || !media_ready_) return;
        if (metadata_sent_us_ > 0 && now_us < metadata_sent_us_ + kMetadataSettleUs) return;
        if (channels_.control) {
            uint8_t diff = 0;
            if (registration_diff(diff) && !flush_registration(now_us)) return;
        }
        if (modern_needs_sync_) sync_modern_slots();
        bool bypassed_cadence = false;
        if (modern_dirty_) {
            // A release bypasses the 8 ms change cadence so camera/button releases stop at the
            // next 16 ms retry budget instead of waiting behind continuous motion pacing.
            const bool release = have_sent_frame_ && modern_pending_release_;
            if (have_sent_report_ && now_us < last_sent_us_ + kMinSendIntervalUs) {
                if (!release) return;
                bypassed_cadence = true;
            }
            if (report_retry_at_us_ != 0 && now_us < report_retry_at_us_) return;
            build_modern_frame();
        } else {
            if (!pending_unacked_ || !has_latest_frame_) return;
            if (report_retry_at_us_ != 0 && now_us < report_retry_at_us_) return;
            const bool retransmit = have_sent_report_ && latest_frame_.frame_id == last_sent_frame_id_;
            if (retransmit && now_us < last_sent_us_ + retransmit_interval_us()) return;
            if (!retransmit && have_sent_report_ && now_us < last_sent_us_ + kMinSendIntervalUs) return;
        }
        if (!pending_unacked_ || !has_latest_frame_) return;
        const bool retransmit = have_sent_report_ && latest_frame_.frame_id == last_sent_frame_id_;
        const auto report = make_modern_input_report(config_.version, next_token(), timestamp_ms_from_us(now_us),
                                                     latest_frame_);
        if (report.empty()) return;
        const auto disposition = send_(InputChannel::UnreliableInput, report.data(), report.size());
        if (disposition == InputSendDisposition::Accepted) {
            if (stats_.reports_sent == 0)
                LOGI("input", "V2 report stream started: %u logical pad slot(s) per frame, aggregation=%s",
                     latest_frame_.pad_count, config_.aggregate_pads ? "shared_slot0" : "per_controller_slots");
            stats_.reports_sent++;
            if (retransmit) {
                const bool fast = latest_frame_retransmits_ < frame_fast_retransmit_limit();
                stats_.retransmits++;
                if (!fast) {
                    stats_.retransmits_backed_off++;
                    if (latest_frame_slow_retransmits_ != UINT32_MAX) latest_frame_slow_retransmits_++;
                }
                if (latest_frame_retransmits_ != UINT32_MAX) latest_frame_retransmits_++;
            }
            const bool first_send = mark_pending_frame_sent(latest_frame_.frame_id, now_us);
            if (first_send) {
                last_sent_frame_ = latest_frame_;
                have_sent_frame_ = true;
                if (bypassed_cadence) stats_.release_immediate_sends++;
                if (latest_frame_change_us_ > 0) {
                    record_sample_delay(now_us - latest_frame_change_us_);
                    latest_frame_change_us_ = 0;
                }
            }
            have_sent_report_ = true;
            last_sent_frame_id_ = latest_frame_.frame_id;
            last_sent_us_ = now_us;
            report_retry_at_us_ = 0;
            if (pending_since_us_ == 0) pending_since_us_ = now_us;
        } else if (disposition == InputSendDisposition::Backpressured) {
            stats_.backpressure_skips++;
            report_retry_at_us_ = now_us + kBackpressureRetryUs;
        } else {
            report_retry_at_us_ = now_us + kClosedRetryUs;
        }
        return;
    }

    if (!handshake_done_ || !channels_.input) return;
    if (config_.version >= 3) {
        if (!legacy_metadata_sent_) {
            if (legacy_metadata_retry_at_us_ != 0 && now_us < legacy_metadata_retry_at_us_) return;
            const auto metadata = make_legacy_input_client_metadata(config_.version, next_token(),
                                                                    timestamp_ms_from_us(now_us));
            if (metadata.empty()) return;
            const auto disposition = send_(InputChannel::Input, metadata.data(), metadata.size());
            if (disposition == InputSendDisposition::Accepted) {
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

    const bool dirty = legacy_dirty();
    const bool heartbeat_due = !legacy_have_sent_ || now_us >= legacy_last_sent_us_ + kLegacyHeartbeatUs;
    if (!dirty && !heartbeat_due) return;
    if (report_retry_at_us_ != 0 && now_us < report_retry_at_us_) return;
    trim_legacy_stalled_queue(now_us);

    LegacyQueuedState selected;
    bool have_selected = false;
    while (!legacy_queue_.empty()) {
        const LegacyQueuedState candidate = legacy_queue_.front();
        bool wire_change = false;
        for (int i = 0; i < 4 && !wire_change; i++) {
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            if (!(candidate.mask & bit)) continue;
            if (!(legacy_last_sent_mask_ & bit) || !gamepad_equal(legacy_last_sent_[i], candidate.pads[i]))
                wire_change = true;
        }
        if (wire_change) {
            selected = candidate;
            have_selected = true;
            break;
        }
        // Only removals or duplicates already represented on the wire: drop them without a report.
        legacy_last_sent_mask_ = candidate.mask;
        legacy_queue_.pop_front();
    }
    if (!have_selected && !heartbeat_due) {
        if (legacy_queue_.empty()) legacy_backpressure_since_us_ = 0;
        return;
    }

    const bool selected_release = have_selected && legacy_selected_releases(selected.pads, selected.mask);
    if (legacy_have_sent_ && dirty && !heartbeat_due && !selected_release &&
        now_us < legacy_last_sent_us_ + kMinSendIntervalUs)
        return;

    bool selected_edge = false;
    const int64_t dwell_us = legacy_edge_dwell_us();
    if (have_selected) {
        selected_edge = legacy_edge_changed(selected.pads, selected.mask, legacy_last_sent_mask_);
        if (!selected_release && selected_edge && legacy_edge_sent_ &&
            now_us < legacy_last_edge_sent_us_ + dwell_us) {
            // Keep the previous discrete state visible while continuous analog updates still
            // flow at the normal cadence.
            LegacyGamepadEntry held[4];
            const size_t held_count = legacy_held_analog_entries(held);
            if (held_count == 0) return;
            const auto report = make_legacy_input_report(config_.version, next_token(),
                                                         timestamp_ms_from_us(now_us), held, held_count);
            if (report.empty()) return;
            const auto disposition = send_(InputChannel::Input, report.data(), report.size());
            if (disposition == InputSendDisposition::Accepted) {
                stats_.reports_sent++;
                stats_.legacy_reports_sent++;
                legacy_have_sent_ = true;
                legacy_last_sent_us_ = now_us;
                legacy_backpressure_since_us_ = 0;
                report_retry_at_us_ = 0;
                if (selected.captured_us > 0 && now_us >= selected.captured_us)
                    record_sample_delay(now_us - selected.captured_us);
                for (size_t i = 0; i < held_count; i++) legacy_last_sent_[held[i].index] = held[i].state;
            } else if (disposition == InputSendDisposition::Backpressured) {
                stats_.backpressure_skips++;
                note_legacy_backpressure(now_us);
                report_retry_at_us_ = now_us + kBackpressureRetryUs;
            } else {
                report_retry_at_us_ = now_us + kClosedRetryUs;
            }
            return;
        }
    }

    LegacyGamepadEntry entries[4];
    size_t count = 0;
    if (have_selected) {
        for (int i = 0; i < 4; i++) {
            const uint8_t bit = static_cast<uint8_t>(1u << i);
            if (!(selected.mask & bit)) continue;
            if (!(legacy_last_sent_mask_ & bit) || !gamepad_equal(legacy_last_sent_[i], selected.pads[i])) {
                const GamepadState state =
                    selected_edge ? legacy_wire_pad(selected.pads[i], i) : selected.pads[i];
                entries[count++] = {static_cast<uint8_t>(i), state};
            }
        }
    } else {
        for (int i = 0; i < 4; i++) {
            if (!(input_mask_ & (1u << i))) continue;
            entries[count++] = {static_cast<uint8_t>(i), pads_[i]};
        }
    }
    if (count == 0) return;
    const auto report = make_legacy_input_report(config_.version, next_token(), timestamp_ms_from_us(now_us),
                                                 entries, count);
    if (report.empty()) return;
    const auto disposition = send_(InputChannel::Input, report.data(), report.size());
    if (disposition == InputSendDisposition::Accepted) {
        const bool had_sent = legacy_have_sent_;
        stats_.reports_sent++;
        stats_.legacy_reports_sent++;
        if (have_selected) {
            if (selected.captured_us > 0 && now_us >= selected.captured_us)
                record_sample_delay(now_us - selected.captured_us);
            legacy_queue_.pop_front();
            legacy_last_sent_mask_ = selected.mask;
            if (selected_edge &&
                (had_sent || legacy_state_has_discrete_input(selected.pads, selected.mask))) {
                legacy_edge_sent_ = true;
                legacy_last_edge_sent_us_ = now_us;
            }
        } else {
            legacy_last_sent_mask_ = input_mask_;
        }
        legacy_have_sent_ = true;
        legacy_last_sent_us_ = now_us;
        legacy_backpressure_since_us_ = 0;
        report_retry_at_us_ = 0;
        for (size_t i = 0; i < count; i++) legacy_last_sent_[entries[i].index] = entries[i].state;
    } else if (disposition == InputSendDisposition::Backpressured) {
        stats_.backpressure_skips++;
        note_legacy_backpressure(now_us);
        report_retry_at_us_ = now_us + kBackpressureRetryUs;
    } else {
        report_retry_at_us_ = now_us + kClosedRetryUs;
    }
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
        if (channels_.control) {
            uint8_t diff = 0;
            if (registration_diff(diff)) {
                const int64_t due =
                    registration_retry_at_us_ == 0 ? report_ready_us : std::max(report_ready_us, registration_retry_at_us_);
                consider(due);
                return best;
            }
        }
        if (modern_needs_sync_ || modern_dirty_) {
            int64_t due = report_ready_us;
            const bool release = have_sent_frame_ && modern_pending_release_;
            if (have_sent_report_ && !release)
                due = std::max(due, last_sent_us_ + kMinSendIntervalUs);
            if (report_retry_at_us_ > due) due = report_retry_at_us_;
            if (due < now_us) due = now_us;
            consider(due);
        } else if (pending_unacked_) {
            int64_t due = report_ready_us;
            if (have_sent_report_) {
                const bool retransmit = latest_frame_.frame_id == last_sent_frame_id_;
                due = std::max(due, last_sent_us_ + (retransmit ? retransmit_interval_us() : kMinSendIntervalUs));
            }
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
    if (channels_.control) {
        uint8_t diff = 0;
        if (registration_diff(diff)) {
            const int64_t due =
                registration_retry_at_us_ == 0 ? now_us : std::max(now_us, registration_retry_at_us_);
            consider(due);
            return best;
        }
    }
    const uint8_t removed = static_cast<uint8_t>(legacy_last_sent_mask_ & ~input_mask_);
    const bool dirty = legacy_dirty();
    if (removed && !dirty) {
        consider(now_us);
        return best;
    }
    int64_t due = now_us;
    if (!dirty) {
        if (legacy_have_sent_) due = legacy_last_sent_us_ + kLegacyHeartbeatUs;
        if (report_retry_at_us_ > due) due = report_retry_at_us_;
        if (due < now_us) due = now_us;
        consider(due);
        return best;
    }
    due = legacy_have_sent_ ? legacy_last_sent_us_ + kMinSendIntervalUs : now_us;
    if (legacy_have_sent_) {
        LegacyQueuedState selected;
        uint8_t previous_mask = 0;
        if (legacy_next_wire_state(selected, previous_mask)) {
            if (legacy_selected_releases(selected.pads, selected.mask)) {
                due = now_us;  // release bypasses cadence/dwell
            } else if (legacy_edge_sent_ &&
                       legacy_edge_changed(selected.pads, selected.mask, previous_mask)) {
                const int64_t edge_due = legacy_last_edge_sent_us_ + legacy_edge_dwell_us();
                if (now_us < edge_due) {
                    LegacyGamepadEntry held[4];
                    due = legacy_held_analog_entries(held) != 0 ? legacy_last_sent_us_ + kMinSendIntervalUs
                                                                : edge_due;
                }
            }
        }
    }
    if (report_retry_at_us_ > due) due = report_retry_at_us_;
    if (due < now_us) due = now_us;
    consider(due);
    return best;
}

}  // namespace xs
