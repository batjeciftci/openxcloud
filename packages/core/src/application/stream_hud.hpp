// Pure in-stream live performance HUD telemetry model and formatter (Off / Compact / Detailed).
// Zero SDL, OS, clock or I/O dependencies; host-testable and safe against secret/host leaks.
#pragma once

#include <algorithm>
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

struct StreamHudView {
    int mode = 0;  // 0 = Off, 1 = Compact, 2 = Detailed
    std::vector<HudMetric> primary;
    std::vector<HudMetric> secondary;

    bool visible() const { return mode > 0 && !primary.empty(); }
};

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

    return view;
}

}  // namespace xs::application
