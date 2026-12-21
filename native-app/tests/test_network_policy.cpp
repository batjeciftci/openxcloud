// Host tests for static network cap policy, stream metrics estimator, recovery timing and HUD
// formatting.
#include <cstdio>
#include <string>
#include <vector>

#include "adapters/transport/webrtc/stream_pause_control.hpp"
#include "core/application/hud_format.hpp"
#include "core/application/network_policy.hpp"
#include "core/application/stream_debug_format.hpp"
#include "core/application/stream_metrics.hpp"
#include "core/domain/stats.hpp"

using namespace xs;
using namespace xs::application;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_fail++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

#define CHECK_EQ(a, b)                                                                        \
    do {                                                                                      \
        g_checks++;                                                                           \
        auto _a = (a);                                                                        \
        auto _b = (b);                                                                        \
        if (!(_a == _b)) {                                                                    \
            g_fail++;                                                                         \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);            \
        }                                                                                     \
    } while (0)

static const char *identity(const char *s) { return s; }
static const char *fake_tr(const char *s) {
    if (std::string(s) == "Ping (data channel)") return "PINGFR";
    return s;
}

static void test_estimator() {
    RecoveryCounters c0;
    StreamMetricsEstimator est;
    est.start(0, c0);
    int64_t t = 0;
    uint32_t rtp = 0;
    for (int i = 0; i < 51; i++) {
        est.on_packet(t, rtp);
        t += 20;
        rtp += 1800;  // 90 kHz / 20 ms
    }
    WindowMetrics snap = est.snapshot(1020, c0);
    CHECK_EQ(snap.window_ms, 1020u);
    CHECK_EQ(snap.arrival_packets, 51u);
    CHECK_EQ(snap.max_gap_ms, 20u);
    CHECK_EQ(snap.p95_gap_ms, 20u);
    CHECK(snap.jitter_ms <= 1u);

    RecoveryCounters c1;
    c1.packets = 51;
    c1.missing = 5;
    c1.recovered = 3;
    c1.rtx = 2;
    c1.lost = 2;
    c1.nacks = 7;
    c1.plis = 1;
    WindowMetrics w = est.take_window(1200, c1);
    CHECK_EQ(w.packets, 51u);
    CHECK_EQ(w.missing, 5u);
    CHECK_EQ(w.recovered, 3u);
    CHECK_EQ(w.rtx, 2u);
    CHECK_EQ(w.lost, 2u);
    CHECK_EQ(w.nacks, 7u);
    CHECK_EQ(w.plis, 1u);
    CHECK_EQ(w.loss_permille, 37u);  // 2 / (51 + 2) * 1000
    WindowMetrics empty = est.snapshot(1500, c1);
    CHECK_EQ(empty.packets, 0u);
    CHECK_EQ(empty.arrival_packets, 0u);
    CHECK_EQ(empty.max_gap_ms, 0u);

    RecoveryCounters c2 = c1;
    c2.packets += 10;
    c2.recovered += 2;
    c2.rtx += 1;
    est.on_packet(1700, 90000);
    est.on_packet(1720, 91800);
    WindowMetrics w2 = est.take_window(2000, c2);
    CHECK_EQ(w2.packets, 10u);
    CHECK_EQ(w2.recovered, 2u);
    CHECK_EQ(w2.rtx, 1u);
    CHECK_EQ(w2.missing, 0u);
    CHECK_EQ(w2.arrival_packets, 2u);

    // 235 ms delivery pause (zero sequence loss) must surface as max gap.
    StreamMetricsEstimator pause;
    pause.start(0, {});
    for (int i = 0; i < 10; i++) pause.on_packet(i * 20, static_cast<uint32_t>(i * 1800));
    pause.on_packet(180 + 235, 10 * 1800);
    CHECK_EQ(pause.last_gap_ms(), 235u);
    WindowMetrics pw = pause.take_window(1000, {});
    CHECK_EQ(pw.max_gap_ms, 235u);

    // p95 delivery gap: 10% of gaps at 90 ms -> p95 >= 90 ms.
    StreamMetricsEstimator p95;
    p95.start(0, {});
    int64_t at = 0;
    uint32_t ts = 0;
    p95.on_packet(0, 0);
    for (int i = 0; i < 100; i++) {
        int gap = (i % 10 == 0) ? 90 : 16;
        at += gap;
        ts += static_cast<uint32_t>(gap * 90);
        p95.on_packet(at, ts);
    }
    WindowMetrics p95w = p95.take_window(at + 1, {});
    CHECK(p95w.p95_gap_ms >= 90u);
    CHECK_EQ(p95w.max_gap_ms, 90u);

    // RTX arrivals still count as delivery gap but must not spike jitter.
    StreamMetricsEstimator rtx;
    rtx.start(0, {});
    for (int i = 0; i < 20; i++) rtx.on_packet(i * 20, static_cast<uint32_t>(i * 1800));
    rtx.on_packet(1000, 0, true);
    WindowMetrics rw = rtx.take_window(1100, {});
    CHECK(rw.jitter_ms <= 1u);
    CHECK_EQ(rw.max_gap_ms, 620u);

    // A delivery stall crossing a 1 s diagnostics window boundary stays visible in the next.
    StreamMetricsEstimator boundary;
    boundary.start(0, {});
    for (int i = 0; i < 10; i++) boundary.on_packet(i * 20, static_cast<uint32_t>(i * 1800));
    WindowMetrics before = boundary.take_window(1000, {});
    CHECK_EQ(before.max_gap_ms, 20u);
    boundary.on_packet(180 + 1920, 10 * 1800);
    CHECK_EQ(boundary.last_gap_ms(), 1920u);
    WindowMetrics after = boundary.take_window(3000, {});
    CHECK_EQ(after.arrival_packets, 1u);
    CHECK_EQ(after.max_gap_ms, 1920u);

    // Normal cadence across a window boundary: the first gap is measured in the new window.
    StreamMetricsEstimator cross;
    cross.start(0, {});
    int64_t cross_at = 0;
    uint32_t cross_ts = 0;
    for (int i = 0; i < 50; i++) {
        cross.on_packet(cross_at, cross_ts);
        cross_at += 20;
        cross_ts += 1800;
    }
    cross.take_window(1000, {});
    cross.on_packet(1000, cross_ts);
    cross_ts += 1800;
    cross.on_packet(1020, cross_ts);
    WindowMetrics cw = cross.take_window(1100, {});
    CHECK_EQ(cw.arrival_packets, 2u);
    CHECK_EQ(cw.max_gap_ms, 20u);
    CHECK_EQ(cw.p95_gap_ms, 20u);

    // Cross-window p95 keeps the 10% 90 ms tail, including the first gap after the boundary.
    StreamMetricsEstimator cross_p95;
    cross_p95.start(0, {});
    cross_p95.on_packet(980, 0);
    cross_p95.take_window(1000, {});
    int64_t cp_at = 980;
    uint32_t cp_ts = 0;
    for (int i = 0; i <= 100; i++) {
        const int gap = (i % 10 == 0) ? 90 : 16;
        cp_at += gap;
        cp_ts += static_cast<uint32_t>(gap * 90);
        cross_p95.on_packet(cp_at, cp_ts);
    }
    WindowMetrics cpw = cross_p95.take_window(cp_at + 1, {});
    CHECK(cpw.p95_gap_ms >= 90u);
    CHECK_EQ(cpw.max_gap_ms, 90u);

    // Pause/session reset clears the arrival baseline so resume never reports a fake huge gap.
    StreamMetricsEstimator resumed;
    resumed.start(0, {});
    resumed.on_packet(100, 0);
    resumed.start(5000, {});
    resumed.on_packet(9000, 0);
    WindowMetrics rw2 = resumed.take_window(10000, {});
    CHECK_EQ(rw2.max_gap_ms, 0u);

    // RTP timestamp wrap (0xFFFFFFFF -> small) must not look like a huge transit jump.
    StreamMetricsEstimator wrap;
    wrap.start(0, {});
    wrap.on_packet(0, 0xFFFFFFFFu);
    wrap.on_packet(20, 0x00000707u);  // +1800 ticks across the 32-bit wrap
    wrap.on_packet(40, 0x00000E0Fu);
    WindowMetrics wrapw = wrap.take_window(100, {});
    CHECK(wrapw.jitter_ms <= 1u);
    CHECK_EQ(wrapw.max_gap_ms, 20u);
}

static void test_stream_pause_control() {
    using Control = StreamPauseControl;
    Control control;
    CHECK(!control.paused());
    CHECK(control.media_allowed());
    CHECK(!control.cap_reapply_pending());
    CHECK(control.set_background(false) == Control::Transition::None);  // repeated active state
    CHECK(!control.take_cap_reapply());
    CHECK(control.set_background(true) == Control::Transition::Paused);
    CHECK(control.paused());
    CHECK(!control.media_allowed());  // paused gate drops incoming RTP/RTCP
    CHECK(!control.cap_reapply_pending());
    CHECK(!control.take_cap_reapply());  // no REMB cap work while paused
    CHECK(control.set_background(true) == Control::Transition::None);
    CHECK(control.set_background(false) == Control::Transition::Resumed);
    CHECK(control.media_allowed());
    CHECK(control.cap_reapply_pending());
    CHECK(control.take_cap_reapply());  // resume re-applies the cap exactly once
    CHECK(!control.cap_reapply_pending());
    CHECK(!control.take_cap_reapply());
    CHECK(control.set_background(false) == Control::Transition::None);  // no duplicate resume
    CHECK(!control.cap_reapply_pending());
    // A cap sent from after_handshake clears a pending resume request.
    CHECK(control.set_background(true) == Control::Transition::Paused);
    CHECK(control.set_background(false) == Control::Transition::Resumed);
    CHECK(control.cap_reapply_pending());
    control.note_cap_sent();
    CHECK(!control.cap_reapply_pending());
    CHECK(!control.take_cap_reapply());
    // Pausing cancels an unapplied resume request; the next resume arms one again.
    CHECK(control.set_background(true) == Control::Transition::Paused);
    CHECK(control.set_background(false) == Control::Transition::Resumed);
    CHECK(control.set_background(true) == Control::Transition::Paused);
    CHECK(!control.cap_reapply_pending());
    CHECK(control.set_background(false) == Control::Transition::Resumed);
    CHECK(control.take_cap_reapply());
}

static void test_recovery_timing() {
    CHECK_EQ(recovery_max_wait_ms(-1), 120u);
    CHECK_EQ(recovery_max_wait_ms(0), 120u);
    CHECK_EQ(recovery_max_wait_ms(20), 120u);
    CHECK_EQ(recovery_max_wait_ms(60), 120u);
    CHECK_EQ(recovery_max_wait_ms(100), 180u);
    CHECK_EQ(recovery_max_wait_ms(200), 180u);
    CHECK_EQ(recovery_max_wait_ms(20, 235), 180u);
    CHECK_EQ(recovery_max_wait_ms(20, 1000), 180u);
    CHECK_EQ(recovery_max_wait_ms(100, 235), 180u);
    CHECK_EQ(recovery_nack_retry_ms(5), 20u);
    CHECK_EQ(recovery_nack_retry_ms(80), 80u);
    CHECK_EQ(recovery_nack_retry_ms(500), 120u);
    RecoveryTiming rt = recovery_timing(100, 235, 4);
    CHECK_EQ(rt.max_wait_ms, 180u);
    CHECK_EQ(rt.nack_retry_ms, 100u);
    CHECK_EQ(rt.max_nacks, 4);
    CHECK_EQ(recovery_timing(20, 0, 0).max_nacks, 1);
}

static void test_network_policy() {
    // Legacy/default profile: 15 Mbit/s Ethernet/unknown, 12 Mbit/s Wi-Fi.
    NetworkPolicy p;
    p.configure(0, LinkHint::Ethernet);
    CHECK_EQ(p.effective_cap_kbps(), 15000u);
    CHECK(p.reason() == CapReason::Auto);
    p.configure(0, LinkHint::Unknown);
    CHECK_EQ(p.effective_cap_kbps(), 15000u);
    CHECK(p.reason() == CapReason::Auto);
    p.configure(0, LinkHint::Wifi);
    CHECK_EQ(p.effective_cap_kbps(), 12000u);
    CHECK(p.reason() == CapReason::Auto);

    // Explicit user caps are authoritative and replace the Auto ceiling.
    p.configure(20000, LinkHint::Wifi);
    CHECK_EQ(p.effective_cap_kbps(), 20000u);
    CHECK(p.reason() == CapReason::User);
    p.configure(5000, LinkHint::Ethernet);
    CHECK_EQ(p.effective_cap_kbps(), 5000u);
    CHECK(p.reason() == CapReason::User);
    p.configure(1000, LinkHint::Wifi);
    CHECK_EQ(p.effective_cap_kbps(), 1000u);
    CHECK(p.reason() == CapReason::User);

    // Capability profiles keep static ceilings for wired and Wi-Fi.
    NetworkPolicyConfig legacy_cfg = auto_policy_for_profile(false);
    CHECK_EQ(legacy_cfg.auto_ceiling_wired_kbps, 15000u);
    CHECK_EQ(legacy_cfg.auto_ceiling_wifi_kbps, 12000u);
    NetworkPolicy legacy_wifi;
    legacy_wifi.configure(0, LinkHint::Wifi, legacy_cfg);
    CHECK_EQ(legacy_wifi.effective_cap_kbps(), 12000u);

    NetworkPolicyConfig capable_cfg = auto_policy_for_profile(true);
    CHECK_EQ(capable_cfg.auto_ceiling_wired_kbps, 21000u);
    CHECK_EQ(capable_cfg.auto_ceiling_wifi_kbps, 21000u);
    NetworkPolicy capable;
    capable.configure(0, LinkHint::Ethernet, capable_cfg);
    CHECK_EQ(capable.effective_cap_kbps(), 21000u);
    CHECK(capable.reason() == CapReason::Auto);
    capable.configure(0, LinkHint::Unknown, capable_cfg);
    CHECK_EQ(capable.effective_cap_kbps(), 21000u);
    capable.configure(0, LinkHint::Wifi, capable_cfg);
    CHECK_EQ(capable.effective_cap_kbps(), 21000u);
    CHECK(capable.reason() == CapReason::Auto);

    NetworkPolicyConfig high_cfg = auto_policy_for_profile(true, true);
    CHECK_EQ(high_cfg.auto_ceiling_wired_kbps, 30000u);
    CHECK_EQ(high_cfg.auto_ceiling_wifi_kbps, 30000u);
    // 1440p at 30 fps is still a high-resolution session, not a legacy 15/12 Mbit/s profile.
    NetworkPolicyConfig high_30fps_cfg = auto_policy_for_profile(false, true);
    CHECK_EQ(high_30fps_cfg.auto_ceiling_wired_kbps, 30000u);
    CHECK_EQ(high_30fps_cfg.auto_ceiling_wifi_kbps, 30000u);
    NetworkPolicy high;
    high.configure(0, LinkHint::Ethernet, high_cfg);
    CHECK_EQ(high.effective_cap_kbps(), 30000u);
    high.configure(0, LinkHint::Wifi, high_cfg);
    CHECK_EQ(high.effective_cap_kbps(), 30000u);
    CHECK(high.reason() == CapReason::Auto);

    // Explicit user caps win over capable/1440p profiles on any link.
    NetworkPolicy capable_user;
    capable_user.configure(20000, LinkHint::Wifi, capable_cfg);
    CHECK_EQ(capable_user.effective_cap_kbps(), 20000u);
    CHECK(capable_user.reason() == CapReason::User);
    capable_user.configure(15000, LinkHint::Ethernet, high_cfg);
    CHECK_EQ(capable_user.effective_cap_kbps(), 15000u);
    CHECK(capable_user.reason() == CapReason::User);
    capable_user.configure(3000, LinkHint::Wifi, high_cfg);
    CHECK_EQ(capable_user.effective_cap_kbps(), 3000u);
    CHECK(capable_user.reason() == CapReason::User);
}

static void test_hud_format() {
    CHECK_EQ(sanitize_label("East US"), std::string("East US"));
    CHECK_EQ(sanitize_label("us-east-1"), std::string("us-east-1"));
    CHECK_EQ(sanitize_label("ndl-webos5"), std::string("ndl-webos5"));
    CHECK(sanitize_label("10.0.0.5").empty());
    CHECK(sanitize_label("https://host.example/x?token=abc").empty());
    CHECK(sanitize_label("user@example.com").empty());
    CHECK(sanitize_label("my-token-host").empty());
    CHECK(sanitize_label("C:\\secret\\path").empty());

    HudInputs in;
    in.cloud = true;
    in.width = 1280;
    in.height = 720;
    in.fps_tenths = 600;
    in.mbps_tenths = 123;
    in.decoded_frames = 1000;
    in.decoder_errors = 0;
    in.audio_dropped_ms_tenths = 15;
    in.audio_feed_errors = 2;
    in.stats.region = "East US";
    in.stats.video_codec = "H.264 Main L4.2";
    in.stats.backend = "ndl-webos5";
    in.stats.rtt_valid = true;
    in.stats.rtt_ms = 24;
    in.stats.effective_cap_kbps = 12000;
    in.stats.cap_reason = CapReason::User;
    in.stats.window.window_ms = 3000;
    in.stats.window.arrival_packets = 300;
    in.stats.window.packets = 300;
    in.stats.window.missing = 2;
    in.stats.window.recovered = 3;
    in.stats.window.rtx = 2;
    in.stats.window.lost = 1;
    in.stats.window.nacks = 4;
    in.stats.window.plis = 1;
    in.stats.window.max_gap_ms = 235;
    in.stats.window.p95_gap_ms = 42;
    in.stats.window.jitter_ms = 3;
    in.stats.window.loss_permille = 33;
    in.stats.reorder_buffer = 1;
    in.stats.pending_missing = 2;
    in.stats.frame_queue = 3;
    in.stats.keyframes = 12;
    in.stats.keyframe_age_valid = true;
    in.stats.keyframe_age_ms = 1234;
    in.stats.receive_buffer_kib = 1024;

    std::vector<std::string> lines = format_hud_lines(in, identity);
    CHECK_EQ(lines.size(), 7u);
    CHECK(lines[0].find("Performance") != std::string::npos);
    CHECK(lines[0].find("Cloud gaming") != std::string::npos);
    CHECK(lines[0].find("East US") != std::string::npos);
    CHECK(lines[0].find("H.264 Main L4.2") != std::string::npos);
    CHECK(lines[0].find("ndl-webos5") != std::string::npos);
    CHECK(lines[1].find("1280x720") != std::string::npos);
    CHECK(lines[1].find("60.0") != std::string::npos);
    CHECK(lines[1].find("12.3") != std::string::npos);
    CHECK(lines[1].find("Cap 12 Mbit/s") != std::string::npos);
    CHECK(lines[1].find("(User)") != std::string::npos);
    HudInputs auto_hud = in;
    auto_hud.stats.cap_reason = CapReason::Auto;
    const std::vector<std::string> auto_lines = format_hud_lines(auto_hud, identity);
    CHECK(auto_lines[1].find("(Auto)") != std::string::npos);
    CHECK(lines[2].find("Ping (data channel) 24 ms") != std::string::npos);
    CHECK(lines[2].find("max 235 / p95 42 ms") != std::string::npos);
    CHECK(lines[2].find("Jitter 3 ms") != std::string::npos);
    CHECK(lines[2].find("RX buffer 1024 KiB") != std::string::npos);
    CHECK(lines[3].find("Loss 3.3%") != std::string::npos);
    CHECK(lines[3].find("Recovered 3") != std::string::npos);
    CHECK(lines[3].find("RTX 2") != std::string::npos);
    CHECK(lines[3].find("NACK 4") != std::string::npos);
    CHECK(lines[3].find("PLI 1") != std::string::npos);
    CHECK(lines[4].find("Frames 1000") != std::string::npos);
    CHECK(lines[4].find("Errors 0") != std::string::npos);
    CHECK(lines[4].find("Keyframes 12 (1.2 s)") != std::string::npos);
    CHECK(lines[4].find("Queue 1/2/3") != std::string::npos);
    CHECK(lines[4].find("Video lag") == std::string::npos);
    CHECK(lines[5].find("1.5 ms dropped") != std::string::npos);
    CHECK(lines[6].find("Menu") != std::string::npos);

    // Unavailable values render as "--" (never NaN/invented values).
    HudInputs empty;
    empty.width = 1280;
    empty.height = 720;
    std::vector<std::string> el = format_hud_lines(empty, identity);
    CHECK_EQ(el.size(), 7u);
    CHECK(el[0].find("--") != std::string::npos);
    CHECK(el[1].find("Cap --") != std::string::npos);
    CHECK(el[2].find("Ping (data channel) --") != std::string::npos);
    CHECK(el[2].find("Gap --") != std::string::npos);
    CHECK(el[2].find("Jitter --") != std::string::npos);
    CHECK(el[3].find("Loss --") != std::string::npos);
    CHECK(el[4].find("Keyframes --") != std::string::npos);
    CHECK(el[4].find("Video lag") == std::string::npos);

    // Redaction: URLs, IPs, emails and secret-looking labels must not leak into the HUD.
    HudInputs red;
    red.stats.region = "https://evil.example:8443/path?token=abc";
    red.stats.video_codec = "10.0.0.5";
    red.stats.backend = "user@example.com";
    std::vector<std::string> rl = format_hud_lines(red, identity);
    for (const auto &line : rl) {
        CHECK(line.find("evil") == std::string::npos);
        CHECK(line.find("token") == std::string::npos);
        CHECK(line.find("10.0.0.5") == std::string::npos);
        CHECK(line.find("user@") == std::string::npos);
        CHECK(line.find("@") == std::string::npos);
    }
    CHECK(rl[0].find("--") != std::string::npos);

    // Translation callback is used for every visible label.
    std::vector<std::string> trl = format_hud_lines(in, fake_tr);
    CHECK(trl[2].find("PINGFR 24 ms") != std::string::npos);

    // Requested vs delivered resolution: delivered wins and a lower delivery is annotated once.
    HudInputs delivered = in;
    delivered.width = 2560;
    delivered.height = 1440;
    delivered.delivered_width = 1920;
    delivered.delivered_height = 1080;
    std::vector<std::string> dl = format_hud_lines(delivered, identity);
    CHECK(dl[1].find("Video 1920x1080 (requested 2560x1440)") != std::string::npos);
    delivered.delivered_width = 2560;
    delivered.delivered_height = 1440;
    dl = format_hud_lines(delivered, identity);
    CHECK(dl[1].find("Video 2560x1440") != std::string::npos);
    CHECK(dl[1].find("(requested") == std::string::npos);
    delivered.delivered_width = 0;
    delivered.delivered_height = 0;
    dl = format_hud_lines(delivered, identity);
    CHECK(dl[1].find("Video 2560x1440") != std::string::npos);
    CHECK(dl[1].find("(requested") == std::string::npos);
}

static void test_stream_debug_format() {
    CHECK_EQ(pending_unacked_age_ms(false, 1000000, 9999999), 0u);
    CHECK_EQ(pending_unacked_age_ms(true, 0, 9999999), 0u);
    CHECK_EQ(pending_unacked_age_ms(true, 1000000, 1000000), 0u);
    CHECK_EQ(pending_unacked_age_ms(true, 1000000, 9456000), 8456u);
    CHECK_EQ(pending_unacked_age_ms(true, 1, 0x7fffffffffffffffLL), 0xffffffffu);

    StreamStats s;
    s.video_frames = 100;
    s.keyframes = 3;
    s.audio_packets = 50;
    s.effective_cap_kbps = 15000;
    s.input.modern = true;
    s.input.metadata_sent = 1;
    s.input.gamepad_changed_sent = 2;
    s.input.frames_built = 10;
    s.input.reports_sent = 12;
    s.input.reports_acked = 11;
    s.input.retransmits = 2;
    s.input.last_sample_to_send_us = 12000;
    s.input.max_sample_to_send_us = 68000;
    s.input.sample_send_spikes = 1;
    s.input.last_ack_rtt_us = 45000;
    s.input.max_ack_rtt_us = 260000;
    s.input.ack_rtt_spikes = 2;
    s.input.pending_unacked = true;
    s.input.pending_unacked_ms = 89;
    s.recovery_holds.holds = 6;
    s.recovery_holds.recovered = 2;
    s.recovery_holds.wait_expired = 1;
    s.recovery_holds.nack_exhausted = 1;
    s.recovery_holds.memory_bound = 1;
    s.recovery_holds.overdue = 1;
    s.recovery_holds.max_hold_ms = 150;
    s.recovery_holds.last_hold_ms = 120;
    s.recovery.packets = 500;
    s.recovery.missing = 4;
    s.recovery.recovered = 2;
    s.recovery.lost = 2;
    s.recovery.nacks = 7;
    s.recovery.plis = 1;
    s.window.max_gap_ms = 235;
    s.window.p95_gap_ms = 42;
    s.window.jitter_ms = 3;
    s.window.loss_permille = 33;
    s.reorder_buffer = 1;
    s.pending_missing = 2;
    s.video_feed.calls = 100;
    s.video_feed.slow_calls = 2;
    s.video_feed.last_us = 1500;
    s.video_feed.max_us = 12300;
    s.audio_feed.calls = 50;
    s.audio_feed.slow_calls = 0;
    s.audio_feed.last_us = -1;
    s.audio_feed.max_us = 4000;
    s.video_onframe.calls = 100;
    s.video_onframe.slow_calls = 2;
    s.video_onframe.last_us = 1500;
    s.video_onframe.max_us = 12300;
    s.h264_inspect.calls = 100;
    s.h264_inspect.slow_calls = 0;
    s.h264_inspect.last_us = 250;
    s.h264_inspect.max_us = 2100;
    s.audio_onframe.calls = 50;
    s.audio_onframe.slow_calls = 1;
    s.audio_onframe.last_us = 6000;
    s.audio_onframe.max_us = 15000;
    s.audio_buffer_query.calls = 50;
    s.audio_buffer_query.slow_calls = 0;
    s.audio_buffer_query.last_us = 200;
    s.audio_buffer_query.max_us = 1100;
    StreamDebugInterval iv;
    iv.window_ms = 1000;
    iv.fps_tenths = 599;
    iv.kbps = 12345;
    const std::string line = format_stream_debug_stats(s, iv);
    CHECK(line.find("stream win=1000ms fps=59.9 kbit=12345 cap=15000 frames=100 key=3 audio=50") !=
          std::string::npos);
    CHECK(line.find("| input=v2 meta=1 reg=2 built=10 sent=12 acked=11 retx=2") != std::string::npos);
    CHECK(line.find("s2s=12/68ms sp=1 ack=45/260ms asp=2 pend=89ms") != std::string::npos);
    CHECK(line.find("| rtp hold=6 rec=2 wait=1 nackx=1 mem=1 overdue=1 max=150ms last=120ms") !=
          std::string::npos);
    CHECK(line.find("pkt=500 missing=4 recovered=2 lost=2 nack=7 pli=1 q=1/2") != std::string::npos);
    CHECK(line.find("| rtpwin maxgap=235ms p95=42ms jitter=3ms loss=33pm") != std::string::npos);
    CHECK(line.find("feed video calls=100 slow=2 last=1/max=12ms") != std::string::npos);
    CHECK(line.find("audio calls=50 slow=0 last=-/max=4ms") != std::string::npos);
    CHECK(line.find("| timing video_onframe calls=100 slow=2 last=1/max=12ms "
                    "h264_inspect calls=100 slow=0 last=0/max=2ms "
                    "audio_onframe calls=50 slow=1 last=6/max=15ms "
                    "audio_buf calls=50 slow=0 last=0/max=1ms") != std::string::npos);
    CHECK(line.find('\n') == std::string::npos);
    CHECK(line.size() < 1024u);

    StreamStats empty;
    const std::string blank = format_stream_debug_stats(empty, StreamDebugInterval{});
    CHECK(blank.find("input=legacy") != std::string::npos);
    CHECK(blank.find("s2s=-/0ms sp=0 ack=-/0ms asp=0 pend=-") != std::string::npos);
    CHECK(blank.find("| rtpwin maxgap=0ms p95=0ms jitter=0ms loss=0pm") != std::string::npos);
    CHECK(blank.find("feed video calls=0 slow=0 last=-/max=0ms audio calls=0 slow=0 last=-/max=0ms") !=
          std::string::npos);
    CHECK(blank.find("| timing video_onframe calls=0 slow=0 last=-/max=0ms "
                     "h264_inspect calls=0 slow=0 last=-/max=0ms "
                     "audio_onframe calls=0 slow=0 last=-/max=0ms "
                     "audio_buf calls=0 slow=0 last=-/max=0ms") != std::string::npos);
}

int main() {
    test_estimator();
    test_stream_pause_control();
    test_recovery_timing();
    test_network_policy();
    test_hud_format();
    test_stream_debug_format();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
