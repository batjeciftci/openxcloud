// Deterministic host tests for the pure C++17 BitrateController (Balanced / Performance / Quality).
// Verifies Wi-Fi burst reaction, smooth AIMD recovery without oscillation, floor clamping,
// cooldown anti-collapse, rolling baseline RTT adaptation, REMB hysteresis and NACK hold timing.
#include <cstdio>
#include <vector>

#include "application/bitrate_controller.hpp"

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

static BitrateSample make_sample(int64_t now_ms, int rtt_ms, double loss_pct, uint32_t packets,
                                 uint32_t lost, uint32_t nacks, unsigned received_kbps,
                                 unsigned ceiling_kbps = 10000) {
    BitrateSample s;
    s.now_ms = now_ms;
    s.rtt_ms = rtt_ms;
    s.packet_loss_pct = loss_pct;
    s.packets = packets;
    s.lost = lost;
    s.nacks = nacks;
    s.received_kbps = received_kbps;
    s.ceiling_kbps = ceiling_kbps;
    return s;
}

static void test_wifi_burst_simulation_all_modes() {
    BitrateController balanced(AdaptiveBitrateMode::Balanced, 10000);
    BitrateController perf(AdaptiveBitrateMode::Performance, 10000);
    BitrateController quality(AdaptiveBitrateMode::Quality, 10000);

    int bal_emits = 0, perf_emits = 0, qual_emits = 0;
    unsigned bal_first_drop = 0, perf_first_drop = 0;
    unsigned bal_trough = 10000, perf_trough = 10000;
    int64_t bal_recovered_ms = -1, perf_recovered_ms = -1;

    // Phase 1 (0..4000 ms): steady 10 Mbit/s stream, 20 ms RTT, 0% loss.
    for (int64_t t = 0; t <= 4000; t += 500) {
        const auto s = make_sample(t, 20, 0.0, 400, 0, 0, 10000);
        const auto db = balanced.update(s);
        const auto dp = perf.update(s);
        const auto dq = quality.update(s);
        CHECK_EQ(db.target_kbps, 10000u);
        CHECK_EQ(dp.target_kbps, 10000u);
        CHECK_EQ(dq.target_kbps, 10000u);
        CHECK(!db.should_emit);
        CHECK(!dp.should_emit);
        CHECK(!dq.should_emit);
    }

    // Phase 2 (4500..6500 ms): sudden Wi-Fi burst (+80 ms RTT spike -> 100 ms, 5% loss, NACK burst).
    for (int64_t t = 4500; t <= 6500; t += 500) {
        const auto s = make_sample(t, 100, 5.0, 380, 20, 18, 10000);
        const auto db = balanced.update(s);
        const auto dp = perf.update(s);
        const auto dq = quality.update(s);
        if (db.should_emit) ++bal_emits;
        if (dp.should_emit) ++perf_emits;
        if (dq.should_emit) ++qual_emits;
        if (t == 4500) {
            CHECK(db.should_emit);
            CHECK(dp.should_emit);
            CHECK(db.action == BitrateAction::Decrease);
            CHECK(dp.action == BitrateAction::Decrease);
            bal_first_drop = db.target_kbps;
            perf_first_drop = dp.target_kbps;
            CHECK(perf_first_drop < bal_first_drop);
        }
        if (db.target_kbps < bal_trough) bal_trough = db.target_kbps;
        if (dp.target_kbps < perf_trough) perf_trough = dp.target_kbps;
        CHECK_EQ(dq.target_kbps, 10000u);
        CHECK(!dq.should_emit);
        // Baseline RTT must remain immune to burst with loss.
        CHECK_EQ(db.baseline_rtt_ms, 20);
        CHECK_EQ(dp.baseline_rtt_ms, 20);
    }

    CHECK(bal_trough < 10000u);
    CHECK(perf_trough < bal_trough);
    CHECK(perf_trough >= 2000u);
    CHECK(bal_trough >= 2500u);

    // Phase 3 (7000..30000 ms): burst ends (20 ms RTT, 0% loss); verify monotonic recovery with zero oscillation.
    unsigned prev_bal = balanced.target_kbps();
    unsigned prev_perf = perf.target_kbps();
    for (int64_t t = 7000; t <= 30000; t += 500) {
        const auto s = make_sample(t, 20, 0.0, 400, 0, 0, prev_bal);
        const auto db = balanced.update(s);
        const auto dp = perf.update(s);
        const auto dq = quality.update(s);
        CHECK(db.target_kbps >= prev_bal);
        CHECK(dp.target_kbps >= prev_perf);
        CHECK(db.target_kbps <= 10000u);
        CHECK(dp.target_kbps <= 10000u);
        CHECK_EQ(dq.target_kbps, 10000u);
        // Balanced must hold steady during its 2.5 s clean hold (7000..9000 ms).
        if (t <= 9000) CHECK_EQ(db.target_kbps, bal_trough);
        // Performance must hold steady during its 3.5 s clean hold (7000..10000 ms).
        if (t <= 10000) CHECK_EQ(dp.target_kbps, perf_trough);
        if (db.target_kbps == 10000u && bal_recovered_ms < 0) bal_recovered_ms = t - 7000;
        if (dp.target_kbps == 10000u && perf_recovered_ms < 0) perf_recovered_ms = t - 7000;
        if (db.should_emit) ++bal_emits;
        if (dp.should_emit) ++perf_emits;
        if (dq.should_emit) ++qual_emits;
        prev_bal = db.target_kbps;
        prev_perf = dp.target_kbps;
    }

    CHECK_EQ(balanced.target_kbps(), 10000u);
    CHECK_EQ(perf.target_kbps(), 10000u);
    CHECK_EQ(quality.target_kbps(), 10000u);
    CHECK_EQ(qual_emits, 0);
    CHECK(bal_recovered_ms > 2500 && bal_recovered_ms < 12000);
    CHECK(perf_recovered_ms > bal_recovered_ms);

    // Post-recovery stability: zero further emissions once back at ceiling.
    for (int64_t t = 30500; t <= 35000; t += 500) {
        const auto s = make_sample(t, 20, 0.0, 400, 0, 0, 10000);
        CHECK(!balanced.update(s).should_emit);
        CHECK(!perf.update(s).should_emit);
    }

    printf("sim(10M -> +80ms/5%% burst): balanced first=%u trough=%u recover=%lldms emits=%d | "
           "perf first=%u trough=%u recover=%lldms emits=%d | quality=%u emits=%d\n",
           bal_first_drop, bal_trough, static_cast<long long>(bal_recovered_ms), bal_emits,
           perf_first_drop, perf_trough, static_cast<long long>(perf_recovered_ms), perf_emits,
           quality.target_kbps(), qual_emits);
}

static void test_cooldown_anti_collapse() {
    BitrateController balanced(AdaptiveBitrateMode::Balanced, 15000);
    BitrateController perf(AdaptiveBitrateMode::Performance, 15000);

    // Establish baseline RTT = 15 ms.
    (void)balanced.update(make_sample(0, 15, 0.0, 300, 0, 0, 15000, 15000));
    (void)perf.update(make_sample(0, 15, 0.0, 300, 0, 0, 15000, 15000));

    // Rapid burst samples 200 ms apart.
    const auto b1 = balanced.update(make_sample(1000, 100, 5.0, 300, 15, 10, 15000, 15000));
    const auto p1 = perf.update(make_sample(1000, 100, 5.0, 300, 15, 10, 15000, 15000));
    CHECK_EQ(b1.target_kbps, 10800u);  // 15000 * 0.72
    CHECK_EQ(p1.target_kbps, 9750u);   // 15000 * 0.65
    CHECK(b1.should_emit && p1.should_emit);

    // +200 ms: within both 600 ms (Balanced) and 350 ms (Performance) cooldowns -> no double-halving!
    const auto b2 = balanced.update(make_sample(1200, 100, 5.0, 300, 15, 10, 10800, 15000));
    const auto p2 = perf.update(make_sample(1200, 100, 5.0, 300, 15, 10, 9750, 15000));
    CHECK_EQ(b2.target_kbps, 10800u);
    CHECK_EQ(p2.target_kbps, 9750u);
    CHECK(!b2.should_emit && !p2.should_emit);

    // +400 ms from first drop: past Performance cooldown (350 ms), still inside Balanced cooldown (600 ms).
    const auto b3 = balanced.update(make_sample(1400, 100, 5.0, 300, 15, 10, 10800, 15000));
    const auto p3 = perf.update(make_sample(1400, 100, 5.0, 300, 15, 10, 9750, 15000));
    CHECK_EQ(b3.target_kbps, 10800u);
    CHECK(!b3.should_emit);
    CHECK(p3.target_kbps < 9750u);
    CHECK(p3.should_emit);

    // +600 ms from first drop: Balanced cooldown expires and reacts cleanly.
    const auto b4 = balanced.update(make_sample(1600, 100, 5.0, 300, 15, 10, 10800, 15000));
    CHECK(b4.target_kbps < 10800u);
    CHECK(b4.should_emit);
}

static void test_floor_clamping_and_low_manual_cap() {
    BitrateController balanced(AdaptiveBitrateMode::Balanced, 10000);
    BitrateController perf(AdaptiveBitrateMode::Performance, 10000);
    (void)balanced.update(make_sample(0, 20, 0.0, 300, 0, 0, 10000));
    (void)perf.update(make_sample(0, 20, 0.0, 300, 0, 0, 10000));

    // Hammer with severe loss for 20 s.
    for (int64_t t = 1000; t <= 20000; t += 1000) {
        const auto s = make_sample(t, 150, 10.0, 200, 25, 20, 0);
        (void)balanced.update(s);
        (void)perf.update(s);
    }
    CHECK_EQ(balanced.target_kbps(), 2500u);
    CHECK_EQ(perf.target_kbps(), 2000u);

    // Once at floor, repeated bursts must not spam identical REMB packets.
    const auto b_at_floor = balanced.update(make_sample(21000, 150, 10.0, 200, 25, 20, 0));
    const auto p_at_floor = perf.update(make_sample(21000, 150, 10.0, 200, 25, 20, 0));
    CHECK(!b_at_floor.should_emit);
    CHECK(!p_at_floor.should_emit);

    // Low manual cap below default floor (e.g. 1000 kbps) is never raised by the floor.
    BitrateController low_cap(AdaptiveBitrateMode::Balanced, 1000);
    CHECK_EQ(low_cap.floor_kbps(), 1000u);
    (void)low_cap.update(make_sample(0, 20, 0.0, 100, 0, 0, 1000, 1000));
    const auto d = low_cap.update(make_sample(1000, 120, 8.0, 100, 10, 8, 1000, 1000));
    CHECK_EQ(d.target_kbps, 1000u);
    CHECK(!d.should_emit);
}

static void test_rtt_triggers_nack_and_gap() {
    BitrateController balanced(AdaptiveBitrateMode::Balanced, 15000);
    BitrateController perf(AdaptiveBitrateMode::Performance, 15000);
    (void)balanced.update(make_sample(0, 20, 0.0, 400, 0, 0, 15000, 15000));
    (void)perf.update(make_sample(0, 20, 0.0, 400, 0, 0, 15000, 15000));

    // +25 ms RTT inflation (45 ms): triggers Performance immediately, NOT Balanced.
    const auto b_mod = balanced.update(make_sample(1000, 45, 0.0, 400, 0, 0, 15000, 15000));
    const auto p_mod = perf.update(make_sample(1000, 45, 0.0, 400, 0, 0, 15000, 15000));
    CHECK_EQ(b_mod.target_kbps, 15000u);
    CHECK(!b_mod.congested);
    CHECK(p_mod.congested);
    CHECK(p_mod.target_kbps < 15000u);

    // +40 ms RTT inflation (60 ms): Balanced tolerates 1 transient sample, drops on 2nd sustained sample.
    const auto b_s1 = balanced.update(make_sample(2000, 60, 0.0, 400, 0, 0, 15000, 15000));
    CHECK(!b_s1.congested);
    CHECK_EQ(b_s1.target_kbps, 15000u);
    const auto b_s2 = balanced.update(make_sample(3000, 60, 0.0, 400, 0, 0, 15000, 15000));
    CHECK(b_s2.congested);
    CHECK(b_s2.target_kbps < 15000u);

    // NACK burst without permanent drops (recovered via RTX, still indicates Wi-Fi burst).
    BitrateController nack_ctrl(AdaptiveBitrateMode::Balanced, 15000);
    (void)nack_ctrl.update(make_sample(0, 20, -1.0, 300, 0, 0, 15000, 15000));
    // Single stray NACK (1 / 300 = 0.33%) must NOT trigger congestion.
    const auto n_ok = nack_ctrl.update(make_sample(1000, 20, -1.0, 300, 0, 1, 15000, 15000));
    CHECK(!n_ok.congested);
    // Burst of 10 NACKs / 300 packets (3.3%) triggers congestion.
    const auto n_bad = nack_ctrl.update(make_sample(2000, 20, -1.0, 300, 0, 10, 15000, 15000));
    CHECK(n_bad.congested);
    CHECK(n_bad.target_kbps < 15000u);

    // Delivery gap stall (max_gap_ms >= 120) triggers Balanced even with 0 loss and stable RTT.
    BitrateController gap_ctrl(AdaptiveBitrateMode::Balanced, 15000);
    (void)gap_ctrl.update(make_sample(0, 20, -1.0, 300, 0, 0, 15000, 15000));
    auto gap_s = make_sample(1000, 20, -1.0, 300, 0, 0, 15000, 15000);
    gap_s.max_gap_ms = 140;
    const auto g_bad = gap_ctrl.update(gap_s);
    CHECK(g_bad.congested);
    CHECK(g_bad.target_kbps < 15000u);
}

static void test_baseline_rtt_route_change_adaptation() {
    BitrateController ctrl(AdaptiveBitrateMode::Balanced, 15000);
    // Establish initial baseline of 20 ms for 4 s.
    for (int64_t t = 0; t <= 4000; t += 1000) {
        (void)ctrl.update(make_sample(t, 20, 0.0, 400, 0, 0, 15000, 15000));
    }
    CHECK_EQ(ctrl.baseline_rtt_ms(), 20);

    // Permanent clean route shift to 65 ms (+45 ms) with 0% loss.
    // Initially triggers congestion, then clean 15 s epochs drift baseline upward and allow full recovery.
    for (int64_t t = 5000; t <= 75000; t += 1000) {
        (void)ctrl.update(make_sample(t, 65, 0.0, 400, 0, 0, ctrl.target_kbps(), 15000));
    }
    CHECK(ctrl.baseline_rtt_ms() >= 55);
    CHECK_EQ(ctrl.target_kbps(), 15000u);

    // Route improves to 15 ms -> baseline snaps down immediately.
    (void)ctrl.update(make_sample(76000, 15, 0.0, 400, 0, 0, 15000, 15000));
    CHECK_EQ(ctrl.baseline_rtt_ms(), 15);
}

static void test_ceilings_hysteresis_and_recovery_timing() {
    // Resolution-aware Auto ceilings.
    CHECK_EQ(resolve_bitrate_ceiling_kbps(AdaptiveBitrateMode::Balanced, 0, 1280, 720, false), 10000u);
    CHECK_EQ(resolve_bitrate_ceiling_kbps(AdaptiveBitrateMode::Balanced, 0, 1920, 1080, false), 15000u);
    CHECK_EQ(resolve_bitrate_ceiling_kbps(AdaptiveBitrateMode::Balanced, 0, 1920, 1080, true), 20000u);
    CHECK_EQ(resolve_bitrate_ceiling_kbps(AdaptiveBitrateMode::Balanced, 0, 2560, 1440, false), 30000u);
    CHECK_EQ(resolve_bitrate_ceiling_kbps(AdaptiveBitrateMode::Performance, 0, 1920, 1080, false), 15000u);
    // Quality + Auto preserves legacy no-artificial-cap behavior (0).
    CHECK_EQ(resolve_bitrate_ceiling_kbps(AdaptiveBitrateMode::Quality, 0, 1920, 1080, false), 0u);
    // Manual cap always wins across all modes.
    CHECK_EQ(resolve_bitrate_ceiling_kbps(AdaptiveBitrateMode::Quality, 15000, 1920, 1080, false), 15000u);
    CHECK_EQ(resolve_bitrate_ceiling_kbps(AdaptiveBitrateMode::Balanced, 8000, 2560, 1440, false), 8000u);

    // Quality + Auto returns 0 with zero emissions.
    BitrateController q_auto(AdaptiveBitrateMode::Quality, 0);
    const auto qa = q_auto.update(make_sample(1000, 100, 5.0, 200, 10, 5, 12000, 0));
    CHECK_EQ(qa.target_kbps, 0u);
    CHECK(!qa.should_emit);

    // Mid-session ceiling reduction (e.g. 1440p -> 1080p fallback).
    BitrateController fallback(AdaptiveBitrateMode::Balanced, 30000);
    fallback.set_ceiling_kbps(15000);
    CHECK_EQ(fallback.ceiling_kbps(), 15000u);
    CHECK_EQ(fallback.target_kbps(), 15000u);

    // REMB hysteresis (>= 250 kbps) on 250 ms Performance ticks (+125 kbps/tick).
    BitrateController hyst(AdaptiveBitrateMode::Performance, 10000);
    (void)hyst.update(make_sample(0, 20, 0.0, 200, 0, 0, 10000));
    const auto drop = hyst.update(make_sample(1000, 100, 5.0, 200, 10, 8, 10000));
    CHECK_EQ(drop.target_kbps, 6500u);
    CHECK(drop.should_emit);
    // Clean from t=2000; hold expires at t=5500.
    for (int64_t t = 2000; t <= 5500; t += 250) {
        const auto d = hyst.update(make_sample(t, 20, 0.0, 200, 0, 0, 6500));
        CHECK_EQ(d.target_kbps, 6500u);
        CHECK(!d.should_emit);
    }
    // t=5750: +125 kbps -> 6625 (< 250 delta) -> should NOT emit!
    const auto r1 = hyst.update(make_sample(5750, 20, 0.0, 200, 0, 0, 6500));
    CHECK_EQ(r1.target_kbps, 6625u);
    CHECK(!r1.should_emit);
    // t=6000: +125 kbps -> 6750 (== 250 delta) -> MUST emit!
    const auto r2 = hyst.update(make_sample(6000, 20, 0.0, 200, 0, 0, 6500));
    CHECK_EQ(r2.target_kbps, 6750u);
    CHECK(r2.should_emit);

    // Pause resets clean hold timer, and backward timestamp is safe.
    hyst.on_pause();
    const auto after_pause = hyst.update(make_sample(5000, 20, 0.0, 200, 0, 0, 6750));
    CHECK_EQ(after_pause.target_kbps, 6750u);
    CHECK(!after_pause.should_emit);

    // Mode-aware RTP recovery timing: Performance bounds NACK hold window tightly.
    const RecoveryTiming bal_rt = recovery_timing_for_mode(AdaptiveBitrateMode::Balanced, 60, 0, 10);
    const RecoveryTiming qual_rt = recovery_timing_for_mode(AdaptiveBitrateMode::Quality, 60, 0, 10);
    const RecoveryTiming perf_rt = recovery_timing_for_mode(AdaptiveBitrateMode::Performance, 60, 0, 10);
    CHECK_EQ(bal_rt.max_wait_ms, 135u);
    CHECK_EQ(qual_rt.max_wait_ms, 135u);
    CHECK_EQ(bal_rt.max_nacks, 10);
    CHECK_EQ(perf_rt.max_wait_ms, 80u);
    CHECK_EQ(perf_rt.max_nacks, 4);
    CHECK(perf_rt.nack_retry_ms <= 40u);
}

int main() {
    test_wifi_burst_simulation_all_modes();
    test_cooldown_anti_collapse();
    test_floor_clamping_and_low_manual_cap();
    test_rtt_triggers_nack_and_gap();
    test_baseline_rtt_route_change_adaptation();
    test_ceilings_hysteresis_and_recovery_timing();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
