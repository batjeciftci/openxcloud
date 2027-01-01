// Falsifying deterministic host unit tests for pure C++17 AudioJitterPolicy:
//  - Floor/ceiling clamping invariants ([20, 100] floor; min(140, max(floor, floor + 60)) ceiling)
//  - Clean LAN convergence & stability at user floor (20 ms / 40 ms) with < 4 ms jitter
//  - Wi-Fi jitter burst fast ramp-up (within 1-2 updates) and strict ceiling bound
//  - Sequence-loss burst bump and slow asymmetric hysteresis decay back to floor without thrashing
//  - RTP 32-bit timestamp wraparound, 16-bit sequence wraparound, duplicate/out-of-order packets
//  - > 500 ms silence discontinuity resync without polluting jitter or falsely decaying
//  - Explicit reset() on pause/resume and runtime set_floor_ms() changes
#include <cstdint>
#include <cstdio>

#include "audio_jitter_policy.hpp"

using namespace xs;

namespace {

int g_checks = 0;
int g_fail = 0;

#define CHECK(cond)                                                                     \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(cond)) {                                                                  \
            ++g_fail;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                               \
    } while (0)

#define CHECK_EQ(a, b)                                                                  \
    do {                                                                                \
        ++g_checks;                                                                     \
        auto _a = (a);                                                                  \
        auto _b = (b);                                                                  \
        if (!(_a == _b)) {                                                              \
            ++g_fail;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__,     \
                         __LINE__, #a, #b, static_cast<long long>(_a),                  \
                         static_cast<long long>(_b));                                   \
        }                                                                               \
    } while (0)

constexpr int64_t kFrameUs = 20000;       // 20 ms Opus packet
constexpr uint32_t kFrameTicks = 960u;    // 20 ms at 48 kHz

void test_bounds_and_clamping() {
    {
        AudioJitterPolicy p(5);
        CHECK_EQ(p.floor_ms(), 20);
        CHECK_EQ(p.ceil_ms(), 80);
        CHECK_EQ(p.effective_target_ms(), 20);
    }
    {
        AudioJitterPolicy p(20);
        CHECK_EQ(p.floor_ms(), 20);
        CHECK_EQ(p.ceil_ms(), 80);
        CHECK_EQ(p.effective_target_ms(), 20);
    }
    {
        AudioJitterPolicy p(40);
        CHECK_EQ(p.floor_ms(), 40);
        CHECK_EQ(p.ceil_ms(), 100);
        CHECK_EQ(p.effective_target_ms(), 40);
    }
    {
        AudioJitterPolicy p(80);
        CHECK_EQ(p.floor_ms(), 80);
        CHECK_EQ(p.ceil_ms(), 140);
        CHECK_EQ(p.effective_target_ms(), 80);
    }
    {
        AudioJitterPolicy p(100);
        CHECK_EQ(p.floor_ms(), 100);
        CHECK_EQ(p.ceil_ms(), 140);
        CHECK_EQ(p.effective_target_ms(), 100);
    }
    {
        AudioJitterPolicy p(250);
        CHECK_EQ(p.floor_ms(), 100);
        CHECK_EQ(p.ceil_ms(), 140);
        CHECK_EQ(p.effective_target_ms(), 100);
    }
}

void test_clean_lan_stays_at_floor_20_and_40() {
    for (int floor_ms : {20, 40}) {
        AudioJitterPolicy p(floor_ms);
        int64_t t_us = 1000000;
        uint32_t ts = 48000;
        uint16_t seq = 1000;
        int changes = 0;

        // 10 seconds of wired-LAN traffic with alternating +/- 1.5 ms arrival jitter (|D| = 3 ms < 4 ms).
        for (int i = 0; i < 500; ++i) {
            const int64_t jitter_offset_us = (i % 2 == 0) ? 0 : 1500;
            const auto u = p.on_packet(t_us + jitter_offset_us, ts, seq);
            if (u.target_changed) ++changes;
            CHECK_EQ(u.effective_target_ms, floor_ms);
            CHECK_EQ(u.lost_packets, 0);
            t_us += kFrameUs;
            ts += kFrameTicks;
            ++seq;
        }
        CHECK_EQ(changes, 0);
        CHECK(p.jitter_ms() < 4.0);
        CHECK_EQ(p.effective_target_ms(), floor_ms);
    }
}

void test_wifi_jitter_burst_fast_attack_and_bounded_ceiling() {
    AudioJitterPolicy p(40);
    CHECK_EQ(p.ceil_ms(), 100);

    int64_t t_us = 1000000;
    uint32_t ts = 0;
    uint16_t seq = 1;

    // Warm up 10 clean packets.
    for (int i = 0; i < 10; ++i) {
        const auto u = p.on_packet(t_us, ts, seq);
        CHECK_EQ(u.effective_target_ms, 40);
        t_us += kFrameUs;
        ts += kFrameTicks;
        ++seq;
    }

    // Sudden 35 ms Wi-Fi arrival spike: must expand rapidly on the very first update!
    t_us += 35000;
    const auto u1 = p.on_packet(t_us, ts, seq);
    CHECK(u1.target_changed);
    CHECK(u1.effective_target_ms >= 60);
    CHECK(u1.effective_target_ms <= p.ceil_ms());
    CHECK_EQ((u1.effective_target_ms - p.floor_ms()) % 5, 0);
    ts += kFrameTicks;
    ++seq;

    // Second severe 45 ms spike: must expand further within 2 updates, never exceeding ceil_ms (100).
    t_us += kFrameUs + 45000;
    const auto u2 = p.on_packet(t_us, ts, seq);
    CHECK(u2.effective_target_ms > u1.effective_target_ms);
    CHECK(u2.effective_target_ms <= p.ceil_ms());
    CHECK_EQ((u2.effective_target_ms - p.floor_ms()) % 5, 0);
    ts += kFrameTicks;
    ++seq;

    // Extreme sustained 120 ms spikes: strictly bounded at ceil_ms = 100 ms.
    for (int i = 0; i < 20; ++i) {
        t_us += kFrameUs + ((i % 2 == 0) ? 120000 : -15000);
        const auto u = p.on_packet(t_us, ts, seq);
        CHECK(u.effective_target_ms >= p.floor_ms());
        CHECK(u.effective_target_ms <= p.ceil_ms());
        ts += kFrameTicks;
        ++seq;
    }
    CHECK_EQ(p.effective_target_ms(), 100);
}

void test_loss_burst_bump_and_slow_hysteresis_decay_without_thrashing() {
    AudioJitterPolicy p(20);
    int64_t t_us = 2000000;
    uint32_t ts = 96000;
    uint16_t seq = 50;

    // Clean baseline.
    for (int i = 0; i < 10; ++i) {
        (void)p.on_packet(t_us, ts, seq);
        t_us += kFrameUs;
        ts += kFrameTicks;
        ++seq;
    }
    CHECK_EQ(p.effective_target_ms(), 20);

    // 3-packet loss burst (seq jumps +4, 60 ms elapsed on wire so 0 jitter, pure sequence gap).
    seq = static_cast<uint16_t>(seq + 3);
    ts += 3u * kFrameTicks;
    t_us += 3 * kFrameUs;
    const auto loss_u = p.on_packet(t_us, ts, seq);
    CHECK_EQ(loss_u.lost_packets, 3);
    CHECK(loss_u.target_changed);
    CHECK_EQ(loss_u.effective_target_ms, 50);  // 20 ms floor + 30 ms loss bump
    t_us += kFrameUs;
    ts += kFrameTicks;
    ++seq;

    // 2.5 seconds of clean traffic must NOT step down yet (asymmetric hysteresis >= 3.5 s).
    for (int i = 0; i < 125; ++i) {
        const auto u = p.on_packet(t_us, ts, seq);
        CHECK_EQ(u.effective_target_ms, 50);
        t_us += kFrameUs;
        ts += kFrameTicks;
        ++seq;
    }

    // Continue clean traffic for 30 seconds: must decay strictly in 5 ms monotonic steps to 20 ms.
    int prev = p.effective_target_ms();
    int downward_steps = 0;
    int upward_bounces = 0;
    for (int i = 0; i < 1500; ++i) {
        const auto u = p.on_packet(t_us, ts, seq);
        if (u.effective_target_ms < prev) {
            CHECK_EQ(prev - u.effective_target_ms, 5);
            ++downward_steps;
        } else if (u.effective_target_ms > prev) {
            ++upward_bounces;
        }
        prev = u.effective_target_ms;
        t_us += kFrameUs;
        ts += kFrameTicks;
        ++seq;
    }
    CHECK_EQ(upward_bounces, 0);
    CHECK_EQ(downward_steps, 6);  // 50 -> 45 -> 40 -> 35 -> 30 -> 25 -> 20
    CHECK_EQ(p.effective_target_ms(), 20);

    // Boundary oscillation test: steady ~6.5 ms jitter sits right on the +5/+10 ms quantization
    // boundary (2 * (6.5 - 4.0) = 5.0 ms). Once settled, target must NEVER oscillate/thrash.
    int64_t base_t = t_us;
    for (int i = 0; i < 200; ++i) {
        // Alternating +/- 3.3 ms arrival deviation -> |D| = 6.6 ms.
        const int64_t offset = (i % 2 == 0) ? 0 : 6600;
        (void)p.on_packet(base_t + offset, ts, seq);
        base_t += kFrameUs;
        ts += kFrameTicks;
        ++seq;
    }
    const int settled = p.effective_target_ms();
    CHECK(settled >= 25 && settled <= 35);
    int thrash_transitions = 0;
    for (int i = 0; i < 500; ++i) {
        // Slight jitter wobble around boundary (6.3 ms .. 6.7 ms) for 10 s.
        const int64_t offset = (i % 2 == 0) ? 0 : ((i % 4 == 1) ? 6300 : 6700);
        const auto u = p.on_packet(base_t + offset, ts, seq);
        if (u.target_changed) ++thrash_transitions;
        base_t += kFrameUs;
        ts += kFrameTicks;
        ++seq;
    }
    CHECK_EQ(thrash_transitions, 0);
}

void test_wraparound_duplicates_reordering_and_discontinuity() {
    AudioJitterPolicy p(40);

    // Start right below both 32-bit RTP timestamp wraparound AND 16-bit sequence wraparound!
    int64_t t_us = 5000000;
    uint32_t ts = 0xFFFFFC40u;  // 0x100000000 - 960 -> next packet wraps to exact 0
    uint16_t seq = 65534u;

    for (int i = 0; i < 6; ++i) {
        const auto u = p.on_packet(t_us, ts, seq);
        CHECK(!u.discontinuity_reset);
        CHECK(!u.duplicate_or_reordered);
        CHECK_EQ(u.lost_packets, 0);
        CHECK_EQ(u.effective_target_ms, 40);
        t_us += kFrameUs;
        ts += kFrameTicks;
        ++seq;
    }
    CHECK(p.jitter_ms() < 0.01);

    // Duplicate of previous packet (seq - 1): ignored without jitter/loss pollution.
    const uint16_t prev_seq = static_cast<uint16_t>(seq - 1u);
    const uint32_t prev_ts = ts - kFrameTicks;
    const auto dup = p.on_packet(t_us + 5000, prev_ts, prev_seq);
    CHECK(dup.duplicate_or_reordered);
    CHECK_EQ(dup.lost_packets, 0);
    CHECK_EQ(dup.effective_target_ms, 40);
    CHECK(p.jitter_ms() < 0.01);

    // Out-of-order late packet (3 behind max_seq_): ignored without regressing max_seq_ or
    // inflating jitter.
    const auto ooo =
        p.on_packet(t_us + 6000, prev_ts - 3u * kFrameTicks, static_cast<uint16_t>(prev_seq - 3u));
    CHECK(ooo.duplicate_or_reordered);
    CHECK_EQ(ooo.lost_packets, 0);
    CHECK(p.jitter_ms() < 0.01);

    // Non-monotonic arrival clock regression: safely ignored.
    const auto back_clock = p.on_packet(t_us - 100000, ts, seq);
    CHECK(back_clock.duplicate_or_reordered);
    CHECK(p.jitter_ms() < 0.01);

    // Next normal in-order packet still sees zero loss and zero jitter!
    const auto after_ooo = p.on_packet(t_us, ts, seq);
    CHECK(!after_ooo.duplicate_or_reordered);
    CHECK_EQ(after_ooo.lost_packets, 0);
    CHECK_EQ(after_ooo.effective_target_ms, 40);
    CHECK(p.jitter_ms() < 0.01);
    t_us += kFrameUs;
    ts += kFrameTicks;
    ++seq;

    // > 500 ms silence discontinuity (e.g., 1.2 s DTX silence gap): resyncs baseline cleanly
    // without polluting jitter or expanding target.
    t_us += 1200000;
    ts += 1200u * 48u;
    const auto silence = p.on_packet(t_us, ts, seq);
    CHECK(silence.discontinuity_reset);
    CHECK_EQ(silence.lost_packets, 0);
    CHECK_EQ(silence.effective_target_ms, 40);
    CHECK(p.jitter_ms() < 0.01);
    t_us += kFrameUs;
    ts += kFrameTicks;
    ++seq;

    // Pure RTP timestamp jump (> 500 ms) with normal 20 ms arrival: resyncs without jitter spike.
    ts += 48000u;  // +1000 ms RTP jump
    const auto ts_jump = p.on_packet(t_us, ts, seq);
    CHECK(ts_jump.discontinuity_reset);
    CHECK_EQ(ts_jump.effective_target_ms, 40);
    CHECK(p.jitter_ms() < 0.01);
    t_us += kFrameUs;
    ts += kFrameTicks;
    ++seq;

    // Normal packet after discontinuity stays clean.
    const auto post_disc = p.on_packet(t_us, ts, seq);
    CHECK(!post_disc.discontinuity_reset);
    CHECK_EQ(post_disc.effective_target_ms, 40);
    CHECK(p.jitter_ms() < 0.01);
}

void test_reset_and_runtime_set_floor_ms() {
    AudioJitterPolicy p(40);
    int64_t t_us = 1000000;
    uint32_t ts = 0;
    uint16_t seq = 1;

    (void)p.on_packet(t_us, ts, seq);
    // Spike with 3 lost packets -> +30 ms headroom (40 -> 70 ms).
    t_us += 4 * kFrameUs;
    ts += 4u * kFrameTicks;
    seq = static_cast<uint16_t>(seq + 4u);
    const auto u = p.on_packet(t_us, ts, seq);
    CHECK_EQ(u.effective_target_ms, 70);

    // Runtime floor raise 40 -> 80 preserves active +30 ms headroom -> 110 ms (ceil 140).
    CHECK(p.set_floor_ms(80));
    CHECK_EQ(p.floor_ms(), 80);
    CHECK_EQ(p.ceil_ms(), 140);
    CHECK_EQ(p.effective_target_ms(), 110);

    // Runtime floor raise 80 -> 100 clamps active headroom against ceil 140 -> 130 ms.
    CHECK(p.set_floor_ms(100));
    CHECK_EQ(p.floor_ms(), 100);
    CHECK_EQ(p.ceil_ms(), 140);
    CHECK_EQ(p.effective_target_ms(), 130);

    // Runtime floor lower 100 -> 20 preserves +30 ms headroom -> 50 ms (strictly <= new ceil 80).
    CHECK(p.set_floor_ms(20));
    CHECK_EQ(p.floor_ms(), 20);
    CHECK_EQ(p.ceil_ms(), 80);
    CHECK_EQ(p.effective_target_ms(), 50);

    // Same floor returns false (no change).
    CHECK(!p.set_floor_ms(20));

    // Pause/resume reset clears jitter/loss/baseline and restores floor_ms (20 ms) cleanly.
    p.reset();
    CHECK(!p.initialized());
    CHECK_EQ(p.floor_ms(), 20);
    CHECK_EQ(p.ceil_ms(), 80);
    CHECK_EQ(p.effective_target_ms(), 20);
    CHECK(p.jitter_ms() == 0.0);
    CHECK(p.loss_headroom_ms() == 0.0);

    // Post-reset packet with huge jump in seq/ts starts fresh baseline with zero bogus loss/jitter.
    const auto resumed = p.on_packet(t_us + 9000000, ts + 999999u, static_cast<uint16_t>(seq + 500u));
    CHECK(p.initialized());
    CHECK_EQ(resumed.lost_packets, 0);
    CHECK_EQ(resumed.effective_target_ms, 20);
    CHECK(p.jitter_ms() == 0.0);
}

void test_floor_boundary_hysteresis_around_4ms() {
    AudioJitterPolicy p(40);
    int64_t base_t = 1000000;
    uint32_t ts = 48000;
    uint16_t seq = 1;

    // Push jitter just over the 4.0 ms clean threshold so target steps up to floor + 5 (45 ms).
    for (int i = 0; i < 60; ++i) {
        const int64_t offset = (i % 2 == 0) ? 0 : 4150;
        (void)p.on_packet(base_t + offset, ts, seq);
        base_t += kFrameUs;
        ts += kFrameTicks;
        ++seq;
    }
    CHECK_EQ(p.effective_target_ms(), 45);

    // Hover around 3.9-4.1 ms jitter across multiple 4-second windows (> kDecayHoldUs = 3.5 s):
    // without downward hysteresis below 4.0 ms, this would oscillate 45 -> 40 -> 45 every 3.5 s.
    int boundary_transitions = 0;
    for (int cycle = 0; cycle < 3; ++cycle) {
        // 4 seconds (200 packets) at 3.9 ms jitter.
        for (int i = 0; i < 200; ++i) {
            const int64_t offset = (i % 2 == 0) ? 0 : 3900;
            const auto u = p.on_packet(base_t + offset, ts, seq);
            if (u.target_changed) ++boundary_transitions;
            CHECK_EQ(u.effective_target_ms, 45);
            base_t += kFrameUs;
            ts += kFrameTicks;
            ++seq;
        }
        // Brief 4.1 ms wobble.
        for (int i = 0; i < 20; ++i) {
            const int64_t offset = (i % 2 == 0) ? 0 : 4100;
            const auto u = p.on_packet(base_t + offset, ts, seq);
            if (u.target_changed) ++boundary_transitions;
            CHECK_EQ(u.effective_target_ms, 45);
            base_t += kFrameUs;
            ts += kFrameTicks;
            ++seq;
        }
    }
    CHECK_EQ(boundary_transitions, 0);

    // Once jitter genuinely drops below the 3.0 ms floor-decay threshold (e.g. 2.5 ms) for > 3.5 s,
    // target must step cleanly back down to floor_ms (40 ms).
    for (int i = 0; i < 250; ++i) {
        const int64_t offset = (i % 2 == 0) ? 0 : 2500;
        (void)p.on_packet(base_t + offset, ts, seq);
        base_t += kFrameUs;
        ts += kFrameTicks;
        ++seq;
    }
    CHECK_EQ(p.effective_target_ms(), 40);
}

}  // namespace

int main() {
    test_bounds_and_clamping();
    test_clean_lan_stays_at_floor_20_and_40();
    test_wifi_jitter_burst_fast_attack_and_bounded_ceiling();
    test_loss_burst_bump_and_slow_hysteresis_decay_without_thrashing();
    test_wraparound_duplicates_reordering_and_discontinuity();
    test_reset_and_runtime_set_floor_ms();
    test_floor_boundary_hysteresis_around_4ms();
    std::printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
