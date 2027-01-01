#include "tv_app_support.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

#include "ports/log_port.hpp"

namespace xs::tv::app_detail {

unsigned library_facet_bit(int facet) { return catalog_filter_bit(facet); }

const char *library_facet_slug(int facet) {
    static const char *const slugs[] = {"recent",       "all",          "game_pass",     "cloud",
                                        "free_to_play", "owned",        "favorites",     "sort",
                                        "touch",        "mouse_keyboard", "genre"};
    return slugs[std::clamp(facet, 0, 10)];
}

const char *library_facet_name(int facet) {
    static const char *const names[] = {"Recently played", "My games",     "Game Pass",
                                        "Cloud gaming",    "Free to play", "Owned",
                                        "Favorites",       "Sort",         "Touch",
                                        "Mouse & keyboard", "All genres"};
    return names[std::clamp(facet, 0, 10)];
}

bool library_facet_selected(CatalogFilterMask filters, int facet) {
    return catalog_filter_selected(filters, facet);
}

const char *library_sort_name(LibrarySort sort) {
    switch (clamp_library_sort(static_cast<int>(sort))) {
        case LibrarySort::Alphabetical: return "Sort: A-Z";
        case LibrarySort::RecentlyAdded: return "Sort: Recently added";
        case LibrarySort::FavoritesFirst: return "Sort: Favorites first";
        case LibrarySort::OwnedFirst: return "Sort: Owned first";
        case LibrarySort::Default:
        default: return "Sort: Default";
    }
}

// Stable semantic slug for a Settings row (used by automation IDs).
std::string setting_slug(const std::string &label) {
    if (label == "Video quality") return "video_quality";
    if (label == "Frame rate") return "frame_rate";
    if (label == "Maximum bitrate") return "maximum_bitrate";
    if (label == "Video codec") return "video_codec";
    if (label == "Aspect ratio") return "aspect_ratio";
    if (label == "Display mode") return "display_mode";
    if (label == "Audio buffer") return "audio_buffer";
    if (label == "Stream language") return "stream_language";
    if (label == "Performance overlay") return "performance_overlay";
    if (label == "Cloud region") return "cloud_region";
    if (label == "Bypass region lock") return "region_bypass";
    if (label == "Prefer IPv6") return "prefer_ipv6";
    if (label == "Performance HUD") return "performance_hud";
    if (label == "UI animations") return "ui_animations";
    if (label == "Startup sound") return "startup_sound";
    if (label == "Controllers") return "controllers";
    if (label == "Controller rumble") return "controller_rumble";
    if (label == "Local co-op") return "local_coop";
    if (label == "Controller layout") return "controller_layout";
    if (label == "Controller deadzone") return "controller_deadzone";
    if (label == "Trigger sensitivity") return "trigger_sensitivity";
    if (label == "Check for updates") return "check_for_updates";
    if (label == "Previous versions") return "previous_versions";
    if (label == "High contrast") return "high_contrast";
    if (label == "Text size") return "text_size";
    if (label == "UI scale") return "ui_scale";
    if (label == "Diagnostics") return "diagnostics";
    if (label == "Restore defaults") return "restore_defaults";
    if (label == "Sign out") return "sign_out";
    std::string out;
    for (unsigned char c : label) {
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
        else if (!out.empty() && out.back() != '_') out.push_back('_');
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? "row" : out;
}


void log_stats(ports::TransportPort &transport, ports::MediaSinkPort &sink) {
    auto s = transport.stats_snapshot();
    LOGD("stats", "media sink %llu frames (%llu key), decoded-fed %llu, feed errors %llu, audio %llu",
         (unsigned long long) s.video_frames, (unsigned long long) s.keyframes, (unsigned long long) sink.fed(),
         (unsigned long long) sink.errors(), (unsigned long long) s.audio_packets);
    const char *rtt_prefix = s.rtt_valid ? "" : "n/a ";
    const char *rtt_src = !s.rtt_valid ? "none" : (s.rtt_from_ice ? "ice" : "sctp");
    const char *path_str = stream_path_label(s.path_type);
    LOGD("stats", "network: rtt %s%u ms (%s), path %s, cap %u kbit/s (reason %d), gap max %u / p95 %u ms, "
                  "jitter %u ms, loss %u permille, rxbuf %u KiB",
         rtt_prefix, s.rtt_ms, rtt_src, path_str[0] ? path_str : "n/a", s.effective_cap_kbps,
         static_cast<int>(s.cap_reason), s.window.max_gap_ms, s.window.p95_gap_ms, s.window.jitter_ms,
         s.window.loss_permille, s.receive_buffer_kib);
    LOGD("stats", "audio: %llu samples decoded, %llu concealed, %llu decode errors, %llu feed errors",
         (unsigned long long) sink.audio_decoded(), (unsigned long long) sink.audio_concealed(),
         (unsigned long long) sink.audio_decode_errors(), (unsigned long long) sink.audio_feed_errors());
    auto range = sink.take_buffer_range();
    LOGD("stats", "audio buffer range %.0f-%.0f ms over last 5 s; feed rate %.1f samples/s; dropped %.0f ms in total",
         range.first == ~0u ? 0 : range.first / 192.0, range.second / 192.0, sink.audio_feed_rate(),
         sink.audio_dropped() / 48.0);
    LOGD("stats", "rtp: %llu packets, %llu missing, %llu recovered (%llu rtx), %llu lost, %llu nacks, "
                  "%llu keyframe requests; queue %u/%u/%u",
         (unsigned long long) s.recovery.packets, (unsigned long long) s.recovery.missing,
         (unsigned long long) s.recovery.recovered, (unsigned long long) s.recovery.rtx,
         (unsigned long long) s.recovery.lost, (unsigned long long) s.recovery.nacks,
         (unsigned long long) s.recovery.plis, s.reorder_buffer, s.pending_missing, s.frame_queue);
    const long long sample_last_ms =
        s.input.last_sample_to_send_us >= 0 ? s.input.last_sample_to_send_us / 1000 : -1;
    const long long ack_last_ms = s.input.last_ack_rtt_us >= 0 ? s.input.last_ack_rtt_us / 1000 : -1;
    const long long video_feed_last_ms = s.video_feed.last_us >= 0 ? s.video_feed.last_us / 1000 : -1;
    const long long audio_feed_last_ms = s.audio_feed.last_us >= 0 ? s.audio_feed.last_us / 1000 : -1;
    LOGD("stats", "input: %s metadata %llu, registration %llu, frames built %llu, sent %llu, acked %llu, "
                  "retransmits %llu, queued %llu, backpressure %llu, stale dropped %llu; "
                  "sample->send last/max %lld/%lld ms spikes %llu; "
                  "ack RTT last/max %lld/%lld ms spikes %llu; pending unacked %u ms%s",
         s.input.modern ? "v2" : "legacy", (unsigned long long) s.input.metadata_sent,
         (unsigned long long) s.input.gamepad_changed_sent, (unsigned long long) s.input.frames_built,
         (unsigned long long) s.input.reports_sent, (unsigned long long) s.input.reports_acked,
         (unsigned long long) s.input.retransmits, (unsigned long long) s.input.queued_sends,
         (unsigned long long) s.input.backpressure_skips,
         (unsigned long long) s.input.stale_states_dropped,
         sample_last_ms, (long long) s.input.max_sample_to_send_us / 1000,
         (unsigned long long) s.input.sample_send_spikes, ack_last_ms,
         (long long) s.input.max_ack_rtt_us / 1000, (unsigned long long) s.input.ack_rtt_spikes,
         s.input.pending_unacked_ms, s.input.pending_unacked ? "" : " (none)");
    LOGD("stats", "rtp hold: %llu total (recovered %llu, wait expired %llu, NACK exhausted %llu, "
                  "memory bound %llu, overdue %llu), last/max %u/%u ms; "
                  "feed video calls %llu slow %llu last/max %lld/%lld ms; "
                  "audio calls %llu slow %llu last/max %lld/%lld ms",
         (unsigned long long) s.recovery_holds.holds, (unsigned long long) s.recovery_holds.recovered,
         (unsigned long long) s.recovery_holds.wait_expired,
         (unsigned long long) s.recovery_holds.nack_exhausted,
         (unsigned long long) s.recovery_holds.memory_bound,
         (unsigned long long) s.recovery_holds.overdue, s.recovery_holds.last_hold_ms,
         s.recovery_holds.max_hold_ms, (unsigned long long) s.video_feed.calls,
         (unsigned long long) s.video_feed.slow_calls, video_feed_last_ms,
         (long long) s.video_feed.max_us / 1000, (unsigned long long) s.audio_feed.calls,
         (unsigned long long) s.audio_feed.slow_calls, audio_feed_last_ms,
         (long long) s.audio_feed.max_us / 1000);
}


std::vector<screens::PairDevice> to_pair_devices(const std::vector<ports::BluetoothDevice> &in) {
    std::vector<screens::PairDevice> out;
    out.reserve(in.size());
    for (const auto &d : in) out.push_back({d.name, d.address, d.paired, d.connected});
    return out;
}


}  // namespace xs::tv::app_detail
