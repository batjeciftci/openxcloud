// Pure network policy: conservative AIMD bitrate feedback (1 s window reductions and clean
// ramp) and RTT/gap-aware RTP recovery timing. No clocks, threads or platform APIs.
#pragma once

#include <algorithm>
#include <cstdint>

#include "domain/stats.hpp"

namespace xs::application {

struct RecoveryTiming {
    unsigned max_wait_ms = 120;
    unsigned nack_retry_ms = 20;
    int max_nacks = 10;
};

// Keep retransmission waits fast on low-RTT links while allowing high-RTT links enough time
// to recover a packet before expiry. Negative RTT means unknown (65 ms default); 0 ms is a
// valid sub-millisecond LAN sample (clamped to the 45 ms floor).
inline unsigned recovery_max_wait_ms(int rtt_ms, int observed_gap_ms = 0) {
    long long base = rtt_ms >= 0 ? static_cast<long long>(rtt_ms) * 2 + 15 : 65;
    if (base < 45) base = 45;
    if (base > 180) base = 180;
    if (observed_gap_ms > 0) {
        const long long gap = std::min<long long>(observed_gap_ms, 180);
        if (gap > base) base = gap;
    }
    return static_cast<unsigned>(base);
}

// Retry NACKs about one RTT after the previous one, clamped to 20..120 ms.
inline unsigned recovery_nack_retry_ms(int rtt_ms) {
    long long rtt = rtt_ms > 0 ? rtt_ms : 20;
    if (rtt < 20) rtt = 20;
    if (rtt > 120) rtt = 120;
    return static_cast<unsigned>(rtt);
}

// On a verified direct LAN (host -> host private/ULA) pair using legacy ordered input,
// sparse 2 Hz keepalive DATA->SACK can trigger RFC 4960's 200 ms Delayed SACK timer in
// SCTP SRTT. Cap the RTT fed into recovery ONLY when falling back to SCTP SRTT
// (rtt_from_ice == false); when RTT comes directly from ICE connectivity/consent checks
// (rtt_from_ice == true), use the measured value directly with no cap hack.
inline constexpr int kDirectLanLegacyRecoveryRttCapMs = 20;

inline int effective_recovery_rtt_ms(int raw_rtt_ms, bool direct_lan, bool unreliable_input,
                                     bool rtt_from_ice = false) {
    if (rtt_from_ice) return raw_rtt_ms;
    if (raw_rtt_ms <= 0 || !direct_lan || unreliable_input) return raw_rtt_ms;
    return std::min(raw_rtt_ms, kDirectLanLegacyRecoveryRttCapMs);
}

struct EffectiveRtt {
    int hud_ms = -1;       // < 0 when unavailable
    int recovery_ms = -1;  // < 0 when unavailable; fed into RTP recovery timing
    bool from_ice = false;
};

// Prefer ICE STUN RTT (immune to SCTP Delayed SACK) whenever measured (>= 0); fall back to
// SCTP SRTT only when ICE RTT is not yet available (< 0).
inline EffectiveRtt select_effective_rtt_ms(int ice_rtt_ms, int sctp_rtt_ms, bool direct_lan,
                                            bool modern_input) {
    EffectiveRtt out;
    if (ice_rtt_ms >= 0) {
        out.hud_ms = ice_rtt_ms;
        out.recovery_ms = effective_recovery_rtt_ms(ice_rtt_ms, direct_lan, modern_input, true);
        out.from_ice = true;
        return out;
    }
    if (sctp_rtt_ms >= 0) {
        out.hud_ms = sctp_rtt_ms;
        out.recovery_ms = effective_recovery_rtt_ms(sctp_rtt_ms, direct_lan, modern_input, false);
        out.from_ice = false;
        return out;
    }
    return out;
}

// Rate-limits RTT polling during rapid recovery wakeups while keeping initial acquisition
// responsive. Always permits the first poll; once an RTT sample is available, limits polling
// to at most once per interval_ms (default 1000 ms). Before a valid sample is acquired, caps
// retries at kRttInitialRetryIntervalMs so repeated wakeups never spin on the transport lock.
inline constexpr int64_t kRttSampleIntervalMs = 1000;
inline constexpr int64_t kRttInitialRetryIntervalMs = 250;

inline bool should_sample_rtt(int64_t now_ms, int64_t last_sample_ms, bool has_sampled,
                              bool has_valid_rtt, int64_t interval_ms = kRttSampleIntervalMs) {
    if (!has_sampled) return true;
    if (now_ms < last_sample_ms) return true;
    const int64_t min_interval =
        has_valid_rtt ? interval_ms : std::min<int64_t>(interval_ms, kRttInitialRetryIntervalMs);
    return (now_ms - last_sample_ms) >= min_interval;
}

// Retries are bounded closer to WebRTC (official allows up to 100); the max_wait window still
// bounds recovery latency and the default cap stays at 10 NACKs.
inline RecoveryTiming recovery_timing(int rtt_ms, int observed_gap_ms, int max_nacks = 10) {
    RecoveryTiming t;
    t.max_wait_ms = recovery_max_wait_ms(rtt_ms, observed_gap_ms);
    t.nack_retry_ms = recovery_nack_retry_ms(rtt_ms);
    t.nack_retry_ms = std::min(t.nack_retry_ms, std::max<unsigned>(20, t.max_wait_ms / 2));
    t.max_nacks = max_nacks > 0 ? max_nacks : 1;
    return t;
}

struct NetworkPolicyConfig {
    unsigned auto_ceiling_wired_kbps = 15000;
    unsigned auto_ceiling_wifi_kbps = 12000;
    unsigned auto_initial_wifi_kbps = 12000;  // conservatively lower Wi-Fi Auto start
    unsigned floor_kbps = 4000;
    unsigned max_gap_ms = 100;
    unsigned max_p95_gap_ms = 40;
    unsigned loss_reduction_pct = 10;
    unsigned gap_reduction_pct = 15;
    unsigned clean_ramp_windows = 3;
    unsigned ramp_step_pct = 10;
    unsigned ramp_min_step_kbps = 250;
};

// Capability profile: legacy/default keeps 15 Mbit/s Ethernet/unknown and 12 Mbit/s Wi-Fi Auto
// ceilings with a 4 Mbit/s floor. Hardened 1080p60 sessions follow the observed Xbox web
// ceiling of about 21 Mbit/s (wired and Wi-Fi) with a 12 Mbit/s Wi-Fi start and 6 Mbit/s
// floor. The opt-in 1440p profile allows up to 30 Mbit/s (wired and Wi-Fi), starts Wi-Fi at
// 15 Mbit/s and floors at 6 Mbit/s. Clean ramp starts conservatively on every profile.
inline NetworkPolicyConfig auto_policy_for_profile(bool capable_1080p60, bool high_resolution_1440p = false) {
    NetworkPolicyConfig cfg;
    if (high_resolution_1440p) {
        cfg.auto_ceiling_wired_kbps = 30000;
        cfg.auto_ceiling_wifi_kbps = 30000;
        cfg.auto_initial_wifi_kbps = 15000;
        cfg.floor_kbps = 6000;
    } else if (capable_1080p60) {
        cfg.auto_ceiling_wired_kbps = 21000;
        cfg.auto_ceiling_wifi_kbps = 21000;
        cfg.auto_initial_wifi_kbps = 12000;
        cfg.floor_kbps = 6000;
    }
    return cfg;
}

struct CapDecision {
    unsigned effective_kbps = 0;
    bool changed = false;
    bool loss_reduction = false;
    bool gap_reduction = false;
    bool ramped = false;
    CapReason reason = CapReason::Auto;
};

// Explicit user caps are a hard maximum: feedback may lower below them, never above, and the
// floor is clamped to the cap. Auto uses the profile ceiling for the link and starts Wi-Fi
// conservatively. One reduction per active 1 s window (loss takes precedence over gaps), then
// a slow clean-window ramp back toward the ceiling.
class NetworkPolicy {
public:
    NetworkPolicy() { configure(0, LinkHint::Unknown); }

    void configure(unsigned user_cap_kbps, LinkHint link, NetworkPolicyConfig cfg = {}) {
        cfg_ = cfg;
        clean_windows_ = 0;
        if (user_cap_kbps > 0) {
            ceiling_kbps_ = user_cap_kbps;
            cap_kbps_ = user_cap_kbps;
            reason_ = CapReason::User;
        } else {
            const bool wifi = link == LinkHint::Wifi;
            ceiling_kbps_ = wifi ? cfg_.auto_ceiling_wifi_kbps : cfg_.auto_ceiling_wired_kbps;
            cap_kbps_ = ceiling_kbps_;
            if (wifi && cfg_.auto_initial_wifi_kbps > 0)
                cap_kbps_ = std::min(cfg_.auto_initial_wifi_kbps, ceiling_kbps_);
            reason_ = CapReason::Auto;
        }
        floor_kbps_ = std::min(cfg_.floor_kbps, ceiling_kbps_);
    }

    unsigned effective_cap_kbps() const { return cap_kbps_; }
    unsigned ceiling_kbps() const { return ceiling_kbps_; }
    unsigned floor_kbps() const { return floor_kbps_; }
    CapReason reason() const { return reason_; }

    void reset_clean_window() { clean_windows_ = 0; }

    // Applies one active 1 s window. Measurements are deltas for that window.
    CapDecision observe(const WindowMetrics &m) {
        const unsigned before = cap_kbps_;
        const CapReason before_reason = reason_;
        CapDecision d;
        d.effective_kbps = cap_kbps_;
        d.reason = reason_;

        const bool activity = m.packets > 0 || m.arrival_packets > 0 || m.missing > 0 || m.lost > 0;
        if (!activity) {
            clean_windows_ = 0;
            d.changed = cap_kbps_ != before || reason_ != before_reason;
            return d;
        }

        const bool lossy =
            m.lost >= 4 &&
            (m.packets == 0 || static_cast<uint64_t>(m.lost) * 100 >= static_cast<uint64_t>(m.packets) * 2);
        const bool gap = m.max_gap_ms > cfg_.max_gap_ms || m.p95_gap_ms > cfg_.max_p95_gap_ms;

        if (lossy) {
            d.loss_reduction = reduce_cap(cfg_.loss_reduction_pct);
            clean_windows_ = 0;
        } else if (gap) {
            d.gap_reduction = reduce_cap(cfg_.gap_reduction_pct);
            clean_windows_ = 0;
        } else if (cap_kbps_ < ceiling_kbps_) {
            if (++clean_windows_ >= cfg_.clean_ramp_windows) {
                const unsigned pct_step = static_cast<unsigned>(
                    static_cast<uint64_t>(cap_kbps_) * cfg_.ramp_step_pct / 100);
                const unsigned step = std::max(cfg_.ramp_min_step_kbps, pct_step);
                const uint64_t target = static_cast<uint64_t>(cap_kbps_) + step;
                const unsigned next = target > ceiling_kbps_ ? ceiling_kbps_ : static_cast<unsigned>(target);
                if (next > cap_kbps_) {
                    cap_kbps_ = next;
                    d.ramped = true;
                }
                clean_windows_ = 0;
            }
        } else {
            clean_windows_ = 0;
        }

        d.effective_kbps = cap_kbps_;
        d.reason = reason_;
        d.changed = cap_kbps_ != before || reason_ != before_reason;
        return d;
    }

private:
    bool reduce_cap(unsigned pct) {
        const unsigned before = cap_kbps_;
        const unsigned cut = static_cast<unsigned>(static_cast<uint64_t>(cap_kbps_) * pct / 100);
        const unsigned target = cap_kbps_ > cut ? cap_kbps_ - cut : 0;
        cap_kbps_ = clamp_cap(target);
        return cap_kbps_ < before;
    }

    unsigned clamp_cap(unsigned target) const {
        if (target < floor_kbps_) target = floor_kbps_;
        if (target > ceiling_kbps_) target = ceiling_kbps_;
        return target;
    }

    NetworkPolicyConfig cfg_;
    unsigned ceiling_kbps_ = 15000;
    unsigned floor_kbps_ = 4000;
    unsigned cap_kbps_ = 15000;
    CapReason reason_ = CapReason::Auto;
    unsigned clean_windows_ = 0;
};

}  // namespace xs::application
