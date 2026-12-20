// Pure HUD snapshot formatting for the performance overlay: compact rows, explicit "--" for
// unavailable values and redaction of labels (no URLs, IPs, tokens or account identifiers).
#pragma once

#include <cctype>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "domain/stats.hpp"

namespace xs::application {

using TranslateFn = const char *(*)(const char *);

struct HudInputs {
    StreamStats stats;
    bool cloud = true;
    int width = 0;
    int height = 0;
    uint32_t fps_tenths = 0;
    uint32_t mbps_tenths = 0;
    uint32_t delivered_width = 0;   // 0 = unknown; falls back to width/height
    uint32_t delivered_height = 0;
    uint64_t decoded_frames = 0;
    uint64_t decoder_errors = 0;
    uint32_t audio_dropped_ms_tenths = 0;
    uint64_t audio_feed_errors = 0;
    int64_t video_latency_us = -1;  // <0 when SS4S_PlayerGetVideoLatency is unavailable
};

inline std::string fixed1(uint32_t tenths) {
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

inline std::string format_mbps(unsigned kbps) {
    const unsigned tenths = (kbps * 10 + 500) / 1000;
    if (tenths % 10 == 0) return std::to_string(tenths / 10);
    return fixed1(tenths);
}

// Keeps a short display label: ASCII alphanumerics, spaces, hyphen, underscore, dot.
// Rejects URLs, email-like strings, IP literals, secret-looking words and folder paths.
inline std::string sanitize_label(const std::string &raw, size_t max_len = 32) {
    if (raw.empty()) return {};
    std::string lower;
    lower.reserve(raw.size());
    for (char c : raw) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    if (raw.find("://") != std::string::npos || raw.find('@') != std::string::npos ||
        raw.find('/') != std::string::npos || raw.find('\\') != std::string::npos ||
        raw.find('?') != std::string::npos || raw.find('&') != std::string::npos ||
        raw.find('=') != std::string::npos || raw.find(':') != std::string::npos)
        return {};
    for (const char *bad : {"token", "secret", "bearer", "password", "gamertag"}) {
        if (lower.find(bad) != std::string::npos) return {};
    }

    std::string out;
    bool last_space = false;
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.') {
            out.push_back(static_cast<char>(c));
            last_space = false;
        } else if (std::isspace(c)) {
            if (!last_space && !out.empty()) {
                out.push_back(' ');
                last_space = true;
            }
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    // Reject IPv4 literals (four dot-separated all-digit groups).
    int dots = 0, digits_in_group = 0;
    bool digits_only = true, has_digit = false;
    for (char c : out) {
        if (c == '.') {
            if (digits_in_group == 0) digits_only = false;
            dots++;
            digits_in_group = 0;
        } else if (std::isdigit(static_cast<unsigned char>(c))) {
            digits_in_group++;
            has_digit = true;
        } else {
            digits_only = false;
        }
    }
    if (digits_only && has_digit && dots == 3) return {};
    if (out.size() > max_len) out.resize(max_len);
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

inline std::vector<std::string> format_hud_lines(const HudInputs &in, TranslateFn tr) {
    if (!tr) tr = [](const char *s) { return s; };
    const StreamStats &s = in.stats;
    std::vector<std::string> lines;
    const std::string sep = "  \xC2\xB7  ";
    const std::string dash = "--";

    // Header: Performance · Cloud gaming/Remote play · region · codec · backend
    std::string header = std::string(tr("Performance")) + sep + (in.cloud ? tr("Cloud gaming") : tr("Remote play"));
    const std::string region = sanitize_label(s.region, 24);
    if (!region.empty()) header += sep + region;
    const std::string codec = sanitize_label(s.video_codec, 32);
    header += sep + (codec.empty() ? dash : codec);
    const std::string backend = sanitize_label(s.backend, 24);
    header += sep + (backend.empty() ? dash : backend);
    lines.push_back(std::move(header));

    // Video / cap / reason
    const char *reason = s.cap_reason == CapReason::User
                             ? "User"
                             : s.cap_reason == CapReason::Loss
                                   ? "Loss"
                                   : s.cap_reason == CapReason::Gap ? "Gap" : "Auto";
    std::string cap = s.effective_cap_kbps ? format_mbps(s.effective_cap_kbps) + " " + tr("Mbit/s") : dash;
    const uint32_t requested_w = in.width > 0 ? static_cast<uint32_t>(in.width) : 0;
    const uint32_t requested_h = in.height > 0 ? static_cast<uint32_t>(in.height) : 0;
    const bool has_delivered = in.delivered_width > 0 && in.delivered_height > 0;
    const uint32_t shown_w = has_delivered ? in.delivered_width : requested_w;
    const uint32_t shown_h = has_delivered ? in.delivered_height : requested_h;
    std::string video = std::string(tr("Video")) + " " + std::to_string(shown_w) + "x" + std::to_string(shown_h);
    if (has_delivered && requested_w > 0 && requested_h > 0 &&
        (shown_w != requested_w || shown_h != requested_h)) {
        video += " (" + std::string(tr("requested")) + " " + std::to_string(requested_w) + "x" +
                 std::to_string(requested_h) + ")";
    }
    video += sep + fixed1(in.fps_tenths) + " " + tr("fps") + sep + fixed1(in.mbps_tenths) + " " +
             tr("Mbit/s") + sep + tr("Cap") + " " + cap + " (" + tr(reason) + ")";
    lines.push_back(std::move(video));

    // Network: ping / delivery gap / jitter
    std::string ping = s.rtt_valid ? std::to_string(s.rtt_ms) + " " + tr("ms") : dash;
    const bool has_gap = s.window.arrival_packets > 0;
    std::string gap = has_gap ? std::string(tr("max")) + " " + std::to_string(s.window.max_gap_ms) + " / " +
                                   tr("p95") + " " + std::to_string(s.window.p95_gap_ms) + " " + tr("ms")
                             : dash;
    std::string jitter = has_gap ? std::to_string(s.window.jitter_ms) + " " + tr("ms") : dash;
    std::string network = std::string(tr("Network")) + sep + tr("Ping (data channel)") + " " + ping + sep +
                          tr("Gap") + " " + gap + sep + tr("Jitter") + " " + jitter;
    if (s.receive_buffer_kib > 0)
        network += sep + tr("RX buffer") + " " + std::to_string(s.receive_buffer_kib) + " " + tr("KiB");
    lines.push_back(std::move(network));

    // RTP recovery deltas
    const WindowMetrics &w = s.window;
    const bool has_rtp = w.packets > 0 || w.missing > 0 || w.lost > 0 || w.recovered > 0 || w.rtx > 0 ||
                         w.nacks > 0 || w.plis > 0 || w.arrival_packets > 0;
    // loss_permille is per-mille; one decimal of percent equals loss_permille / 10 -> tenths digit.
    std::string loss = has_rtp ? fixed1(w.loss_permille) + "%" : dash;
    std::string rtp = std::string(tr("RTP")) + sep + tr("Loss") + " " + loss + sep + tr("Recovered") + " " +
                      std::to_string(w.recovered) + sep + tr("RTX") + " " + std::to_string(w.rtx) + sep +
                      tr("NACK") + " " + std::to_string(w.nacks) + sep + tr("PLI") + " " + std::to_string(w.plis);
    lines.push_back(std::move(rtp));

    // Decode: frames/errors, module-reported video lag, keyframe age, queues
    std::string lag = dash;
    if (in.video_latency_us >= 0) {
        const uint32_t tenths_ms = static_cast<uint32_t>((in.video_latency_us + 50) / 100);
        lag = fixed1(tenths_ms) + " " + tr("ms");
    }
    std::string key = dash;
    if (s.keyframe_age_valid) {
        const uint32_t tenths_s = (s.keyframe_age_ms + 50) / 100;
        key = std::to_string(s.keyframes) + " (" + fixed1(tenths_s) + " " + tr("s") + ")";
    }
    std::string decode = std::string(tr("Decode")) + sep + tr("Frames") + " " + std::to_string(in.decoded_frames) +
                         sep + tr("Errors") + " " + std::to_string(in.decoder_errors) + sep +
                         tr("Video lag (module-reported)") + " " + lag + sep + tr("Keyframes") + " " + key + sep +
                         tr("Queue") + " " + std::to_string(s.reorder_buffer) + "/" +
                         std::to_string(s.pending_missing) + "/" + std::to_string(s.frame_queue);
    lines.push_back(std::move(decode));

    // Audio
    std::string audio = std::string(tr("Audio")) + " " + tr("48 kHz stereo") + sep +
                        fixed1(in.audio_dropped_ms_tenths) + " " + tr("ms") + " " + tr("dropped") + sep +
                        std::to_string(in.audio_feed_errors) + " " + tr("errors");
    lines.push_back(std::move(audio));

    // Menu hint
    lines.push_back(std::string(tr("Menu")) + sep + tr("EXIT / hold Guide: menu"));
    return lines;
}

}  // namespace xs::application
