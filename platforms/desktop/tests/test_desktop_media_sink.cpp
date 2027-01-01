// Deterministic host + sanitizer tests for DesktopMediaSinkPolicy, H.264 Annex B inspection,
// Fit/Stretch rect math, bounded HW->SW fallback, and lock-free SPSC DesktopAudioEngine.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "adapters/desktop_media_sink_policy.hpp"

using namespace xs::desktop;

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

void test_h264_inspection() {
    const std::vector<uint8_t> sps_pps_idr = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x64, 0x00, 0x2A,
        0x00, 0x00, 0x01, 0x68, 0xEE, 0x3C, 0x80,
        0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84,
    };
    const auto full = inspect_desktop_h264(sps_pps_idr.data(), sps_pps_idr.size());
    CHECK(full.has_sps && full.has_pps && full.has_idr && full.valid_csd());

    const std::vector<uint8_t> idr_only = {0x00, 0x00, 0x01, 0x65, 0x88};
    const auto idr = inspect_desktop_h264(idr_only.data(), idr_only.size());
    CHECK(!idr.has_sps && !idr.has_pps && idr.has_idr && !idr.valid_csd());

    const std::vector<uint8_t> slice_p = {0x00, 0x00, 0x00, 0x01, 0x41, 0x9A};
    const auto p = inspect_desktop_h264(slice_p.data(), slice_p.size());
    CHECK(!p.has_sps && !p.has_pps && !p.has_idr && !p.valid_csd());

    const auto empty = inspect_desktop_h264(nullptr, 0);
    CHECK(!empty.has_sps && !empty.has_pps && !empty.has_idr);
}

void test_video_dest_rect() {
    // 16:9 stream in 16:10 Steam Deck canvas (1280x800): Fit letterboxes vertically; Stretch fills.
    const VideoRect fit_deck = compute_video_dest_rect(0, 0, 1280, 800, 1920, 1080, 0);
    CHECK_EQ(fit_deck.x, 0);
    CHECK_EQ(fit_deck.y, 40);
    CHECK_EQ(fit_deck.w, 1280);
    CHECK_EQ(fit_deck.h, 720);

    const VideoRect stretch_deck = compute_video_dest_rect(0, 0, 1280, 800, 1920, 1080, 1);
    CHECK_EQ(stretch_deck.x, 0);
    CHECK_EQ(stretch_deck.y, 0);
    CHECK_EQ(stretch_deck.w, 1280);
    CHECK_EQ(stretch_deck.h, 800);

    // 16:9 stream in 21:9 ultrawide (2560x1080): Fit pillarboxes horizontally.
    const VideoRect fit_wide = compute_video_dest_rect(0, 0, 2560, 1080, 1920, 1080, 0);
    CHECK_EQ(fit_wide.x, 320);
    CHECK_EQ(fit_wide.y, 0);
    CHECK_EQ(fit_wide.w, 1920);
    CHECK_EQ(fit_wide.h, 1080);

    // PiP offset rect (non-zero x/y) preserves offset cleanly.
    const VideoRect pip = compute_video_dest_rect(1400, 60, 480, 270, 1280, 720, 0);
    CHECK_EQ(pip.x, 1400);
    CHECK_EQ(pip.y, 60);
    CHECK_EQ(pip.w, 480);
    CHECK_EQ(pip.h, 270);
}

void test_decoder_probe_and_hw_fallback() {
    const auto auto_order = desktop_decoder_probe_order(false);
    CHECK_EQ(auto_order.size(), size_t(4));
    CHECK_EQ(auto_order[0], VideoDecodeBackend::Vaapi);
    CHECK_EQ(auto_order[1], VideoDecodeBackend::Vdpau);
    CHECK_EQ(auto_order[2], VideoDecodeBackend::Cuda);
    CHECK_EQ(auto_order[3], VideoDecodeBackend::Software);

    const auto sw_order = desktop_decoder_probe_order(true);
    CHECK_EQ(sw_order.size(), size_t(1));
    CHECK_EQ(sw_order[0], VideoDecodeBackend::Software);

    CHECK_EQ(std::string(video_decode_backend_name(VideoDecodeBackend::Vaapi)), std::string("ffmpeg-vaapi"));
    CHECK_EQ(std::string(video_decode_backend_name(VideoDecodeBackend::Vdpau)), std::string("ffmpeg-vdpau"));
    CHECK_EQ(std::string(video_decode_backend_name(VideoDecodeBackend::Cuda)), std::string("ffmpeg-cuda"));
    CHECK_EQ(std::string(video_decode_backend_name(VideoDecodeBackend::Software)), std::string("ffmpeg-sw"));

    DesktopMediaSinkPolicy pol;
    CHECK(!pol.sw_fallback_used());
    // Software backend cannot fallback to software.
    CHECK(!pol.request_software_fallback(VideoDecodeBackend::Software));
    CHECK(!pol.sw_fallback_used());
    // First VAAPI failure triggers bounded one-shot fallback to SW and arms PLI.
    CHECK(pol.request_software_fallback(VideoDecodeBackend::Vaapi));
    CHECK(pol.sw_fallback_used());
    CHECK(pol.awaiting_keyframe());
    CHECK(!pol.decoder_primed());
    CHECK(pol.take_keyframe_request());
    // Second fallback attempt is rejected (prevents infinite fallback loop).
    CHECK(!pol.request_software_fallback(VideoDecodeBackend::Cuda));
    CHECK(!pol.take_keyframe_request());
}

void test_policy_lifecycle_two_phase_and_fatal() {
    DesktopMediaSinkPolicy pol;
    pol.set_video_info(1920, 1080, 60);
    const DesktopH264AccessUnit csd_idr{true, true, true};
    const DesktopH264AccessUnit idr_no_csd{false, false, true};
    const DesktopH264AccessUnit delta{false, false, false};

    // Before first SPS+PPS+IDR: P-frames and CSD-less IDRs drop and arm PLI.
    CHECK_EQ(pol.offer_video(0, false, 1000, delta).decision, DesktopVideoDecision::DropGate);
    CHECK_EQ(pol.offer_video(0, true, 2500, idr_no_csd).decision, DesktopVideoDecision::DropGate);
    CHECK_EQ(pol.video_fed(), 0ull);
    CHECK(pol.take_keyframe_request());

    // Two-phase offer/commit: offer does not clear gate or increment fed until note_video_fed.
    const auto offer1 = pol.offer_video(0, true, 4000, csd_idr);
    CHECK_EQ(offer1.decision, DesktopVideoDecision::Accept);
    CHECK_EQ(offer1.pts_us, int64_t(0));
    CHECK_EQ(pol.video_fed(), 0ull);
    CHECK(pol.awaiting_keyframe());
    pol.note_video_fed(true, true);
    CHECK_EQ(pol.video_fed(), 1ull);
    CHECK(pol.decoder_primed());
    CHECK(!pol.awaiting_keyframe());

    // Subsequent P-frame accepted with monotonic PTS delta (1500 ticks @ 90 kHz = 16667 us).
    const auto offer2 = pol.offer_video(0, false, 5500, delta);
    CHECK_EQ(offer2.decision, DesktopVideoDecision::Accept);
    CHECK_EQ(offer2.pts_us, int64_t(16667));
    pol.note_video_fed(false, false);
    CHECK_EQ(pol.video_fed(), 2ull);

    // Epoch bump drops stale pre-pause feeds.
    pol.set_feed_epoch(2);
    CHECK_EQ(pol.offer_video(0, true, 7000, csd_idr).decision, DesktopVideoDecision::DropEpoch);
    CHECK_EQ(pol.video_dropped_epoch(), 1ull);

    // Background drops all frames and suppresses keyframe requests.
    pol.set_background(true);
    CHECK_EQ(pol.offer_video(2, true, 8500, csd_idr).decision, DesktopVideoDecision::DropBackground);
    CHECK(!pol.take_keyframe_request());
    CHECK(!pol.audio_reset_pending());

    // Resume arms one keyframe request + audio reset + IDR gate.
    pol.set_background(false);
    CHECK(pol.awaiting_keyframe());
    CHECK(pol.take_keyframe_request());
    CHECK(!pol.take_keyframe_request());
    CHECK(pol.take_audio_reset_pending());
    CHECK(!pol.take_audio_reset_pending());
    CHECK_EQ(pol.offer_video(2, false, 10000, delta).decision, DesktopVideoDecision::DropGate);
    CHECK_EQ(pol.offer_video(2, true, 11500, idr_no_csd).decision, DesktopVideoDecision::Accept);
    pol.note_video_fed(true, false);
    CHECK(!pol.awaiting_keyframe());

    // Consecutive errors latch fatal at kMaxConsecutiveErrors (8).
    for (int i = 0; i < DesktopMediaSinkPolicy::kMaxConsecutiveErrors - 1; ++i) {
        CHECK(pol.note_decoder_error());
        CHECK(!pol.fatal());
    }
    CHECK(!pol.note_decoder_error());
    CHECK(pol.fatal());
    CHECK(!pol.take_keyframe_request());

    // reset() clears fatal latch, counters, epoch, fallback flag, and PTS for Session 2.
    pol.reset();
    CHECK(!pol.fatal());
    CHECK(!pol.sw_fallback_used());
    CHECK(!pol.decoder_primed());
    CHECK(pol.awaiting_keyframe());
    CHECK_EQ(pol.video_fed(), 0ull);
    CHECK_EQ(pol.video_errors(), 0ull);
    const auto s2 = pol.offer_video(0, true, 900000, csd_idr);
    CHECK_EQ(s2.decision, DesktopVideoDecision::Accept);
    CHECK_EQ(s2.pts_us, int64_t(0));
}

void test_audio_ring_thresholds_and_ramps() {
    for (int target : {-50, 0, 20, 40, 80, 120, 200, 500}) {
        const auto th = desktop_audio_thresholds(target);
        CHECK(th.prefill_frames > 0);
        CHECK(th.prefill_frames <= th.target_frames);
        CHECK(th.target_frames < th.drift_low_frames);
        CHECK(th.drift_low_frames < th.drift_high_frames);
        CHECK(th.drift_high_frames < th.drop_frames);
        CHECK(th.drop_frames < th.clear_backlog_frames);
        CHECK(th.clear_backlog_frames < DesktopAudioRing::kCapacityFrames);
    }

    // Wrap-around across uint32_t overflow boundary.
    {
        DesktopAudioRing ring;
        ring.reset(std::numeric_limits<uint32_t>::max() - 10u);
        int16_t in[64];
        for (int i = 0; i < 64; ++i) in[i] = static_cast<int16_t>(i * 100);
        CHECK_EQ(ring.push(in, 32), 32u);
        CHECK_EQ(ring.producer_available(), 32u);
        int16_t out[64] = {};
        CHECK_EQ(ring.pop(out, 32), 32u);
        for (int i = 0; i < 64; ++i) CHECK_EQ(out[i], in[i]);
        CHECK_EQ(ring.consumer_available(), 0u);
    }

    // Engine prefill, click-free fade-out on underrun, fade-in on recovery, and trim.
    {
        DesktopAudioEngine eng;
        std::vector<int16_t> tone(960 * 2, 16000);  // 20 ms constant tone
        std::vector<int16_t> out(480 * 2, 999);

        // Before 40 ms prefill reached: renders pure silence.
        auto p1 = eng.push_pcm(tone.data(), 960, 40);
        CHECK(!p1.prefill_ready);
        eng.render_callback(out.data(), 480);
        CHECK_EQ(out[0], int16_t(0));
        CHECK_EQ(out[959], int16_t(0));

        // Second 20 ms packet reaches 40 ms prefill.
        auto p2 = eng.push_pcm(tone.data(), 960, 40);
        CHECK(p2.prefill_ready);

        // Drain 40 ms (4 * 10 ms callbacks): first sample ramps from 0 smoothly (click-free!).
        eng.render_callback(out.data(), 480);
        CHECK_EQ(out[0], int16_t(0));
        CHECK(out[144 * 2] == 16000);
        eng.render_callback(out.data(), 480);
        eng.render_callback(out.data(), 480);
        eng.render_callback(out.data(), 480);
        CHECK_EQ(eng.underrun_count(), 0u);

        // Next callback underruns: must fade smoothly to 0 over 144 frames (no hard step!).
        eng.render_callback(out.data(), 480);
        CHECK_EQ(eng.underrun_count(), 1u);
        CHECK(out[0] < 16000 && out[0] > 15000);
        CHECK_EQ(out[144 * 2], int16_t(0));
        CHECK_EQ(out[479 * 2], int16_t(0));
    }

    // Concurrent SPSC producer/consumer stress test for TSan verification.
    {
        DesktopAudioEngine eng;
        std::atomic<bool> done{false};
        std::thread producer([&] {
            std::vector<int16_t> block(960 * 2);
            for (int iter = 0; iter < 400; ++iter) {
                for (size_t i = 0; i < block.size(); ++i) {
                    block[i] = static_cast<int16_t>((iter * 31 + static_cast<int>(i)) & 0x3FFF);
                }
                (void)eng.push_pcm(block.data(), 960, 40);
            }
            done.store(true, std::memory_order_release);
        });
        std::thread consumer([&] {
            std::vector<int16_t> out(480 * 2);
            int pulls = 0;
            while (!done.load(std::memory_order_acquire) || pulls < 200) {
                eng.render_callback(out.data(), 480);
                ++pulls;
                if (pulls > 2000) break;
            }
        });
        producer.join();
        consumer.join();
    }
}

}  // namespace

int main() {
    test_h264_inspection();
    test_video_dest_rect();
    test_decoder_probe_and_hw_fallback();
    test_policy_lifecycle_two_phase_and_fatal();
    test_audio_ring_thresholds_and_ramps();
    if (g_fail != 0) {
        std::fprintf(stderr, "desktop-media-sink: %d/%d checks FAILED\n", g_fail, g_checks);
        return 1;
    }
    std::printf("desktop-media-sink: %d checks passed\n", g_checks);
    return 0;
}
