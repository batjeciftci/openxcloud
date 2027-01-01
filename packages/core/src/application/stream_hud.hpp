// Pure in-stream live performance HUD telemetry model and formatter (Off / Compact / Detailed).
// Zero SDL, OS, clock or I/O dependencies; host-testable and safe against secret/host leaks.
#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "application/hud_format.hpp"
#include "domain/stats.hpp"

namespace xs::application {

enum class HudSeverity : uint8_t { Neutral = 0, Healthy = 1, Warning = 2, Critical = 3 };

struct HudMetric {
    std::string label;
    std::string value;
    HudSeverity severity = HudSeverity::Neutral;
};

struct StreamHudRecovery {
    bool valid = false;
    uint64_t recovered = 0;
    uint64_t lost = 0;
    uint64_t nacks = 0;
    uint64_t plis = 0;
};

struct StreamHudView {
    int mode = 0;  // 0 = Off, 1 = Compact, 2 = Detailed
    std::vector<HudMetric> primary;
    std::vector<HudMetric> secondary;
    std::vector<HudMetric> recovery;
    StreamHudRecovery recovery_counts;

    bool visible() const { return mode > 0 && !primary.empty(); }
};

struct StreamHudSample {
    int32_t rtt_ms = -1;               // network RTT in ms; <0 if invalid
    int32_t decode_tenths_ms = -1;     // decode/feed time in tenths of ms; <0 if invalid
    int32_t bitrate_tenths_mbps = -1;  // bitrate in tenths of Mbps; <0 if invalid
};

// Fixed-capacity 60-second ring buffer for Detailed HUD graphs (zero heap allocations).
class StreamHudHistory {
public:
    static constexpr size_t kCapacity = 60;
    static constexpr int64_t kSampleIntervalMs = 1000;

    void reset() {
        samples_.fill(StreamHudSample{});
        head_ = 0;
        count_ = 0;
        has_last_ms_ = false;
        last_sample_ms_ = 0;
    }

    void push(const StreamHudSample &sample) {
        samples_[head_] = sample;
        head_ = (head_ + 1) % kCapacity;
        if (count_ < kCapacity) ++count_;
    }

    // Pushes at most once per min_interval_ms (default 1 Hz) using explicit monotonic timestamps.
    bool push_if_due(int64_t now_ms, const StreamHudSample &sample,
                     int64_t min_interval_ms = kSampleIntervalMs) {
        if (has_last_ms_) {
            if (now_ms < last_sample_ms_) return false;
            if (now_ms - last_sample_ms_ < min_interval_ms) return false;
        }
        has_last_ms_ = true;
        last_sample_ms_ = now_ms;
        push(sample);
        return true;
    }

    size_t size() const { return count_; }
    bool empty() const { return count_ == 0; }
    bool has_last_sample() const { return has_last_ms_; }
    int64_t last_sample_ms() const { return last_sample_ms_; }

    // Chronological access: 0 = oldest retained sample, size() - 1 = newest sample.
    StreamHudSample at(size_t chrono_index) const {
        if (chrono_index >= count_) return StreamHudSample{};
        const size_t oldest = (count_ < kCapacity) ? 0 : head_;
        return samples_[(oldest + chrono_index) % kCapacity];
    }

private:
    std::array<StreamHudSample, kCapacity> samples_{};
    size_t head_ = 0;
    size_t count_ = 0;
    bool has_last_ms_ = false;
    int64_t last_sample_ms_ = 0;
};

inline StreamHudSample make_stream_hud_sample(const StreamStats &stats, double elapsed_s,
                                              double recent_bitrate_kbps = -1.0) {
    StreamHudSample s;
    if (stats.rtt_valid) {
        s.rtt_ms = static_cast<int32_t>(std::min<uint32_t>(stats.rtt_ms, 9999u));
    }
    if (stats.video_feed.last_us >= 0) {
        const uint64_t tenths_u64 = static_cast<uint64_t>((stats.video_feed.last_us + 50) / 100);
        s.decode_tenths_ms = static_cast<int32_t>(std::min<uint64_t>(tenths_u64, 99999u));
    }
    double kbps = -1.0;
    const bool has_recent_bitrate = std::isfinite(recent_bitrate_kbps) && recent_bitrate_kbps >= 0.0;
    if (has_recent_bitrate) {
        kbps = recent_bitrate_kbps;
    } else if (std::isfinite(elapsed_s) && elapsed_s > 0.0 && stats.video_bytes > 0) {
        kbps = (static_cast<double>(stats.video_bytes) * 8.0) / (elapsed_s * 1000.0);
    } else if (stats.effective_cap_kbps > 0) {
        kbps = static_cast<double>(stats.effective_cap_kbps);
    }
    if (std::isfinite(kbps) && kbps >= 0.0 && (has_recent_bitrate || kbps > 0.0)) {
        if (kbps == 0.0) {
            s.bitrate_tenths_mbps = 0;
        } else {
            const double tenths_d = std::round(kbps / 100.0);
            s.bitrate_tenths_mbps = static_cast<int32_t>(std::clamp(tenths_d, 1.0, 9999.0));
        }
    }
    return s;
}

enum class HudGraphSeries : uint8_t { Rtt = 0, Decode = 1, Bitrate = 2 };

inline int32_t hud_sample_value(const StreamHudSample &s, HudGraphSeries series) {
    switch (series) {
        case HudGraphSeries::Rtt: return s.rtt_ms;
        case HudGraphSeries::Decode: return s.decode_tenths_ms;
        case HudGraphSeries::Bitrate: return s.bitrate_tenths_mbps;
    }
    return -1;
}

inline int32_t hud_graph_scale_max(const StreamHudHistory &history, HudGraphSeries series,
                                   int32_t min_scale) {
    int32_t peak = std::max<int32_t>(1, min_scale);
    for (size_t i = 0; i < history.size(); ++i) {
        const int32_t v = hud_sample_value(history.at(i), series);
        if (v > peak) peak = v;
    }
    return peak;
}

inline int hud_graph_bar_height(int32_t value, int32_t scale_max, int plot_h) {
    if (value < 0 || scale_max <= 0 || plot_h <= 0) return 0;
    if (value == 0) return 1;
    const int64_t scaled = (static_cast<int64_t>(value) * plot_h + scale_max / 2) / scale_max;
    return static_cast<int>(std::clamp<int64_t>(scaled, 2, plot_h));
}

// Rolling 1-second FPS and bitrate estimator from cumulative transport counters.
struct StreamHudSampler {
    bool has_baseline = false;
    bool has_sample = false;  // true once a real >=250 ms rolling window completed
    int64_t last_ms = 0;
    uint64_t last_frames = 0;
    uint64_t last_bytes = 0;
    double recent_fps = -1.0;          // <0 until first rolling window completes; >=0.0 once sampled
    double recent_bitrate_kbps = -1.0; // <0 until first rolling window completes; >=0.0 once sampled

    void reset() { *this = StreamHudSampler{}; }

    void update(int64_t now_ms, uint64_t video_frames, uint64_t video_bytes) {
        if (!has_baseline) {
            has_baseline = true;
            last_ms = now_ms;
            last_frames = video_frames;
            last_bytes = video_bytes;
            return;
        }
        const int64_t dt_ms = now_ms - last_ms;
        if (dt_ms < 250) return;
        const double dt_s = static_cast<double>(dt_ms) / 1000.0;
        const uint64_t df = video_frames >= last_frames ? (video_frames - last_frames) : 0;
        const uint64_t db = video_bytes >= last_bytes ? (video_bytes - last_bytes) : 0;
        recent_fps = static_cast<double>(df) / dt_s;
        recent_bitrate_kbps = (static_cast<double>(db) * 8.0) / (dt_s * 1000.0);
        has_sample = true;
        last_ms = now_ms;
        last_frames = video_frames;
        last_bytes = video_bytes;
    }
};

namespace hud_detail {

// Rejects hostnames (e.g. foo.xboxlive.com), URLs, IPs and secret-looking tokens while
// allowing clean labels like "weu", "ndl-webos5" and codec versions like "H.264 Main L4.2".
inline std::string sanitize_hud_label(const std::string &raw, size_t max_len, bool allow_version_dots) {
    std::string clean = sanitize_label(raw, max_len);
    if (clean.empty()) return {};
    if (!allow_version_dots) {
        if (clean.find('.') != std::string::npos) return {};
        return clean;
    }
    for (size_t i = 0; i < clean.size(); i++) {
        if (clean[i] != '.') continue;
        // Version dots only precede a digit (e.g. H.264, L4.2); ".com"/".local" are hostnames.
        if (i + 1 >= clean.size() || !std::isdigit(static_cast<unsigned char>(clean[i + 1]))) return {};
    }
    return clean;
}

inline std::string format_kbps_as_mbps(double kbps, bool allow_zero = false) {
    if (!std::isfinite(kbps) || kbps < 0.0 || (!allow_zero && kbps <= 0.0)) return "--";
    if (kbps == 0.0) return "0.0 Mbps";
    const double tenths_d = std::round(kbps / 100.0);
    const uint32_t tenths = tenths_d < 1.0 ? 1u : static_cast<uint32_t>(std::min(tenths_d, 9999.0));
    return fixed1(tenths) + " Mbps";
}

inline std::string format_compact_count(uint64_t count) {
    if (count < 10000u) return std::to_string(count);
    if (count < 1000000u) return std::to_string(count / 1000u) + "k";
    return std::to_string(count / 1000000u) + "M";
}

}  // namespace hud_detail

inline StreamHudView format_stream_hud(const StreamStats &stats, double elapsed_s, double recent_fps, int mode,
                                       double recent_bitrate_kbps = -1.0) {
    StreamHudView view;
    if (mode <= 0) return view;
    view.mode = mode >= 2 ? 2 : 1;

    // 1. Resolution + live FPS (e.g. "1080p 60 fps"); genuine 0.0 rolling sample stays 0 fps.
    const uint32_t height = (stats.delivered_resolution_valid && stats.delivered_height > 0)
                                ? stats.delivered_height
                                : stats.requested_height;
    const bool has_recent_fps = std::isfinite(recent_fps) && recent_fps >= 0.0;
    double fps = has_recent_fps ? recent_fps : -1.0;
    if (!has_recent_fps && std::isfinite(elapsed_s) && elapsed_s > 0.0 && stats.video_frames > 0) {
        fps = static_cast<double>(stats.video_frames) / elapsed_s;
    }
    std::string res_fps;
    if (height > 0) res_fps = std::to_string(height) + "p ";
    if (fps >= 0.0) {
        const long rounded = std::lround(std::min(fps, 240.0));
        res_fps += std::to_string(rounded) + " fps";
    } else {
        res_fps += "-- fps";
    }
    const HudSeverity fps_sev = fps < 0.0 ? HudSeverity::Neutral
                                          : (fps >= 24.0 ? HudSeverity::Healthy
                                                         : (fps > 0.0 ? HudSeverity::Warning
                                                                      : HudSeverity::Critical));
    view.primary.push_back({"", std::move(res_fps), fps_sev});

    // 2. PING (ICE STUN RTT when available, SCTP SRTT fallback).
    if (stats.rtt_valid) {
        const HudSeverity sev = stats.rtt_ms <= 60 ? HudSeverity::Healthy
                                                   : (stats.rtt_ms <= 120 ? HudSeverity::Warning
                                                                          : HudSeverity::Critical);
        view.primary.push_back({"PING", std::to_string(stats.rtt_ms) + " ms", sev});
    } else {
        view.primary.push_back({"PING", "--", HudSeverity::Neutral});
    }

    // 3. BR (live bitrate Mbps from rolling delta or elapsed bytes, with effective_cap_kbps fallback).
    double kbps = -1.0;
    bool live_bitrate = false;
    const bool has_recent_bitrate = std::isfinite(recent_bitrate_kbps) && recent_bitrate_kbps >= 0.0;
    if (has_recent_bitrate) {
        kbps = recent_bitrate_kbps;
        live_bitrate = true;
    } else if (std::isfinite(elapsed_s) && elapsed_s > 0.0 && stats.video_bytes > 0) {
        kbps = (static_cast<double>(stats.video_bytes) * 8.0) / (elapsed_s * 1000.0);
        live_bitrate = true;
    } else if (stats.effective_cap_kbps > 0) {
        kbps = static_cast<double>(stats.effective_cap_kbps);
    }
    const HudSeverity br_sev = !live_bitrate ? HudSeverity::Neutral
                                             : (kbps > 0.0 ? HudSeverity::Healthy : HudSeverity::Warning);
    view.primary.push_back({"BR", hud_detail::format_kbps_as_mbps(kbps, has_recent_bitrate), br_sev});

    // 4. LOSS (window.loss_permille formatted as %, amber/red when > 1%).
    const WindowMetrics &w = stats.window;
    const bool has_rtp = w.packets > 0 || w.missing > 0 || w.lost > 0 || w.recovered > 0 || w.rtx > 0 ||
                         w.nacks > 0 || w.plis > 0 || w.arrival_packets > 0 || w.loss_permille > 0;
    if (has_rtp) {
        const HudSeverity sev = w.loss_permille <= 10 ? HudSeverity::Healthy
                                                      : (w.loss_permille <= 30 ? HudSeverity::Warning
                                                                               : HudSeverity::Critical);
        view.primary.push_back({"LOSS", fixed1(w.loss_permille) + "%", sev});
    } else {
        view.primary.push_back({"LOSS", "--", HudSeverity::Neutral});
    }

    if (view.mode < 2) return view;

    // Detailed row 2: DT, JITTER, CODEC, PATH (when known), REGION / BACKEND.
    if (stats.video_feed.last_us >= 0) {
        const uint64_t tenths_u64 = static_cast<uint64_t>((stats.video_feed.last_us + 50) / 100);
        const uint32_t tenths = static_cast<uint32_t>(std::min<uint64_t>(tenths_u64, 99999));
        const HudSeverity sev = tenths < 160 ? HudSeverity::Healthy
                                             : (tenths < 330 ? HudSeverity::Warning : HudSeverity::Critical);
        view.secondary.push_back({"DT", fixed1(tenths) + " ms", sev});
    } else {
        view.secondary.push_back({"DT", "--", HudSeverity::Neutral});
    }

    if (w.arrival_packets > 0) {
        const HudSeverity sev = w.jitter_ms <= 10 ? HudSeverity::Healthy
                                                  : (w.jitter_ms <= 25 ? HudSeverity::Warning
                                                                       : HudSeverity::Critical);
        view.secondary.push_back({"JITTER", std::to_string(w.jitter_ms) + " ms", sev});
    } else {
        view.secondary.push_back({"JITTER", "--", HudSeverity::Neutral});
    }

    const std::string codec = hud_detail::sanitize_hud_label(stats.video_codec, 20, true);
    view.secondary.push_back({"CODEC", codec.empty() ? "--" : codec, HudSeverity::Neutral});

    if (stats.path_type != StreamPathType::Unknown) {
        const HudSeverity path_sev = stats.path_type == StreamPathType::Lan
                                         ? HudSeverity::Healthy
                                         : (stats.path_type == StreamPathType::Relay ? HudSeverity::Warning
                                                                                     : HudSeverity::Neutral);
        view.secondary.push_back({"PATH", stream_path_label(stats.path_type), path_sev});
    }

    const std::string region = hud_detail::sanitize_hud_label(stats.region, 18, false);
    const std::string backend = hud_detail::sanitize_hud_label(stats.backend, 18, false);
    if (!region.empty()) view.secondary.push_back({"REGION", region, HudSeverity::Neutral});
    if (!backend.empty()) view.secondary.push_back({"BACKEND", backend, HudSeverity::Neutral});
    if (region.empty() && backend.empty() && stats.path_type == StreamPathType::Unknown) {
        view.secondary.push_back({"REGION", "--", HudSeverity::Neutral});
    }

    // Detailed recovery summary row: REC / LOST / NACK / PLI.
    const RecoveryCounters &rc = stats.recovery;
    const bool has_cum_recovery =
        (rc.packets | rc.missing | rc.recovered | rc.rtx | rc.lost | rc.nacks | rc.plis) != 0;
    if (has_cum_recovery || has_rtp) {
        const uint64_t recovered = has_cum_recovery ? rc.recovered : static_cast<uint64_t>(w.recovered);
        const uint64_t lost = has_cum_recovery ? rc.lost : static_cast<uint64_t>(w.lost);
        const uint64_t nacks = has_cum_recovery ? rc.nacks : static_cast<uint64_t>(w.nacks);
        const uint64_t plis = has_cum_recovery ? rc.plis : static_cast<uint64_t>(w.plis);
        view.recovery_counts = {true, recovered, lost, nacks, plis};
        view.recovery.push_back({"REC", hud_detail::format_compact_count(recovered),
                                 recovered > 0 ? HudSeverity::Healthy : HudSeverity::Neutral});
        view.recovery.push_back({"LOST", hud_detail::format_compact_count(lost),
                                 lost == 0 ? HudSeverity::Healthy
                                           : (lost < 10 ? HudSeverity::Warning : HudSeverity::Critical)});
        view.recovery.push_back({"NACK", hud_detail::format_compact_count(nacks),
                                 nacks > 0 ? HudSeverity::Warning : HudSeverity::Neutral});
        view.recovery.push_back({"PLI", hud_detail::format_compact_count(plis),
                                 plis > 0 ? HudSeverity::Warning : HudSeverity::Neutral});
    } else {
        view.recovery.push_back({"REC", "--", HudSeverity::Neutral});
        view.recovery.push_back({"LOST", "--", HudSeverity::Neutral});
        view.recovery.push_back({"NACK", "--", HudSeverity::Neutral});
        view.recovery.push_back({"PLI", "--", HudSeverity::Neutral});
    }

    return view;
}

}  // namespace xs::application
