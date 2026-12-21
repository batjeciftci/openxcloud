// Pure network policy: static Auto/user bitrate cap selection and RTT/gap-aware RTP
// recovery timing. No clocks, threads or platform APIs.
#pragma once

#include <cstdint>

#include "domain/stats.hpp"

namespace xs::application {

struct RecoveryTiming {
    unsigned max_wait_ms = 120;
    unsigned nack_retry_ms = 20;
    int max_nacks = 3;
};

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
};

// Capability profile: legacy/default keeps 15 Mbit/s Ethernet/unknown and 12 Mbit/s Wi-Fi Auto
// ceilings. Hardened 1080p60 sessions follow the observed Xbox web ceiling of about 21 Mbit/s
// (wired and Wi-Fi). The opt-in 1440p profile allows up to 30 Mbit/s (wired and Wi-Fi), matching
// the documented 25-29 Mbit/s 1440p result. The service remains free to send less.
inline NetworkPolicyConfig auto_policy_for_profile(bool capable_1080p60, bool high_resolution_1440p = false) {
    NetworkPolicyConfig cfg;
    if (high_resolution_1440p) {
        cfg.auto_ceiling_wired_kbps = 30000;
        cfg.auto_ceiling_wifi_kbps = 30000;
    } else if (capable_1080p60) {
        cfg.auto_ceiling_wired_kbps = 21000;
        cfg.auto_ceiling_wifi_kbps = 21000;
    }
    return cfg;
}

// Effective static cap: explicit user cap wins, otherwise the profile Auto ceiling for the link.
class NetworkPolicy {
public:
    NetworkPolicy() { configure(0, LinkHint::Unknown); }

    void configure(unsigned user_cap_kbps, LinkHint link, NetworkPolicyConfig cfg = {}) {
        if (user_cap_kbps > 0) {
            cap_kbps_ = user_cap_kbps;
            reason_ = CapReason::User;
        } else {
            cap_kbps_ = link == LinkHint::Wifi ? cfg.auto_ceiling_wifi_kbps : cfg.auto_ceiling_wired_kbps;
            reason_ = CapReason::Auto;
        }
    }

    unsigned effective_cap_kbps() const { return cap_kbps_; }
    CapReason reason() const { return reason_; }

private:
    unsigned cap_kbps_ = 15000;
    CapReason reason_ = CapReason::Auto;
};

}  // namespace xs::application
