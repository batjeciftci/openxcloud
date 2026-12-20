// Pure network policy: Auto bitrate ceiling, gap guard, clean ramp, preserved lossy REMB rule
// and RTT/gap-aware RTP recovery timing. No clocks, threads or platform APIs.
#pragma once

#include <algorithm>
#include <cstdint>

#include "domain/stats.hpp"

namespace xs::application {

// Legacy/default Auto ceiling: 15 Mbit/s on Ethernet/unknown, 12 Mbit/s on a Wi-Fi link hint.
inline unsigned auto_ceiling_kbps(LinkHint link) {
    return link == LinkHint::Wifi ? 12000u : 15000u;
}

struct RecoveryTiming {
    unsigned max_wait_ms = 120;
    unsigned nack_retry_ms = 20;
    int max_nacks = 3;
};

// Latches user-visible network trouble only after consecutive degraded adaptive windows, so a
// single transient drop or startup hiccup does not raise the streaming hint.
inline bool sustained_trouble_window(int &consecutive, bool troubled, int required = 2) {
    if (!troubled) {
        consecutive = 0;
        return false;
    }
    if (consecutive < required) ++consecutive;
    return consecutive >= required;
}

// Wait for a missing RTP packet: ~2x SCTP RTT (clamped to 120..180 ms), raised toward an
// observed delivery gap but still bounded to 180 ms. Unknown RTT (<=0) uses the 120 ms floor.
inline unsigned recovery_max_wait_ms(int rtt_ms, int observed_gap_ms = 0) {
    long long base = rtt_ms > 0 ? static_cast<long long>(rtt_ms) * 2 : 120;
    if (observed_gap_ms > 0 && observed_gap_ms > base) base = observed_gap_ms;
    if (base < 120) base = 120;
    if (base > 180) base = 180;
    return static_cast<unsigned>(base);
}

// Retry NACKs about one RTT after the previous one, clamped to 20..120 ms.
inline unsigned recovery_nack_retry_ms(int rtt_ms) {
    long long rtt = rtt_ms > 0 ? rtt_ms : 20;
    if (rtt < 20) rtt = 20;
    if (rtt > 120) rtt = 120;
    return static_cast<unsigned>(rtt);
}

inline RecoveryTiming recovery_timing(int rtt_ms, int observed_gap_ms, int max_nacks = 3) {
    RecoveryTiming t;
    t.max_wait_ms = recovery_max_wait_ms(rtt_ms, observed_gap_ms);
    t.nack_retry_ms = recovery_nack_retry_ms(rtt_ms);
    t.max_nacks = max_nacks > 0 ? max_nacks : 1;
    return t;
}

struct NetworkPolicyConfig {
    unsigned auto_ceiling_wired_kbps = 15000;
    unsigned auto_ceiling_wifi_kbps = 12000;
    unsigned floor_kbps = 1000;
    unsigned max_gap_ms = 120;      // gap guard trigger: max delivery gap above this
    unsigned max_p95_gap_ms = 80;   // gap guard trigger: p95 delivery gap above this
    unsigned gap_reduction_pct = 35;  // faster cut on a delivery stall
    unsigned loss_reduction_pct = 35; // faster cut on packet loss
    int ramp_clean_windows = 3;       // clean, gap-free 1 s windows before ramping up
    unsigned ramp_min_step_kbps = 500;
    unsigned ramp_step_pct = 10;          // clean-link ramp step above the fast-ramp zone
    unsigned ramp_fast_pct = 0;           // faster ramp step below the ceiling threshold; 0 = off
    unsigned ramp_fast_below_ceiling_pct = 75;
    unsigned auto_initial_wifi_kbps = 0;  // Wi-Fi Auto starting cap; 0 = start at ceiling
};

// Capability profile: legacy/default keeps 15 Mbit/s Ethernet/unknown and 12 Mbit/s Wi-Fi Auto
// ceilings and its existing 10% clean-link ramp. Hardened 1080p60 sessions follow the observed
// Xbox web ceiling of about 21 Mbit/s (16.6 Mbit/s median), start Wi-Fi Auto at 12 Mbit/s and
// ramp faster below 75% of the ceiling. The opt-in 1440p profile allows up to 30 Mbit/s, matching
// the documented 25-29 Mbit/s 1440p result, and starts Wi-Fi Auto at 20 Mbit/s. The service remains
// free to send less, and adaptive reductions protect slow links.
inline NetworkPolicyConfig auto_policy_for_profile(bool capable_1080p60, bool high_resolution_1440p = false) {
    NetworkPolicyConfig cfg;
    if (high_resolution_1440p) {
        cfg.auto_ceiling_wired_kbps = 30000;
        cfg.auto_ceiling_wifi_kbps = 30000;
        cfg.auto_initial_wifi_kbps = 20000;
        cfg.ramp_fast_pct = 25;
    } else if (capable_1080p60) {
        cfg.auto_ceiling_wired_kbps = 21000;
        cfg.auto_ceiling_wifi_kbps = 21000;
        cfg.auto_initial_wifi_kbps = 12000;
        cfg.ramp_fast_pct = 25;
    }
    return cfg;
}

struct CapDecision {
    unsigned effective_kbps = 0;
    unsigned adaptive_kbps = 0;
    unsigned ceiling_kbps = 0;
    CapReason reason = CapReason::Auto;
    bool changed = false;
    bool loss_reduction = false;
    bool gap_reduction = false;
    bool ramped = false;
};

// Effective cap = min(user cap if set, Auto ceiling if Auto, adaptive cap). An explicit user cap
// is authoritative: it replaces the Auto ceiling and is only lowered by adaptive reductions.
class NetworkPolicy {
public:
    NetworkPolicy() { configure(0, LinkHint::Unknown); }

    void configure(unsigned user_cap_kbps, LinkHint link, NetworkPolicyConfig cfg = {}) {
        cfg_ = cfg;
        link_ = link;
        user_cap_kbps_ = user_cap_kbps;
        clean_windows_ = 0;
        if (user_cap_kbps_ > 0) {
            ceiling_kbps_ = user_cap_kbps_;
            adaptive_kbps_ = user_cap_kbps_;
            reason_ = CapReason::User;
        } else {
            ceiling_kbps_ = link_ == LinkHint::Wifi ? cfg_.auto_ceiling_wifi_kbps : cfg_.auto_ceiling_wired_kbps;
            adaptive_kbps_ = link_ == LinkHint::Wifi && cfg_.auto_initial_wifi_kbps > 0
                                 ? std::min(cfg_.auto_initial_wifi_kbps, ceiling_kbps_)
                                 : ceiling_kbps_;
            reason_ = CapReason::Auto;
        }
    }

    unsigned effective_cap_kbps() const { return std::min(ceiling_kbps_, adaptive_kbps_); }
    unsigned adaptive_cap_kbps() const { return adaptive_kbps_; }
    unsigned ceiling_kbps() const { return ceiling_kbps_; }
    bool user_cap() const { return user_cap_kbps_ != 0; }
    LinkHint link_hint() const { return link_; }
    CapReason reason() const { return reason_; }

    // Deterministic cap sent on the SDP handshake and first REMB.
    unsigned initial_cap_kbps() const { return effective_cap_kbps(); }

    // Applies one fixed adaptive window. Measurements are deltas for that window.
    CapDecision observe(const WindowMetrics &m, unsigned measured_kbps = 0) {
        const unsigned before_adaptive = adaptive_kbps_;
        const CapReason before_reason = reason_;
        CapDecision d;
        d.ceiling_kbps = ceiling_kbps_;
        d.loss_reduction = false;
        d.gap_reduction = false;
        d.ramped = false;

        // Loss means packets the recovery window gave up on, not sequence gaps that arrived late or
        // were retransmitted within that window. Reordered bursts are handled by gap_guard only
        // when delivery actually stalls.
        const bool lossy = m.lost >= 4 && (m.packets == 0 || static_cast<uint64_t>(m.lost) * 100 >=
                                                                     static_cast<uint64_t>(m.packets) * 2);
        const bool gap_guard = m.max_gap_ms > cfg_.max_gap_ms || m.p95_gap_ms > cfg_.max_p95_gap_ms;
        const bool activity = m.packets > 0 || m.arrival_packets > 0 || m.missing > 0 || m.lost > 0;

        if (lossy) {
            unsigned target = adaptive_kbps_ ? adaptive_kbps_ - adaptive_kbps_ * cfg_.loss_reduction_pct / 100
                                             : (measured_kbps ? measured_kbps - measured_kbps * cfg_.loss_reduction_pct / 100
                                                              : 4000u);
            if (measured_kbps) target = std::min(target, measured_kbps * 85 / 100);
            target = clamp_target(target);
            if (target < adaptive_kbps_) {
                adaptive_kbps_ = target;
                reason_ = CapReason::Loss;
                d.loss_reduction = true;
            }
            clean_windows_ = 0;
        } else if (gap_guard) {
            // Delivery stalls hurt decoding even with zero sequence loss. Cut hard and
            // respect actual delivered throughput so a saturated link drains quickly.
            unsigned target = adaptive_kbps_ - adaptive_kbps_ * cfg_.gap_reduction_pct / 100;
            if (measured_kbps) target = std::min(target, measured_kbps * 85 / 100);
            target = clamp_target(target);
            if (target < adaptive_kbps_) {
                adaptive_kbps_ = target;
                reason_ = CapReason::Gap;
                d.gap_reduction = true;
            }
            clean_windows_ = 0;
        } else if (adaptive_kbps_ < ceiling_kbps_ && activity) {
            if (++clean_windows_ >= cfg_.ramp_clean_windows) {
                const bool fast = cfg_.ramp_fast_pct > 0 &&
                                  static_cast<uint64_t>(adaptive_kbps_) * 100 <
                                      static_cast<uint64_t>(ceiling_kbps_) * cfg_.ramp_fast_below_ceiling_pct;
                const unsigned pct = fast ? cfg_.ramp_fast_pct : cfg_.ramp_step_pct;
                const unsigned step = std::max(cfg_.ramp_min_step_kbps, adaptive_kbps_ * pct / 100);
                const unsigned target = std::min(ceiling_kbps_, adaptive_kbps_ + step);
                if (target > adaptive_kbps_) {
                    adaptive_kbps_ = target;
                    d.ramped = true;
                    if (adaptive_kbps_ >= ceiling_kbps_) reason_ = user_cap_kbps_ ? CapReason::User : CapReason::Auto;
                }
                clean_windows_ = 0;
            }
        } else {
            clean_windows_ = 0;
            if (adaptive_kbps_ >= ceiling_kbps_) reason_ = user_cap_kbps_ ? CapReason::User : CapReason::Auto;
        }

        d.adaptive_kbps = adaptive_kbps_;
        d.effective_kbps = effective_cap_kbps();
        d.reason = reason_;
        d.changed = adaptive_kbps_ != before_adaptive || reason_ != before_reason;
        return d;
    }

private:
    unsigned clamp_target(unsigned target) const {
        const unsigned floor = std::min(cfg_.floor_kbps, ceiling_kbps_);
        if (target < floor) target = floor;
        if (target > ceiling_kbps_) target = ceiling_kbps_;
        return target;
    }

    NetworkPolicyConfig cfg_;
    LinkHint link_ = LinkHint::Unknown;
    unsigned user_cap_kbps_ = 0;
    unsigned ceiling_kbps_ = 15000;
    unsigned adaptive_kbps_ = 15000;
    CapReason reason_ = CapReason::Auto;
    int clean_windows_ = 0;
};

}  // namespace xs::application
