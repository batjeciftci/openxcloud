// Host test for the production SS4S media sink policy: background/paused PiP must not request
// keyframes, the decoder stays open across delta frames (no latency catch-up reopen), and
// debug-gated timing wires are skipped when debug logging is off. SS4S symbols are stubbed
// because the background path must not touch the hardware decoder.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

#include "adapters/platform/webos/ss4s_media_sink.hpp"

namespace {
using namespace std::chrono_literals;
int64_t g_now_ns = 10'000'000'000LL;
}

// Test-local fake monotonic clock so the removed latency warmup/poll/cooldown path would be
// exercised deterministically without adding a production clock hook.
namespace std::chrono {
inline namespace _V2 {
steady_clock::time_point steady_clock::now() noexcept {
    return steady_clock::time_point(std::chrono::nanoseconds(g_now_ns));
}
}
}

namespace {
bool g_video_open_ok = false;
bool g_video_feed_ok = false;
bool g_audio_open_ok = false;
bool g_audio_feed_ok = false;
int g_video_open_calls = 0;
int g_video_close_calls = 0;
int g_video_latency_queries = 0;
int g_ndl_audio_buffered_calls = 0;
int g_audio_feed_calls = 0;
std::function<void()> g_on_video_feed;
std::function<void()> g_on_audio_feed;
std::mutex g_gate_mutex;
std::condition_variable g_gate_cv;
bool g_video_feed_entered = false;
bool g_video_feed_release = false;
bool g_audio_feed_entered = false;
bool g_audio_feed_release = false;
alignas(8) unsigned char g_fake_player[8];
}  // namespace

extern "C" {
const char *SS4S_GetVideoModuleName() { return "fake-module"; }
bool SS4S_GetVideoCapabilities(SS4S_VideoCapabilities *caps) {
    if (caps) *caps = {};
    return false;
}
bool SS4S_PlayerGetVideoLatency(SS4S_Player *, int, int *latency_us) {
    g_video_latency_queries++;
    if (latency_us) *latency_us = 400000;
    return true;
}
SS4S_VideoOpenResult SS4S_PlayerVideoOpen(SS4S_Player *, const SS4S_VideoInfo *) {
    g_video_open_calls++;
    return g_video_open_ok ? SS4S_VIDEO_OPEN_OK : SS4S_VIDEO_OPEN_ERROR;
}
SS4S_VideoFeedResult SS4S_PlayerVideoFeed(SS4S_Player *, const unsigned char *, size_t,
                                          SS4S_VideoFeedFlags) {
    if (g_on_video_feed) g_on_video_feed();
    return g_video_feed_ok ? SS4S_VIDEO_FEED_OK : SS4S_VIDEO_FEED_ERROR;
}
bool SS4S_PlayerVideoClose(SS4S_Player *) {
    g_video_close_calls++;
    return true;
}
SS4S_AudioOpenResult SS4S_PlayerAudioOpen(SS4S_Player *, const SS4S_AudioInfo *) {
    return g_audio_open_ok ? SS4S_AUDIO_OPEN_OK : SS4S_AUDIO_OPEN_ERROR;
}
SS4S_AudioFeedResult SS4S_PlayerAudioFeed(SS4S_Player *, const unsigned char *, size_t) {
    g_audio_feed_calls++;
    if (g_on_audio_feed) g_on_audio_feed();
    return g_audio_feed_ok ? SS4S_AUDIO_FEED_OK : SS4S_AUDIO_FEED_ERROR;
}
bool SS4S_PlayerAudioClose(SS4S_Player *) { return true; }
void SS4S_PlayerSetWaitAudioVideoReady(SS4S_Player *, bool) {}
}

namespace xs {
int ndl_audio_buffered(unsigned int *) {
    g_ndl_audio_buffered_calls++;
    return -1;
}
int ndl_video_set_area(int, int, int, int) { return 0; }
}  // namespace xs

namespace {

struct FakeDecoder : xs::ports::AudioDecoderPort {
    int reset_calls = 0;
    int decode_calls = 0;
    bool emit_pcm = false;
    std::function<void()> on_decode;
    void decode(const std::byte *, size_t, uint32_t, const Output &out) override {
        decode_calls++;
        if (on_decode) on_decode();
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

template <typename Pred>
bool wait_gate(std::unique_lock<std::mutex> &lock, Pred pred, std::chrono::milliseconds timeout) {
    return g_gate_cv.wait_for(lock, timeout, pred);
}

}  // namespace

int main() {
    const std::byte frame[1] = {std::byte{0}};

    FakeDecoder decoder;
    xs::Ss4sSink paused(nullptr, decoder);
    paused.set_background(true);
    paused.video_frame(frame, 0, true, 0, 0);
    check(!paused.take_keyframe_request(), "background frames must not request keyframes");
    paused.video_frame(frame, 0, false, 0, 0);
    check(!paused.take_keyframe_request(), "repeated background frames must not request keyframes");

    FakeDecoder decoder2;
    xs::Ss4sSink resumed(nullptr, decoder2);
    resumed.video_frame(frame, 0, false, 0, 0);  // pre-open delta frame requests one keyframe
    resumed.set_background(true);
    check(!resumed.take_keyframe_request(), "paused background must suppress pending keyframe requests");
    resumed.set_background(false);
    check(resumed.take_keyframe_request(), "resuming requests one keyframe");
    check(!resumed.take_keyframe_request(), "resume keyframe request is consumed once");
    check(paused.video_backend() == "fake-module", "video backend comes from the SS4S module name");

    // The decoder opens on the first keyframe and stays open across delta frames. Advance the
    // fake clock past the removed 1.5 s warmup, 500 ms poll interval and 5 s reopen cooldown:
    // old latency catch-up would query latency and close/reopen the decoder here.
    g_video_open_ok = g_video_feed_ok = true;
    g_video_open_calls = g_video_close_calls = g_video_latency_queries = 0;
    g_now_ns = 10'000'000'000LL;
    {
        FakeDecoder open_decoder;
        SS4S_Player *player = reinterpret_cast<SS4S_Player *>(g_fake_player);
        xs::Ss4sSink open_sink(player, open_decoder);
        open_sink.video_frame(frame, 0, false, 0, 0);
        check(g_video_open_calls == 0, "delta before open waits for a keyframe");
        open_sink.video_frame(frame, 0, true, 0, 0);
        check(g_video_open_calls == 1, "first keyframe opens the decoder");
        for (int i = 0; i < 6; ++i) open_sink.video_frame(frame, 0, false, 0, 0);
        check(g_video_open_calls == 1 && g_video_close_calls == 0,
              "delta frames keep the opened decoder without reopening");
        g_now_ns += 2'000'000'000LL;
        open_sink.video_frame(frame, 0, false, 0, 0);
        g_now_ns += 3'100'000'000LL;
        open_sink.video_frame(frame, 0, false, 0, 0);
        check(g_video_latency_queries == 0, "video frames never poll SS4S video latency");
        check(g_video_open_calls == 1 && g_video_close_calls == 0,
              "advanced frames keep the opened decoder without latency reopen");
        open_sink.close();
        check(g_video_close_calls == 1, "close releases an opened decoder");
    }
    g_video_open_ok = g_video_feed_ok = false;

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
    xs::ports::set_log_debug(false);
    int body_calls = 0;
    xs::timed_debug_call(timing, [&] { body_calls++; });
    const int value_off = xs::timed_debug_call(timing, [&] {
        body_calls++;
        return 42;
    });
    check(body_calls == 2 && value_off == 42, "timed debug call still runs the body when debug is off");
    check(timing.snapshot().calls == 0, "timed debug call records nothing when debug is off");
    xs::ports::set_log_debug(true);
    xs::timed_debug_call(timing, [&] { body_calls++; });
    const int value_on = xs::timed_debug_call(timing, [&] {
        body_calls++;
        return 7;
    });
    ts = timing.snapshot();
    check(body_calls == 4 && value_on == 7, "timed debug call returns the body result when debug is on");
    check(ts.calls == 2 && ts.last_us >= 0 && ts.max_us >= ts.last_us,
          "timed debug call records void and value calls when debug is on");
    xs::ports::set_log_debug(false);
    check(paused.audio_buffer_query_timing().calls == 0 &&
              paused.video_feed_timing().calls == 0 && paused.audio_feed_timing().calls == 0,
          "sink exposes empty timing before feeds");

    // Timing is skipped unless debug logging is enabled and is cleared on close; the audio
    // buffer query still runs for trimming while debug is off.
    g_video_open_ok = g_video_feed_ok = true;
    g_audio_open_ok = g_audio_feed_ok = true;
    {
        FakeDecoder timed_decoder;
        timed_decoder.emit_pcm = true;
        xs::Ss4sSink sink(nullptr, timed_decoder);
        xs::ports::set_log_debug(false);
        g_ndl_audio_buffered_calls = 0;
        sink.video_frame(frame, 0, true, 0, 0);
        sink.audio_packet(frame, 0, 0, 0);
        check(sink.video_feed_timing().calls == 0, "video feed timing skipped when debug is off");
        check(sink.audio_feed_timing().calls == 0, "audio feed timing skipped when debug is off");
        check(sink.audio_buffer_query_timing().calls == 0,
              "audio buffer query timing skipped when debug is off");
        check(g_ndl_audio_buffered_calls == 1, "audio buffer query still runs for trim when debug is off");
        xs::ports::set_log_debug(true);
        sink.video_frame(frame, 0, true, 0, 0);
        sink.audio_packet(frame, 0, 0, 0);
        const xs::FeedTimingStats vs = sink.video_feed_timing();
        const xs::FeedTimingStats as = sink.audio_feed_timing();
        const xs::FeedTimingStats bs = sink.audio_buffer_query_timing();
        check(vs.calls == 1 && vs.last_us >= 0 && vs.max_us >= vs.last_us,
              "video feed timing recorded when debug is on");
        check(as.calls == 1 && as.last_us >= 0 && as.max_us >= as.last_us,
              "audio feed timing recorded when debug is on");
        check(bs.calls == 1 && bs.last_us >= 0 && bs.max_us >= bs.last_us,
              "audio buffer query timing recorded when debug is on");
        check(g_ndl_audio_buffered_calls == 2, "audio buffer query runs once per PCM block");
        sink.close();
        const xs::FeedTimingStats vc = sink.video_feed_timing();
        const xs::FeedTimingStats ac = sink.audio_feed_timing();
        const xs::FeedTimingStats bc = sink.audio_buffer_query_timing();
        check(vc.calls == 0 && vc.slow_calls == 0 && vc.last_us == -1 && vc.max_us == 0,
              "close resets video feed timing");
        check(ac.calls == 0 && ac.slow_calls == 0 && ac.last_us == -1 && ac.max_us == 0,
              "close resets audio feed timing");
        check(bc.calls == 0 && bc.slow_calls == 0 && bc.last_us == -1 && bc.max_us == 0,
              "close resets audio buffer query timing");
        xs::ports::set_log_debug(false);
    }
    g_video_open_ok = g_video_feed_ok = false;
    g_audio_open_ok = g_audio_feed_ok = false;

    FakeDecoder decoder3;
    xs::Ss4sSink resumed_audio(nullptr, decoder3);
    resumed_audio.set_background(true);
    resumed_audio.set_background(false);
    resumed_audio.audio_packet(frame, 0, 0, 0);
    check(decoder3.reset_calls == 1, "resume from background resets the audio decoder before decode");
    resumed_audio.audio_packet(frame, 0, 0, 0);
    check(decoder3.reset_calls == 1, "audio decoder reset is consumed once");

    // Stale background epochs are rejected by the sink, including preventing a stale IDR
    // from clearing await_keyframe after resume.
    g_video_open_ok = g_video_feed_ok = true;
    g_video_open_calls = 0;
    {
        FakeDecoder epoch_decoder;
        SS4S_Player *player = reinterpret_cast<SS4S_Player *>(g_fake_player);
        xs::Ss4sSink sink(player, epoch_decoder);
        sink.set_feed_epoch(1);
        sink.set_background(true);
        sink.set_feed_epoch(2);  // pause transition advances the epoch
        sink.set_background(false);  // resume: await a fresh keyframe
        check(!sink.video_frame(frame, 0, true, 0, 1), "stale video IDR reports rejected");  // stale pre-pause IDR
        check(g_video_open_calls == 0 && sink.fed() == 0,
              "stale video IDR is rejected before opening the decoder");
        check(sink.take_keyframe_request(), "stale video frame preserves the resume keyframe request");
        check(sink.video_frame(frame, 0, true, 0, 2), "fresh epoch IDR reports accepted");
        check(g_video_open_calls == 1 && sink.fed() == 1, "fresh epoch IDR opens and feeds");

        sink.set_background(true);
        sink.set_feed_epoch(3);
        sink.set_background(false);
        const uint64_t fed_before = sink.fed();
        sink.video_frame(frame, 0, true, 0, 2);  // stale IDR from the prior epoch
        check(sink.fed() == fed_before, "stale IDR does not feed after resume");
        sink.video_frame(frame, 0, false, 0, 2);  // stale delta
        check(sink.fed() == fed_before, "stale delta does not feed after resume");
        sink.video_frame(frame, 0, false, 0, 3);  // fresh delta must still wait for a keyframe
        check(sink.fed() == fed_before, "stale IDR does not clear await_keyframe for a fresh delta");
        sink.video_frame(frame, 0, true, 0, 3);
        check(sink.fed() == fed_before + 1, "fresh IDR feeds after resume");
        sink.video_frame(frame, 0, false, 0, 3);
        check(sink.fed() == fed_before + 2, "fresh delta feeds after the fresh resume keyframe");

        // A pause/resume epoch change racing the feed must not let a stale IDR clear await_keyframe.
        sink.set_background(true);
        sink.set_feed_epoch(4);
        sink.set_background(false);
        const uint64_t fed_race = sink.fed();
        g_on_video_feed = [&sink] { sink.set_feed_epoch(5); };
        sink.video_frame(frame, 0, true, 0, 4);
        g_on_video_feed = nullptr;
        check(sink.fed() == fed_race, "epoch change during feed does not count the stale IDR");
        sink.video_frame(frame, 0, false, 0, 5);
        check(sink.fed() == fed_race, "epoch-racing stale IDR does not clear await_keyframe");
        sink.video_frame(frame, 0, true, 0, 5);
        check(sink.fed() == fed_race + 1, "new epoch IDR feeds after the feed race");
        sink.close();
    }
    g_video_open_ok = g_video_feed_ok = false;

    // Stale audio packets are rejected before reset/decode, and a resume epoch change during
    // Opus decode drops the stale PCM callback before NDL feed.
    g_audio_open_ok = g_audio_feed_ok = true;
    g_audio_feed_calls = 0;
    {
        FakeDecoder audio_decoder;
        audio_decoder.emit_pcm = true;
        SS4S_Player *player = reinterpret_cast<SS4S_Player *>(g_fake_player);
        xs::Ss4sSink sink(player, audio_decoder);
        sink.set_feed_epoch(1);
        sink.set_background(true);
        sink.set_feed_epoch(2);
        sink.set_background(false);  // resume schedules audio decoder reset
        check(!sink.audio_packet(frame, 0, 0, 1), "stale pre-pause audio reports rejected");
        check(audio_decoder.reset_calls == 0 && audio_decoder.decode_calls == 0 &&
                  g_audio_feed_calls == 0,
              "stale audio is rejected before reset/decode/feed");
        check(sink.audio_packet(frame, 0, 0, 2), "fresh audio reports accepted");
        check(audio_decoder.reset_calls == 1 && audio_decoder.decode_calls == 1 &&
                  g_audio_feed_calls == 1,
              "fresh audio resets, decodes and feeds");
        check(!sink.audio_packet(frame, 0, 0, 1), "stale audio after resume reports rejected");
        check(audio_decoder.decode_calls == 1 && g_audio_feed_calls == 1,
              "stale audio after resume is rejected");

        sink.set_feed_epoch(3);
        g_audio_feed_calls = 0;
        audio_decoder.on_decode = [&sink] { sink.set_feed_epoch(4); };
        check(!sink.audio_packet(frame, 0, 0, 3), "epoch-racing audio reports not accepted");
        audio_decoder.on_decode = nullptr;
        check(audio_decoder.decode_calls == 2 && g_audio_feed_calls == 0,
              "epoch change during decode drops the stale PCM feed");
        check(sink.audio_packet(frame, 0, 0, 4), "fresh epoch audio reports accepted");
        check(g_audio_feed_calls == 1, "fresh epoch audio feeds after the decode race");
        sink.close();
    }
    g_audio_open_ok = g_audio_feed_ok = false;

    // Audio and video workers feed the sink concurrently: a blocked video feed must not hold up
    // audio decode/feed, and a blocked audio feed must not hold up video feed.
    {
        g_video_open_ok = g_video_feed_ok = true;
        g_audio_open_ok = g_audio_feed_ok = true;
        FakeDecoder concurrent_decoder;
        concurrent_decoder.emit_pcm = true;
        xs::Ss4sSink sink(nullptr, concurrent_decoder);
        check(sink.video_frame(frame, 0, true, 0, 0), "concurrent video pre-open");
        check(sink.audio_packet(frame, 0, 0, 0), "concurrent audio pre-open");
        {
            std::lock_guard<std::mutex> lock(g_gate_mutex);
            g_video_feed_entered = g_video_feed_release = false;
        }
        g_on_video_feed = [] {
            std::unique_lock<std::mutex> lock(g_gate_mutex);
            g_video_feed_entered = true;
            g_gate_cv.notify_all();
            g_gate_cv.wait(lock, [] { return g_video_feed_release; });
        };
        std::thread video_thread([&] { sink.video_frame(frame, 0, false, 0, 0); });
        {
            std::unique_lock<std::mutex> lock(g_gate_mutex);
            check(wait_gate(lock, [] { return g_video_feed_entered; }, 2000ms),
                  "video feed entered gate");
        }
        bool audio_done = false;
        bool audio_ok = false;
        std::thread audio_thread([&] {
            const bool ok = sink.audio_packet(frame, 0, 0, 0);
            {
                std::lock_guard<std::mutex> lock(g_gate_mutex);
                audio_ok = ok;
                audio_done = true;
            }
            g_gate_cv.notify_all();
        });
        {
            std::unique_lock<std::mutex> lock(g_gate_mutex);
            check(wait_gate(lock, [&] { return audio_done; }, 2000ms),
                  "audio feed not blocked behind video feed");
            check(audio_ok, "audio accepted while video feed blocked");
            g_video_feed_release = true;
            g_gate_cv.notify_all();
        }
        video_thread.join();
        audio_thread.join();
        g_on_video_feed = nullptr;

        {
            std::lock_guard<std::mutex> lock(g_gate_mutex);
            g_audio_feed_entered = g_audio_feed_release = false;
        }
        g_on_audio_feed = [] {
            std::unique_lock<std::mutex> lock(g_gate_mutex);
            g_audio_feed_entered = true;
            g_gate_cv.notify_all();
            g_gate_cv.wait(lock, [] { return g_audio_feed_release; });
        };
        std::thread audio_block([&] { sink.audio_packet(frame, 0, 0, 0); });
        {
            std::unique_lock<std::mutex> lock(g_gate_mutex);
            check(wait_gate(lock, [] { return g_audio_feed_entered; }, 2000ms),
                  "audio feed entered gate");
        }
        bool video_done = false;
        bool video_ok = false;
        std::thread video_feed([&] {
            const bool ok = sink.video_frame(frame, 0, false, 0, 0);
            {
                std::lock_guard<std::mutex> lock(g_gate_mutex);
                video_ok = ok;
                video_done = true;
            }
            g_gate_cv.notify_all();
        });
        {
            std::unique_lock<std::mutex> lock(g_gate_mutex);
            check(wait_gate(lock, [&] { return video_done; }, 2000ms),
                  "video feed not blocked behind audio feed");
            check(video_ok, "video feed accepted while audio blocked");
            g_audio_feed_release = true;
            g_gate_cv.notify_all();
        }
        audio_block.join();
        video_feed.join();
        g_on_audio_feed = nullptr;
        sink.close();
    }
    g_video_open_ok = g_video_feed_ok = false;
    g_audio_open_ok = g_audio_feed_ok = false;

    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
