// Cross-platform media sink conformance suite exercising real production policy types:
// Tizen EmssMediaSinkPolicy + EmssCloseRetry, Android MediaCodecSinkPolicy + audio queue policy,
// and shared BoundedMediaQueue / media_policy / media_worker_policy contracts.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

#include "adapters/mediacodec_media_sink_policy.hpp"
#include "application/media_policy.hpp"
#include "application/media_queue.hpp"
#include "application/media_worker_policy.hpp"
#include "ports/media_ports.hpp"
#include "adapters/emss_media_sink_policy.hpp"

using namespace xs::application;
using xs::android::AudioQueueDecision;
using xs::android::AudioQueueRecoveryAction;
using xs::android::AudioQueueThresholds;
using xs::android::DequeueInputResult;
using xs::android::H264Csd;
using xs::android::MediaCodecSinkPolicy;
using xs::android::MediaCodecVideoDecision;
using xs::android::SurfaceSwapAction;
using xs::android::VideoAspectMode;
using xs::android::audio_drift_shed_frames;
using xs::android::audio_drop_escalation_min_ms;
using xs::android::audio_prefill_reached;
using xs::android::audio_queue_recovery_action;
using xs::android::audio_queue_thresholds;
using xs::android::clamp_display_rect;
using xs::android::classify_audio_queue;
using xs::android::classify_dequeue_input_result;
using xs::android::decimate_pcm_linear;
using xs::android::mediacodec_configure_attempts;
using xs::android::surface_swap_action;
using xs::tizen::EmssAttachRetry;
using xs::tizen::EmssAudioDecision;
using xs::tizen::EmssCloseRetry;
using xs::tizen::EmssFailureSurfacePolicy;
using xs::tizen::EmssMediaSinkPolicy;
using xs::tizen::EmssVideoDecision;
using xs::tizen::EmssVideoLimits;
using xs::tizen::emss_aspect_object_fit;
using xs::tizen::emss_audio_accepted;
using xs::tizen::emss_inferred_level_idc;
using xs::tizen::emss_normalize_aspect_mode;
using xs::tizen::emss_resolution_within_limits;
using xs::tizen::emss_should_latch_sync_append;
using xs::tizen::emss_tizen_video_limits;
using xs::tizen::emss_video_accepted;
using xs::tizen::emss_video_mime_for_stream;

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

H264Csd make_csd(uint8_t sps_byte, uint8_t pps_byte) {
    return H264Csd{
        {0x00, 0x00, 0x00, 0x01, 0x67, sps_byte},
        {0x00, 0x00, 0x00, 0x01, 0x68, pps_byte},
    };
}

void open_tizen(EmssMediaSinkPolicy &p) {
    CHECK(p.note_source_open(100));
    p.note_video_track_open();
    p.note_audio_track_open();
}

void test_session_close_reopen_contract() {
    const H264Csd csd1 = make_csd(0x42, 0xCE);
    const H264Csd csd2 = make_csd(0x64, 0xCF);

    // Tizen Session 1 -> pollute every latch/counter -> reset() -> Session 2 reopen.
    EmssMediaSinkPolicy tz;
    tz.set_video_info(1920, 1080, 60);
    open_tizen(tz);
    tz.set_feed_epoch(3);
    auto tz_idr1 = tz.offer_video(3, true, 90000);
    CHECK(emss_video_accepted(tz_idr1.decision));
    tz.note_video_fed(90000, tz_idr1.timing);
    auto tz_p1 = tz.offer_video(3, false, 91500);
    CHECK(emss_video_accepted(tz_p1.decision));
    tz.note_video_fed(91500, tz_p1.timing);
    CHECK_EQ(tz.offer_video(2, true, 93000).decision, EmssVideoDecision::DropEpoch);
    tz.set_background(true);
    CHECK_EQ(tz.offer_video(3, true, 94500).decision, EmssVideoDecision::DropBackground);
    tz.set_background(false);
    CHECK(tz.audio_reset_pending());
    tz.note_video_error();
    CHECK(tz.offer_audio(3, 960).decision == EmssAudioDecision::Accept);
    tz.note_audio_fed(960);
    CHECK_EQ(tz.audio_fed_samples(), 960ull);
    CHECK_EQ(tz.offer_audio(2, 960).decision, EmssAudioDecision::DropEpoch);
    CHECK_EQ(tz.offer_audio(3, 0).decision, EmssAudioDecision::DropInvalid);

    tz.reset();
    CHECK_EQ(tz.feed_epoch(), 0ull);
    CHECK(tz.feed_epoch_current(0));
    CHECK(!tz.background());
    CHECK(!tz.source_open());
    CHECK(!tz.video_track_open());
    CHECK(!tz.audio_track_open());
    CHECK(!tz.opened());
    CHECK(tz.awaiting_keyframe());
    CHECK(!tz.keyframe_request_pending());
    CHECK(!tz.take_keyframe_request());
    CHECK(!tz.audio_reset_pending());
    CHECK(!tz.take_audio_reset_pending());
    CHECK_EQ(tz.video_fed(), 0ull);
    CHECK_EQ(tz.video_errors(), 0ull);
    CHECK_EQ(tz.video_resync_requests(), 0ull);
    CHECK_EQ(tz.video_dropped_epoch(), 0ull);
    CHECK_EQ(tz.video_dropped_background(), 0ull);
    CHECK_EQ(tz.video_dropped_not_open(), 0ull);
    CHECK_EQ(tz.video_dropped_gate(), 0ull);
    CHECK_EQ(tz.audio_fed_samples(), 0ull);
    CHECK_EQ(tz.audio_dropped_samples(), 0ull);
    CHECK_EQ(tz.audio_invalid(), 0ull);

    // Session 2 must reject pre-IDR P-frame, accept fresh IDR, and restart PTS at 0.0.
    open_tizen(tz);
    CHECK(tz.take_keyframe_request());
    CHECK_EQ(tz.offer_video(0, false, 123456).decision, EmssVideoDecision::DropGate);
    CHECK_EQ(tz.video_fed(), 0ull);
    CHECK(tz.awaiting_keyframe());
    auto tz_idr2 = tz.offer_video(0, true, 124956);
    CHECK(emss_video_accepted(tz_idr2.decision));
    CHECK_EQ(tz_idr2.timing.pts, 0.0);
    tz.note_video_fed(124956, tz_idr2.timing);
    CHECK_EQ(tz.video_fed(), 1ull);
    CHECK(!tz.awaiting_keyframe());

    // Android Session 1 -> pollute state including fatal error latch -> reset() -> Session 2.
    MediaCodecSinkPolicy an;
    an.set_video_info(1920, 1080, 60);
    an.set_surface_ready(true);
    an.set_feed_epoch(5);
    auto an_cfg1 = an.offer_video(5, true, 90000, csd1);
    CHECK_EQ(an_cfg1.decision, MediaCodecVideoDecision::NeedConfigure);
    an.note_decoder_configured(csd1);
    an.note_video_fed(true);
    CHECK_EQ(an.offer_video(5, false, 91500, {}).decision, MediaCodecVideoDecision::Accept);
    an.note_video_fed(false);
    CHECK_EQ(an.offer_video(4, true, 93000, csd1).decision, MediaCodecVideoDecision::DropEpoch);
    an.set_background(true);
    CHECK_EQ(an.offer_video(5, true, 94500, csd1).decision, MediaCodecVideoDecision::DropBackground);
    an.set_background(false);
    CHECK(an.audio_reset_pending());
    an.note_video_input_dropped();
    for (int i = 0; i < MediaCodecSinkPolicy::kMaxConsecutiveErrors - 1; ++i) {
        CHECK(an.note_decoder_error());
        CHECK(!an.fatal());
    }
    CHECK(!an.note_decoder_error());
    CHECK(an.fatal());
    CHECK(!an.take_keyframe_request());

    an.reset();
    CHECK(an.feed_epoch_current(0));
    CHECK(!an.background());
    CHECK(!an.surface_ready());
    CHECK(!an.decoder_configured());
    CHECK(an.awaiting_keyframe());
    CHECK(!an.keyframe_request_pending());
    CHECK(!an.take_keyframe_request());
    CHECK(!an.audio_reset_pending());
    CHECK(!an.take_audio_reset_pending());
    CHECK(!an.fatal());
    CHECK_EQ(an.consecutive_errors(), 0);
    CHECK(!an.active_csd().valid());
    CHECK_EQ(an.video_fed(), 0ull);
    CHECK_EQ(an.video_errors(), 0ull);
    CHECK_EQ(an.video_dropped_epoch(), 0ull);
    CHECK_EQ(an.video_dropped_background(), 0ull);
    CHECK_EQ(an.video_dropped_no_surface(), 0ull);
    CHECK_EQ(an.video_dropped_gate(), 0ull);
    CHECK_EQ(an.video_dropped_input(), 0ull);
    CHECK_EQ(an.video_resync_requests(), 0ull);

    // Session 2 must require surface + fresh IDR+CSD, reject P-frame, and restart PTS at 0 us.
    an.set_surface_ready(true);
    CHECK(an.take_keyframe_request());
    CHECK_EQ(an.offer_video(0, false, 500000, {}).decision, MediaCodecVideoDecision::DropGate);
    CHECK_EQ(an.offer_video(0, false, 501500, csd2).decision, MediaCodecVideoDecision::DropGate);
    CHECK_EQ(an.video_fed(), 0ull);
    CHECK(an.awaiting_keyframe());
    auto an_cfg2 = an.offer_video(0, true, 503000, csd2);
    CHECK_EQ(an_cfg2.decision, MediaCodecVideoDecision::NeedConfigure);
    CHECK_EQ(an_cfg2.pts_us, 0);
    an.note_decoder_configured(csd2);
    an.note_video_fed();
    CHECK_EQ(an.video_fed(), 1ull);
    CHECK(!an.awaiting_keyframe());
}

void test_background_resume_contract() {
    const H264Csd csd = make_csd(0x42, 0xCE);
    EmssMediaSinkPolicy tz;
    MediaCodecSinkPolicy an;
    BoundedMediaQueue<std::vector<uint8_t>> q;

    open_tizen(tz);
    CHECK(tz.take_keyframe_request());
    auto tz_idr = tz.offer_video(0, true, 1000);
    CHECK(emss_video_accepted(tz_idr.decision));
    tz.note_video_fed(1000, tz_idr.timing);

    an.set_surface_ready(true);
    CHECK(an.take_keyframe_request());
    CHECK_EQ(an.offer_video(0, true, 1000, csd).decision, MediaCodecVideoDecision::NeedConfigure);
    an.note_decoder_configured(csd);
    an.note_video_fed();

    CHECK_EQ(q.push(MediaKind::Video, {1, 2, 3}, 1000), MediaEnqueueResult::Enqueued);
    const uint64_t pre_pause_epoch = q.epoch();

    // Enter background: pause queue, advance epoch, reject video/audio, suppress keyframe reqs.
    q.set_paused(true);
    const uint64_t post_pause_epoch = q.epoch();
    CHECK(post_pause_epoch > pre_pause_epoch);
    CHECK(q.empty());
    CHECK_EQ(q.push(MediaKind::Video, {4}, 2500), MediaEnqueueResult::RejectedPaused);
    CHECK(!keyframe_request_allowed(true));
    CHECK(!background_frame_sets_keyframe_request(true));
    CHECK(!media_pipeline_allowed(true));
    CHECK(!sink_keyframe_drain_allowed(true, false));

    tz.set_feed_epoch(post_pause_epoch);
    an.set_feed_epoch(post_pause_epoch);
    tz.set_background(true);
    an.set_background(true);
    tz.set_background(true);  // idempotent
    an.set_background(true);

    CHECK_EQ(tz.offer_video(post_pause_epoch, true, 2500).decision, EmssVideoDecision::DropBackground);
    CHECK_EQ(tz.offer_audio(post_pause_epoch, 960).decision, EmssAudioDecision::DropBackground);
    CHECK_EQ(an.offer_video(post_pause_epoch, true, 2500, csd).decision, MediaCodecVideoDecision::DropBackground);
    CHECK(!tz.take_keyframe_request());
    CHECK(!an.take_keyframe_request());
    CHECK(!tz.audio_reset_pending());
    CHECK(!an.audio_reset_pending());
    CHECK_EQ(tz.video_fed(), 1ull);
    CHECK_EQ(an.video_fed(), 1ull);
    CHECK_EQ(tz.audio_fed_samples(), 0ull);

    // Resume: arm IDR wait + one keyframe request + audio decoder reset.
    q.set_paused(false);
    const auto resume_plan = plan_resume_keyframe_request(true, false, false);
    CHECK(resume_plan.consume_sink_need && resume_plan.arm_request);
    CHECK(!plan_resume_keyframe_request(false, false, false).arm_request);
    CHECK(!plan_resume_keyframe_request(true, true, false).arm_request);
    CHECK(!plan_resume_keyframe_request(true, false, true).arm_request);

    tz.set_background(false);
    an.set_background(false);
    CHECK(tz.awaiting_keyframe());
    CHECK(an.awaiting_keyframe());
    CHECK(tz.take_keyframe_request());
    CHECK(!tz.take_keyframe_request());
    CHECK(an.take_keyframe_request());
    CHECK(!an.take_keyframe_request());
    CHECK(tz.take_audio_reset_pending());
    CHECK(!tz.take_audio_reset_pending());
    CHECK(an.take_audio_reset_pending());
    CHECK(!an.take_audio_reset_pending());

    // Redundant set_background(false) must not re-arm audio reset.
    tz.set_background(false);
    an.set_background(false);
    CHECK(!tz.audio_reset_pending());
    CHECK(!an.audio_reset_pending());

    // Pre-pause epoch IDR must still be dropped after resume.
    CHECK(!media_feed_epoch_allowed(pre_pause_epoch, post_pause_epoch));
    CHECK_EQ(tz.offer_video(pre_pause_epoch, true, 4000).decision, EmssVideoDecision::DropEpoch);
    CHECK_EQ(tz.offer_audio(pre_pause_epoch, 960).decision, EmssAudioDecision::DropEpoch);
    CHECK_EQ(an.offer_video(pre_pause_epoch, true, 4000, csd).decision, MediaCodecVideoDecision::DropEpoch);
    CHECK_EQ(tz.video_fed(), 1ull);
    CHECK_EQ(an.video_fed(), 1ull);

    // Current-epoch P-frames stay rejected until a current-epoch IDR commits.
    CHECK_EQ(tz.offer_video(post_pause_epoch, false, 5500).decision, EmssVideoDecision::DropGate);
    CHECK_EQ(an.offer_video(post_pause_epoch, false, 5500, {}).decision, MediaCodecVideoDecision::DropGate);
    auto tz_resume_idr = tz.offer_video(post_pause_epoch, true, 7000);
    CHECK(emss_video_accepted(tz_resume_idr.decision));
    tz.note_video_fed(7000, tz_resume_idr.timing);
    CHECK_EQ(an.offer_video(post_pause_epoch, true, 7000, csd).decision, MediaCodecVideoDecision::Accept);
    an.note_video_fed();
    CHECK_EQ(tz.video_fed(), 2ull);
    CHECK_EQ(an.video_fed(), 2ull);
    CHECK(!tz.awaiting_keyframe());
    CHECK(!an.awaiting_keyframe());
}

void test_truthful_error_and_drop_accounting() {
    const H264Csd csd = make_csd(0x42, 0xCE);

    // Tizen two-phase video offer: rejected append never inflates video_fed or clears IDR gate.
    EmssMediaSinkPolicy tz;
    CHECK_EQ(tz.offer_video(0, true, 1000).decision, EmssVideoDecision::DropNotOpen);
    CHECK_EQ(tz.offer_audio(0, 960).decision, EmssAudioDecision::DropNotOpen);
    CHECK(!emss_video_accepted(EmssVideoDecision::DropNotOpen));
    CHECK(!emss_video_accepted(EmssVideoDecision::DropEpoch));
    CHECK(!emss_video_accepted(EmssVideoDecision::DropBackground));
    CHECK(!emss_video_accepted(EmssVideoDecision::DropGate));
    CHECK(!emss_video_accepted(EmssVideoDecision::ReopenTrack));
    CHECK(emss_video_accepted(EmssVideoDecision::Accept));
    CHECK(!emss_audio_accepted(EmssAudioDecision::DropNotOpen));
    CHECK(!emss_audio_accepted(EmssAudioDecision::DropEpoch));
    CHECK(!emss_audio_accepted(EmssAudioDecision::DropBackground));
    CHECK(!emss_audio_accepted(EmssAudioDecision::DropInvalid));
    CHECK(emss_audio_accepted(EmssAudioDecision::Accept));
    CHECK_EQ(tz.video_fed(), 0ull);
    CHECK_EQ(tz.audio_fed_samples(), 0ull);

    open_tizen(tz);
    CHECK(tz.take_keyframe_request());
    auto tz_offer = tz.offer_video(0, true, 2000);
    CHECK(emss_video_accepted(tz_offer.decision));
    // Before note_video_fed(): counter stays 0 and gate stays armed.
    CHECK_EQ(tz.video_fed(), 0ull);
    CHECK(tz.awaiting_keyframe());
    // Simulate failed append: report error instead of note_video_fed().
    tz.note_video_error();
    CHECK_EQ(tz.video_fed(), 0ull);
    CHECK_EQ(tz.video_errors(), 1ull);
    CHECK(tz.awaiting_keyframe());
    CHECK(tz.take_keyframe_request());
    CHECK_EQ(tz.offer_video(0, false, 3500).decision, EmssVideoDecision::DropGate);

    // Tizen two-phase audio offer: uncommitted or failed appends never inflate counters or PTS.
    const auto tz_audio0 = tz.offer_audio(0, 960);
    CHECK(emss_audio_accepted(tz_audio0.decision));
    CHECK_EQ(tz_audio0.timing.pts, 0.0);
    CHECK_EQ(tz.audio_fed_samples(), 0ull);
    // Simulate failed append: re-offer stays at PTS 0.0 and counter stays 0.
    const auto tz_audio_retry = tz.offer_audio(0, 960);
    CHECK(emss_audio_accepted(tz_audio_retry.decision));
    CHECK_EQ(tz_audio_retry.timing.pts, 0.0);
    CHECK_EQ(tz.audio_fed_samples(), 0ull);
    tz.note_audio_fed(0);
    CHECK_EQ(tz.audio_fed_samples(), 0ull);
    CHECK_EQ(tz.offer_audio(0, 960).timing.pts, 0.0);
    // Only note_audio_fed() commits samples and advances PTS.
    tz.note_audio_fed(960);
    CHECK_EQ(tz.audio_fed_samples(), 960ull);
    const auto tz_audio1 = tz.offer_audio(0, 480);
    CHECK(emss_audio_accepted(tz_audio1.decision));
    CHECK_EQ(tz_audio1.timing.pts, 960.0 / EmssMediaSinkPolicy::kAudioSampleRate);
    CHECK_EQ(tz.audio_fed_samples(), 960ull);
    // Rejected offers after commit must not inflate fed samples or advance PTS.
    CHECK_EQ(tz.offer_audio(99, 960).decision, EmssAudioDecision::DropEpoch);
    CHECK_EQ(tz.offer_audio(0, 0).decision, EmssAudioDecision::DropInvalid);
    CHECK_EQ(tz.audio_fed_samples(), 960ull);
    CHECK_EQ(tz.offer_audio(0, 480).timing.pts, 960.0 / EmssMediaSinkPolicy::kAudioSampleRate);

    // Android two-phase video offer: failed queueInputBuffer/configure never inflates video_fed.
    MediaCodecSinkPolicy an;
    CHECK_EQ(an.offer_video(0, true, 1000, csd).decision, MediaCodecVideoDecision::DropNoSurface);
    CHECK_EQ(an.video_dropped_no_surface(), 1ull);
    CHECK_EQ(an.video_fed(), 0ull);
    an.set_surface_ready(true);
    CHECK(an.take_keyframe_request());
    CHECK_EQ(an.offer_video(0, true, 2000, csd).decision, MediaCodecVideoDecision::NeedConfigure);
    an.note_decoder_configured(csd);
    // Before note_video_fed(): counter stays 0 and gate stays armed.
    CHECK_EQ(an.video_fed(), 0ull);
    CHECK(an.awaiting_keyframe());
    an.note_video_input_dropped();
    CHECK_EQ(an.video_fed(), 0ull);
    CHECK_EQ(an.video_dropped_input(), 1ull);
    CHECK(an.awaiting_keyframe());
    CHECK(an.take_keyframe_request());
    CHECK_EQ(an.offer_video(0, false, 3500, {}).decision, MediaCodecVideoDecision::DropGate);
    CHECK(an.note_decoder_error());
    CHECK_EQ(an.video_errors(), 1ull);
    CHECK_EQ(an.consecutive_errors(), 1);
    CHECK(!an.decoder_configured());
    an.note_video_success();
    CHECK_EQ(an.consecutive_errors(), 0);
    CHECK_EQ(an.video_errors(), 1ull);  // cumulative errors stay truthful

    // Bounded counter saturation must not wrap on large deltas.
    uint64_t tz_cnt = EmssMediaSinkPolicy::kCounterCap - 5;
    EmssMediaSinkPolicy::add_bounded(tz_cnt, std::numeric_limits<uint64_t>::max());
    CHECK_EQ(tz_cnt, EmssMediaSinkPolicy::kCounterCap);
    uint64_t an_cnt = MediaCodecSinkPolicy::kCounterCap - 5;
    MediaCodecSinkPolicy::add_bounded(an_cnt, std::numeric_limits<uint64_t>::max());
    CHECK_EQ(an_cnt, MediaCodecSinkPolicy::kCounterCap);
}

void test_audio_buffer_and_queue_ordering_contract() {
    const int targets[] = {-100, 0, 1, 20, 40, 60, 100, 150, 200, 500, 5000};
    const uint32_t dev_bufs[] = {0u, 1920u, 3840u, 7680u, 15360u, 19200u, 38400u, 57600u, 120000u,
                                 std::numeric_limits<uint32_t>::max()};
    constexpr int kRate = xs::ports::AudioDecoderPort::kSampleRate;
    constexpr int kCh = xs::ports::AudioDecoderPort::kChannels;
    constexpr uint32_t kBytesPerMs = (kRate / 1000) * kCh * sizeof(int16_t);
    const uint32_t max_dev_cap = static_cast<uint32_t>(MediaCodecSinkPolicy::kAudioDeviceMaxMs) * kBytesPerMs;

    for (int target : targets) {
        const AudioQueueThresholds capped_ref = audio_queue_thresholds(target, kRate, kCh, max_dev_cap);
        for (uint32_t dev : dev_bufs) {
            const AudioQueueThresholds th = audio_queue_thresholds(target, kRate, kCh, dev);
            CHECK(th.prefill_bytes > 0);
            CHECK(th.prefill_bytes < th.drift_shed_watermark_bytes);
            CHECK(th.drift_shed_watermark_bytes < th.drop_watermark_bytes);
            CHECK(th.drop_watermark_bytes < th.clear_backlog_bytes);

            if (dev >= max_dev_cap) {
                CHECK_EQ(th.prefill_bytes, capped_ref.prefill_bytes);
                CHECK_EQ(th.drift_shed_watermark_bytes, capped_ref.drift_shed_watermark_bytes);
                CHECK_EQ(th.drop_watermark_bytes, capped_ref.drop_watermark_bytes);
                CHECK_EQ(th.clear_backlog_bytes, capped_ref.clear_backlog_bytes);
            }

            CHECK(!audio_prefill_reached(th.prefill_bytes - 1, target, kRate, kCh, dev));
            CHECK(audio_prefill_reached(th.prefill_bytes, target, kRate, kCh, dev));
            CHECK_EQ(audio_drift_shed_frames(th.drift_shed_watermark_bytes, 960, target, kRate, kCh, dev), 0);
            const int shed =
                audio_drift_shed_frames(th.drift_shed_watermark_bytes + 1, 960, target, kRate, kCh, dev);
            CHECK(shed > 0 && shed <= 32);
            CHECK_EQ(audio_drift_shed_frames(th.drop_watermark_bytes + 1, 960, target, kRate, kCh, dev), 0);
            CHECK_EQ(classify_audio_queue(th.drop_watermark_bytes, target, kRate, kCh, dev),
                     AudioQueueDecision::Queue);
            CHECK_EQ(classify_audio_queue(th.drop_watermark_bytes + 1, target, kRate, kCh, dev),
                     AudioQueueDecision::DropIncoming);
            CHECK_EQ(classify_audio_queue(th.clear_backlog_bytes, target, kRate, kCh, dev),
                     AudioQueueDecision::DropIncoming);
            CHECK_EQ(classify_audio_queue(th.clear_backlog_bytes + 1, target, kRate, kCh, dev),
                     AudioQueueDecision::ClearAndQueue);
        }
    }
    CHECK(!audio_prefill_reached(1024, 40, 0, kCh, 0));

    // Running Android audio device never pauses on ClearAndQueue, and a burst of 3+ drops within
    // one hardware drain period never falsely escalates to ClearAndQueue.
    {
        const AudioQueueRecoveryAction clear_running =
            audio_queue_recovery_action(AudioQueueDecision::ClearAndQueue, false);
        CHECK(clear_running.clear_queue && !clear_running.pause_device && !clear_running.next_paused &&
              clear_running.arm_fade_in && clear_running.queue_packet);
        const uint32_t dev100 = 100u * kBytesPerMs;
        CHECK_EQ(audio_drop_escalation_min_ms(dev100, kRate, kCh), 200);
        MediaCodecSinkPolicy ap;
        const uint32_t drop_q = audio_queue_thresholds(40, kRate, kCh, dev100).drop_watermark_bytes + 1u;
        CHECK_EQ(ap.classify_audio_queue_step(drop_q, 40, 1000, kRate, kCh, dev100),
                 AudioQueueDecision::DropIncoming);
        CHECK_EQ(ap.classify_audio_queue_step(drop_q, 40, 1020, kRate, kCh, dev100),
                 AudioQueueDecision::DropIncoming);
        CHECK_EQ(ap.classify_audio_queue_step(drop_q, 40, 1040, kRate, kCh, dev100),
                 AudioQueueDecision::DropIncoming);
        CHECK_EQ(ap.classify_audio_queue_step(drop_q, 40, 1200, kRate, kCh, dev100),
                 AudioQueueDecision::ClearAndQueue);
        int16_t in_ramp[8] = {0, 0, 1000, -1000, 2000, -2000, 3000, -3000};
        int16_t out_ramp[6] = {};
        CHECK_EQ(decimate_pcm_linear(in_ramp, 4, 2, 3, out_ramp), 3);
        CHECK_EQ(out_ramp[0], int16_t{0});
        CHECK_EQ(out_ramp[2], int16_t{1500});
        CHECK_EQ(out_ramp[3], int16_t{-1500});
        CHECK_EQ(out_ramp[4], int16_t{3000});
        CHECK_EQ(out_ramp[5], int16_t{-3000});
    }

    // Shared BoundedMediaQueue: audio overflow drops oldest without dropping video; video overflow
    // clears video and opens a resync generation without dropping audio.
    MediaQueueLimits lim;
    lim.video_max_items = 2;
    lim.audio_max_items = 2;
    BoundedMediaQueue<std::vector<uint8_t>> q(lim);
    CHECK_EQ(q.push(MediaKind::Video, {1}, 100), MediaEnqueueResult::Enqueued);
    CHECK_EQ(q.push(MediaKind::Audio, {10}, 10), MediaEnqueueResult::Enqueued);
    CHECK_EQ(q.push(MediaKind::Audio, {20}, 20), MediaEnqueueResult::Enqueued);
    CHECK_EQ(q.push(MediaKind::Audio, {30}, 30), MediaEnqueueResult::AudioDroppedOldest);
    CHECK_EQ(q.video_items(), 1u);
    CHECK_EQ(q.audio_items(), 2u);
    CHECK_EQ(q.push(MediaKind::Video, {2}, 200), MediaEnqueueResult::Enqueued);
    const auto ovf = q.push(MediaKind::Video, {3}, 300);
    CHECK_EQ(ovf, MediaEnqueueResult::VideoOverflowCleared);
    CHECK(media_result_starts_video_resync(ovf));
    CHECK_EQ(q.video_items(), 1u);
    CHECK_EQ(q.audio_items(), 2u);
    const uint64_t gen = q.video_resync().generation;
    CHECK(q.video_resync().active);
    CHECK_EQ(video_resync_decision(true, gen, true, gen, false), VideoResyncDecision::DropDelta);
    CHECK_EQ(video_resync_decision(true, gen, true, gen - 1, false), VideoResyncDecision::DropDelta);
    CHECK_EQ(video_resync_decision(true, gen, true, gen, true), VideoResyncDecision::ClearResyncAndFeed);
    CHECK(q.clear_video_resync(gen));
    CHECK(!q.video_resync().active);
}

void test_aspect_close_retry_and_teardown_parity() {
    // Tizen CSS object-fit parity with Android clamp_display_rect().
    CHECK_EQ(emss_normalize_aspect_mode(0), 0);
    CHECK_EQ(emss_normalize_aspect_mode(1), 1);
    CHECK_EQ(emss_normalize_aspect_mode(99), 0);
    CHECK_EQ(std::string(emss_aspect_object_fit(0)), std::string("contain"));
    CHECK_EQ(std::string(emss_aspect_object_fit(1)), std::string("fill"));
    CHECK_EQ(std::string(emss_aspect_object_fit(-1)), std::string("contain"));

    const auto fit_wide = clamp_display_rect(0, 0, 1920, 1080, 2400, 1080, VideoAspectMode::Fit);
    const auto fill_wide = clamp_display_rect(0, 0, 1920, 1080, 2400, 1080, VideoAspectMode::Stretch);
    CHECK(fit_wide.w < fill_wide.w && fit_wide.x > 0);
    CHECK(fill_wide.x == 0 && fill_wide.w == 2400);
    const auto pip_fit = clamp_display_rect(1400, 60, 480, 270, 2400, 1080, VideoAspectMode::Fit);
    const auto pip_fill = clamp_display_rect(1400, 60, 480, 270, 2400, 1080, VideoAspectMode::Stretch);
    CHECK(pip_fit.x == pip_fill.x && pip_fit.y == pip_fill.y && pip_fit.w == pip_fill.w && pip_fit.h == pip_fill.h);

    // Tizen close retry window and sync append latch.
    EmssCloseRetry retry;
    CHECK(retry.should_retry(1000));
    CHECK(retry.should_retry(1000 + EmssCloseRetry::kWindowMs - 1));
    CHECK(!retry.should_retry(1000 + EmssCloseRetry::kWindowMs));
    retry.reset();
    CHECK(retry.should_retry(5000));
    CHECK(!emss_should_latch_sync_append(true, true));
    CHECK(!emss_should_latch_sync_append(false, false));
    CHECK(emss_should_latch_sync_append(false, true));
    CHECK_EQ(std::string(emss_video_mime_for_stream(1920, 1080, 42)),
             std::string("video/mp4; codecs=\"avc1.64002A\""));
    CHECK_EQ(std::string(emss_video_mime_for_stream(2560, 1440, 51)),
             std::string("video/mp4; codecs=\"avc1.640033\""));
    const EmssVideoLimits t55 = emss_tizen_video_limits(false);
    CHECK_EQ(std::string(emss_video_mime_for_stream(2560, 1440, 51, t55)),
             std::string("video/mp4; codecs=\"avc1.64002A\""));
    CHECK(!emss_resolution_within_limits(2560, 1440, 51, t55));
    CHECK(emss_resolution_within_limits(1920, 1080, 42, t55));
    CHECK_EQ(emss_inferred_level_idc(1920, 1080, 0, t55), uint8_t{42});
    EmssAttachRetry attach;
    CHECK(attach.should_retry(100));
    CHECK(!attach.should_retry(100 + EmssAttachRetry::kWindowMs));
    EmssFailureSurfacePolicy fail_surface;
    CHECK(fail_surface.note_failure(1000));
    CHECK(!fail_surface.can_surface(false, 1100));
    CHECK(fail_surface.can_surface(true, 1100));
    CHECK(fail_surface.can_surface(false, 1000 + EmssFailureSurfacePolicy::kMaxDeferMs));

    // Android configure tier ladder and dequeue input classification.
    const auto api30 = mediacodec_configure_attempts(30);
    CHECK(api30.size() == 3u && api30[0].set_low_latency && !api30[1].set_low_latency && !api30[2].set_max_input_size);
    const auto api29 = mediacodec_configure_attempts(29);
    CHECK(api29.size() == 2u && !api29[0].set_low_latency && !api29[1].set_max_input_size);
    CHECK_EQ(classify_dequeue_input_result(0, -1), DequeueInputResult::BufferReady);
    CHECK_EQ(classify_dequeue_input_result(-1, -1), DequeueInputResult::TryAgainLater);
    CHECK_EQ(classify_dequeue_input_result(-2, -1), DequeueInputResult::Error);

    // Android AMediaCodec_setOutputSurface hot-swap policy (API 24+ dlsym vs API 21-23 / error reconfigure).
    CHECK_EQ(surface_swap_action(21, true, true), SurfaceSwapAction::Reconfigure);
    CHECK_EQ(surface_swap_action(22, true, true), SurfaceSwapAction::Reconfigure);
    CHECK_EQ(surface_swap_action(23, true, true), SurfaceSwapAction::Reconfigure);
    CHECK_EQ(surface_swap_action(24, false, true), SurfaceSwapAction::Reconfigure);
    CHECK_EQ(surface_swap_action(24, true, false), SurfaceSwapAction::Reconfigure);
    CHECK_EQ(surface_swap_action(24, true, true), SurfaceSwapAction::HotSwapped);
    CHECK_EQ(surface_swap_action(36, true, true), SurfaceSwapAction::HotSwapped);
    CHECK_EQ(surface_swap_action(36, true, false), SurfaceSwapAction::Reconfigure);
    CHECK_EQ(surface_swap_action(36, false, false), SurfaceSwapAction::Reconfigure);

    // Hot-swap keeps decoder configured & decoding deltas seamlessly while gently arming PLI;
    // fallback surface replacement tears down decoder and gates on IDR+CSD reconfigure.
    {
        const H264Csd csd = make_csd(0x42, 0xCE);
        MediaCodecSinkPolicy swap_pol;
        swap_pol.set_surface_ready(true);
        CHECK(swap_pol.take_keyframe_request());
        CHECK_EQ(swap_pol.offer_video(0, true, 1000, csd).decision, MediaCodecVideoDecision::NeedConfigure);
        swap_pol.note_decoder_configured(csd);
        swap_pol.note_video_fed();
        CHECK(swap_pol.decoder_configured());
        CHECK(!swap_pol.awaiting_keyframe());
        CHECK(!swap_pol.take_keyframe_request());

        swap_pol.note_surface_hot_swapped();
        CHECK(swap_pol.surface_ready());
        CHECK(swap_pol.decoder_configured());
        CHECK(!swap_pol.awaiting_keyframe());
        // Mirror exact production order in Stream::process_video_frame(): a delta P-frame fed
        // immediately after hot-swap MUST pass without teardown AND MUST NOT wipe the armed PLI
        // request before WebRTC polls take_keyframe_request().
        CHECK_EQ(swap_pol.offer_video(0, false, 2500, {}).decision, MediaCodecVideoDecision::Accept);
        swap_pol.note_video_fed(false);
        CHECK(swap_pol.take_keyframe_request());
        CHECK(!swap_pol.take_keyframe_request());

        // When an actual IDR commits before take_keyframe_request(), the PLI is satisfied and cleared.
        swap_pol.note_surface_hot_swapped();
        CHECK_EQ(swap_pol.offer_video(0, true, 3250, csd).decision, MediaCodecVideoDecision::Accept);
        swap_pol.note_video_fed(true);
        CHECK(!swap_pol.take_keyframe_request());

        // Fallback path on API 21-23 or non-AMEDIA_OK: must unconfigure and gate until IDR+CSD.
        swap_pol.note_surface_replaced();
        CHECK(swap_pol.surface_ready());
        CHECK(!swap_pol.decoder_configured());
        CHECK(swap_pol.awaiting_keyframe());
        CHECK(swap_pol.take_keyframe_request());
        CHECK_EQ(swap_pol.offer_video(0, false, 4000, {}).decision, MediaCodecVideoDecision::DropGate);
        CHECK_EQ(swap_pol.offer_video(0, true, 5500, csd).decision, MediaCodecVideoDecision::NeedConfigure);
    }

    // Shared webOS NDL v2 audio-wait fallback & resolution capability gate.
    CHECK_EQ(audio_wait_step(1499, false, false, false), AudioWaitAction::Wait);
    CHECK_EQ(audio_wait_step(1500, false, false, false), AudioWaitAction::OpenAudioNow);
    CHECK_EQ(audio_wait_step(1500, false, true, false), AudioWaitAction::LoadVideoOnly);
    CHECK_EQ(audio_wait_step(6000, false, false, true), AudioWaitAction::FailVideo);
    CHECK_EQ(audio_wait_step(6000, true, false, false), AudioWaitAction::FailVideo);
    CHECK(video_capability_supports_resolution(0, 0, 2560, 1440));
    CHECK(!video_capability_supports_resolution(1920, 1080, 2560, 1440));
    CHECK(!video_capability_supports_resolution(3840, 2160, 0, 1080));
}

}  // namespace

int main() {
    test_session_close_reopen_contract();
    test_background_resume_contract();
    test_truthful_error_and_drop_accounting();
    test_audio_buffer_and_queue_ordering_contract();
    test_aspect_close_retry_and_teardown_parity();
    if (g_fail != 0) {
        std::fprintf(stderr, "media-sink-contract: %d/%d checks FAILED\n", g_fail, g_checks);
        return 1;
    }
    std::printf("media-sink-contract: %d checks passed\n", g_checks);
    return 0;
}
