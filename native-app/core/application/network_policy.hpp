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

// Wait for a missing RTP packet: ~2x SCTP RTT (clamped to 120..300 ms), raised toward an
// observed delivery gap but still bounded to 300 ms. Unknown RTT (<=0) uses the 120 ms floor.
inline unsigned recovery_max_wait_ms(int rtt_ms, int observed_gap_ms = 0) {
    long long base = rtt_ms > 0 ? static_cast<long long>(rtt_ms) * 2 : 120;
    if (observed_gap_ms > 0 && observed_gap_ms > base) base = observed_gap_ms;
    if (base < 120) base = 120;
    if (base > 300) base = 300;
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
    unsigned floor_kbps = 2500;
    unsigned max_gap_ms = 120;      // gap guard trigger: max delivery gap above this
    unsigned max_p95_gap_ms = 80;   // gap guard trigger: p95 delivery gap above this
    unsigned gap_reduction_pct = 20;  // 20-25% cap reduction
    int ramp_clean_windows = 3;       // clean, gap-free windows before ramping up
    unsigned ramp_min_step_kbps = 500;
    unsigned auto_initial_wifi_kbps = 0;  // Wi-Fi Auto starting cap; 0 = start at ceiling
};

// Capability profile: legacy/default keeps 15 Mbit/s Ethernet/unknown and 12 Mbit/s Wi-Fi Auto
// ceilings. Capable 1080p60 sessions raise both ceilings to 20 Mbit/s; Wi-Fi starts at 15 Mbit/s
// and ramps to 20 on clean links, while Ethernet/unknown starts at the 20 Mbit/s ceiling.
inline NetworkPolicyConfig auto_policy_for_profile(bool capable_1080p60) {
    NetworkPolicyConfig cfg;
    if (capable_1080p60) {
        cfg.auto_ceiling_wired_kbps = 20000;
        cfg.auto_ceiling_wifi_kbps = 20000;
        cfg.auto_initial_wifi_kbps = 15000;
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

        // Preserved existing lossy condition: at least 4 missing and >=2% of received packets.
        const bool lossy = m.missing >= 4 && (m.packets == 0 || static_cast<uint64_t>(m.missing) * 100 >=
                                                                       static_cast<uint64_t>(m.packets) * 2);
        const bool gap_guard = m.max_gap_ms > cfg_.max_gap_ms || m.p95_gap_ms > cfg_.max_p95_gap_ms;
        const bool activity = m.packets > 0 || m.arrival_packets > 0 || m.missing > 0 || m.lost > 0;

        if (lossy) {
            unsigned target = adaptive_kbps_ ? adaptive_kbps_ * 3 / 4
                                             : (measured_kbps ? measured_kbps * 3 / 4 : 6000u);
            target = clamp_target(target);
            if (target < adaptive_kbps_) {
                adaptive_kbps_ = target;
                reason_ = CapReason::Loss;
                d.loss_reduction = true;
            }
            clean_windows_ = 0;
        } else if (gap_guard) {
            // Delivery stalls hurt decoding even with zero sequence loss: reduce 20-25%, floor 2.5 Mbit/s.
            unsigned target = adaptive_kbps_ - adaptive_kbps_ * cfg_.gap_reduction_pct / 100;
            target = clamp_target(target);
            if (target < adaptive_kbps_) {
                adaptive_kbps_ = target;
                reason_ = CapReason::Gap;
                d.gap_reduction = true;
            }
            clean_windows_ = 0;
        } else if (adaptive_kbps_ < ceiling_kbps_ && activity) {
            if (++clean_windows_ >= cfg_.ramp_clean_windows) {
                const unsigned step = std::max(cfg_.ramp_min_step_kbps, adaptive_kbps_ / 10);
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
