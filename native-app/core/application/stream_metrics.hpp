// Pure fixed-window stream metrics estimator (integer timestamps, no clocks/threads/atomics).
// Fed by the transport adapter with media arrival timestamps; produces jitter, max/p95 delivery
// gap and recovery counter deltas for adaptive bitrate feedback and HUD/debug diagnostics.
#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

#include "domain/stats.hpp"

namespace xs::application {

class StreamMetricsEstimator {
public:
    static constexpr uint32_t kGapBuckets = 257;  // 0..255 ms exact, 256 = >= 256 ms

    explicit StreamMetricsEstimator(uint32_t clock_rate_hz = 90000) : clock_rate_hz_(clock_rate_hz) {}

    void reset() {
        reset_window();
        has_arrival_ = false;
        last_arrival_ms_ = 0;
        baseline_ = {};
        window_started_ = false;
        window_start_ms_ = 0;
    }

    // Starts a window at now_ms with the cumulative counter values already accounted for.
    void start(int64_t now_ms, const RecoveryCounters &baseline) {
        reset();
        window_started_ = true;
        window_start_ms_ = now_ms;
        baseline_ = baseline;
    }

    // One arrival. RTX arrivals count toward delivery gaps and arrival_packets but not jitter.
    void on_packet(int64_t arrival_ms, uint32_t rtp_ts, bool is_rtx = false) {
        arrival_count_++;
        if (has_arrival_) {
            int64_t gap = arrival_ms - last_arrival_ms_;
            if (gap < 0) gap = 0;
            last_gap_ms_ = gap > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())
                               ? std::numeric_limits<uint32_t>::max()
                               : static_cast<uint32_t>(gap);
            max_gap_ms_ = std::max(max_gap_ms_, last_gap_ms_);
            const uint32_t bucket = std::min<uint32_t>(last_gap_ms_, kGapBuckets - 1);
            gap_hist_[bucket]++;
            gap_count_++;
        }
        last_arrival_ms_ = arrival_ms;
        has_arrival_ = true;

        if (is_rtx) return;
        // Arrival delta in RTP clock ticks minus the wrap-safe 32-bit RTP timestamp delta.
        const int64_t ticks_per_ms = clock_rate_hz_ / 1000;
        const int64_t arrival_ticks = ticks_per_ms > 0
                                          ? arrival_ms * ticks_per_ms
                                          : arrival_ms * static_cast<int64_t>(clock_rate_hz_) / 1000;
        if (has_transit_) {
            const int64_t arrival_delta = arrival_ticks - last_arrival_ticks_;
            const int32_t rtp_delta = static_cast<int32_t>(rtp_ts - last_rtp_ts_);
            int64_t d = arrival_delta - static_cast<int64_t>(rtp_delta);
            if (d < 0) d = -d;
            jitter_ticks_ += (d - jitter_ticks_) / 16;
            if (jitter_ticks_ < 0) jitter_ticks_ = 0;
        }
        last_rtp_ts_ = rtp_ts;
        last_arrival_ticks_ = arrival_ticks;
        has_transit_ = true;
    }

    uint32_t last_gap_ms() const { return last_gap_ms_; }
    uint32_t window_arrivals() const { return arrival_count_; }

    // Metrics for the current window without resetting it (safe for periodic HUD snapshots).
    WindowMetrics snapshot(int64_t now_ms, const RecoveryCounters &cumulative) const {
        WindowMetrics out;
        fill(now_ms, cumulative, out);
        return out;
    }

    // Closes the current window: returns its metrics and starts a new one at now_ms.
    WindowMetrics take_window(int64_t now_ms, const RecoveryCounters &cumulative) {
        WindowMetrics out;
        fill(now_ms, cumulative, out);
        // Keep has_arrival_/last_arrival_ms_ so a delivery gap crossing the window boundary is
        // measured in the new window; session/pause/reset paths call start()/reset() to clear it.
        reset_window();
        window_started_ = true;
        window_start_ms_ = now_ms;
        baseline_ = cumulative;
        return out;
    }

private:
    void reset_window() {
        for (uint32_t &bucket : gap_hist_) bucket = 0;
        gap_count_ = 0;
        max_gap_ms_ = 0;
        last_gap_ms_ = 0;
        arrival_count_ = 0;
        has_transit_ = false;
        last_rtp_ts_ = 0;
        last_arrival_ticks_ = 0;
        jitter_ticks_ = 0;
    }

    static uint32_t delta(uint64_t now, uint64_t before) {
        if (now <= before) return 0;
        const uint64_t d = now - before;
        return d > std::numeric_limits<uint32_t>::max() ? std::numeric_limits<uint32_t>::max()
                                                        : static_cast<uint32_t>(d);
    }

    uint32_t percentile95() const {
        if (gap_count_ == 0) return 0;
        const uint64_t target = (gap_count_ * 95 + 99) / 100;  // ceil(95%)
        uint64_t acc = 0;
        for (uint32_t i = 0; i < kGapBuckets; i++) {
            acc += gap_hist_[i];
            if (acc >= target) return i == kGapBuckets - 1 ? max_gap_ms_ : i;
        }
        return max_gap_ms_;
    }

    uint32_t jitter_ms() const {
        const int64_t ticks_per_ms = clock_rate_hz_ >= 1000 ? clock_rate_hz_ / 1000 : 1;
        const int64_t scaled = clock_rate_hz_ >= 1000 ? jitter_ticks_ : jitter_ticks_ * 1000 / clock_rate_hz_;
        return static_cast<uint32_t>((scaled + ticks_per_ms / 2) / ticks_per_ms);
    }

    void fill(int64_t now_ms, const RecoveryCounters &c, WindowMetrics &out) const {
        if (window_started_ && now_ms > window_start_ms_) {
            const uint64_t span = static_cast<uint64_t>(now_ms - window_start_ms_);
            out.window_ms = span > std::numeric_limits<uint32_t>::max()
                                ? std::numeric_limits<uint32_t>::max()
                                : static_cast<uint32_t>(span);
        }
        out.arrival_packets = arrival_count_ > std::numeric_limits<uint32_t>::max()
                                  ? std::numeric_limits<uint32_t>::max()
                                  : arrival_count_;
        out.packets = delta(c.packets, baseline_.packets);
        out.missing = delta(c.missing, baseline_.missing);
        out.recovered = delta(c.recovered, baseline_.recovered);
        out.rtx = delta(c.rtx, baseline_.rtx);
        out.lost = delta(c.lost, baseline_.lost);
        out.nacks = delta(c.nacks, baseline_.nacks);
        out.plis = delta(c.plis, baseline_.plis);
        out.max_gap_ms = max_gap_ms_;
        out.p95_gap_ms = percentile95();
        out.jitter_ms = jitter_ms();
        const uint64_t expected = static_cast<uint64_t>(out.packets) + out.lost;
        out.loss_permille = expected > 0 ? static_cast<uint32_t>(static_cast<uint64_t>(out.lost) * 1000 / expected) : 0;
    }

    uint32_t clock_rate_hz_;
    uint32_t gap_hist_[kGapBuckets] = {};
    uint64_t gap_count_ = 0;
    uint32_t max_gap_ms_ = 0;
    uint32_t last_gap_ms_ = 0;
    bool has_arrival_ = false;
    int64_t last_arrival_ms_ = 0;
    uint32_t arrival_count_ = 0;
    bool has_transit_ = false;
    uint32_t last_rtp_ts_ = 0;
    int64_t last_arrival_ticks_ = 0;
    int64_t jitter_ticks_ = 0;
    RecoveryCounters baseline_;
    bool window_started_ = false;
    int64_t window_start_ms_ = 0;
};

}  // namespace xs::application
