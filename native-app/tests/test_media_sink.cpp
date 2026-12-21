// Host test for the production SS4S media sink policy: background/paused PiP must not request
// keyframes (regression for the paused-PiP keyframe flood). SS4S symbols are stubbed because
// the background path must not touch the hardware decoder.
#include <cstdio>
#include <cstddef>
#include <cstdint>

#include "adapters/platform/webos/ss4s_media_sink.hpp"

extern "C" {
const char *SS4S_GetVideoModuleName() { return "fake-module"; }
bool SS4S_GetVideoCapabilities(SS4S_VideoCapabilities *caps) {
    if (caps) *caps = {};
    return false;
}
bool SS4S_PlayerGetVideoLatency(SS4S_Player *, int, int *) { return false; }
SS4S_VideoOpenResult SS4S_PlayerVideoOpen(SS4S_Player *, const SS4S_VideoInfo *) { return SS4S_VIDEO_OPEN_ERROR; }
SS4S_VideoFeedResult SS4S_PlayerVideoFeed(SS4S_Player *, const unsigned char *, size_t,
                                          SS4S_VideoFeedFlags) {
    return SS4S_VIDEO_FEED_ERROR;
}
bool SS4S_PlayerVideoClose(SS4S_Player *) { return true; }
SS4S_AudioOpenResult SS4S_PlayerAudioOpen(SS4S_Player *, const SS4S_AudioInfo *) { return SS4S_AUDIO_OPEN_ERROR; }
SS4S_AudioFeedResult SS4S_PlayerAudioFeed(SS4S_Player *, const unsigned char *, size_t) {
    return SS4S_AUDIO_FEED_ERROR;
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
    void decode(const std::byte *, size_t, uint32_t, const Output &) override {}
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
