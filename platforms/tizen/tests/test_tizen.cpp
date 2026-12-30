// Host tests for Tizen pure logic: EMSS sink policy, remote/gamepad mapping and OS capability
// thresholds. No Emscripten, SDL or Samsung headers are needed.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#define XC_HTTP_POLICY_ONLY
#include "atomic64.hpp"
#include "client_cert.hpp"
#include "http.hpp"
#include "adapters/emss_media_sink_policy.hpp"
#include "adapters/tizen_http_policy.hpp"
#include "adapters/tizen_input_map.hpp"
#include "adapters/tizen_platform_info.hpp"

using namespace xs;
using namespace xs::tizen;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        g_checks++;                                                                          \
        if (!(cond)) {                                                                       \
            g_fail++;                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
        }                                                                                    \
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

static bool near(double a, double b, double eps = 1e-6) { return std::fabs(a - b) <= eps; }

// Source plus both tracks open: the state a healthy EMSS pipeline reaches before packets flow.
static void open_all(EmssMediaSinkPolicy &policy) {
    policy.note_source_open();
    policy.note_video_track_open();
    policy.note_audio_track_open();
}

static void test_emss_policy() {
    EmssMediaSinkPolicy p;
    p.set_video_info(1920, 1080, 60);
    CHECK(!p.source_open());
    CHECK(!p.take_keyframe_request());

    // Before the source opens, accepted video is rejected without advancing the gate.
    auto offer = p.offer_video(0, true, 1000);
    CHECK(offer.decision == EmssVideoDecision::DropNotOpen);
    CHECK_EQ(p.video_dropped_not_open(), uint64_t{1});
    CHECK_EQ(p.video_fed(), uint64_t{0});

    // Opening requires an IDR and arms one keyframe request.
    open_all(p);
    CHECK(p.source_open());
    CHECK(p.awaiting_keyframe());
    CHECK(p.keyframe_request_pending());
    CHECK_EQ(p.video_resync_requests(), uint64_t{1});
    CHECK(p.take_keyframe_request());
    CHECK(!p.take_keyframe_request());

    // Delta frames before the first IDR are dropped and re-arm the request once.
    offer = p.offer_video(0, false, 1000);
    CHECK(offer.decision == EmssVideoDecision::DropGate);
    CHECK_EQ(p.video_dropped_gate(), uint64_t{1});
    CHECK_EQ(p.video_resync_requests(), uint64_t{2});
    offer = p.offer_video(0, false, 1500);
    CHECK(offer.decision == EmssVideoDecision::DropGate);
    CHECK_EQ(p.video_dropped_gate(), uint64_t{2});
    // Already pending: a second delta does not double-count the arm.
    CHECK_EQ(p.video_resync_requests(), uint64_t{2});
    CHECK(p.take_keyframe_request());
    CHECK(!p.take_keyframe_request());

    // The first accepted keyframe is uncommitted until note_video_fed() confirms append.
    offer = p.offer_video(0, true, 1000);
    CHECK(offer.decision == EmssVideoDecision::Accept);
    CHECK(p.awaiting_keyframe());
    CHECK(!p.opened());
    CHECK_EQ(p.video_fed(), uint64_t{0});
    CHECK(near(offer.timing.pts, 0.0));
    CHECK(near(offer.timing.dts, 0.0));
    CHECK(near(offer.timing.duration, 1.0 / 60.0));
    p.note_video_fed(1000, offer.timing);
    CHECK(!p.awaiting_keyframe());
    CHECK(p.opened());
    CHECK(!p.keyframe_request_pending());
    CHECK_EQ(p.video_fed(), uint64_t{1});

    // RTP delta sets duration; duplicate/backwards timestamps keep a positive duration.
    offer = p.offer_video(0, false, 2500);
    CHECK(offer.decision == EmssVideoDecision::Accept);
    CHECK(near(offer.timing.pts, 1.0 / 60.0));
    CHECK(near(offer.timing.duration, 1500.0 / 90000.0));
    p.note_video_fed(2500, offer.timing);
    offer = p.offer_video(0, false, 2500);
    CHECK(offer.decision == EmssVideoDecision::Accept);
    CHECK(offer.timing.pts > 1.0 / 60.0);
    CHECK(near(offer.timing.duration, 1500.0 / 90000.0));
    p.note_video_fed(2500, offer.timing);
    offer = p.offer_video(0, false, 1000);
    CHECK(offer.decision == EmssVideoDecision::Accept);
    CHECK(near(offer.timing.duration, 1500.0 / 90000.0));
    p.note_video_fed(1000, offer.timing);
    // Backwards RTP timestamp must not rewind video_last_rtp_.
    offer = p.offer_video(0, false, 3400);
    CHECK(offer.decision == EmssVideoDecision::Accept);
    CHECK(near(offer.timing.duration, 900.0 / 90000.0));

    // RTP 32-bit wrap unwraps as a positive delta.
    EmssMediaSinkPolicy wrap;
    wrap.set_video_info(1920, 1080, 60);
    open_all(wrap);
    auto first = wrap.offer_video(0, true, 0xFFFFFF00u);
    CHECK(first.decision == EmssVideoDecision::Accept);
    wrap.note_video_fed(0xFFFFFF00u, first.timing);
    auto wrapped = wrap.offer_video(0, false, 0x2228u);
    CHECK(wrapped.decision == EmssVideoDecision::Accept);
    CHECK(near(wrapped.timing.duration, 9000.0 / 90000.0));
    CHECK(near(wrapped.timing.pts, first.timing.pts + 1.0 / 60.0));

    // Pause epoch transition rejects stale pre-pause feeds and requires a fresh IDR.
    EmssMediaSinkPolicy epoch;
    open_all(epoch);
    auto ep0 = epoch.offer_video(0, true, 0);
    CHECK(ep0.decision == EmssVideoDecision::Accept);
    epoch.note_video_fed(0, ep0.timing);
    epoch.set_feed_epoch(7);
    CHECK(epoch.awaiting_keyframe());
    CHECK(!epoch.feed_epoch_current(0));
    CHECK(epoch.offer_video(0, true, 3000).decision == EmssVideoDecision::DropEpoch);
    CHECK_EQ(epoch.video_dropped_epoch(), uint64_t{1});
    CHECK(epoch.offer_video(7, false, 3000).decision == EmssVideoDecision::DropGate);
    CHECK(epoch.take_keyframe_request());
    CHECK(epoch.offer_video(7, true, 3000).decision == EmssVideoDecision::Accept);

    // Background drops both video and audio, suppresses requests and needs an IDR on resume.
    EmssMediaSinkPolicy bg;
    open_all(bg);
    auto bg0 = bg.offer_video(0, true, 0);
    CHECK(bg0.decision == EmssVideoDecision::Accept);
    bg.note_video_fed(0, bg0.timing);
    bg.set_background(true);
    CHECK(!bg.audio_reset_pending());
    CHECK(bg.offer_video(0, false, 3000).decision == EmssVideoDecision::DropBackground);
    CHECK(bg.offer_video(0, true, 3000).decision == EmssVideoDecision::DropBackground);
    CHECK_EQ(bg.video_dropped_background(), uint64_t{2});
    CHECK(!bg.take_keyframe_request());
    CHECK_EQ(bg.offer_audio(0, 960).decision, EmssAudioDecision::DropBackground);
    CHECK_EQ(bg.audio_dropped_background_samples(), uint64_t{960});
    bg.set_background(false);
    CHECK(bg.audio_reset_pending());
    CHECK(bg.take_audio_reset_pending());
    CHECK(!bg.take_audio_reset_pending());
    CHECK(bg.awaiting_keyframe());
    CHECK(bg.take_keyframe_request());
    CHECK(bg.offer_video(0, false, 3000).decision == EmssVideoDecision::DropGate);
    auto bg1 = bg.offer_video(0, true, 3000);
    CHECK(bg1.decision == EmssVideoDecision::Accept);
    bg.note_video_fed(3000, bg1.timing);

    // Decoder errors return to the IDR gate.
    bg.note_video_error();
    CHECK(bg.awaiting_keyframe());
    CHECK(bg.take_keyframe_request());
    CHECK_EQ(bg.video_errors(), uint64_t{1});
    CHECK(bg.offer_video(0, false, 3000).decision == EmssVideoDecision::DropGate);
    CHECK(bg.offer_video(0, true, 3000).decision == EmssVideoDecision::Accept);

    // Source close also closes the video gate.
    bg.note_source_closed();
    CHECK(!bg.source_open());
    CHECK(bg.offer_video(0, true, 3000).decision == EmssVideoDecision::DropNotOpen);

    // Audio offered before the EMSS source opens is dropped without advancing PTS.
    EmssMediaSinkPolicy closed_audio;
    CHECK(closed_audio.offer_audio(0, 960).decision == EmssAudioDecision::DropNotOpen);
    CHECK_EQ(closed_audio.audio_dropped_not_open_samples(), uint64_t{960});
    CHECK_EQ(closed_audio.audio_fed_samples(), uint64_t{0});
    CHECK(near(closed_audio.offer_audio(0, 480).timing.pts, 0.0));
    CHECK_EQ(closed_audio.audio_dropped_samples(), uint64_t{1440});
    open_all(closed_audio);
    auto first_open_audio = closed_audio.offer_audio(0, 960);
    CHECK(first_open_audio.decision == EmssAudioDecision::Accept);
    CHECK(near(first_open_audio.timing.pts, 0.0));
    CHECK_EQ(closed_audio.audio_fed_samples(), uint64_t{0});
    closed_audio.note_audio_fed(960);
    CHECK_EQ(closed_audio.audio_fed_samples(), uint64_t{960});

    // Audio timing steps by samples at 48 kHz only after note_audio_fed() commits.
    EmssMediaSinkPolicy audio;
    open_all(audio);
    auto a0 = audio.offer_audio(0, 960);
    CHECK(a0.decision == EmssAudioDecision::Accept);
    CHECK(near(a0.timing.pts, 0.0));
    CHECK(near(a0.timing.dts, 0.0));
    CHECK(near(a0.timing.duration, 960.0 / 48000.0));
    CHECK_EQ(audio.audio_fed_samples(), uint64_t{0});
    // Uncommitted offer does not advance PTS or sample counter.
    auto a0_retry = audio.offer_audio(0, 960);
    CHECK(a0_retry.decision == EmssAudioDecision::Accept);
    CHECK(near(a0_retry.timing.pts, 0.0));
    CHECK_EQ(audio.audio_fed_samples(), uint64_t{0});
    audio.note_audio_fed(960);
    CHECK_EQ(audio.audio_fed_samples(), uint64_t{960});
    auto a1 = audio.offer_audio(0, 480);
    CHECK(a1.decision == EmssAudioDecision::Accept);
    CHECK(near(a1.timing.pts, 960.0 / 48000.0));
    CHECK(near(a1.timing.duration, 480.0 / 48000.0));
    CHECK_EQ(audio.audio_fed_samples(), uint64_t{960});
    audio.note_audio_fed(480);
    CHECK_EQ(audio.audio_fed_samples(), uint64_t{1440});
    audio.note_audio_fed(0);
    CHECK_EQ(audio.audio_fed_samples(), uint64_t{1440});
    CHECK(near(audio.offer_audio(0, 480).timing.pts, 1440.0 / 48000.0));
    audio.set_feed_epoch(3);
    CHECK(audio.offer_audio(0, 960).decision == EmssAudioDecision::DropEpoch);
    CHECK_EQ(audio.audio_dropped_epoch_samples(), uint64_t{960});
    CHECK_EQ(audio.audio_dropped_samples(), uint64_t{960});
    CHECK(audio.offer_audio(3, 0).decision == EmssAudioDecision::DropInvalid);
    CHECK_EQ(audio.audio_invalid(), uint64_t{1});

    // Sink close/reopen resets the policy timeline, flags and counters for a fresh stream.
    {
        EmssMediaSinkPolicy reopen;
        reopen.set_video_info(1920, 1080, 60);
        open_all(reopen);
        auto rv0 = reopen.offer_video(0, true, 0);
        CHECK(rv0.decision == EmssVideoDecision::Accept);
        reopen.note_video_fed(0, rv0.timing);
        auto ra0 = reopen.offer_audio(0, 960);
        CHECK(ra0.decision == EmssAudioDecision::Accept);
        CHECK_EQ(reopen.audio_fed_samples(), uint64_t{0});
        reopen.note_audio_fed(960);
        CHECK(reopen.video_fed() > 0);
        CHECK_EQ(reopen.audio_fed_samples(), uint64_t{960});
        reopen.reset();
        CHECK(!reopen.source_open());
        CHECK(!reopen.background());
        CHECK_EQ(reopen.video_fed(), uint64_t{0});
        CHECK_EQ(reopen.video_errors(), uint64_t{0});
        CHECK_EQ(reopen.audio_fed_samples(), uint64_t{0});
        CHECK_EQ(reopen.audio_dropped_samples(), uint64_t{0});
        CHECK_EQ(reopen.audio_dropped_not_open_samples(), uint64_t{0});
        CHECK(reopen.awaiting_keyframe());
        CHECK(reopen.offer_video(0, true, 0).decision == EmssVideoDecision::DropNotOpen);
        CHECK(reopen.offer_audio(0, 960).decision == EmssAudioDecision::DropNotOpen);
        reopen.set_video_info(1920, 1080, 60);
        open_all(reopen);
        const auto fresh_video = reopen.offer_video(0, true, 0);
        CHECK(fresh_video.decision == EmssVideoDecision::Accept);
        CHECK(near(fresh_video.timing.pts, 0.0));
        const auto fresh_audio = reopen.offer_audio(0, 960);
        CHECK(fresh_audio.decision == EmssAudioDecision::Accept);
        CHECK(near(fresh_audio.timing.pts, 0.0));
    }

    // Saturation helper keeps counters bounded.
    uint64_t value = 0;
    EmssMediaSinkPolicy::add_bounded(value, 7, 10);
    CHECK_EQ(value, uint64_t{7});
    EmssMediaSinkPolicy::add_bounded(value, 9, 10);
    CHECK_EQ(value, uint64_t{10});
    EmssMediaSinkPolicy::add_bounded(value, 1, 10);
    CHECK_EQ(value, uint64_t{10});

    p.reset();
    CHECK_EQ(p.video_fed(), uint64_t{0});
    CHECK_EQ(p.video_errors(), uint64_t{0});
    CHECK(!p.source_open());
    CHECK(!p.background());
}

// Per-track open gating: a track that is not open must never be offered packets, and each track
// gates independently of the other.
static void test_emss_track_gating() {
    // Source open alone is not enough for either track.
    EmssMediaSinkPolicy p;
    p.note_source_open();
    CHECK(!p.video_ready());
    CHECK(!p.audio_ready());
    CHECK(p.offer_video(0, true, 0).decision == EmssVideoDecision::DropNotOpen);
    CHECK(p.offer_audio(0, 960).decision == EmssAudioDecision::DropNotOpen);
    CHECK_EQ(p.video_dropped_not_open(), uint64_t{1});
    CHECK_EQ(p.audio_dropped_not_open_samples(), uint64_t{960});
    CHECK_EQ(p.video_fed(), uint64_t{0});
    CHECK_EQ(p.audio_fed_samples(), uint64_t{0});

    // Video opens without audio: video flows from an IDR, audio stays gated.
    p.note_video_track_open();
    CHECK(p.video_ready());
    CHECK(!p.audio_ready());
    CHECK(p.take_keyframe_request());
    CHECK(p.offer_video(0, false, 0).decision == EmssVideoDecision::DropGate);
    auto v0 = p.offer_video(0, true, 0);
    CHECK(v0.decision == EmssVideoDecision::Accept);
    p.note_video_fed(0, v0.timing);
    CHECK(p.offer_audio(0, 960).decision == EmssAudioDecision::DropNotOpen);

    // Audio opens without disturbing the running video gate.
    p.note_audio_track_open();
    CHECK(p.audio_ready());
    CHECK(!p.awaiting_keyframe());
    CHECK(p.offer_video(0, false, 3000).decision == EmssVideoDecision::Accept);
    CHECK(p.offer_audio(0, 960).decision == EmssAudioDecision::Accept);
    // Repeated open (IsOpen fallback after OnTrackOpen) is idempotent and never re-gates video.
    p.note_video_track_open();
    CHECK(!p.awaiting_keyframe());
    CHECK(p.offer_video(0, false, 6000).decision == EmssVideoDecision::Accept);

    // Video track closed: video re-gates, audio keeps flowing. A clean close is not a decoder
    // error: no error count and no keyframe request until the track re-opens.
    p.note_video_track_closed();
    CHECK(!p.video_ready());
    CHECK(p.audio_ready());
    CHECK(!p.keyframe_request_pending());
    CHECK_EQ(p.video_errors(), uint64_t{0});
    CHECK(p.offer_video(0, true, 9000).decision == EmssVideoDecision::DropNotOpen);
    CHECK_EQ(p.video_errors(), uint64_t{0});
    CHECK(!p.keyframe_request_pending());
    CHECK(p.offer_audio(0, 960).decision == EmssAudioDecision::Accept);
    // Re-open needs a fresh IDR again.
    p.note_video_track_open();
    CHECK(p.keyframe_request_pending());
    CHECK(p.offer_video(0, false, 9000).decision == EmssVideoDecision::DropGate);
    auto v1 = p.offer_video(0, true, 9000);
    CHECK(v1.decision == EmssVideoDecision::Accept);
    p.note_video_fed(9000, v1.timing);

    // Audio track closed: audio drops are counted as not open, video keeps flowing.
    p.note_audio_track_closed();
    CHECK(!p.audio_ready());
    CHECK(p.offer_audio(0, 480).decision == EmssAudioDecision::DropNotOpen);
    CHECK_EQ(p.audio_dropped_not_open_samples(), uint64_t{2400});
    CHECK(p.offer_video(0, false, 12000).decision == EmssVideoDecision::Accept);

    // Source close and full reset clear both track flags.
    open_all(p);
    p.note_source_closed();
    CHECK(!p.video_track_open());
    CHECK(!p.audio_track_open());
    open_all(p);
    p.reset();
    CHECK(!p.video_track_open());
    CHECK(!p.audio_track_open());
    CHECK(p.offer_video(0, true, 0).decision == EmssVideoDecision::DropNotOpen);

    // Track open before the source opens (callback order is not guaranteed) still gates on source.
    EmssMediaSinkPolicy early;
    early.note_video_track_open();
    early.note_audio_track_open();
    CHECK(early.offer_video(0, true, 0).decision == EmssVideoDecision::DropNotOpen);
    CHECK(early.offer_audio(0, 960).decision == EmssAudioDecision::DropNotOpen);
    early.note_source_open();
    CHECK(early.offer_video(0, true, 0).decision == EmssVideoDecision::Accept);
    CHECK(early.offer_audio(0, 960).decision == EmssAudioDecision::Accept);
}

// Legacy EMSS that never reports an open track must not drop packets forever.
static void test_emss_track_open_fallback() {
    constexpr int64_t kT0 = 10000;
    EmssMediaSinkPolicy p;
    p.note_source_open(kT0);
    auto fb = p.poll_track_open_fallback(kT0 + EmssMediaSinkPolicy::kTrackOpenFallbackMs - 1);
    CHECK(!fb.video && !fb.audio);
    CHECK(!p.video_ready());
    CHECK(p.offer_video(0, true, 0).decision == EmssVideoDecision::DropNotOpen);

    // Timeout opens both tracks once; video re-gates on an IDR and arms a keyframe request.
    CHECK(p.take_keyframe_request());
    fb = p.poll_track_open_fallback(kT0 + EmssMediaSinkPolicy::kTrackOpenFallbackMs);
    CHECK(fb.video && fb.audio);
    CHECK(p.video_ready() && p.audio_ready());
    CHECK(p.keyframe_request_pending());
    CHECK(p.offer_video(0, false, 0).decision == EmssVideoDecision::DropGate);
    auto v0 = p.offer_video(0, true, 0);
    CHECK(v0.decision == EmssVideoDecision::Accept);
    p.note_video_fed(0, v0.timing);
    CHECK(p.offer_audio(0, 960).decision == EmssAudioDecision::Accept);
    fb = p.poll_track_open_fallback(kT0 + 5000);
    CHECK(!fb.video && !fb.audio);

    // A track the platform explicitly closed is never auto-opened; the other track still is.
    EmssMediaSinkPolicy closed;
    closed.note_source_open(kT0);
    closed.note_video_track_closed();
    fb = closed.poll_track_open_fallback(kT0 + 5000);
    CHECK(!fb.video);
    CHECK(fb.audio);
    CHECK(!closed.video_ready());
    CHECK(closed.audio_ready());

    // An explicit close after a normal open also blocks the fallback.
    EmssMediaSinkPolicy reopened;
    reopened.note_source_open(kT0);
    reopened.note_audio_track_open();
    reopened.note_audio_track_closed();
    CHECK(!reopened.poll_track_open_fallback(kT0 + 5000).audio);

    // A reported open track needs no fallback, and a new source generation clears the close flag.
    EmssMediaSinkPolicy opened;
    opened.note_source_open(kT0);
    opened.note_video_track_open();
    CHECK(!opened.poll_track_open_fallback(kT0 + 5000).video);
    closed.note_source_closed();
    closed.note_source_open(kT0 + 6000);
    CHECK(closed.poll_track_open_fallback(kT0 + 6000 + EmssMediaSinkPolicy::kTrackOpenFallbackMs).video);

    // The fallback never fires while the source is closed.
    EmssMediaSinkPolicy never_open;
    CHECK(!never_open.poll_track_open_fallback(kT0 + 99999).video);
}

// The source-open transition is reported twice (listener and Open() completion). The duplicate
// must not re-gate flowing video or re-arm a keyframe request; a real close/reopen still does.
static void test_emss_duplicate_source_open() {
    EmssMediaSinkPolicy p;
    CHECK(p.note_source_open());
    p.note_video_track_open();
    p.note_audio_track_open();
    CHECK(p.take_keyframe_request());
    auto v0 = p.offer_video(0, true, 0);
    CHECK(v0.decision == EmssVideoDecision::Accept);
    p.note_video_fed(0, v0.timing);
    CHECK(p.opened());

    CHECK(!p.note_source_open());
    CHECK(p.opened());
    CHECK(!p.awaiting_keyframe());
    CHECK(!p.keyframe_request_pending());
    CHECK(p.offer_video(0, false, 3000).decision == EmssVideoDecision::Accept);

    p.note_source_closed();
    CHECK(p.note_source_open());
    CHECK(p.awaiting_keyframe());
    p.reset();
    CHECK(p.note_source_open());
}

// AppendPacketAsync is primary; sync AppendPacket is latched only when async fails before any
// async append has succeeded.
static void test_emss_sync_append_latch() {
    CHECK(emss_should_latch_sync_append(false, true));
    CHECK(!emss_should_latch_sync_append(true, true));
    CHECK(!emss_should_latch_sync_append(false, false));
    CHECK(!emss_should_latch_sync_append(true, false));
}

// video_frame() reports true only for an appended frame; every drop is false so Stream does not
// count it as a delivered first frame.
static void test_emss_video_accept_contract() {
    CHECK(emss_video_accepted(EmssVideoDecision::Accept));
    CHECK(!emss_video_accepted(EmssVideoDecision::DropNotOpen));
    CHECK(!emss_video_accepted(EmssVideoDecision::DropGate));
    CHECK(!emss_video_accepted(EmssVideoDecision::DropEpoch));
    CHECK(!emss_video_accepted(EmssVideoDecision::DropBackground));

    // Audio mirrors video: only an Accept offer is appended, every drop reports false.
    CHECK(emss_audio_accepted(EmssAudioDecision::Accept));
    CHECK(!emss_audio_accepted(EmssAudioDecision::DropNotOpen));
    CHECK(!emss_audio_accepted(EmssAudioDecision::DropInvalid));
    CHECK(!emss_audio_accepted(EmssAudioDecision::DropEpoch));
    CHECK(!emss_audio_accepted(EmssAudioDecision::DropBackground));
    EmssMediaSinkPolicy audio_gate;
    audio_gate.note_source_open();
    audio_gate.note_video_track_open();
    CHECK(!emss_audio_accepted(audio_gate.offer_audio(0, 960).decision));
    audio_gate.note_audio_track_open();
    auto accepted_audio = audio_gate.offer_audio(0, 960);
    CHECK(emss_audio_accepted(accepted_audio.decision));
    CHECK_EQ(audio_gate.audio_fed_samples(), uint64_t{0});
    audio_gate.note_audio_fed(960);
    CHECK_EQ(audio_gate.audio_fed_samples(), uint64_t{960});

    EmssMediaSinkPolicy p;
    CHECK(!emss_video_accepted(p.offer_video(0, true, 0).decision));
    open_all(p);
    CHECK(!emss_video_accepted(p.offer_video(0, false, 0).decision));
    auto v0 = p.offer_video(0, true, 0);
    CHECK(emss_video_accepted(v0.decision));
    CHECK_EQ(p.video_fed(), uint64_t{0});
    p.note_video_fed(0, v0.timing);
    CHECK_EQ(p.video_fed(), uint64_t{1});

    // Uncompressed PCM packets are random-access points.
    CHECK(EmssMediaSinkPolicy::kPcmPacketIsKeyFrame);
}

// Legacy EMSS refuses Close() while a play/pause transition or Open() is in flight; the sink
// retries for a bounded window then tears down anyway so session 2 never inherits session 1.
static void test_emss_close_retry_window() {
    constexpr int64_t kT0 = 10000;
    EmssCloseRetry retry;
    CHECK(retry.should_retry(kT0));
    CHECK(retry.should_retry(kT0 + EmssCloseRetry::kWindowMs - 1));
    CHECK(!retry.should_retry(kT0 + EmssCloseRetry::kWindowMs));
    CHECK(!retry.should_retry(kT0 + EmssCloseRetry::kWindowMs + 5000));

    // The window starts at the first refusal, not at construction, and restarts after reset().
    EmssCloseRetry late;
    CHECK(late.should_retry(kT0 + 60000));
    CHECK(late.should_retry(kT0 + 60000 + EmssCloseRetry::kWindowMs - 1));
    retry.reset();
    CHECK(retry.should_retry(kT0 + 90000));
    CHECK(!retry.should_retry(kT0 + 90000 + EmssCloseRetry::kWindowMs));

    // Close then second session on the same policy: the new source open restarts the track-open
    // fallback clock, so a legacy source that never reports OnTrackOpen is still fed afterwards.
    EmssMediaSinkPolicy p;
    p.set_video_info(1920, 1080, 60);
    CHECK(p.note_source_open(kT0));
    p.note_video_track_open();
    p.note_audio_track_open();
    p.note_source_closed();
    p.reset();
    p.set_video_info(1920, 1080, 60);
    CHECK(p.note_source_open(kT0 + 20000));
    CHECK(!p.video_ready());
    const auto fb = p.poll_track_open_fallback(kT0 + 20000 + EmssMediaSinkPolicy::kTrackOpenFallbackMs);
    CHECK(fb.video);
    CHECK(fb.audio);
    CHECK(p.offer_video(0, true, 0).decision == EmssVideoDecision::Accept);
}

static void test_emss_two_phase_and_controls() {
    // Two-phase video accounting: failed or uncommitted offers do not advance video_fed_,
    // clear await_keyframe_, clear keyframe_request_pending_, or advance PTS/RTP state.
    EmssMediaSinkPolicy p;
    p.set_video_info(1920, 1080, 60);
    open_all(p);
    CHECK(p.awaiting_keyframe());
    CHECK(p.keyframe_request_pending());
    const auto uncommitted = p.offer_video(0, true, 5000);
    CHECK(uncommitted.decision == EmssVideoDecision::Accept);
    CHECK(p.awaiting_keyframe());
    CHECK(!p.opened());
    CHECK(p.keyframe_request_pending());
    CHECK_EQ(p.video_fed(), uint64_t{0});
    CHECK(near(uncommitted.timing.pts, 0.0));
    // A delta frame offered before note_video_fed() is still gated.
    CHECK(p.offer_video(0, false, 6500).decision == EmssVideoDecision::DropGate);
    CHECK_EQ(p.video_fed(), uint64_t{0});
    // Simulating append failure leaves video_fed_ at 0 and keeps the IDR gate armed.
    p.note_video_error();
    CHECK_EQ(p.video_fed(), uint64_t{0});
    CHECK_EQ(p.video_errors(), uint64_t{1});
    CHECK(p.awaiting_keyframe());
    // Retry keyframe starts cleanly at PTS 0 and commits only on note_video_fed().
    const auto retry = p.offer_video(0, true, 8000);
    CHECK(retry.decision == EmssVideoDecision::Accept);
    CHECK(near(retry.timing.pts, 0.0));
    CHECK_EQ(p.video_fed(), uint64_t{0});
    p.note_video_fed(8000, retry.timing);
    CHECK_EQ(p.video_fed(), uint64_t{1});
    CHECK(p.opened());
    CHECK(!p.awaiting_keyframe());
    CHECK(!p.keyframe_request_pending());
    const auto delta = p.offer_video(0, false, 9500);
    CHECK(delta.decision == EmssVideoDecision::Accept);
    CHECK(near(delta.timing.pts, 1.0 / 60.0));
    CHECK(near(delta.timing.duration, 1500.0 / 90000.0));
    CHECK_EQ(p.video_fed(), uint64_t{1});
    p.note_video_fed(9500, delta.timing);
    CHECK_EQ(p.video_fed(), uint64_t{2});

    // Audio decoder reset flag is raised only on background resume, consumed once, and cleared
    // on full policy reset.
    EmssMediaSinkPolicy audio_reset;
    CHECK(!audio_reset.audio_reset_pending());
    CHECK(!audio_reset.take_audio_reset_pending());
    audio_reset.set_background(true);
    CHECK(!audio_reset.audio_reset_pending());
    audio_reset.set_background(false);
    CHECK(audio_reset.audio_reset_pending());
    CHECK(audio_reset.take_audio_reset_pending());
    CHECK(!audio_reset.audio_reset_pending());
    CHECK(!audio_reset.take_audio_reset_pending());
    audio_reset.set_background(true);
    audio_reset.set_background(false);
    CHECK(audio_reset.audio_reset_pending());
    audio_reset.reset();
    CHECK(!audio_reset.audio_reset_pending());

    // Aspect ratio Fit (0 -> "contain") vs Stretch (1 -> "fill"), clamping unknown values to Fit.
    CHECK_EQ(emss_normalize_aspect_mode(0), 0);
    CHECK_EQ(emss_normalize_aspect_mode(1), 1);
    CHECK_EQ(emss_normalize_aspect_mode(-1), 0);
    CHECK_EQ(emss_normalize_aspect_mode(2), 0);
    CHECK_EQ(std::string(emss_aspect_object_fit(0)), std::string("contain"));
    CHECK_EQ(std::string(emss_aspect_object_fit(1)), std::string("fill"));
    CHECK_EQ(std::string(emss_aspect_object_fit(-1)), std::string("contain"));
    CHECK_EQ(std::string(emss_aspect_object_fit(99)), std::string("contain"));
}

static void test_input_map() {
    CHECK(map_key(kKeyReturn) == UiAction::Back);
    CHECK(map_key(kKeyExit) == UiAction::Exit);
    CHECK(map_key(kKeyBackspace) == UiAction::Back);
    CHECK(map_key(kKeyEscape) == UiAction::Back);
    CHECK(map_key(kKeyEnter) == UiAction::Confirm);
    CHECK(map_key(kKeyUp) == UiAction::Up);
    CHECK(map_key(kKeyDown) == UiAction::Down);
    CHECK(map_key(kKeyLeft) == UiAction::Left);
    CHECK(map_key(kKeyRight) == UiAction::Right);
    CHECK(map_key(kKeyInfo) == UiAction::Menu);
    CHECK(map_key(kKeyColorF0Red) == UiAction::None);
    CHECK(map_key(kKeyMediaPlayPause) == UiAction::None);
    CHECK(map_key(0) == UiAction::None);

    // Numeric DOM keyCodes 37-40 map to arrows only when the SDL scan code is unknown
    // (synthetic Tizen keys). Printable ASCII keys use real scan codes and never collide.
    CHECK(map_key_with_scancode(kSdlScancodeUnknown, 37) == UiAction::Left);
    CHECK(map_key_with_scancode(kSdlScancodeUnknown, 38) == UiAction::Up);
    CHECK(map_key_with_scancode(kSdlScancodeUnknown, 39) == UiAction::Right);
    CHECK(map_key_with_scancode(kSdlScancodeUnknown, 40) == UiAction::Down);
    CHECK(map_key_with_scancode(kSdlScancode5, 37) == UiAction::None);
    CHECK(map_key_with_scancode(kSdlScancodeA, 38) == UiAction::None);
    CHECK(map_key_with_scancode(kSdlScancode5, 39) == UiAction::None);
    CHECK(map_key_with_scancode(kSdlScancodeA, 40) == UiAction::None);
    CHECK(map_key_with_scancode(kSdlScancodeLeft, 0) == UiAction::Left);
    CHECK(map_key_with_scancode(kSdlScancodeRight, 0) == UiAction::Right);
    CHECK(map_key_with_scancode(kSdlScancodeUp, 0) == UiAction::Up);
    CHECK(map_key_with_scancode(kSdlScancodeDown, 0) == UiAction::Down);
    CHECK(map_key_with_scancode(kSdlScancodeReturn, 0) == UiAction::Confirm);
    CHECK(map_key_with_scancode(kSdlScancodeKPEnter, 0) == UiAction::Confirm);
    CHECK(map_key_with_scancode(kSdlScancodeEscape, 0) == UiAction::Back);
    CHECK(map_key_with_scancode(kSdlScancodeBackspace, 0) == UiAction::Back);
    CHECK(map_key_with_scancode(kSdlScancodeACBack, 0) == UiAction::Back);
    CHECK(map_key_with_scancode(kSdlScancodeMenu, 0) == UiAction::Menu);
    CHECK(map_key_with_scancode(kSdlScancodeApplication, 0) == UiAction::Menu);
    CHECK(map_key_with_scancode(kSdlScancodeUnknown, kKeyReturn) == UiAction::Back);

    CHECK_EQ(map_stream_pad_key(kKeyEnter), GamepadButton::kA);
    CHECK_EQ(map_stream_pad_key(kKeyColorF1Green), GamepadButton::kA);
    CHECK_EQ(map_stream_pad_key(kKeyReturn), GamepadButton::kB);
    CHECK_EQ(map_stream_pad_key(kKeyBackspace), GamepadButton::kB);
    CHECK_EQ(map_stream_pad_key(kKeyEscape), GamepadButton::kB);
    CHECK_EQ(map_stream_pad_key(kKeyColorF0Red), GamepadButton::kB);
    CHECK_EQ(map_stream_pad_key(kKeyColorF3Blue), GamepadButton::kX);
    CHECK_EQ(map_stream_pad_key(kKeyColorF2Yellow), GamepadButton::kY);
    CHECK_EQ(map_stream_pad_key(kKeyUp), GamepadButton::kUp);
    CHECK_EQ(map_stream_pad_key(kKeyDown), GamepadButton::kDown);
    CHECK_EQ(map_stream_pad_key(kKeyLeft), GamepadButton::kLeft);
    CHECK_EQ(map_stream_pad_key(kKeyRight), GamepadButton::kRight);
    CHECK_EQ(map_stream_pad_key(kKeyMediaPlayPause), GamepadButton::kMenu);
    CHECK_EQ(map_stream_pad_key(kKeyInfo), uint16_t{0});
    CHECK_EQ(map_stream_pad_key(kKeyExit), uint16_t{0});
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeUnknown, kKeyColorF1Green), GamepadButton::kA);
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeUnknown, 37), GamepadButton::kLeft);
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancode5, 37), uint16_t{0});
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeA, 38), uint16_t{0});
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeUp, 0), GamepadButton::kUp);
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeReturn, 0), GamepadButton::kA);
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeEscape, 0), GamepadButton::kB);
    CHECK_EQ(map_stream_pad_key_with_scancode(kSdlScancodeMenu, 0), GamepadButton::kMenu);

    CHECK(is_stream_menu_key(kKeyExit));
    CHECK(is_stream_menu_key(kKeyInfo));
    CHECK(!is_stream_menu_key(kKeyReturn));
    CHECK(!is_stream_menu_key(kKeyEnter));

    CHECK(looks_playstation("Wireless Controller (STANDARD GAMEPAD Vendor: 054c Product: 09cc)"));
    CHECK(looks_playstation("Sony DualSense"));
    CHECK(looks_playstation("DualShock 4"));
    CHECK(!looks_playstation("Xbox Wireless Controller"));
    CHECK(!looks_playstation("Standard Gamepad"));

    W3cGamepad empty;
    GamepadState none = map_w3c_gamepad(empty);
    CHECK_EQ(none.buttons, uint16_t{0});
    CHECK_EQ(none.lx, int16_t{0});

    W3cGamepad pad;
    pad.present = true;
    pad.standard_mapping = true;
    pad.axes[0] = 1.0f;
    pad.axes[1] = -0.5f;
    pad.axes[2] = -1.0f;
    pad.axes[3] = 0.25f;
    for (int i = 0; i < kW3cButtonCount; i++) pad.buttons[i] = 1.0f;
    pad.buttons[6] = 0.5f;
    pad.buttons[7] = 1.0f;
    GamepadState all = map_w3c_gamepad(pad);
    CHECK_EQ(all.buttons,
             uint16_t{GamepadButton::kA | GamepadButton::kB | GamepadButton::kX | GamepadButton::kY |
                      GamepadButton::kLB | GamepadButton::kRB | GamepadButton::kView |
                      GamepadButton::kMenu | GamepadButton::kLS | GamepadButton::kRS |
                      GamepadButton::kUp | GamepadButton::kDown | GamepadButton::kLeft |
                      GamepadButton::kRight | GamepadButton::kGuide});
    CHECK_EQ(all.lx, int16_t{32767});
    CHECK_EQ(all.ly, int16_t{16384});
    CHECK_EQ(all.rx, int16_t{-32767});
    CHECK_EQ(all.ry, int16_t{-8192});
    CHECK_EQ(all.lt, uint16_t{32768});
    CHECK_EQ(all.rt, uint16_t{65535});

    // Deadzone 0 keeps raw axes; a 50% radial deadzone rejects the small stick.
    W3cGamepad small;
    small.present = true;
    small.standard_mapping = true;
    small.axes[0] = 0.2f;
    GamepadState raw = map_w3c_gamepad(small, 0);
    CHECK_EQ(raw.lx, int16_t{6553});
    GamepadState dead = map_w3c_gamepad(small, 50);
    CHECK_EQ(dead.lx, int16_t{0});

    W3cGamepad nonstandard = pad;
    nonstandard.standard_mapping = false;
    GamepadState rejected = map_w3c_gamepad(nonstandard);
    CHECK_EQ(rejected.buttons, uint16_t{0});
    CHECK_EQ(rejected.lx, int16_t{0});
}

static void test_platform_info() {
    TizenVersion v;
    CHECK(parse_tizen_version("5.5", v));
    CHECK_EQ(v.major, 5);
    CHECK_EQ(v.minor, 5);
    CHECK(parse_tizen_version("6.0", v));
    CHECK_EQ(v.major, 6);
    CHECK_EQ(v.minor, 0);
    CHECK(parse_tizen_version("6.5", v));
    CHECK_EQ(v.major, 6);
    CHECK_EQ(v.minor, 5);
    CHECK(parse_tizen_version("8.0", v));
    CHECK_EQ(v.major, 8);
    CHECK(parse_tizen_version("Tizen 6.5 (abc)", v));
    CHECK_EQ(v.major, 6);
    CHECK_EQ(v.minor, 5);
    CHECK(parse_tizen_version("8.0.1", v));
    CHECK_EQ(v.major, 8);
    CHECK_EQ(v.minor, 0);
    CHECK(parse_tizen_version("10.0", v));
    CHECK_EQ(v.major, 10);
    CHECK(!parse_tizen_version("", v));
    CHECK(!parse_tizen_version("Tizen", v));
    CHECK(!parse_tizen_version("5", v));
    CHECK(!parse_tizen_version("5.", v));
    CHECK(!parse_tizen_version("5.x", v));
    CHECK(!parse_tizen_version("0.0", v));

    CHECK(!tizen_version_supported({5, 4}));
    CHECK(!tizen_version_supported({4, 10}));
    CHECK(tizen_version_supported({5, 5}));
    CHECK(tizen_version_supported({6, 0}));
    CHECK(tizen_version_supported({8, 0}));

    // Tizen 5.5 (Chromium 69 / legacy EMSS 1.0) caps hardware decode at 1080p L4.2; Tizen 6.0+ unlocks 1440p.
    CHECK(!tizen_supports_1440p_emss({5, 4}));
    CHECK(!tizen_supports_1440p_emss({5, 5}));
    CHECK(!tizen_supports_1440p_emss({5, 9}));
    CHECK(tizen_supports_1440p_emss({6, 0}));
    CHECK(tizen_supports_1440p_emss({6, 5}));
    CHECK(tizen_supports_1440p_emss({8, 0}));

    auto c55 = tizen_capabilities({5, 5});
    CHECK(c55.modern_decoder);
    CHECK(c55.supports_fluid_motion);
    CHECK(c55.supports_rumble);
    CHECK(!c55.exclusive_gamepad_hint);
    CHECK(!c55.in_app_bluetooth_pairing);
    CHECK(!c55.list_paired_bluetooth);
    CHECK(c55.supports_remote_exit_menu);
    CHECK(!c55.supports_companion_receiver);
    CHECK(!c55.supports_companion_sender);
    auto c64 = tizen_capabilities({6, 4});
    CHECK(c64.modern_decoder);
    CHECK(c64.supports_fluid_motion);
    CHECK(c64.supports_rumble);
    CHECK(!c64.exclusive_gamepad_hint);
    auto c65 = tizen_capabilities({6, 5});
    CHECK(c65.modern_decoder);
    CHECK(c65.supports_fluid_motion);
    CHECK(c65.supports_rumble);
    CHECK(c65.exclusive_gamepad_hint);
    auto c80 = tizen_capabilities({8, 0});
    CHECK(c80.modern_decoder);
    CHECK(c80.supports_fluid_motion);
    CHECK(c80.supports_rumble);
    CHECK(c80.exclusive_gamepad_hint);
    CHECK(!c80.in_app_bluetooth_pairing);
    auto c54 = tizen_capabilities({5, 4});
    CHECK(!c54.modern_decoder);
    CHECK(!c54.supports_fluid_motion);
    CHECK(!c54.supports_rumble);
    CHECK(!c54.exclusive_gamepad_hint);

    auto parsed = parse_tizen_capabilities("Tizen 6.5");
    CHECK(parsed.modern_decoder);
    CHECK(parsed.exclusive_gamepad_hint);
    auto fallback = parse_tizen_capabilities("unknown");
    CHECK(fallback.modern_decoder);
    CHECK(!fallback.exclusive_gamepad_hint);
}

static void test_http_policy() {
    // RFC 3986 encoding preserves unreserved characters and percent-encodes everything else uppercase.
    CHECK_EQ(url_encode_rfc3986("AZaz09-._~"), std::string("AZaz09-._~"));
    CHECK_EQ(url_encode_rfc3986("hello world+a/b=c&d"), std::string("hello%20world%2Ba%2Fb%3Dc%26d"));
    CHECK_EQ(url_encode_rfc3986(std::string("\x00\x7f\xff", 3)), std::string("%00%7F%FF"));
    CHECK_EQ(url_encode_rfc3986("urn:ietf:params:oauth:grant-type:device_code"),
             std::string("urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code"));

    std::map<std::string, std::string> fields = {
        {"client_id", "abc-123"},
        {"scope", "Xboxlive.signin offline_access"},
    };
    CHECK_EQ(encode_form_fields(fields),
             std::string("client_id=abc-123&scope=Xboxlive.signin%20offline_access"));

    // Forbidden headers are stripped case-insensitively; Xbox/API headers are preserved.
    CHECK(is_browser_forbidden_header("User-Agent"));
    CHECK(is_browser_forbidden_header("user-agent"));
    CHECK(is_browser_forbidden_header("ORIGIN"));
    CHECK(is_browser_forbidden_header("Referer"));
    CHECK(is_browser_forbidden_header("Host"));
    CHECK(is_browser_forbidden_header("connection"));
    CHECK(is_browser_forbidden_header("Content-Length"));
    CHECK(is_browser_forbidden_header("expect"));
    CHECK(is_browser_forbidden_header("Accept-Encoding"));
    CHECK(is_browser_forbidden_header("accept-encoding"));
    CHECK(!is_browser_forbidden_header("Authorization"));
    CHECK(!is_browser_forbidden_header("Content-Type"));
    CHECK(!is_browser_forbidden_header("Accept"));
    CHECK(!is_browser_forbidden_header("x-xbl-contract-version"));
    CHECK(!is_browser_forbidden_header("x-gssv-client"));
    CHECK(!is_browser_forbidden_header("Cache-Control"));
    CHECK(!is_browser_forbidden_header("skillplatform"));
    CHECK(!is_browser_forbidden_header("X-MS-Device-Info"));

    std::map<std::string, std::string> raw = {
        {"User-Agent", "Mozilla/5.0"},
        {"Origin", "https://www.xbox.com"},
        {"Referer", "https://www.xbox.com/"},
        {"host", "xhome.gssv-play-prod.xboxlive.com"},
        {"Connection", "close"},
        {"Content-Length", "42"},
        {"Expect", ""},
        {"Accept-Encoding", "gzip, deflate"},
        {"Authorization", "Bearer tok"},
        {"Content-Type", "application/json"},
        {"Accept", "application/json"},
        {"x-xbl-contract-version", "2"},
        {"x-gssv-client", "XboxComBrowser"},
        {"Cache-Control", "no-store"},
        {"skillplatform", "RemoteManagement"},
        {"X-MS-Device-Info", "{}"},
    };
    const auto filtered = filter_browser_headers(raw);
    CHECK_EQ(filtered.size(), size_t{8});
    CHECK(filtered.count("User-Agent") == 0);
    CHECK(filtered.count("Origin") == 0);
    CHECK(filtered.count("Referer") == 0);
    CHECK(filtered.count("host") == 0);
    CHECK(filtered.count("Connection") == 0);
    CHECK(filtered.count("Content-Length") == 0);
    CHECK(filtered.count("Expect") == 0);
    CHECK(filtered.count("Accept-Encoding") == 0);
    CHECK_EQ(filtered.at("Authorization"), std::string("Bearer tok"));
    CHECK_EQ(filtered.at("Content-Type"), std::string("application/json"));
    CHECK_EQ(filtered.at("Accept"), std::string("application/json"));
    CHECK_EQ(filtered.at("x-xbl-contract-version"), std::string("2"));
    CHECK_EQ(filtered.at("x-gssv-client"), std::string("XboxComBrowser"));
    CHECK_EQ(filtered.at("Cache-Control"), std::string("no-store"));
    CHECK_EQ(filtered.at("skillplatform"), std::string("RemoteManagement"));
    CHECK_EQ(filtered.at("X-MS-Device-Info"), std::string("{}"));

    // 16 MiB response body cap: accepts 6 MiB catalog payloads, rejects > 16 MiB.
    CHECK_EQ(kMaxHttpResponseBytes, size_t{16u * 1024u * 1024u});
    CHECK_EQ(http::kMaxHttpResponseBytes, kMaxHttpResponseBytes);
    CHECK(response_size_allowed(0));
    CHECK(response_size_allowed(6u * 1024u * 1024u));
    CHECK(response_size_allowed(kMaxHttpResponseBytes));
    CHECK(!response_size_allowed(kMaxHttpResponseBytes + 1));

    // Shared append_http_body honors the 16 MiB cap (accepts 6 MiB, rejects > 16 MiB).
    {
        std::string large;
        const std::string chunk(1024u * 1024u, 'x');
        for (int i = 0; i < 6; i++) {
            CHECK(http::append_http_body(large, chunk.data(), chunk.size()));
        }
        CHECK_EQ(large.size(), size_t{6u * 1024u * 1024u});
        for (int i = 6; i < 16; i++) {
            CHECK(http::append_http_body(large, chunk.data(), chunk.size()));
        }
        CHECK_EQ(large.size(), size_t{16u * 1024u * 1024u});
        CHECK(!http::append_http_body(large, "x", 1));
        CHECK_EQ(large.size(), size_t{16u * 1024u * 1024u});
    }

    // Native curl -> TV fetch fallback policy: transport failures on real TVs only.
    CHECK(should_fallback_native_curl_to_fetch(0, "Couldn't connect to server", false, false, true));
    CHECK(should_fallback_native_curl_to_fetch(0, "Timeout was reached", false, false, true));
    CHECK(!should_fallback_native_curl_to_fetch(200, "", false, false, true));
    CHECK(!should_fallback_native_curl_to_fetch(403, "Forbidden", false, false, true));
    CHECK(!should_fallback_native_curl_to_fetch(0, "HTTP response body exceeds 16 MiB limit", true, false, true));
    CHECK(!should_fallback_native_curl_to_fetch(0, "Couldn't connect to server", false, true, true));
    CHECK(!should_fallback_native_curl_to_fetch(0, "cancelled", false, false, true));
    CHECK(!should_fallback_native_curl_to_fetch(0, "Couldn't connect to server", false, false, false));

    // Sanitized transport error details: preserve diagnostics, strip URLs/tokens/PII, cap length.
    CHECK_EQ(http::sanitize_transport_error("HTTP response body exceeds 16 MiB limit"),
             std::string("HTTP response body exceeds 16 MiB limit"));
    CHECK_EQ(http::sanitize_transport_error("timeout"), std::string("timeout"));
    CHECK_EQ(http::sanitize_transport_error("Failed to fetch"), std::string("Failed to fetch"));
    CHECK_EQ(http::sanitize_transport_error("Couldn't connect to server"),
             std::string("Couldn't connect to server"));
    CHECK_EQ(http::sanitize_transport_error("Problem with the SSL CA cert (path? access rights?)"),
             std::string("Problem with the SSL CA cert (path? access rights?)"));
    CHECK_EQ(http::format_transport_error("timeout"), std::string("http.transport: timeout"));
    CHECK_EQ(http::format_transport_error("   \r\n\t "), std::string("http.transport"));

    const std::string url_sanitized = http::sanitize_transport_error(
        "Failed to fetch https://uks.core.gssv-play-prod.xboxlive.com/v2/titles?token=secret123&code=abc");
    CHECK(url_sanitized.find("xboxlive") == std::string::npos);
    CHECK(url_sanitized.find("secret123") == std::string::npos);
    CHECK(url_sanitized.find("https://") == std::string::npos);
    CHECK_EQ(url_sanitized, std::string("Failed to fetch [redacted]"));

    const std::string bearer_sanitized = http::sanitize_transport_error(
        "Auth failed Bearer eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJzdWIiOiIxMjMifQ.sig");
    CHECK(bearer_sanitized.find("eyJ") == std::string::npos);
    CHECK_EQ(bearer_sanitized, std::string("Auth failed Bearer [redacted]"));

    const std::string xbl_sanitized = http::sanitize_transport_error(
        "Rejected XBL3.0 x=1234567890;verysecrettokenvalue");
    CHECK(xbl_sanitized.find("1234567890") == std::string::npos);
    CHECK(xbl_sanitized.find("verysecret") == std::string::npos);
    CHECK_EQ(xbl_sanitized, std::string("Rejected XBL3.0 [redacted]"));

    const std::string pii_sanitized = http::sanitize_transport_error(
        "Connect to 192.168.1.50:443 for user@example.com failed on [fe80::1]\r\nnow");
    CHECK(pii_sanitized.find("192.168.1.50") == std::string::npos);
    CHECK(pii_sanitized.find("user@example.com") == std::string::npos);
    CHECK(pii_sanitized.find("fe80::1") == std::string::npos);
    CHECK(pii_sanitized.find('\r') == std::string::npos);
    CHECK(pii_sanitized.find('\n') == std::string::npos);

    const std::string long_msg = http::sanitize_transport_error(
        "error detail word one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen seventeen eighteen");
    CHECK(long_msg.size() <= http::kMaxTransportErrorChars);
    CHECK(!long_msg.empty());

    // Compact Tizen transport tags survive sanitization while URLs/tokens after them and
    // spoofed tags are still redacted.
    const std::string tagged_curl =
        format_tizen_transport_error(true, "curl", "HTTP response body exceeds 16 MiB limit");
    CHECK_EQ(tagged_curl, std::string("[tizen:sock=1 via=curl] HTTP response body exceeds 16 MiB limit"));
    CHECK_EQ(http::sanitize_transport_error(tagged_curl), tagged_curl);
    CHECK_EQ(http::format_transport_error(tagged_curl),
             std::string("http.transport: [tizen:sock=1 via=curl] HTTP response body exceeds 16 MiB limit"));

    const std::string tagged_xhr = format_tizen_transport_error(
        false, "fetch->xhr", "Failed to fetch https://user.auth.xboxlive.com/user/authenticate?code=secret");
    const std::string tagged_xhr_clean = http::sanitize_transport_error(tagged_xhr);
    CHECK_EQ(tagged_xhr_clean, std::string("[tizen:sock=0 via=fetch->xhr] Failed to fetch [redacted]"));
    CHECK(tagged_xhr_clean.find("xboxlive") == std::string::npos);
    CHECK(tagged_xhr_clean.find("secret") == std::string::npos);

    const std::string spoofed_tag =
        http::sanitize_transport_error("[tizen:sock=0 token=eyJhbGciOiJIUzI1NiJ9] Failed");
    CHECK(spoofed_tag.find("eyJ") == std::string::npos);
    CHECK(spoofed_tag.find("[tizen:") == std::string::npos);

    // Samsung Tizen WebView-first selection and native curl/TV fetch fallback policy.
    CHECK(should_prefer_tizen_webview(true, true, false, false));
    CHECK(!should_prefer_tizen_webview(true, false, false, false));
    CHECK(!should_prefer_tizen_webview(false, true, false, false));
    CHECK(!should_prefer_tizen_webview(false, false, false, false));
    CHECK(should_prefer_tizen_webview(true, true, false, true));
    // BYO client certificate with native sockets prefers native libcurl TLS 1.2 mTLS.
    CHECK(!should_prefer_tizen_webview(true, true, true, true));
    CHECK(!should_prefer_tizen_webview(true, false, true, true));
    // Without native sockets the existing WebView selection is unchanged.
    CHECK(should_prefer_tizen_webview(true, true, true, false));
    CHECK(!should_prefer_tizen_webview(false, true, true, false));
    CHECK(should_fallback_tizen_webview_to_native_curl(0, "Failed to fetch", true, false, true));
    CHECK(should_fallback_tizen_webview_to_native_curl(0, "timeout", true, false, true));
    CHECK(!should_fallback_tizen_webview_to_native_curl(403, "Forbidden", true, false, true));
    CHECK(!should_fallback_native_curl_to_fetch(0, "SSL connect error", false, false, true, false));
    CHECK(should_fallback_native_curl_to_fetch(0, "SSL connect error", false, false, true, true));
    CHECK(!should_fallback_tizen_webview_to_native_curl(0, "cancelled", true, true, true));
    CHECK(!should_fallback_tizen_webview_to_native_curl(0, "cancelled", true, false, true));
    CHECK(!should_fallback_tizen_webview_to_native_curl(0, "Failed to fetch", false, false, true));
    CHECK(!should_fallback_tizen_webview_to_native_curl(0, "Failed to fetch", true, false, false));
    CHECK(!should_fallback_tizen_webview_to_native_curl(
        0, "HTTP response body exceeds 16 MiB limit", true, false, true));
    CHECK(should_retry_tizen_tv_fetch(0, "Failed to fetch", false, true, false));
    CHECK(should_retry_tizen_tv_fetch(0, "Failed to fetch", false, true, false, true));
    CHECK(!should_retry_tizen_tv_fetch(0, "Failed to fetch", false, true, false, false));
    CHECK(!should_retry_tizen_tv_fetch(0, "Failed to fetch", true, true, false));
    CHECK(!should_retry_tizen_tv_fetch(0, "Failed to fetch", false, false, false));
    CHECK(!should_retry_tizen_tv_fetch(403, "Forbidden", false, true, false));
    CHECK(!should_retry_tizen_tv_fetch(0, "cancelled", false, true, true));
    CHECK(!should_retry_tizen_tv_fetch(0, "HTTP response body exceeds 16 MiB limit", false, true, false));
    CHECK_EQ(format_tizen_transport_tag(true, "fetch"), std::string("[tizen:sock=1 via=fetch]"));
    CHECK_EQ(format_tizen_transport_tag(false, "fetch->curl"),
             std::string("[tizen:sock=0 via=fetch->curl]"));
    CHECK_EQ(format_tizen_transport_error(false, "fetch->curl", "Failed to fetch"),
             std::string("[tizen:sock=0 via=fetch->curl] Failed to fetch"));
}

static void write_text_file(const std::string &path, const std::string &content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

static void test_client_cert_loader() {
    const std::string valid_cert =
        "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n"
        "-----BEGIN CERTIFICATE-----\nMIIC\n-----END CERTIFICATE-----\n";
    const std::string valid_key =
        "-----BEGIN PRIVATE KEY-----\nMIIE\n-----END PRIVATE KEY-----\n";
    char dir_tmpl[] = "/tmp/xc-mtls-XXXXXX";
    char *dir_p = mkdtemp(dir_tmpl);
    CHECK(dir_p != nullptr);
    if (!dir_p) return;
    const std::string dir(dir_p);
    const std::string cert_path = dir + "/samsung_mtls.pem";
    const std::string key_path = dir + "/samsung_mtls.key";

    const auto missing = http::load_client_cert_from_dir(dir);
    CHECK(missing.status == http::ClientCertStatus::Absent);
    CHECK(missing.config.cert_path.empty());
    CHECK(missing.config.key_path.empty());
    CHECK(http::load_client_cert_from_dir("").status == http::ClientCertStatus::Absent);

    write_text_file(cert_path, valid_cert);
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Incomplete);
    unlink(cert_path.c_str());
    write_text_file(key_path, valid_key);
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Incomplete);
    unlink(key_path.c_str());

    write_text_file(cert_path, valid_cert);
    write_text_file(key_path, valid_key);
    const auto valid = http::load_client_cert_from_dir(dir);
    CHECK(valid.status == http::ClientCertStatus::Valid);
    CHECK_EQ(valid.config.cert_path, cert_path);
    CHECK_EQ(valid.config.key_path, key_path);

    write_text_file(cert_path, "");
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Invalid);
    write_text_file(cert_path, valid_cert);
    write_text_file(key_path, "");
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Invalid);
    write_text_file(key_path, valid_key);
    write_text_file(cert_path, "not a pem certificate");
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Invalid);
    write_text_file(cert_path, valid_cert);
    write_text_file(key_path, "-----BEGIN PUBLIC KEY-----\nMIIB\n-----END PUBLIC KEY-----\n");
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Invalid);

    // Encrypted PEM private keys are rejected immediately as Invalid so startup warns cleanly.
    write_text_file(key_path,
                    "-----BEGIN ENCRYPTED PRIVATE KEY-----\nMIIE\n-----END ENCRYPTED PRIVATE KEY-----\n");
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Invalid);
    write_text_file(key_path,
                    "-----BEGIN RSA PRIVATE KEY-----\nProc-Type: 4,ENCRYPTED\n"
                    "DEK-Info: AES-128-CBC,00112233\n\nMIIE\n-----END RSA PRIVATE KEY-----\n");
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Invalid);
    write_text_file(key_path,
                    "-----BEGIN EC PRIVATE KEY-----\nProc-Type:4,ENCRYPTED\nMIIE\n-----END EC PRIVATE KEY-----\n");
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Invalid);
    // Unencrypted RSA / EC private keys remain accepted.
    write_text_file(key_path, "-----BEGIN RSA PRIVATE KEY-----\nMIIE\n-----END RSA PRIVATE KEY-----\n");
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Valid);

    // Truncated PEM without a matching END marker is rejected for cert and key.
    write_text_file(cert_path, "-----BEGIN CERTIFICATE-----\nMIIB\n");
    write_text_file(key_path, valid_key);
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Invalid);
    write_text_file(cert_path, valid_cert);
    write_text_file(key_path, "-----BEGIN PRIVATE KEY-----\nMIIE\n");
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Invalid);

    const std::string cert_end = "\n-----END CERTIFICATE-----\n";
    std::string oversized = "-----BEGIN CERTIFICATE-----\n";
    oversized.append(http::kMaxClientCertFileBytes, 'A');
    oversized += cert_end;
    write_text_file(cert_path, oversized);
    write_text_file(key_path, valid_key);
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Invalid);
    std::string at_cap = "-----BEGIN CERTIFICATE-----\n";
    at_cap.append(http::kMaxClientCertFileBytes - at_cap.size() - cert_end.size(), 'A');
    at_cap += cert_end;
    CHECK_EQ(at_cap.size(), http::kMaxClientCertFileBytes);
    write_text_file(cert_path, at_cap);
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Valid);

    const std::string outside = dir + ".outside-cert";
    unlink(outside.c_str());
    write_text_file(outside, valid_cert);
    unlink(cert_path.c_str());
    CHECK(symlink(outside.c_str(), cert_path.c_str()) == 0);
    CHECK(http::load_client_cert_from_dir(dir).status == http::ClientCertStatus::Invalid);

    unlink(cert_path.c_str());
    unlink(key_path.c_str());
    unlink(outside.c_str());
    rmdir(dir.c_str());
}

static void test_atomic64() {
    AtomicU64 u{0};
    CHECK_EQ(u.load(), uint64_t{0});
    u.store(42);
    CHECK_EQ(u.load(), uint64_t{42});
    CHECK_EQ(static_cast<uint64_t>(u), uint64_t{42});
    CHECK_EQ(u.fetch_add(8), uint64_t{42});
    CHECK_EQ(u.load(), uint64_t{50});
    CHECK_EQ(u.fetch_sub(5), uint64_t{50});
    CHECK_EQ(u.load(), uint64_t{45});
    CHECK_EQ(++u, uint64_t{46});
    CHECK_EQ(u++, uint64_t{46});
    CHECK_EQ(u.load(), uint64_t{47});
    CHECK_EQ(--u, uint64_t{46});
    CHECK_EQ(u--, uint64_t{46});
    CHECK_EQ(u.load(), uint64_t{45});
    CHECK_EQ(u += 5, uint64_t{50});
    CHECK_EQ(u -= 10, uint64_t{40});
    CHECK_EQ(u.exchange(99), uint64_t{40});
    CHECK_EQ(u.load(), uint64_t{99});

    uint64_t expected = 123;
    CHECK(!u.compare_exchange_strong(expected, 200));
    CHECK_EQ(expected, uint64_t{99});
    CHECK(u.compare_exchange_strong(expected, 200));
    CHECK_EQ(u.load(), uint64_t{200});
    expected = 1;
    CHECK(!u.compare_exchange_weak(expected, 300));
    CHECK_EQ(expected, uint64_t{200});
    CHECK(u.compare_exchange_weak(expected, 300));
    CHECK_EQ(u.load(), uint64_t{300});

    // High-bit 64-bit values round-trip cleanly without 32-bit truncation.
    const uint64_t high = (uint64_t{0x12345678u} << 32) | uint64_t{0x9abcdef0u};
    u = high;
    CHECK_EQ(u.load(), high);

    // Signed operations including negative values and two's-complement wrap.
    AtomicI64 s{-1};
    CHECK_EQ(s.load(), int64_t{-1});
    CHECK_EQ(s.fetch_add(1), int64_t{-1});
    CHECK_EQ(s.load(), int64_t{0});
    CHECK_EQ(s.fetch_sub(5), int64_t{0});
    CHECK_EQ(s.load(), int64_t{-5});
    CHECK_EQ(s.exchange(std::numeric_limits<int64_t>::min()), int64_t{-5});
    CHECK_EQ(s.load(), std::numeric_limits<int64_t>::min());
    int64_t sexpected = 0;
    CHECK(!s.compare_exchange_strong(sexpected, 7));
    CHECK_EQ(sexpected, std::numeric_limits<int64_t>::min());
    CHECK(s.compare_exchange_strong(sexpected, -42));
    CHECK_EQ(s.load(), int64_t{-42});
    CHECK_EQ(s += 2, int64_t{-40});
    CHECK_EQ(s -= 10, int64_t{-50});

    // Multi-threaded increment, CAS max tracking, and signed net-zero check.
    AtomicU64 counter{0};
    AtomicI64 max_seen{-100};
    AtomicI64 signed_sum{0};
    constexpr int kThreads = 4;
    constexpr int kIters = 10000;
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t]() {
            const int64_t sign = (t % 2 == 0) ? 1 : -1;
            for (int i = 0; i < kIters; ++i) {
                counter.fetch_add(1, std::memory_order_relaxed);
                signed_sum.fetch_add(sign, std::memory_order_relaxed);
                const int64_t candidate = static_cast<int64_t>(t * kIters + i);
                int64_t prev = max_seen.load(std::memory_order_relaxed);
                while (candidate > prev &&
                       !max_seen.compare_exchange_weak(prev, candidate, std::memory_order_relaxed)) {
                }
            }
        });
    }
    for (auto &th : threads) th.join();
    CHECK_EQ(counter.load(), static_cast<uint64_t>(kThreads * kIters));
    CHECK_EQ(signed_sum.load(), int64_t{0});
    CHECK_EQ(max_seen.load(), static_cast<int64_t>(kThreads * kIters - 1));
}

static void test_emss_packet_dimensions() {
    EmssMediaSinkPolicy p;
    p.set_video_info(1920, 1080, 60);
    p.note_video_track_configured(1920, 1080, 60);
    open_all(p);

    // Steady-state keyframe matching AddTrack config emits 0 for all dynamic fields.
    auto key_same = p.offer_video(0, true, 0, 1920, 1080, 60);
    CHECK(key_same.decision == EmssVideoDecision::Accept);
    CHECK_EQ(key_same.dimensions.width, uint32_t{0});
    CHECK_EQ(key_same.dimensions.height, uint32_t{0});
    CHECK_EQ(key_same.dimensions.framerate_num, uint32_t{0});
    CHECK_EQ(key_same.dimensions.framerate_den, uint32_t{0});
    p.note_video_fed(0, key_same.timing, key_same.dimensions);

    // Delta frame without SPS dimensions and matching fps also emits 0.
    auto delta_same = p.offer_video(0, false, 1500, 0, 0, 60);
    CHECK(delta_same.decision == EmssVideoDecision::Accept);
    CHECK_EQ(delta_same.dimensions.width, uint32_t{0});
    CHECK_EQ(delta_same.dimensions.height, uint32_t{0});
    CHECK_EQ(delta_same.dimensions.framerate_num, uint32_t{0});
    CHECK_EQ(delta_same.dimensions.framerate_den, uint32_t{0});
    p.note_video_fed(1500, delta_same.timing, delta_same.dimensions);

    // Real resolution change stamps new dimensions; uncommitted offer keeps previous config.
    auto resize_uncommitted = p.offer_video(0, true, 3000, 1280, 720, 60);
    CHECK(resize_uncommitted.decision == EmssVideoDecision::Accept);
    CHECK_EQ(resize_uncommitted.dimensions.width, uint32_t{1280});
    CHECK_EQ(resize_uncommitted.dimensions.height, uint32_t{720});
    CHECK_EQ(resize_uncommitted.dimensions.framerate_num, uint32_t{0});
    CHECK_EQ(resize_uncommitted.dimensions.framerate_den, uint32_t{0});
    CHECK_EQ(p.configured_video_width(), uint32_t{1920});
    CHECK_EQ(p.configured_video_height(), uint32_t{1080});

    // Retry after failed append still stamps 1280x720 until note_video_fed() commits it.
    auto resize_retry = p.offer_video(0, true, 4500, 1280, 720, 60);
    CHECK(resize_retry.decision == EmssVideoDecision::Accept);
    CHECK_EQ(resize_retry.dimensions.width, uint32_t{1280});
    CHECK_EQ(resize_retry.dimensions.height, uint32_t{720});
    p.note_video_fed(4500, resize_retry.timing, resize_retry.dimensions);
    CHECK_EQ(p.configured_video_width(), uint32_t{1280});
    CHECK_EQ(p.configured_video_height(), uint32_t{720});

    // Subsequent keyframes at 1280x720 return to 0 (no reconfiguration).
    auto steady_720 = p.offer_video(0, true, 6000, 1280, 720, 60);
    CHECK(steady_720.decision == EmssVideoDecision::Accept);
    CHECK_EQ(steady_720.dimensions.width, uint32_t{0});
    CHECK_EQ(steady_720.dimensions.height, uint32_t{0});
    p.note_video_fed(6000, steady_720.timing, steady_720.dimensions);

    // Real framerate change stamps num/den once and commits on note_video_fed().
    auto fps_change = p.offer_video(0, false, 9000, 0, 0, 30);
    CHECK(fps_change.decision == EmssVideoDecision::Accept);
    CHECK_EQ(fps_change.dimensions.width, uint32_t{0});
    CHECK_EQ(fps_change.dimensions.height, uint32_t{0});
    CHECK_EQ(fps_change.dimensions.framerate_num, uint32_t{30});
    CHECK_EQ(fps_change.dimensions.framerate_den, uint32_t{1});
    p.note_video_fed(9000, fps_change.timing, fps_change.dimensions);
    CHECK_EQ(p.configured_video_fps(), uint32_t{30});
    auto fps_steady = p.offer_video(0, false, 12000, 0, 0, 30);
    CHECK_EQ(fps_steady.dimensions.framerate_num, uint32_t{0});
    CHECK_EQ(fps_steady.dimensions.framerate_den, uint32_t{0});

    // reset() clears configured track dimensions and track_max bounds.
    p.reset();
    CHECK_EQ(p.track_max_width(), uint32_t{0});
    CHECK_EQ(p.track_max_height(), uint32_t{0});
    CHECK_EQ(p.configured_video_width(), uint32_t{0});
    CHECK_EQ(p.configured_video_height(), uint32_t{0});
    CHECK_EQ(p.configured_video_fps(), uint32_t{0});
}

static void test_emss_mime_and_upward_reopen() {
    // Codec MIME selection: High L4.2 for <=1080p L4.2, High L5.1 for >1080p or level > 42.
    CHECK_EQ(std::string(emss_video_mime_for_stream(1920, 1080, 42)),
             std::string("video/mp4; codecs=\"avc1.64002A\""));
    CHECK_EQ(std::string(emss_video_mime_for_stream(1920, 1080, 0)),
             std::string("video/mp4; codecs=\"avc1.64002A\""));
    CHECK_EQ(std::string(emss_video_mime_for_stream(1280, 720, 31)),
             std::string("video/mp4; codecs=\"avc1.64002A\""));
    CHECK_EQ(std::string(emss_video_mime_for_stream(2560, 1440, 51)),
             std::string("video/mp4; codecs=\"avc1.640033\""));
    CHECK_EQ(std::string(emss_video_mime_for_stream(2560, 1440, 0)),
             std::string("video/mp4; codecs=\"avc1.640033\""));
    CHECK_EQ(std::string(emss_video_mime_for_stream(1920, 1080, 50)),
             std::string("video/mp4; codecs=\"avc1.640033\""));
    CHECK_EQ(std::string(emss_video_mime_for_stream(1920, 1080, 43)),
             std::string("video/mp4; codecs=\"avc1.640033\""));
    CHECK_EQ(std::string(emss_video_mime_for_stream(3840, 2160, 51)),
             std::string("video/mp4; codecs=\"avc1.640033\""));

    // 1. Deferred open: configuring the track from the first IDR's 2560x1440 SPS yields
    // track_max=2560x1440 and leaves frame #1 dynamic dimensions at {0,0,0,0}.
    EmssMediaSinkPolicy p;
    p.set_video_info(1920, 1080, 60);
    // Pre-open non-IDR delta arms a keyframe request via note_awaiting_initial_idr().
    CHECK(p.offer_video(0, false, 0).decision == EmssVideoDecision::DropNotOpen);
    p.note_awaiting_initial_idr();
    CHECK(p.take_keyframe_request());
    CHECK(!p.take_keyframe_request());
    // Deferred AddTrack uses actual 2560x1440 SPS dimensions from the first IDR.
    p.note_video_track_configured(2560, 1440, 60);
    CHECK_EQ(p.track_max_width(), uint32_t{2560});
    CHECK_EQ(p.track_max_height(), uint32_t{1440});
    open_all(p);
    CHECK(p.take_keyframe_request());
    auto frame1 = p.offer_video(0, true, 1000, 2560, 1440, 60);
    CHECK(frame1.decision == EmssVideoDecision::Accept);
    CHECK_EQ(frame1.dimensions.width, uint32_t{0});
    CHECK_EQ(frame1.dimensions.height, uint32_t{0});
    CHECK_EQ(frame1.dimensions.framerate_num, uint32_t{0});
    CHECK_EQ(frame1.dimensions.framerate_den, uint32_t{0});
    p.note_video_fed(1000, frame1.timing, frame1.dimensions);

    // 2. Downward and within-bounds ABR changes (2560x1440 -> 1920x1080 -> 2560x1440) stamp
    // dynamic dimensions cleanly without triggering ReopenTrack.
    auto abr_down = p.offer_video(0, true, 2500, 1920, 1080, 60);
    CHECK(abr_down.decision == EmssVideoDecision::Accept);
    CHECK_EQ(abr_down.dimensions.width, uint32_t{1920});
    CHECK_EQ(abr_down.dimensions.height, uint32_t{1080});
    p.note_video_fed(2500, abr_down.timing, abr_down.dimensions);
    CHECK_EQ(p.track_max_width(), uint32_t{2560});
    CHECK_EQ(p.track_max_height(), uint32_t{1440});
    CHECK_EQ(p.configured_video_width(), uint32_t{1920});
    CHECK_EQ(p.configured_video_height(), uint32_t{1080});

    auto abr_recover = p.offer_video(0, true, 4000, 2560, 1440, 60);
    CHECK(abr_recover.decision == EmssVideoDecision::Accept);
    CHECK_EQ(abr_recover.dimensions.width, uint32_t{2560});
    CHECK_EQ(abr_recover.dimensions.height, uint32_t{1440});
    p.note_video_fed(4000, abr_recover.timing, abr_recover.dimensions);
    CHECK_EQ(p.configured_video_width(), uint32_t{2560});
    CHECK_EQ(p.configured_video_height(), uint32_t{1440});

    // 3. Upward change exceeding track_max (1920x1080 -> 2560x1440) returns ReopenTrack with
    // zero dynamic dimensions and is not counted as accepted.
    EmssMediaSinkPolicy up;
    up.set_video_info(1920, 1080, 60);
    up.note_video_track_configured(1920, 1080, 60);
    open_all(up);
    up.set_feed_epoch(4);
    auto v1080 = up.offer_video(4, true, 1000, 1920, 1080, 60);
    CHECK(v1080.decision == EmssVideoDecision::Accept);
    up.note_video_fed(1000, v1080.timing, v1080.dimensions);
    auto a0 = up.offer_audio(4, 960);
    CHECK(a0.decision == EmssAudioDecision::Accept);
    up.note_audio_fed(960);

    auto jump = up.offer_video(4, true, 2500, 2560, 1440, 60);
    CHECK(jump.decision == EmssVideoDecision::ReopenTrack);
    CHECK(!emss_video_accepted(jump.decision));
    CHECK_EQ(jump.dimensions.width, uint32_t{0});
    CHECK_EQ(jump.dimensions.height, uint32_t{0});
    CHECK_EQ(up.video_fed(), uint64_t{1});

    // 4. Reopen schedule debounce, monotonic widening, cooldown, bound cap, and recycle reset.
    constexpr int64_t kT0 = 10000;
    uint32_t target_w = 0, target_h = 0;
    uint8_t target_lvl = 0;
    CHECK(up.try_schedule_reopen(2560, 1440, 51, kT0, target_w, target_h, target_lvl));
    CHECK_EQ(target_w, uint32_t{2560});
    CHECK_EQ(target_h, uint32_t{1440});
    CHECK_EQ(target_lvl, uint8_t{51});
    CHECK(up.reopen_pending());
    CHECK_EQ(up.reopen_count(), 1);
    // While reopen is pending, both tracks stop accepting packets immediately and duplicate
    // reopen requests are debounced.
    CHECK(!up.video_ready());
    CHECK(!up.audio_ready());
    CHECK(up.offer_video(4, true, 4000, 2560, 1440, 60).decision == EmssVideoDecision::DropNotOpen);
    CHECK(up.offer_audio(4, 960).decision == EmssAudioDecision::DropNotOpen);
    CHECK(!up.try_schedule_reopen(3840, 2160, 51, kT0 + 50, target_w, target_h, target_lvl));
    CHECK_EQ(up.reopen_count(), 1);

    // Source recycle resets PTS to 0.0 while keeping feed_epoch, reopen_count, and cumulative stats.
    up.note_source_recycled();
    CHECK(!up.reopen_pending());
    CHECK(!up.source_open());
    CHECK_EQ(up.feed_epoch(), uint64_t{4});
    CHECK_EQ(up.reopen_count(), 1);
    CHECK_EQ(up.video_fed(), uint64_t{1});
    up.note_video_track_configured(static_cast<int>(target_w), static_cast<int>(target_h), 60);
    open_all(up);
    auto v1440 = up.offer_video(4, true, 5500, 2560, 1440, 60);
    CHECK(v1440.decision == EmssVideoDecision::Accept);
    CHECK(near(v1440.timing.pts, 0.0));
    CHECK_EQ(v1440.dimensions.width, uint32_t{0});
    CHECK_EQ(v1440.dimensions.height, uint32_t{0});
    up.note_video_fed(5500, v1440.timing, v1440.dimensions);
    auto a_post = up.offer_audio(4, 960);
    CHECK(a_post.decision == EmssAudioDecision::Accept);
    CHECK(near(a_post.timing.pts, 0.0));

    // Cooldown rejects rapid follow-up upward jumps before kTrackReopenCooldownMs, and
    // ReopenTrack re-arms await_keyframe_ so follow-up oversized deltas hit DropGate + arm PLI.
    CHECK(!up.take_keyframe_request());
    auto jump2 = up.offer_video(4, true, 7000, 3200, 1080, 51);
    CHECK(jump2.decision == EmssVideoDecision::ReopenTrack);
    CHECK(up.awaiting_keyframe());
    CHECK(!up.try_schedule_reopen(3200, 1080, 51, kT0 + EmssMediaSinkPolicy::kTrackReopenCooldownMs - 1,
                                  target_w, target_h, target_lvl));
    CHECK_EQ(up.reopen_count(), 1);
    CHECK(up.awaiting_keyframe());
    CHECK(up.offer_video(4, false, 7500, 0, 0, 60).decision == EmssVideoDecision::DropGate);
    CHECK(up.take_keyframe_request());

    // After cooldown, monotonic max preserves previous height (max(1080, 1440) = 1440).
    CHECK(up.try_schedule_reopen(3200, 1080, 51, kT0 + EmssMediaSinkPolicy::kTrackReopenCooldownMs,
                                 target_w, target_h, target_lvl));
    CHECK_EQ(target_w, uint32_t{3200});
    CHECK_EQ(target_h, uint32_t{1440});
    CHECK_EQ(up.reopen_count(), 2);
    // Once reopen close starts (note_source_closed), a background -> resume cycle before
    // finish_close() must keep video_ready() and audio_ready() false until recycle + new open.
    up.note_source_closed();
    up.set_background(true);
    up.cancel_pending_reopen();
    up.set_background(false);
    CHECK(!up.video_ready());
    CHECK(!up.audio_ready());
    CHECK(up.offer_video(4, true, 8000, 2560, 1440, 60).decision == EmssVideoDecision::DropNotOpen);
    CHECK(up.offer_audio(4, 960).decision == EmssAudioDecision::DropNotOpen);
    up.note_source_recycled();
    up.note_video_track_configured(static_cast<int>(target_w), static_cast<int>(target_h), 60);
    open_all(up);
    CHECK(up.video_ready());
    CHECK(up.audio_ready());
    auto v3200 = up.offer_video(4, true, 8500, 3200, 1440, 60);
    CHECK(v3200.decision == EmssVideoDecision::Accept);
    up.note_video_fed(8500, v3200.timing, v3200.dimensions);

    // Third reopen reaches kMaxTrackReopens; fourth is permanently capped for this session and
    // keeps await_keyframe_ armed so follow-up oversized deltas are rejected by DropGate.
    const int64_t kT3 = kT0 + 2 * EmssMediaSinkPolicy::kTrackReopenCooldownMs;
    CHECK(up.try_schedule_reopen(3840, 2160, 51, kT3, target_w, target_h, target_lvl));
    CHECK_EQ(up.reopen_count(), EmssMediaSinkPolicy::kMaxTrackReopens);
    up.note_source_recycled();
    up.note_video_track_configured(3840, 2160, 60);
    open_all(up);
    auto v3840 = up.offer_video(4, true, 8800, 3840, 2160, 60);
    CHECK(v3840.decision == EmssVideoDecision::Accept);
    up.note_video_fed(8800, v3840.timing, v3840.dimensions);
    CHECK(!up.awaiting_keyframe());
    CHECK(up.offer_video(4, true, 9000, 4096, 2160, 60).decision == EmssVideoDecision::ReopenTrack);
    CHECK(up.awaiting_keyframe());
    CHECK(!up.try_schedule_reopen(4096, 2160, 51, kT3 + 10000, target_w, target_h, target_lvl));
    CHECK_EQ(up.reopen_count(), EmssMediaSinkPolicy::kMaxTrackReopens);
    CHECK(up.awaiting_keyframe());
    CHECK(up.offer_video(4, false, 9500, 0, 0, 60).decision == EmssVideoDecision::DropGate);

    // Full session reset() restores the reopen budget for the next game session.
    up.reset();
    CHECK_EQ(up.reopen_count(), 0);
    CHECK(!up.reopen_pending());
    up.note_video_track_configured(1920, 1080, 60);
    CHECK(up.try_schedule_reopen(2560, 1440, 51, kT3 + 10001, target_w, target_h, target_lvl));
    CHECK_EQ(up.reopen_count(), 1);
}

// Regression tests for #90 (Samsung Tizen 5.5 UE65TU7090UXRU):
// 1. Hardware 1080p L4.2 ceiling never emits avc1.640033 or attempts a 2560x1440 reopen.
// 2. Fallback IDR without inline SPS infers standard level_idc instead of logging level=0.
// 3. EmssAttachRetry waits through asynchronous SetSrc attachment (avoiding error 16).
// 4. EmssFailureSurfacePolicy defers failed() while spawned Workers have loaded !== true
//    so main-thread Stream::stop() -> pthread_join() cannot deadlock the WebView on error 23.
static void test_emss_tizen55_caps_attach_and_failure_deferral() {
    const EmssVideoLimits tizen55 = emss_tizen_video_limits(false);
    const EmssVideoLimits tizen60 = emss_tizen_video_limits(true);
    CHECK_EQ(tizen55.max_width, uint32_t{1920});
    CHECK_EQ(tizen55.max_height, uint32_t{1080});
    CHECK_EQ(tizen55.max_level_idc, uint8_t{42});
    CHECK_EQ(tizen60.max_width, uint32_t{0});
    CHECK_EQ(tizen60.max_height, uint32_t{0});
    CHECK_EQ(tizen60.max_level_idc, uint8_t{0});

    CHECK(emss_resolution_within_limits(1280, 720, 31, tizen55));
    CHECK(emss_resolution_within_limits(1920, 1080, 42, tizen55));
    CHECK(!emss_resolution_within_limits(2560, 1440, 51, tizen55));
    CHECK(!emss_resolution_within_limits(2560, 1440, 0, tizen55));
    CHECK(!emss_resolution_within_limits(1920, 1080, 51, tizen55));
    CHECK(emss_resolution_within_limits(2560, 1440, 51, tizen60));

    // Tizen 5.5 MIME selection MUST NEVER emit avc1.640033 even if passed >1080p or level 51.
    CHECK_EQ(std::string(emss_video_mime_for_stream(2560, 1440, 51, tizen55)),
             std::string("video/mp4; codecs=\"avc1.64002A\""));
    CHECK_EQ(std::string(emss_video_mime_for_stream(1920, 1080, 51, tizen55)),
             std::string("video/mp4; codecs=\"avc1.64002A\""));
    CHECK_EQ(std::string(emss_video_mime_for_stream(2560, 1440, 51, tizen60)),
             std::string("video/mp4; codecs=\"avc1.640033\""));

    // Level inference avoids misleading level=0 when first IDR lacks an SPS.
    CHECK_EQ(emss_inferred_level_idc(1920, 1080, 0, tizen55), uint8_t{42});
    CHECK_EQ(emss_inferred_level_idc(1280, 720, 0, tizen55), uint8_t{31});
    CHECK_EQ(emss_inferred_level_idc(2560, 1440, 0, tizen55), uint8_t{42});
    CHECK_EQ(emss_inferred_level_idc(2560, 1440, 0, tizen60), uint8_t{51});
    CHECK_EQ(emss_inferred_level_idc(1920, 1080, 41, tizen55), uint8_t{41});

    // Tizen 5.5 policy drops mid-stream 2560x1440 L5.1 frames cleanly, keeps the 1080p track
    // alive, refuses reopen above hardware limits, arms PLI, and recovers if 1080p returns.
    EmssMediaSinkPolicy p;
    p.set_video_limits(tizen55);
    p.set_video_info(1920, 1080, 60);
    p.note_video_track_configured(1920, 1080, 60);
    open_all(p);
    CHECK(p.take_keyframe_request());
    auto v1080 = p.offer_video(0, true, 1000, 1920, 1080, 60, 42);
    CHECK(v1080.decision == EmssVideoDecision::Accept);
    p.note_video_fed(1000, v1080.timing, v1080.dimensions);

    auto v1440 = p.offer_video(0, true, 2500, 2560, 1440, 60, 51);
    CHECK(v1440.decision == EmssVideoDecision::DropUnsupportedResolution);
    CHECK(!emss_video_accepted(v1440.decision));
    CHECK(p.awaiting_keyframe());
    CHECK(p.take_keyframe_request());
    CHECK_EQ(p.video_dropped_unsupported_res(), uint64_t{1});
    // Subsequent delta after an unsupported IDR hits DropGate so oversized deltas never leak in.
    CHECK(p.offer_video(0, false, 4000, 0, 0, 60, 0).decision == EmssVideoDecision::DropGate);

    // try_schedule_reopen MUST refuse 2560x1440 on Tizen 5.5, even after reset().
    uint32_t rw = 0, rh = 0;
    uint8_t rlvl = 0;
    CHECK(!p.try_schedule_reopen(2560, 1440, 51, 10000, rw, rh, rlvl));
    CHECK_EQ(p.reopen_count(), 0);
    // Still allows within-limit upward reopen (e.g. 720p -> 1080p L4.2 on Tizen 5.5).
    p.note_video_track_configured(1280, 720, 60);
    CHECK(p.try_schedule_reopen(1920, 1080, 42, 10000, rw, rh, rlvl));
    CHECK_EQ(rw, uint32_t{1920});
    CHECK_EQ(rh, uint32_t{1080});
    CHECK_EQ(rlvl, uint8_t{42});

    // reset() preserves hardware video_limits_ across sessions.
    p.reset();
    CHECK_EQ(p.video_limits().max_width, uint32_t{1920});
    CHECK_EQ(p.video_limits().max_height, uint32_t{1080});
    CHECK_EQ(p.video_limits().max_level_idc, uint8_t{42});
    CHECK_EQ(p.video_dropped_unsupported_res(), uint64_t{0});

    // Unsupported resolution grace window: allows sender to step down, escalates after min IDRs + grace ms.
    CHECK(!p.note_unsupported_resolution_idr(1000));
    CHECK(!p.note_unsupported_resolution_idr(2000));
    CHECK(!p.note_unsupported_resolution_idr(1000 + EmssMediaSinkPolicy::kUnsupportedResGraceMs - 1));
    CHECK(p.note_unsupported_resolution_idr(1000 + EmssMediaSinkPolicy::kUnsupportedResGraceMs));
    p.clear_unsupported_resolution_streak();
    // Supported IDR fed clears any earlier streak (both count and start timestamp).
    p.note_video_track_configured(1920, 1080, 60);
    open_all(p);
    CHECK(!p.note_unsupported_resolution_idr(20000));
    CHECK(!p.note_unsupported_resolution_idr(21000));
    auto recovered = p.offer_video(0, true, 5000, 1920, 1080, 60, 42);
    CHECK(recovered.decision == EmssVideoDecision::Accept);
    p.note_video_fed(5000, recovered.timing, recovered.dimensions);
    CHECK(!p.note_unsupported_resolution_idr(30000));
    CHECK(!p.note_unsupported_resolution_idr(31000));

    // Attach retry window prevents premature error 16 (kSourceNotAttached) right after recycle_source().
    EmssAttachRetry attach;
    CHECK(attach.should_retry(5000));
    CHECK(attach.should_retry(5000 + EmssAttachRetry::kWindowMs - 1));
    CHECK(!attach.should_retry(5000 + EmssAttachRetry::kWindowMs));
    attach.reset();
    CHECK(attach.should_retry(9000));

    // Failure surface policy: defers failed() while spawned Workers are still loading so
    // main-thread Stream::stop() -> pthread_join() cannot deadlock, then wakes once loaded.
    EmssFailureSurfacePolicy fs;
    CHECK(!fs.internal_failed());
    CHECK(!fs.can_surface(true, 1000));
    CHECK(fs.note_failure(1000));
    CHECK(!fs.note_failure(1050));
    CHECK(fs.internal_failed());
    // Unloaded worker blocks surfacing and wakeup before kMaxDeferMs.
    CHECK(!fs.can_surface(false, 1000));
    CHECK(!fs.should_wake(false, 1000));
    CHECK(!fs.can_surface(false, 1000 + EmssFailureSurfacePolicy::kMaxDeferMs - 1));
    // Once all workers finish loading, surfaces immediately and emits one wakeup.
    CHECK(fs.can_surface(true, 1120));
    CHECK(fs.should_wake(true, 1120));
    CHECK(!fs.should_wake(true, 1140));
    // If another newly spawned worker appears before teardown consumes the wakeup, defer again
    // and emit a fresh wakeup once it finishes loading.
    CHECK(!fs.can_surface(false, 1160));
    CHECK(!fs.should_wake(false, 1160));
    CHECK(fs.can_surface(true, 1200));
    CHECK(fs.should_wake(true, 1200));
    // Bounded timeout guarantees failure still surfaces even if a worker never loads.
    CHECK(fs.can_surface(false, 1000 + EmssFailureSurfacePolicy::kMaxDeferMs));
    fs.reset();
    CHECK(!fs.internal_failed());
    CHECK(!fs.can_surface(true, 99999));
}

int main() {
    test_emss_policy();
    test_emss_packet_dimensions();
    test_emss_mime_and_upward_reopen();
    test_emss_tizen55_caps_attach_and_failure_deferral();
    test_emss_track_gating();
    test_emss_track_open_fallback();
    test_emss_duplicate_source_open();
    test_emss_sync_append_latch();
    test_emss_video_accept_contract();
    test_emss_two_phase_and_controls();
    test_emss_close_retry_window();
    test_input_map();
    test_platform_info();
    test_http_policy();
    test_client_cert_loader();
    test_atomic64();
    printf("tizen: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
