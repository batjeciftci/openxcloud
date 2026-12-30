// Host unit & multi-threaded sanitizer tests for Android AAudio SPSC ring, real-time callback
// engine, burst latency tuner, and disconnect recovery policy.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

#include "adapters/android_audio_ring.hpp"

using xs::android::AAudioRecoveryPolicy;
using xs::android::AudioCallbackEngine;
using xs::android::AudioCallbackThresholds;
using xs::android::AudioPushResult;
using xs::android::BurstLatencyTuner;
using xs::android::SpscAudioRing;
using xs::android::audio_callback_thresholds;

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
            std::fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                               \
    } while (0)

std::vector<int16_t> make_const_stereo(size_t frames, int16_t left, int16_t right) {
    std::vector<int16_t> pcm(frames * 2u);
    for (size_t i = 0; i < frames; ++i) {
        pcm[i * 2u] = left;
        pcm[i * 2u + 1u] = right;
    }
    return pcm;
}

std::vector<int16_t> make_ramp_stereo(size_t frames, int16_t start) {
    std::vector<int16_t> pcm(frames * 2u);
    for (size_t i = 0; i < frames; ++i) {
        const auto v = static_cast<int16_t>(start + static_cast<int16_t>(i));
        pcm[i * 2u] = v;
        pcm[i * 2u + 1u] = static_cast<int16_t>(-v);
    }
    return pcm;
}

void test_spsc_wrap_around() {
    auto ring = std::make_unique<SpscAudioRing>();
    const uint32_t near_max = std::numeric_limits<uint32_t>::max() - 100u;
    ring->reset(near_max);

    CHECK_EQ(ring->producer_available(), 0u);
    CHECK_EQ(ring->consumer_available(), 0u);
    CHECK_EQ(ring->producer_free(), SpscAudioRing::kRingCapacityFrames);

    // Push 960 frames crossing UINT32_MAX -> 0 wrap boundary.
    const auto in = make_ramp_stereo(960, 100);
    CHECK_EQ(ring->push(in.data(), 960u), 960u);
    CHECK_EQ(ring->producer_available(), 960u);
    CHECK_EQ(ring->consumer_available(), 960u);
    CHECK_EQ(ring->producer_free(), SpscAudioRing::kRingCapacityFrames - 960u);

    // Pop in prime-sized bursts spanning the wrap point and verify bit-exact stereo frames.
    std::vector<int16_t> out(960u * 2u, 0);
    const uint32_t bursts[] = {137u, 251u, 572u};
    uint32_t off = 0;
    for (uint32_t b : bursts) {
        CHECK_EQ(ring->pop(out.data() + off * 2u, b), b);
        off += b;
    }
    CHECK_EQ(off, 960u);
    CHECK_EQ(ring->consumer_available(), 0u);
    for (size_t i = 0; i < in.size(); ++i) {
        CHECK_EQ(out[i], in[i]);
    }

    // Consumer-side trim across wrap boundary keeps the newest target_frames frames.
    ring->reset(near_max);
    const auto bulk = make_ramp_stereo(4000, 1);
    CHECK_EQ(ring->push(bulk.data(), 4000u), 4000u);
    ring->request_trim_to(960u);
    const uint32_t skipped = ring->consume_trim_request();
    CHECK_EQ(skipped, 3040u);
    CHECK_EQ(ring->consumer_available(), 960u);
    CHECK_EQ(ring->consume_trim_request(), 0u);

    std::vector<int16_t> tail(960u * 2u, 0);
    CHECK_EQ(ring->pop(tail.data(), 960u), 960u);
    for (size_t i = 0; i < 960u * 2u; ++i) {
        CHECK_EQ(tail[i], bulk[3040u * 2u + i]);
    }

    // Capacity saturation: never overwrites unread frames.
    ring->reset(near_max);
    const auto huge = make_const_stereo(SpscAudioRing::kRingCapacityFrames + 500u, 123, -456);
    CHECK_EQ(ring->push(huge.data(), SpscAudioRing::kRingCapacityFrames + 500u),
             SpscAudioRing::kRingCapacityFrames);
    CHECK_EQ(ring->producer_free(), 0u);
    CHECK_EQ(ring->push(huge.data(), 64u), 0u);
}

void test_prefill_drift_drop_and_trim() {
    for (int target_ms : {20, 40, 80, 100, 150, 200}) {
        const AudioCallbackThresholds th = audio_callback_thresholds(target_ms);
        CHECK(th.prefill_frames > 0u);
        CHECK(th.prefill_frames < th.drift_low_frames);
        CHECK(th.drift_low_frames < th.drift_high_frames);
        CHECK(th.drift_high_frames < th.drop_frames);
        CHECK(th.drop_frames < th.clear_backlog_frames);
        CHECK(th.clear_backlog_frames < SpscAudioRing::kRingCapacityFrames);
    }

    auto engine = std::make_unique<AudioCallbackEngine>();
    const auto pkt = make_const_stereo(960, 10000, -10000);
    std::vector<int16_t> out(240u * 2u, 777);

    // Before prefill (40 ms = 1920 frames), render_callback emits silence with 0 underruns.
    AudioPushResult r1 = engine->push_pcm(pkt.data(), 960, 40);
    CHECK_EQ(r1.frames_pushed, 960u);
    CHECK(!r1.prefill_ready);
    engine->render_callback(out.data(), 240);
    CHECK_EQ(engine->underrun_count(), 0u);
    for (int16_t s : out) CHECK_EQ(s, static_cast<int16_t>(0));

    // Second 20 ms packet reaches 1920 frames -> prefill armed.
    AudioPushResult r2 = engine->push_pcm(pkt.data(), 960, 40);
    CHECK(r2.prefill_ready);
    CHECK(engine->prefill_ready());

    // Push into drift-shedding band [60 ms, 120 ms] = [2880, 5760] frames for target_ms = 40.
    AudioPushResult r3 = engine->push_pcm(pkt.data(), 960, 40);  // 2880 frames
    CHECK(!r3.shed);
    AudioPushResult r4 = engine->push_pcm(pkt.data(), 960, 40);  // queued=2880 -> drift shed
    CHECK(r4.shed);
    CHECK(r4.frames_pushed >= 930u && r4.frames_pushed <= 945u);
    CHECK_EQ(r4.frames_dropped, 0u);

    // Push up past drop threshold (140 ms = 6720 frames): incoming packet is dropped.
    while (engine->queued_frames() <= 6720u) {
        engine->push_pcm(pkt.data(), 960, 40);
    }
    const AudioPushResult r_drop = engine->push_pcm(pkt.data(), 960, 40);
    CHECK_EQ(r_drop.frames_pushed, 0u);
    CHECK_EQ(r_drop.frames_dropped, 960u);
    CHECK(!r_drop.trimmed);

    // Fill to > 260 ms (12480 frames) using target_ms=200, then push at target_ms=40 -> trim.
    while (engine->queued_frames() <= 12600u) {
        engine->push_pcm(pkt.data(), 960, 200);
    }
    const AudioPushResult r_trim = engine->push_pcm(pkt.data(), 960, 40);
    CHECK(r_trim.trimmed);

    // Consumer processes trim on next callback without pausing, snapping backlog to target_ms.
    engine->render_callback(out.data(), 192);
    const uint32_t trimmed = engine->take_trimmed_frames();
    CHECK(trimmed > 9000u);
    CHECK(engine->queued_frames() <= 1920u);
}

void test_underrun_fade_continuity() {
    auto engine = std::make_unique<AudioCallbackEngine>();
    constexpr int16_t kLeft = 20000;
    constexpr int16_t kRight = -16000;
    constexpr int32_t kMaxSlopeL = (20000 / static_cast<int32_t>(AudioCallbackEngine::kFadeFrames)) + 2;
    constexpr int32_t kMaxSlopeR = (16000 / static_cast<int32_t>(AudioCallbackEngine::kFadeFrames)) + 2;

    // Prefill with 2400 frames (50 ms at target_ms=40).
    const auto dc = make_const_stereo(2400, kLeft, kRight);
    const AudioPushResult pr = engine->push_pcm(dc.data(), 2400, 40);
    CHECK(pr.prefill_ready);

    // Initial startup fade-in must ramp smoothly from 0 to full scale over 144 frames.
    std::vector<int16_t> startup(240u * 2u, 0);
    engine->render_callback(startup.data(), 240);
    CHECK_EQ(startup[0], static_cast<int16_t>(0));
    CHECK_EQ(startup[1], static_cast<int16_t>(0));
    for (size_t f = 1; f < 240; ++f) {
        CHECK(std::abs(startup[f * 2u] - startup[(f - 1u) * 2u]) <= kMaxSlopeL);
        CHECK(std::abs(startup[f * 2u + 1u] - startup[(f - 1u) * 2u + 1u]) <= kMaxSlopeR);
    }
    CHECK_EQ(startup[144u * 2u], kLeft);
    CHECK_EQ(startup[144u * 2u + 1u], kRight);

    // Drain down to 50 frames remaining so next 120-frame callback hits partial underrun (rem=70 < 144).
    std::vector<int16_t> drain(2110u * 2u, 0);
    engine->render_callback(drain.data(), 2110);
    CHECK_EQ(engine->queued_frames(), 50u);
    CHECK_EQ(engine->underrun_count(), 0u);

    std::vector<int16_t> partial1(120u * 2u, 0);
    engine->render_callback(partial1.data(), 120);
    CHECK_EQ(engine->underrun_count(), 1u);
    CHECK_EQ(partial1[49u * 2u], kLeft);
    // Boundary at frame 49 -> 50 must decay linearly (no hard DC step to 0).
    CHECK(partial1[50u * 2u] > 19000);
    CHECK(std::abs(partial1[50u * 2u] - partial1[49u * 2u]) <= kMaxSlopeL);
    CHECK(std::abs(partial1[50u * 2u + 1u] - partial1[49u * 2u + 1u]) <= kMaxSlopeR);
    for (size_t f = 50; f < 120; ++f) {
        CHECK(std::abs(partial1[f * 2u] - partial1[(f - 1u) * 2u]) <= kMaxSlopeL);
        CHECK(std::abs(partial1[f * 2u + 1u] - partial1[(f - 1u) * 2u + 1u]) <= kMaxSlopeR);
    }
    // Only 70 of 144 ramp frames elapsed, so fade-out is still active at frame 119.
    CHECK(partial1[119u * 2u] > 9000 && partial1[119u * 2u] < 11000);

    // Second callback with empty ring finishes remaining 74 ramp frames cleanly, then zeros tail.
    std::vector<int16_t> partial2(120u * 2u, 0);
    engine->render_callback(partial2.data(), 120);
    CHECK_EQ(engine->underrun_count(), 2u);
    CHECK(std::abs(partial2[0] - partial1[119u * 2u]) <= kMaxSlopeL);
    CHECK(std::abs(partial2[1] - partial1[119u * 2u + 1u]) <= kMaxSlopeR);
    for (size_t f = 1; f < 120; ++f) {
        CHECK(std::abs(partial2[f * 2u] - partial2[(f - 1u) * 2u]) <= kMaxSlopeL);
        CHECK(std::abs(partial2[f * 2u + 1u] - partial2[(f - 1u) * 2u + 1u]) <= kMaxSlopeR);
    }
    CHECK_EQ(partial2[73u * 2u], static_cast<int16_t>(0));
    CHECK_EQ(partial2[119u * 2u], static_cast<int16_t>(0));

    // Recovery after full underrun: linear fade-in from 0 to full signal with zero step.
    const auto rec_in = make_const_stereo(960, kLeft, kRight);
    engine->push_pcm(rec_in.data(), 960, 40);
    std::vector<int16_t> rec_out(240u * 2u, 0);
    engine->render_callback(rec_out.data(), 240);
    CHECK_EQ(rec_out[0], static_cast<int16_t>(0));
    CHECK_EQ(rec_out[1], static_cast<int16_t>(0));
    for (size_t f = 1; f < 240; ++f) {
        CHECK(std::abs(rec_out[f * 2u] - rec_out[(f - 1u) * 2u]) <= kMaxSlopeL);
        CHECK(std::abs(rec_out[f * 2u + 1u] - rec_out[(f - 1u) * 2u + 1u]) <= kMaxSlopeR);
    }
    CHECK_EQ(rec_out[144u * 2u], kLeft);
    CHECK_EQ(rec_out[144u * 2u + 1u], kRight);

    // Mid-fade-out recovery: audio arrives while fade-out is halfway done (no DC jump).
    std::vector<int16_t> drain2(720u * 2u, 0);
    engine->render_callback(drain2.data(), 720);
    CHECK_EQ(engine->queued_frames(), 0u);
    std::vector<int16_t> mid_fade(60u * 2u, 0);
    engine->render_callback(mid_fade.data(), 60);
    const int16_t mid_l = mid_fade[59u * 2u];
    const int16_t mid_r = mid_fade[59u * 2u + 1u];
    CHECK(mid_l > 10000 && mid_l < 13000);

    engine->push_pcm(rec_in.data(), 960, 40);
    std::vector<int16_t> mid_rec(200u * 2u, 0);
    engine->render_callback(mid_rec.data(), 200);
    CHECK(std::abs(mid_rec[0] - mid_l) <= kMaxSlopeL);
    CHECK(std::abs(mid_rec[1] - mid_r) <= kMaxSlopeR);
    for (size_t f = 1; f < 200; ++f) {
        CHECK(std::abs(mid_rec[f * 2u] - mid_rec[(f - 1u) * 2u]) <= kMaxSlopeL);
        CHECK(std::abs(mid_rec[f * 2u + 1u] - mid_rec[(f - 1u) * 2u + 1u]) <= kMaxSlopeR);
    }
    CHECK_EQ(mid_rec[144u * 2u], kLeft);
    CHECK_EQ(mid_rec[144u * 2u + 1u], kRight);

    // Boundary callback sizes: 0 and negative num_frames are safe no-ops; oversized bursts
    // (> kRingCapacityFrames) pop safely, fade out cleanly, and zero-fill the tail.
    std::vector<int16_t> sentinel(8, 1234);
    const uint32_t underruns_before_noop = engine->underrun_count();
    engine->render_callback(sentinel.data(), 0);
    engine->render_callback(sentinel.data(), -1);
    CHECK_EQ(engine->underrun_count(), underruns_before_noop);
    for (int16_t s : sentinel) CHECK_EQ(s, static_cast<int16_t>(1234));

    const uint32_t oversized_frames = SpscAudioRing::kRingCapacityFrames + 512u;
    std::vector<int16_t> oversized(static_cast<size_t>(oversized_frames) * 2u, 999);
    const uint32_t rem_before = engine->queued_frames();
    CHECK(rem_before > 0u && rem_before < oversized_frames);
    engine->render_callback(oversized.data(), static_cast<int32_t>(oversized_frames));
    CHECK_EQ(engine->queued_frames(), 0u);
    CHECK_EQ(engine->underrun_count(), underruns_before_noop + 1u);
    // Boundary at rem_before -> fade-out stays smooth and final tail is zero-filled.
    CHECK(std::abs(oversized[static_cast<size_t>(rem_before) * 2u] -
                   oversized[static_cast<size_t>(rem_before - 1u) * 2u]) <= kMaxSlopeL);
    CHECK_EQ(oversized[static_cast<size_t>(oversized_frames - 1u) * 2u], static_cast<int16_t>(0));
    CHECK_EQ(oversized[static_cast<size_t>(oversized_frames - 1u) * 2u + 1u], static_cast<int16_t>(0));
}

void test_multithreaded_spsc_stress() {
    auto engine = std::make_unique<AudioCallbackEngine>();
    engine->reset(std::numeric_limits<uint32_t>::max() - 2048u);

    constexpr uint32_t kTargetFrames = 140000u;
    std::atomic<bool> producer_done{false};
    std::atomic<uint32_t> produced_frames{0};
    std::atomic<uint32_t> consumed_frames{0};
    std::atomic<uint32_t> shed_events{0};
    std::atomic<uint32_t> trim_events{0};

    std::thread producer([&] {
        std::vector<int16_t> pkt(960u * 2u);
        uint32_t total = 0;
        uint32_t iter = 0;
        while (total < kTargetFrames) {
            for (size_t i = 0; i < 960; ++i) {
                const auto v = static_cast<int16_t>(((total + i) & 0x3fffu) - 8192);
                pkt[i * 2u] = v;
                pkt[i * 2u + 1u] = static_cast<int16_t>(-v);
            }
            // Alternate target_ms occasionally to force concurrent drift-shedding and trims.
            const int target_ms = (iter % 47 == 0) ? 20 : ((iter % 19 == 0) ? 180 : 40);
            const AudioPushResult r = engine->push_pcm(pkt.data(), 960, target_ms);
            total += r.frames_pushed + r.frames_dropped;
            if (r.shed) shed_events.fetch_add(1u, std::memory_order_relaxed);
            if (r.trimmed) trim_events.fetch_add(1u, std::memory_order_relaxed);
            ++iter;
            if ((iter % 8u) == 0u) std::this_thread::yield();
        }
        produced_frames.store(total, std::memory_order_release);
        producer_done.store(true, std::memory_order_release);
    });

    std::thread consumer([&] {
        const int32_t bursts[] = {96, 128, 192, 240, 480};
        std::vector<int16_t> out(480u * 2u);
        uint32_t rendered = 0;
        uint32_t idx = 0;
        while (!producer_done.load(std::memory_order_acquire) || rendered < kTargetFrames) {
            const int32_t burst = bursts[idx % 5u];
            engine->render_callback(out.data(), burst);
            rendered += static_cast<uint32_t>(burst);
            ++idx;
            if ((idx % 16u) == 0u) std::this_thread::yield();
            if (producer_done.load(std::memory_order_acquire) && rendered >= kTargetFrames) break;
        }
        consumed_frames.store(rendered, std::memory_order_release);
    });

    producer.join();
    consumer.join();

    CHECK(produced_frames.load(std::memory_order_acquire) >= kTargetFrames);
    CHECK(consumed_frames.load(std::memory_order_acquire) >= kTargetFrames);
    CHECK(engine->prefill_ready());
}

void test_burst_latency_tuner() {
    BurstLatencyTuner tuner;
    CHECK_EQ(tuner.configure(192, 2048, 0, 1000), 384);  // 2 * 192
    CHECK_EQ(tuner.burst_frames(), 192);
    CHECK_EQ(tuner.max_buffer_frames(), 768);            // 4 * 192

    // No bump without xrun increase.
    CHECK_EQ(tuner.on_xrun_sample(0, 1000), 0);
    CHECK_EQ(tuner.on_xrun_sample(-1, 1200), 0);

    // First xrun bumps 2*burst -> 3*burst.
    CHECK_EQ(tuner.on_xrun_sample(1, 1000), 576);
    CHECK_EQ(tuner.current_buffer_frames(), 576);

    // Cooldown (500 ms) blocks immediate second bump.
    CHECK_EQ(tuner.on_xrun_sample(2, 1200), 0);
    CHECK_EQ(tuner.on_xrun_sample(2, 1499), 0);

    // After 500 ms cooldown, bumps 3*burst -> 4*burst.
    CHECK_EQ(tuner.on_xrun_sample(2, 1500), 768);
    CHECK_EQ(tuner.current_buffer_frames(), 768);

    // Already at 4*burst ceiling: further xruns do not exceed max.
    CHECK_EQ(tuner.on_xrun_sample(5, 2500), 0);
    CHECK_EQ(tuner.current_buffer_frames(), 768);

    // Capacity cap below 4*burst.
    CHECK_EQ(tuner.configure(240, 600, 0, 0), 480);
    CHECK_EQ(tuner.on_xrun_sample(1, 100), 600);
    CHECK_EQ(tuner.on_xrun_sample(2, 1000), 0);

    // Capacity cap below 2*burst.
    CHECK_EQ(tuner.configure(240, 300, 0, 0), 300);
    CHECK_EQ(tuner.on_xrun_sample(1, 100), 0);

    // Bogus burst sizes clamped to [48, 2048].
    CHECK_EQ(tuner.configure(0, 4096, 0, 0), 96);
    CHECK_EQ(tuner.burst_frames(), 48);
    CHECK_EQ(tuner.configure(-99, 4096, 0, 0), 96);
    CHECK_EQ(tuner.burst_frames(), 48);
    CHECK_EQ(tuner.configure(99999, 16384, 0, 0), 4096);
    CHECK_EQ(tuner.burst_frames(), 2048);

    // HAL actual buffer size clamping via note_actual_buffer_size().
    CHECK_EQ(tuner.configure(192, 2048, 0, 1000), 384);
    tuner.note_actual_buffer_size(0);
    tuner.note_actual_buffer_size(-50);
    CHECK_EQ(tuner.current_buffer_frames(), 384);
    tuner.note_actual_buffer_size(512);
    CHECK_EQ(tuner.current_buffer_frames(), 512);
    CHECK_EQ(tuner.on_xrun_sample(1, 1000), 704);  // 512 + 192 <= 768
    tuner.note_actual_buffer_size(9999);           // clamped to capacity_frames_ (2048)
    CHECK_EQ(tuner.current_buffer_frames(), 2048);
    CHECK_EQ(tuner.on_xrun_sample(2, 2000), 0);    // already above max_buffer_frames_ (768)
}

void test_aaudio_recovery_policy() {
    AAudioRecoveryPolicy policy;
    CHECK(policy.can_attempt_open(0));
    CHECK(!policy.fallback_latched());

    // Transient disconnect enters 150 ms backoff, then allows reopen.
    CHECK(policy.on_disconnect(1000));
    CHECK(!policy.fallback_latched());
    CHECK_EQ(policy.consecutive_failures(), 1);
    CHECK(!policy.can_attempt_open(1000));
    CHECK(!policy.can_attempt_open(1149));
    CHECK(policy.can_attempt_open(1150));

    // Successful reopen + stable playback resets failure streak.
    policy.on_open_success(1150);
    CHECK(policy.can_attempt_open(1150));
    policy.on_stable_playback(1150 + AAudioRecoveryPolicy::kStableResetMs);
    CHECK_EQ(policy.consecutive_failures(), 0);

    // Clean background close resets transient state without counting as failure.
    CHECK(policy.on_disconnect(5000));
    CHECK_EQ(policy.consecutive_failures(), 1);
    for (int i = 0; i < 5; ++i) {
        policy.on_background_close();
    }
    CHECK_EQ(policy.consecutive_failures(), 0);
    CHECK(!policy.fallback_latched());
    CHECK(policy.can_attempt_open(5001));

    // Three consecutive failures permanently latch SDL2 fallback for the session.
    CHECK(policy.on_open_failure(6000));
    CHECK(!policy.fallback_latched());
    CHECK(!policy.can_attempt_open(6100));
    CHECK(policy.can_attempt_open(6150));
    CHECK(policy.on_open_failure(6150));
    CHECK(!policy.fallback_latched());
    CHECK(!policy.on_open_failure(6300));
    CHECK(policy.fallback_latched());
    CHECK(!policy.can_attempt_open(999999));

    // Background close preserves an already-latched session fallback; reset() clears it for a new session.
    policy.on_background_close();
    CHECK(policy.fallback_latched());
    CHECK(!policy.can_attempt_open(999999));

    policy.reset();
    CHECK(!policy.fallback_latched());
    CHECK_EQ(policy.consecutive_failures(), 0);
    CHECK(policy.can_attempt_open(0));
}

}  // namespace

int main() {
    test_spsc_wrap_around();
    test_prefill_drift_drop_and_trim();
    test_underrun_fade_continuity();
    test_multithreaded_spsc_stress();
    test_burst_latency_tuner();
    test_aaudio_recovery_policy();

    if (g_fail != 0) {
        std::fprintf(stderr, "FAILED %d of %d checks\n", g_fail, g_checks);
        return 1;
    }
    std::printf("OK (%d checks)\n", g_checks);
    return 0;
}
