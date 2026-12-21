// Host test for the production SS4S media sink policy: background/paused PiP must not request
// keyframes (regression for the paused-PiP keyframe flood). SS4S symbols are stubbed because
// the background path must not touch the hardware decoder.
#include <cstdio>
#include <cstddef>
#include <cstdint>

#include "adapters/platform/webos/ss4s_media_sink.hpp"

namespace {
bool g_video_open_ok = false;
bool g_video_feed_ok = false;
bool g_audio_open_ok = false;
bool g_audio_feed_ok = false;
}  // namespace

extern "C" {
const char *SS4S_GetVideoModuleName() { return "fake-module"; }
bool SS4S_GetVideoCapabilities(SS4S_VideoCapabilities *caps) {
    if (caps) *caps = {};
    return false;
}
bool SS4S_PlayerGetVideoLatency(SS4S_Player *, int, int *) { return false; }
SS4S_VideoOpenResult SS4S_PlayerVideoOpen(SS4S_Player *, const SS4S_VideoInfo *) {
    return g_video_open_ok ? SS4S_VIDEO_OPEN_OK : SS4S_VIDEO_OPEN_ERROR;
}
SS4S_VideoFeedResult SS4S_PlayerVideoFeed(SS4S_Player *, const unsigned char *, size_t,
                                          SS4S_VideoFeedFlags) {
    return g_video_feed_ok ? SS4S_VIDEO_FEED_OK : SS4S_VIDEO_FEED_ERROR;
}
bool SS4S_PlayerVideoClose(SS4S_Player *) { return true; }
SS4S_AudioOpenResult SS4S_PlayerAudioOpen(SS4S_Player *, const SS4S_AudioInfo *) {
    return g_audio_open_ok ? SS4S_AUDIO_OPEN_OK : SS4S_AUDIO_OPEN_ERROR;
}
SS4S_AudioFeedResult SS4S_PlayerAudioFeed(SS4S_Player *, const unsigned char *, size_t) {
    return g_audio_feed_ok ? SS4S_AUDIO_FEED_OK : SS4S_AUDIO_FEED_ERROR;
}
bool SS4S_PlayerAudioClose(SS4S_Player *) { return true; }
void SS4S_PlayerSetWaitAudioVideoReady(SS4S_Player *, bool) {}
}

namespace xs {
int ndl_audio_buffered(unsigned int *) { return -1; }
int ndl_video_set_area(int, int, int, int) { return 0; }
}  // namespace xs

namespace {

struct FakeDecoder : xs::ports::AudioDecoderPort {
    int reset_calls = 0;
    bool emit_pcm = false;
    void decode(const std::byte *, size_t, uint32_t, const Output &out) override {
        if (!emit_pcm) return;
        const int16_t pcm[4] = {};
        out(pcm, 2);
    }
    void reset() override { reset_calls++; }
    uint64_t decoded() const override { return 0; }
    uint64_t concealed() const override { return 0; }
    uint64_t errors() const override { return 0; }
};

int g_checks = 0;
int g_fail = 0;

void check(bool condition, const char *what) {
    g_checks++;
    if (!condition) {
        g_fail++;
        fprintf(stderr, "FAIL: %s\n", what);
    }
}

}  // namespace

int main() {
    const std::byte frame[1] = {std::byte{0}};

    FakeDecoder decoder;
    xs::Ss4sSink paused(nullptr, decoder);
    paused.set_background(true);
    paused.video_frame(frame, 0, true, 0);
    check(!paused.take_keyframe_request(), "background frames must not request keyframes");
    paused.video_frame(frame, 0, false, 0);
    check(!paused.take_keyframe_request(), "repeated background frames must not request keyframes");

    FakeDecoder decoder2;
    xs::Ss4sSink resumed(nullptr, decoder2);
    resumed.video_frame(frame, 0, false, 0);  // pre-open delta frame requests one keyframe
    resumed.set_background(true);
    check(!resumed.take_keyframe_request(), "paused background must suppress pending keyframe requests");
    resumed.set_background(false);
    check(resumed.take_keyframe_request(), "resuming requests one keyframe");
    check(!resumed.take_keyframe_request(), "resume keyframe request is consumed once");
    check(paused.video_latency_us() == -1, "unavailable SS4S video latency reports -1");
    check(paused.video_backend() == "fake-module", "video backend comes from the SS4S module name");

    xs::FeedTimingCounter timing;
    xs::FeedTimingStats ts = timing.snapshot();
    check(ts.calls == 0 && ts.slow_calls == 0 && ts.last_us == -1 && ts.max_us == 0,
          "feed timing starts empty");
    timing.record_us(1000);
    timing.record_us(5000);
    timing.record_us(20000);
    timing.record_us(-5);
    ts = timing.snapshot();
    check(ts.calls == 4, "feed timing counts every call");
    check(ts.slow_calls == 2, "feed calls at or above the slow threshold are counted");
    check(ts.last_us == 0, "negative feed durations clamp to zero");
    check(ts.max_us == 20000, "feed timing tracks the maximum duration");
    timing.reset();
    ts = timing.snapshot();
    check(ts.calls == 0 && ts.slow_calls == 0 && ts.last_us == -1 && ts.max_us == 0,
          "feed timing reset clears counters");
    check(paused.video_feed_timing().calls == 0 && paused.audio_feed_timing().calls == 0,
          "sink exposes empty feed timing before feeds");

    // Feed timing is skipped unless debug logging is enabled and is cleared on close.
    g_video_open_ok = g_video_feed_ok = true;
    g_audio_open_ok = g_audio_feed_ok = true;
    {
        FakeDecoder timed_decoder;
        timed_decoder.emit_pcm = true;
        xs::Ss4sSink sink(nullptr, timed_decoder);
        xs::ports::set_log_debug(false);
        sink.video_frame(frame, 0, true, 0);
        sink.audio_packet(frame, 0, 0);
        check(sink.video_feed_timing().calls == 0, "video feed timing skipped when debug is off");
        check(sink.audio_feed_timing().calls == 0, "audio feed timing skipped when debug is off");
        xs::ports::set_log_debug(true);
        sink.video_frame(frame, 0, true, 0);
        sink.audio_packet(frame, 0, 0);
        const xs::FeedTimingStats vs = sink.video_feed_timing();
        const xs::FeedTimingStats as = sink.audio_feed_timing();
        check(vs.calls == 1 && vs.last_us >= 0 && vs.max_us >= vs.last_us,
              "video feed timing recorded when debug is on");
        check(as.calls == 1 && as.last_us >= 0 && as.max_us >= as.last_us,
              "audio feed timing recorded when debug is on");
        sink.close();
        const xs::FeedTimingStats vc = sink.video_feed_timing();
        const xs::FeedTimingStats ac = sink.audio_feed_timing();
        check(vc.calls == 0 && vc.slow_calls == 0 && vc.last_us == -1 && vc.max_us == 0,
              "close resets video feed timing");
        check(ac.calls == 0 && ac.slow_calls == 0 && ac.last_us == -1 && ac.max_us == 0,
              "close resets audio feed timing");
        xs::ports::set_log_debug(false);
    }
    g_video_open_ok = g_video_feed_ok = false;
    g_audio_open_ok = g_audio_feed_ok = false;

    FakeDecoder decoder3;
    xs::Ss4sSink resumed_audio(nullptr, decoder3);
    resumed_audio.set_background(true);
    resumed_audio.set_background(false);
    resumed_audio.audio_packet(frame, 0, 0);
    check(decoder3.reset_calls == 1, "resume from background resets the audio decoder before decode");
    resumed_audio.audio_packet(frame, 0, 0);
    check(decoder3.reset_calls == 1, "audio decoder reset is consumed once");
    check(!xs::application::video_latency_catchup_due(300000, 1), "one high lag sample does not flush");
    check(xs::application::video_latency_catchup_due(250000, 2), "two high lag samples flush");
    check(!xs::application::video_latency_catchup_due(200000, 2), "normal lag does not flush");

    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
