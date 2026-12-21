// Compact periodic debug stats formatting for live sessions. Numeric-only and bounded so TV
// logs stay small and contain no labels, endpoints or account data.
#pragma once

#include <cstdint>
#include <string>

#include "domain/stats.hpp"

namespace xs::application {

struct StreamDebugInterval {
    uint32_t window_ms = 0;
    uint32_t fps_tenths = 0;
    uint32_t kbps = 0;
};

inline uint32_t pending_unacked_age_ms(bool pending, int64_t since_us, int64_t now_us) {
    if (!pending || since_us <= 0 || now_us <= since_us) return 0;
    const uint64_t ms = static_cast<uint64_t>(now_us - since_us) / 1000;
    return ms > 0xffffffffull ? 0xffffffffu : static_cast<uint32_t>(ms);
}

namespace detail {

inline std::string fixed_tenths(uint32_t tenths) {
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

inline std::string ms_or_dash(int64_t us) {
    if (us < 0) return "-";
    return std::to_string(us / 1000);
}

}  // namespace detail

inline std::string format_stream_debug_stats(const StreamStats &s, const StreamDebugInterval &iv) {
    std::string out;
    out.reserve(384);
    out += "stream win=" + std::to_string(iv.window_ms) + "ms fps=" + detail::fixed_tenths(iv.fps_tenths) +
           " kbit=" + std::to_string(iv.kbps) + " cap=" + std::to_string(s.effective_cap_kbps) +
           " frames=" + std::to_string(s.video_frames) + " key=" + std::to_string(s.keyframes) +
           " audio=" + std::to_string(s.audio_packets);
    const InputMetrics &in = s.input;
    out += " | input=";
    out += in.modern ? "v2" : "legacy";
    out += " meta=" + std::to_string(in.metadata_sent) + " reg=" + std::to_string(in.gamepad_changed_sent) +
           " built=" + std::to_string(in.frames_built) + " sent=" + std::to_string(in.reports_sent) +
           " acked=" + std::to_string(in.reports_acked) + " retx=" + std::to_string(in.retransmits) +
           " bp=" + std::to_string(in.backpressure_skips);
    out += " s2s=" + detail::ms_or_dash(in.last_sample_to_send_us) + "/" +
           detail::ms_or_dash(in.max_sample_to_send_us) + "ms sp=" + std::to_string(in.sample_send_spikes);
    out += " ack=" + detail::ms_or_dash(in.last_ack_rtt_us) + "/" + detail::ms_or_dash(in.max_ack_rtt_us) +
           "ms asp=" + std::to_string(in.ack_rtt_spikes);
    out += " pend=";
    if (in.pending_unacked) out += std::to_string(in.pending_unacked_ms) + "ms";
    else out += "-";
    const RecoveryHoldStats &h = s.recovery_holds;
    out += " | rtp hold=" + std::to_string(h.holds) + " rec=" + std::to_string(h.recovered) +
           " wait=" + std::to_string(h.wait_expired) + " nackx=" + std::to_string(h.nack_exhausted) +
           " mem=" + std::to_string(h.memory_bound) + " overdue=" + std::to_string(h.overdue) +
           " max=" + std::to_string(h.max_hold_ms) + "ms last=" + std::to_string(h.last_hold_ms) + "ms";
    out += " pkt=" + std::to_string(s.recovery.packets) + " missing=" + std::to_string(s.recovery.missing) +
           " recovered=" + std::to_string(s.recovery.recovered) + " lost=" + std::to_string(s.recovery.lost) +
           " nack=" + std::to_string(s.recovery.nacks) + " pli=" + std::to_string(s.recovery.plis) +
           " q=" + std::to_string(s.reorder_buffer) + "/" + std::to_string(s.pending_missing);
    out += " | feed video calls=" + std::to_string(s.video_feed.calls) +
           " slow=" + std::to_string(s.video_feed.slow_calls) +
           " last=" + detail::ms_or_dash(s.video_feed.last_us) +
           "/max=" + detail::ms_or_dash(s.video_feed.max_us) + "ms";
    out += " audio calls=" + std::to_string(s.audio_feed.calls) +
           " slow=" + std::to_string(s.audio_feed.slow_calls) +
           " last=" + detail::ms_or_dash(s.audio_feed.last_us) +
           "/max=" + detail::ms_or_dash(s.audio_feed.max_us) + "ms";
    return out;
}

}  // namespace xs::application
