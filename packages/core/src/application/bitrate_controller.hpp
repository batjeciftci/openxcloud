// Pure C++17 deterministic adaptive bitrate / congestion controller (AIMD).
// Drives dynamic video REMB bitrate targets from explicit timestamps, RTT, packet loss/NACK
// bursts, delivery gaps and received throughput. Zero OS, SDL, JSON, thread, atomic or clock deps.
#pragma once

#include <algorithm>
#include <cstdint>

#include "application/network_policy.hpp"

namespace xs {

enum class AdaptiveBitrateMode : uint8_t {
    Balanced = 0,     // Auto AIMD: smooth RTT + loss/NACK congestion control
    Performance = 1,  // Low latency: tighter triggers, faster queue drain, cautious recovery
    Quality = 2,      // Fixed ceiling (no dynamic reductions below ceiling)
};

inline AdaptiveBitrateMode adaptive_bitrate_mode_from_int(int value) {
    if (value == 1) return AdaptiveBitrateMode::Performance;
    if (value == 2) return AdaptiveBitrateMode::Quality;
    return AdaptiveBitrateMode::Balanced;
}

inline const char *adaptive_bitrate_mode_name(AdaptiveBitrateMode mode) {
    switch (mode) {
        case AdaptiveBitrateMode::Performance: return "performance";
        case AdaptiveBitrateMode::Quality: return "quality";
        case AdaptiveBitrateMode::Balanced:
        default: return "balanced";
    }
}

}  // namespace xs

namespace xs::application {

// Resolution-aware default Auto bitrate ceilings (kbit/s) when user max_kbps == 0.
inline unsigned default_auto_ceiling_kbps(int width, int height, bool hq_profile = false) {
    if (width >= 2560 && height >= 1440) return 30000u;
    if (width >= 1920 && height >= 1080) return hq_profile ? 20000u : 15000u;
    return 10000u;
}

// Resolves the effective bitrate ceiling (kbit/s). Manual user caps are always a hard maximum.
// Quality + Auto returns 0 to preserve legacy behavior (no artificial cap / REMB).
inline unsigned resolve_bitrate_ceiling_kbps(AdaptiveBitrateMode mode, unsigned user_max_kbps,
                                             int width, int height, bool hq_profile = false) {
    if (user_max_kbps > 0) return user_max_kbps;
    if (mode == AdaptiveBitrateMode::Quality) return 0u;
    return default_auto_ceiling_kbps(width, height, hq_profile);
}

// Mode-aware RTP recovery timing: Performance bounds the NACK hold window tightly to prioritize
// low latency over long retransmission stalls.
inline RecoveryTiming recovery_timing_for_mode(AdaptiveBitrateMode mode, int rtt_ms,
                                               int observed_gap_ms, int max_nacks = 10) {
    RecoveryTiming t = recovery_timing(rtt_ms, observed_gap_ms, max_nacks);
    if (mode == AdaptiveBitrateMode::Performance) {
        t.max_wait_ms = std::min<unsigned>(t.max_wait_ms, 80u);
        t.nack_retry_ms = std::min(t.nack_retry_ms, std::max<unsigned>(20u, t.max_wait_ms / 2));
        t.max_nacks = std::min(t.max_nacks, 4);
    }
    return t;
}

struct BitrateSample {
    int64_t now_ms = 0;
    int rtt_ms = -1;               // < 0 when unavailable
    double packet_loss_pct = -1.0; // >= 0 overrides derived loss %; < 0 computes from lost/packets
    uint32_t packets = 0;          // delta RTP packets delivered in interval
    uint32_t lost = 0;             // delta RTP packets dropped in interval
    uint32_t nacks = 0;            // delta NACK packets sent in interval
    uint32_t max_gap_ms = 0;       // optional max delivery gap in interval
    uint32_t p95_gap_ms = 0;       // optional p95 delivery gap in interval
    unsigned received_kbps = 0;    // recent received video bitrate (0 = unknown/idle)
    unsigned ceiling_kbps = 0;     // 0 = keep configured ceiling
};

enum class BitrateAction : uint8_t { Hold = 0, Decrease = 1, Increase = 2 };

struct BitrateDecision {
    unsigned target_kbps = 0;
    unsigned previous_emitted_kbps = 0;
    bool should_emit = false;
    BitrateAction action = BitrateAction::Hold;
    int baseline_rtt_ms = -1;
    double loss_pct = 0.0;
    bool congested = false;
};

struct BitrateModeParams {
    unsigned floor_kbps = 2500;
    unsigned decrease_num = 72;
    unsigned decrease_den = 100;
    int64_t decrease_cooldown_ms = 600;
    int rtt_sustained_delta_ms = 35;
    int rtt_sustained_samples = 2;
    int rtt_spike_delta_ms = 60;
    int rtt_clean_delta_ms = 20;
    double loss_pct_threshold = 2.0;
    uint32_t lost_count_min = 2;
    uint32_t lost_count_hard = 4;
    uint32_t nack_count_threshold = 6;
    double nack_pct_threshold = 2.0;
    uint32_t max_gap_ms_threshold = 120;
    uint32_t p95_gap_ms_threshold = 50;
    uint32_t clean_max_gap_ms = 80;
    uint32_t clean_max_nacks = 1;
    int64_t clean_hold_ms = 2500;
    unsigned ramp_kbps_per_sec = 850;
    unsigned emit_min_delta_kbps = 250;
    int64_t baseline_epoch_ms = 15000;
};

inline BitrateModeParams bitrate_mode_params(AdaptiveBitrateMode mode) {
    BitrateModeParams p;
    if (mode == AdaptiveBitrateMode::Performance) {
        p.floor_kbps = 2000;
        p.decrease_num = 65;
        p.decrease_den = 100;
        p.decrease_cooldown_ms = 350;
        p.rtt_sustained_delta_ms = 20;
        p.rtt_sustained_samples = 1;
        p.rtt_spike_delta_ms = 35;
        p.rtt_clean_delta_ms = 12;
        p.loss_pct_threshold = 1.0;
        p.lost_count_min = 1;
        p.lost_count_hard = 2;
        p.nack_count_threshold = 3;
        p.nack_pct_threshold = 1.0;
        p.max_gap_ms_threshold = 80;
        p.p95_gap_ms_threshold = 35;
        p.clean_max_gap_ms = 60;
        p.clean_max_nacks = 0;
        p.clean_hold_ms = 3500;
        p.ramp_kbps_per_sec = 500;
        p.emit_min_delta_kbps = 250;
        p.baseline_epoch_ms = 15000;
    }
    return p;
}

class BitrateController {
public:
    BitrateController() = default;

    explicit BitrateController(AdaptiveBitrateMode mode, unsigned ceiling_kbps = 0) {
        configure(mode, ceiling_kbps);
    }

    void configure(AdaptiveBitrateMode mode, unsigned ceiling_kbps) {
        mode_ = mode;
        params_ = bitrate_mode_params(mode);
        ceiling_kbps_ = ceiling_kbps;
        target_kbps_ = ceiling_kbps;
        emitted_kbps_ = ceiling_kbps;
        initialized_ = (ceiling_kbps > 0);
        has_baseline_rtt_ = false;
        min_rtt_ms_ = -1;
        epoch_min_rtt_ms_ = -1;
        epoch_start_ms_ = 0;
        epoch_clean_ = true;
        high_rtt_streak_ = 0;
        has_last_decrease_ = false;
        last_decrease_ms_ = 0;
        clean_since_valid_ = false;
        clean_since_ms_ = 0;
        ramp_accum_ = 0;
        has_last_tick_ = false;
        last_tick_ms_ = 0;
    }

    // Updates ceiling mid-session (e.g., 1440p -> 1080p profile fallback) without wiping RTT history.
    void set_ceiling_kbps(unsigned ceiling_kbps) {
        ceiling_kbps_ = ceiling_kbps;
        if (mode_ == AdaptiveBitrateMode::Quality || !initialized_) {
            target_kbps_ = ceiling_kbps_;
            emitted_kbps_ = ceiling_kbps_;
            initialized_ = (ceiling_kbps_ > 0);
            return;
        }
        if (target_kbps_ > ceiling_kbps_) {
            target_kbps_ = ceiling_kbps_;
            emitted_kbps_ = ceiling_kbps_;
        }
    }

    // Resets transient clean-hold and burst streak on pause/background so resume starts cleanly.
    void on_pause() {
        high_rtt_streak_ = 0;
        clean_since_valid_ = false;
        ramp_accum_ = 0;
        has_last_tick_ = false;
    }

    AdaptiveBitrateMode mode() const { return mode_; }
    unsigned ceiling_kbps() const { return ceiling_kbps_; }
    unsigned target_kbps() const { return target_kbps_; }
    unsigned emitted_kbps() const { return emitted_kbps_; }
    unsigned floor_kbps() const { return std::min(params_.floor_kbps, ceiling_kbps_); }
    int baseline_rtt_ms() const { return has_baseline_rtt_ ? min_rtt_ms_ : -1; }

    BitrateDecision update(const BitrateSample &s) {
        BitrateDecision out;
        if (s.ceiling_kbps > 0) {
            ceiling_kbps_ = s.ceiling_kbps;
            if (!initialized_) {
                target_kbps_ = ceiling_kbps_;
                emitted_kbps_ = ceiling_kbps_;
                initialized_ = true;
            }
        }

        const double loss_pct = compute_loss_pct(s);
        out.loss_pct = loss_pct;

        if (mode_ == AdaptiveBitrateMode::Quality) {
            update_baseline_rtt(s.now_ms, s.rtt_ms, false);
            out.baseline_rtt_ms = baseline_rtt_ms();
            target_kbps_ = ceiling_kbps_;
            out.target_kbps = target_kbps_;
            out.previous_emitted_kbps = emitted_kbps_;
            if (target_kbps_ != emitted_kbps_) {
                out.should_emit = (target_kbps_ > 0);
                emitted_kbps_ = target_kbps_;
            }
            record_tick(s.now_ms);
            return out;
        }

        if (ceiling_kbps_ == 0) {
            update_baseline_rtt(s.now_ms, s.rtt_ms, false);
            out.baseline_rtt_ms = baseline_rtt_ms();
            record_tick(s.now_ms);
            return out;
        }

        const unsigned effective_floor = std::min(params_.floor_kbps, ceiling_kbps_);
        if (target_kbps_ > ceiling_kbps_) target_kbps_ = ceiling_kbps_;
        if (target_kbps_ < effective_floor) target_kbps_ = effective_floor;

        const bool loss_congested = is_loss_or_nack_congested(s, loss_pct);
        const bool gap_congested = (s.max_gap_ms >= params_.max_gap_ms_threshold) ||
                                   (s.p95_gap_ms >= params_.p95_gap_ms_threshold);

        update_baseline_rtt(s.now_ms, s.rtt_ms, loss_congested || gap_congested);
        out.baseline_rtt_ms = baseline_rtt_ms();

        const int rtt_delta = (s.rtt_ms >= 0 && has_baseline_rtt_)
                                  ? std::max(0, s.rtt_ms - min_rtt_ms_)
                                  : 0;
        if (s.rtt_ms >= 0) {
            if (rtt_delta >= params_.rtt_sustained_delta_ms) {
                ++high_rtt_streak_;
            } else {
                high_rtt_streak_ = 0;
            }
        }
        const bool rtt_spike = (s.rtt_ms >= 0 && has_baseline_rtt_ &&
                                rtt_delta >= params_.rtt_spike_delta_ms);
        const bool rtt_sustained = (s.rtt_ms >= 0 && has_baseline_rtt_ &&
                                    high_rtt_streak_ >= params_.rtt_sustained_samples);
        const bool congested = rtt_spike || rtt_sustained || loss_congested || gap_congested;
        out.congested = congested;

        if (congested) {
            clean_since_valid_ = false;
            ramp_accum_ = 0;
            const bool cooldown_ok =
                !has_last_decrease_ ||
                (s.now_ms >= last_decrease_ms_ &&
                 (s.now_ms - last_decrease_ms_) >= params_.decrease_cooldown_ms);
            if (cooldown_ok) {
                unsigned base = target_kbps_;
                if (s.received_kbps >= effective_floor && s.received_kbps < base) {
                    base = s.received_kbps;
                }
                unsigned next = static_cast<unsigned>(
                    static_cast<uint64_t>(base) * params_.decrease_num / params_.decrease_den);
                if (next < effective_floor) next = effective_floor;
                if (next > ceiling_kbps_) next = ceiling_kbps_;
                has_last_decrease_ = true;
                last_decrease_ms_ = s.now_ms;
                if (next < target_kbps_) {
                    target_kbps_ = next;
                    out.action = BitrateAction::Decrease;
                }
            }
            if (target_kbps_ < emitted_kbps_ || emitted_kbps_ > ceiling_kbps_) {
                out.previous_emitted_kbps = emitted_kbps_;
                out.should_emit = true;
                emitted_kbps_ = target_kbps_;
            } else {
                out.previous_emitted_kbps = emitted_kbps_;
            }
            out.target_kbps = target_kbps_;
            record_tick(s.now_ms);
            return out;
        }

        // Not congested: evaluate clean-window additive recovery back toward ceiling_kbps_.
        const bool has_activity = (s.packets > 0) || (s.received_kbps > 0) || (s.rtt_ms >= 0) ||
                                  (s.packet_loss_pct >= 0.0);
        const bool rtt_clean = (s.rtt_ms < 0) || !has_baseline_rtt_ ||
                               (rtt_delta < params_.rtt_clean_delta_ms);
        const bool loss_clean = (loss_pct == 0.0) && (s.lost == 0) &&
                                (s.nacks <= params_.clean_max_nacks);
        const bool gap_clean = (s.max_gap_ms == 0) || (s.max_gap_ms < params_.clean_max_gap_ms);
        const bool is_clean = has_activity && rtt_clean && loss_clean && gap_clean;

        if (!is_clean) {
            clean_since_valid_ = false;
            ramp_accum_ = 0;
        } else if (target_kbps_ < ceiling_kbps_) {
            if (!clean_since_valid_) {
                clean_since_valid_ = true;
                clean_since_ms_ = s.now_ms;
                ramp_accum_ = 0;
            } else if (s.now_ms >= clean_since_ms_) {
                const int64_t clean_elapsed = s.now_ms - clean_since_ms_;
                if (clean_elapsed >= params_.clean_hold_ms) {
                    const int64_t ramp_start = clean_since_ms_ + params_.clean_hold_ms;
                    const int64_t prev_t =
                        has_last_tick_ ? std::max(last_tick_ms_, ramp_start) : ramp_start;
                    const int64_t ramp_dt =
                        s.now_ms > prev_t ? std::min<int64_t>(s.now_ms - prev_t, 2000) : 0;
                    if (ramp_dt > 0) {
                        const uint64_t num =
                            static_cast<uint64_t>(ramp_dt) * params_.ramp_kbps_per_sec +
                            ramp_accum_;
                        const unsigned add = static_cast<unsigned>(num / 1000u);
                        ramp_accum_ = static_cast<uint32_t>(num % 1000u);
                        if (add > 0) {
                            const uint64_t candidate = static_cast<uint64_t>(target_kbps_) + add;
                            const unsigned next = candidate > ceiling_kbps_
                                                      ? ceiling_kbps_
                                                      : static_cast<unsigned>(candidate);
                            if (next > target_kbps_) {
                                target_kbps_ = next;
                                out.action = BitrateAction::Increase;
                            }
                        }
                    }
                }
            }
        } else {
            clean_since_valid_ = false;
            ramp_accum_ = 0;
        }

        out.target_kbps = target_kbps_;
        out.previous_emitted_kbps = emitted_kbps_;
        const bool meaningful_increase =
            target_kbps_ > emitted_kbps_ &&
            ((target_kbps_ - emitted_kbps_) >= params_.emit_min_delta_kbps ||
             target_kbps_ == ceiling_kbps_);
        const bool ceiling_clamped_drop = target_kbps_ < emitted_kbps_;
        if (meaningful_increase || ceiling_clamped_drop) {
            out.should_emit = true;
            emitted_kbps_ = target_kbps_;
        }
        record_tick(s.now_ms);
        return out;
    }

private:
    static double compute_loss_pct(const BitrateSample &s) {
        if (s.packet_loss_pct >= 0.0) return s.packet_loss_pct;
        const uint64_t expected = static_cast<uint64_t>(s.packets) + s.lost;
        if (expected == 0) return 0.0;
        return 100.0 * static_cast<double>(s.lost) / static_cast<double>(expected);
    }

    bool is_loss_or_nack_congested(const BitrateSample &s, double loss_pct) const {
        const bool loss_hit = (s.packet_loss_pct >= 0.0)
                                  ? (loss_pct >= params_.loss_pct_threshold)
                                  : (s.lost >= params_.lost_count_hard ||
                                     (s.lost >= params_.lost_count_min &&
                                      loss_pct >= params_.loss_pct_threshold));
        if (loss_hit) return true;
        if (s.nacks >= params_.nack_count_threshold) {
            if (s.packets == 0) return true;
            const double nack_pct =
                100.0 * static_cast<double>(s.nacks) / static_cast<double>(s.packets);
            if (nack_pct >= params_.nack_pct_threshold) return true;
        }
        return false;
    }

    void update_baseline_rtt(int64_t now_ms, int rtt_ms, bool non_rtt_congestion) {
        if (rtt_ms < 0) return;
        if (!has_baseline_rtt_) {
            min_rtt_ms_ = rtt_ms;
            epoch_min_rtt_ms_ = rtt_ms;
            epoch_start_ms_ = now_ms;
            epoch_clean_ = !non_rtt_congestion;
            has_baseline_rtt_ = true;
            return;
        }
        if (rtt_ms < min_rtt_ms_) min_rtt_ms_ = rtt_ms;
        if (rtt_ms < epoch_min_rtt_ms_) epoch_min_rtt_ms_ = rtt_ms;
        if (non_rtt_congestion) epoch_clean_ = false;
        if (now_ms >= epoch_start_ms_ && (now_ms - epoch_start_ms_) >= params_.baseline_epoch_ms) {
            if (epoch_clean_ && epoch_min_rtt_ms_ > min_rtt_ms_) {
                const int diff = epoch_min_rtt_ms_ - min_rtt_ms_;
                min_rtt_ms_ += std::max(1, (diff + 1) / 2);
            }
            epoch_start_ms_ = now_ms;
            epoch_min_rtt_ms_ = rtt_ms;
            epoch_clean_ = !non_rtt_congestion;
        }
    }

    void record_tick(int64_t now_ms) {
        if (!has_last_tick_ || now_ms >= last_tick_ms_) {
            last_tick_ms_ = now_ms;
            has_last_tick_ = true;
        }
    }

    AdaptiveBitrateMode mode_ = AdaptiveBitrateMode::Balanced;
    BitrateModeParams params_ = bitrate_mode_params(AdaptiveBitrateMode::Balanced);
    unsigned ceiling_kbps_ = 0;
    unsigned target_kbps_ = 0;
    unsigned emitted_kbps_ = 0;
    bool initialized_ = false;

    bool has_baseline_rtt_ = false;
    int min_rtt_ms_ = -1;
    int epoch_min_rtt_ms_ = -1;
    int64_t epoch_start_ms_ = 0;
    bool epoch_clean_ = true;
    int high_rtt_streak_ = 0;

    bool has_last_decrease_ = false;
    int64_t last_decrease_ms_ = 0;
    bool clean_since_valid_ = false;
    int64_t clean_since_ms_ = 0;
    uint32_t ramp_accum_ = 0;
    bool has_last_tick_ = false;
    int64_t last_tick_ms_ = 0;
};

}  // namespace xs::application
