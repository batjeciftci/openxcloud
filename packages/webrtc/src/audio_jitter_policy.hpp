// Pure C++17 deterministic adaptive Opus audio jitter policy (48 kHz RTP clock).
// Zero OS clocks, threads, atomics, or heap allocations; safe on host and Tizen 5.5 WASM.
//
// Tracks RFC 3550 inter-arrival jitter paired with a fast-attack jitter envelope and
// sequence-loss headroom, quantized in 5 ms steps and bounded strictly to [floor_ms, ceil_ms]:
//   - floor_ms = clamp(configured_audio_target_ms, 20, 100)
//   - ceil_ms  = min(140, max(floor_ms, floor_ms + 60))
// Expands upward rapidly (within 1-2 updates) on Wi-Fi jitter spikes or packet-loss bursts,
// and decays slowly (5 ms per sustained clean window) with downward hysteresis to avoid thrash.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace xs {

struct AudioJitterUpdate {
    int effective_target_ms = 40;
    bool target_changed = false;
    bool discontinuity_reset = false;
    bool duplicate_or_reordered = false;
    int lost_packets = 0;
};

class AudioJitterPolicy {
public:
    static constexpr int kClockRateHz = 48000;
    static constexpr int kDefaultFloorMs = 40;
    static constexpr int kMinFloorMs = 20;
    static constexpr int kMaxFloorMs = 100;
    static constexpr int kMaxCeilingMs = 140;
    static constexpr int kMaxExpansionMs = 60;
    static constexpr int kQuantStepMs = 5;

    static constexpr double kCleanJitterThresholdMs = 4.0;
    static constexpr double kFloorDecayJitterThresholdMs = kCleanJitterThresholdMs - 1.0;
    static constexpr double kJitterHeadroomGain = 2.0;
    static constexpr double kFastAttackAlpha = 0.5;
    static constexpr double kRfc3550Alpha = 1.0 / 16.0;
    static constexpr double kLossBumpPerPacketMs = 10.0;
    static constexpr double kMaxSingleGapBumpMs = 40.0;
    static constexpr double kLossDecayPerSecMs = 15.0;
    static constexpr double kDecayHysteresisMs = 2.0;

    static constexpr int64_t kDecayHoldUs = 3500000;       // 3.5 s sustained clean window
    static constexpr int64_t kDiscontinuityUs = 500000;    // > 500 ms arrival silence gap
    static constexpr int64_t kDiscontinuityRtpTicks = 24000;  // > 500 ms at 48 kHz
    static constexpr int16_t kMaxDropout = 3000;
    static constexpr int16_t kMaxMisorder = 100;

    explicit AudioJitterPolicy(int configured_floor_ms = kDefaultFloorMs) {
        floor_ms_ = clamp_floor_ms(configured_floor_ms);
        ceil_ms_ = compute_ceil_ms(floor_ms_);
        effective_target_ms_ = floor_ms_;
    }

    static constexpr int clamp_floor_ms(int configured_ms) {
        return std::clamp(configured_ms, kMinFloorMs, kMaxFloorMs);
    }

    static constexpr int compute_ceil_ms(int floor_ms) {
        return std::min(kMaxCeilingMs, std::max(floor_ms, floor_ms + kMaxExpansionMs));
    }

    // Resets dynamic jitter, loss, and RTP baselines while keeping configured floor/ceil.
    void reset() {
        initialized_ = false;
        max_seq_ = 0;
        last_rtp_ts_ = 0;
        last_arrival_us_ = 0;
        rfc3550_jitter_ms_ = 0.0;
        jitter_envelope_ms_ = 0.0;
        loss_headroom_ms_ = 0.0;
        stable_since_us_ = 0;
        has_stable_since_ = false;
        effective_target_ms_ = floor_ms_;
    }

    // Updates configured user floor at runtime, preserving active headroom within the new bounds.
    // Returns true if effective_target_ms() changed.
    bool set_floor_ms(int configured_floor_ms) {
        const int old_floor = floor_ms_;
        const int new_floor = clamp_floor_ms(configured_floor_ms);
        const int new_ceil = compute_ceil_ms(new_floor);
        const int old_target = effective_target_ms_;
        const int active_headroom = std::max(0, effective_target_ms_ - old_floor);
        floor_ms_ = new_floor;
        ceil_ms_ = new_ceil;
        effective_target_ms_ = std::clamp(floor_ms_ + active_headroom, floor_ms_, ceil_ms_);
        if (effective_target_ms_ == floor_ms_) {
            has_stable_since_ = false;
        }
        return effective_target_ms_ != old_target;
    }

    AudioJitterUpdate on_packet(int64_t arrival_us, uint32_t rtp_timestamp, uint16_t seq) {
        AudioJitterUpdate out;
        out.effective_target_ms = effective_target_ms_;

        if (!initialized_) {
            resync_baseline(arrival_us, rtp_timestamp, seq);
            return out;
        }

        if (arrival_us < last_arrival_us_) {
            // Defensively ignore non-monotonic arrival timestamps without polluting state.
            out.duplicate_or_reordered = true;
            return out;
        }

        const int16_t seq_diff = seq_diff_signed(seq, max_seq_);
        if (seq_diff == 0) {
            // Duplicate packet: ignore completely so zero-delta RTP timestamps never skew jitter.
            out.duplicate_or_reordered = true;
            return out;
        }

        if (seq_diff < 0 && seq_diff >= -kMaxMisorder) {
            // Out-of-order late packet: do not regress max_seq_ or corrupt baseline, but hold
            // decay because reordering occurred on the link.
            out.duplicate_or_reordered = true;
            has_stable_since_ = false;
            return out;
        }

        const int64_t delta_arrival_us = arrival_us - last_arrival_us_;
        const int64_t delta_rtp_ticks = rtp_ts_diff_ticks(rtp_timestamp, last_rtp_ts_);

        // Resync cleanly on large sequence jumps, backward RTP jumps, or > 500 ms silence gaps
        // without polluting jitter or mistaking silence for a clean decay window.
        if (seq_diff > kMaxDropout || seq_diff < -kMaxMisorder ||
            delta_arrival_us > kDiscontinuityUs || delta_rtp_ticks < 0 ||
            delta_rtp_ticks > kDiscontinuityRtpTicks) {
            resync_baseline(arrival_us, rtp_timestamp, seq);
            has_stable_since_ = false;
            out.discontinuity_reset = true;
            return out;
        }

        const int lost_packets = static_cast<int>(seq_diff) - 1;
        out.lost_packets = lost_packets;

        // RFC 3550 Appendix A.8 inter-arrival transit difference in ms (48 kHz = 48 ticks/ms).
        const double delta_arrival_ms = static_cast<double>(delta_arrival_us) / 1000.0;
        const double delta_rtp_ms = static_cast<double>(delta_rtp_ticks) / 48.0;
        const double abs_d_ms = std::fabs(delta_arrival_ms - delta_rtp_ms);

        rfc3550_jitter_ms_ += (abs_d_ms - rfc3550_jitter_ms_) * kRfc3550Alpha;
        if (abs_d_ms > jitter_envelope_ms_) {
            jitter_envelope_ms_ += (abs_d_ms - jitter_envelope_ms_) * kFastAttackAlpha;
        } else {
            jitter_envelope_ms_ += (rfc3550_jitter_ms_ - jitter_envelope_ms_) * kRfc3550Alpha;
        }

        if (lost_packets > 0) {
            const double bump = std::min(kMaxSingleGapBumpMs,
                                         kLossBumpPerPacketMs * static_cast<double>(lost_packets));
            loss_headroom_ms_ =
                std::min(static_cast<double>(kMaxExpansionMs), loss_headroom_ms_ + bump);
        } else if (loss_headroom_ms_ > 0.0) {
            const double dt_s = static_cast<double>(delta_arrival_us) / 1000000.0;
            loss_headroom_ms_ = std::max(0.0, loss_headroom_ms_ - kLossDecayPerSecMs * dt_s);
        }

        max_seq_ = seq;
        last_rtp_ts_ = rtp_timestamp;
        last_arrival_us_ = arrival_us;

        const double effective_jitter_ms = std::max(rfc3550_jitter_ms_, jitter_envelope_ms_);
        const double jitter_headroom_ms =
            effective_jitter_ms >= kCleanJitterThresholdMs
                ? kJitterHeadroomGain * (effective_jitter_ms - kCleanJitterThresholdMs)
                : 0.0;
        const double raw_headroom_ms = std::max(jitter_headroom_ms, loss_headroom_ms_);
        const double raw_target_ms = static_cast<double>(floor_ms_) + raw_headroom_ms;
        const int desired_target_ms =
            std::clamp(floor_ms_ + quantize_headroom_up(raw_headroom_ms), floor_ms_, ceil_ms_);

        const int prev_target_ms = effective_target_ms_;
        if (desired_target_ms > effective_target_ms_) {
            // Fast attack: expand immediately so the audio sink builds headroom before underrun.
            effective_target_ms_ = desired_target_ms;
            has_stable_since_ = false;
        } else if (effective_target_ms_ > floor_ms_) {
            const int step_down_target = std::max(floor_ms_, effective_target_ms_ - kQuantStepMs);
            const bool clean_for_step_down =
                lost_packets == 0 &&
                (step_down_target == floor_ms_
                     ? (effective_jitter_ms <= kFloorDecayJitterThresholdMs &&
                        loss_headroom_ms_ <= 0.0)
                     : (raw_target_ms <=
                        static_cast<double>(step_down_target) - kDecayHysteresisMs));
            if (clean_for_step_down) {
                if (!has_stable_since_) {
                    stable_since_us_ = arrival_us;
                    has_stable_since_ = true;
                } else if (arrival_us - stable_since_us_ >= kDecayHoldUs) {
                    effective_target_ms_ = step_down_target;
                    if (effective_target_ms_ > floor_ms_) {
                        stable_since_us_ = arrival_us;
                    } else {
                        has_stable_since_ = false;
                    }
                }
            } else {
                has_stable_since_ = false;
            }
        } else {
            has_stable_since_ = false;
        }

        out.effective_target_ms = effective_target_ms_;
        out.target_changed = effective_target_ms_ != prev_target_ms;
        return out;
    }

    int floor_ms() const { return floor_ms_; }
    int ceil_ms() const { return ceil_ms_; }
    int effective_target_ms() const { return effective_target_ms_; }
    double jitter_ms() const { return rfc3550_jitter_ms_; }
    double jitter_envelope_ms() const { return jitter_envelope_ms_; }
    double loss_headroom_ms() const { return loss_headroom_ms_; }
    bool initialized() const { return initialized_; }

private:
    static constexpr int16_t seq_diff_signed(uint16_t cur, uint16_t prev) {
        const uint16_t diff = static_cast<uint16_t>(cur - prev);
        return diff <= 0x7FFFu ? static_cast<int16_t>(diff)
                               : static_cast<int16_t>(static_cast<int32_t>(diff) - 0x10000);
    }

    static constexpr int64_t rtp_ts_diff_ticks(uint32_t cur, uint32_t prev) {
        const uint32_t diff = static_cast<uint32_t>(cur - prev);
        return diff <= 0x7FFFFFFFu ? static_cast<int64_t>(diff)
                                   : -static_cast<int64_t>(0x100000000ull - diff);
    }

    int quantize_headroom_up(double headroom_ms) const {
        if (headroom_ms <= 1e-6) return 0;
        const int max_headroom = std::max(0, ceil_ms_ - floor_ms_);
        const int rounded_up =
            static_cast<int>(std::ceil(headroom_ms / static_cast<double>(kQuantStepMs))) *
            kQuantStepMs;
        return std::clamp(rounded_up, 0, max_headroom);
    }

    void resync_baseline(int64_t arrival_us, uint32_t rtp_timestamp, uint16_t seq) {
        initialized_ = true;
        max_seq_ = seq;
        last_rtp_ts_ = rtp_timestamp;
        last_arrival_us_ = arrival_us;
    }

    int floor_ms_ = kDefaultFloorMs;
    int ceil_ms_ = compute_ceil_ms(kDefaultFloorMs);
    int effective_target_ms_ = kDefaultFloorMs;

    bool initialized_ = false;
    uint16_t max_seq_ = 0;
    uint32_t last_rtp_ts_ = 0;
    int64_t last_arrival_us_ = 0;

    double rfc3550_jitter_ms_ = 0.0;
    double jitter_envelope_ms_ = 0.0;
    double loss_headroom_ms_ = 0.0;

    int64_t stable_since_us_ = 0;
    bool has_stable_since_ = false;
};

}  // namespace xs
