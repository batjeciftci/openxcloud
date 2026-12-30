// Host test for the production SS4S media sink policy: background/paused PiP must not request
// keyframes, the decoder stays open across delta frames (no latency catch-up reopen), and
// debug-gated timing wires are skipped when debug logging is off. SS4S symbols are stubbed
// because the background path must not touch the hardware decoder.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <time.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

#include "adapters/ss4s_media_sink.hpp"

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
int g_ndl_audio_buffered_rc = -1;
unsigned int g_ndl_audio_buffered_bytes = 0;
int g_audio_feed_calls = 0;
std::function<void()> g_on_video_feed;
std::function<void()> g_on_audio_feed;
std::function<void()> g_on_audio_open;
std::function<void()> g_on_video_open;
std::function<void()> g_on_video_close;
std::mutex g_gate_mutex;
std::condition_variable g_gate_cv;
std::atomic<bool> g_video_feed_entered{false};
std::atomic<bool> g_video_feed_release{false};
std::atomic<bool> g_audio_feed_entered{false};
std::atomic<bool> g_audio_feed_release{false};
std::atomic<int> g_ss4s_active{0};
std::atomic<bool> g_ss4s_overlapped{false};
alignas(8) unsigned char g_fake_player[8];

struct Ss4sCallGuard {
    Ss4sCallGuard() {
        if (g_ss4s_active.fetch_add(1) != 0) g_ss4s_overlapped.store(true);
    }
    ~Ss4sCallGuard() { g_ss4s_active.fetch_sub(1); }
};
}  // namespace

extern "C" {
const char *SS4S_GetVideoModuleName() { return "fake-module"; }
bool SS4S_GetVideoCapabilities(SS4S_VideoCapabilities *caps) {
    Ss4sCallGuard guard;
    if (caps) *caps = {};
    return false;
}
bool SS4S_PlayerGetVideoLatency(SS4S_Player *, int, int *latency_us) {
    Ss4sCallGuard guard;
    g_video_latency_queries++;
    if (latency_us) *latency_us = 400000;
    return true;
}
SS4S_VideoOpenResult SS4S_PlayerVideoOpen(SS4S_Player *, const SS4S_VideoInfo *) {
    Ss4sCallGuard guard;
    g_video_open_calls++;
    if (g_on_video_open) g_on_video_open();
    return g_video_open_ok ? SS4S_VIDEO_OPEN_OK : SS4S_VIDEO_OPEN_ERROR;
}
SS4S_VideoFeedResult SS4S_PlayerVideoFeed(SS4S_Player *, const unsigned char *, size_t,
                                          SS4S_VideoFeedFlags) {
    Ss4sCallGuard guard;
    if (g_on_video_feed) g_on_video_feed();
    return g_video_feed_ok ? SS4S_VIDEO_FEED_OK : SS4S_VIDEO_FEED_ERROR;
}
bool SS4S_PlayerVideoClose(SS4S_Player *) {
    Ss4sCallGuard guard;
    g_video_close_calls++;
    if (g_on_video_close) g_on_video_close();
    return true;
}
SS4S_AudioOpenResult SS4S_PlayerAudioOpen(SS4S_Player *, const SS4S_AudioInfo *) {
    Ss4sCallGuard guard;
    if (g_on_audio_open) g_on_audio_open();
    return g_audio_open_ok ? SS4S_AUDIO_OPEN_OK : SS4S_AUDIO_OPEN_ERROR;
}
SS4S_AudioFeedResult SS4S_PlayerAudioFeed(SS4S_Player *, const unsigned char *, size_t) {
    Ss4sCallGuard guard;
    g_audio_feed_calls++;
    if (g_on_audio_feed) g_on_audio_feed();
    return g_audio_feed_ok ? SS4S_AUDIO_FEED_OK : SS4S_AUDIO_FEED_ERROR;
}
bool SS4S_PlayerAudioClose(SS4S_Player *) {
    Ss4sCallGuard guard;
    return true;
}
void SS4S_PlayerSetWaitAudioVideoReady(SS4S_Player *, bool) { Ss4sCallGuard guard; }
}

namespace xs {
int ndl_audio_buffered(unsigned int *remain) {
    Ss4sCallGuard guard;
    g_ndl_audio_buffered_calls++;
    if (remain) *remain = g_ndl_audio_buffered_bytes;
    return g_ndl_audio_buffered_rc;
}
int ndl_video_set_area(int, int, int, int) {
    Ss4sCallGuard guard;
    return 0;
}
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

bool wait_real(std::function<bool()> pred, int timeout_ms) {
    timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const int64_t deadline = static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000 + timeout_ms;
    while (!pred()) {
        clock_gettime(CLOCK_MONOTONIC, &ts);
        if (static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000 >= deadline) return pred();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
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

    // Every SS4S/NDL stub overlaps only if the sink fails to serialize hardware calls. Block a
    // video feed while audio opens, and block an audio feed while video opens/reloads/closes.
    {
        g_video_open_ok = g_video_feed_ok = true;
        g_audio_open_ok = g_audio_feed_ok = true;
        g_ss4s_active.store(0);
        g_ss4s_overlapped.store(false);
        FakeDecoder concurrent_decoder;
        concurrent_decoder.emit_pcm = true;
        SS4S_Player *player = reinterpret_cast<SS4S_Player *>(g_fake_player);
        xs::Ss4sSink sink(player, concurrent_decoder);
        check(sink.video_frame(frame, 0, true, 0, 0), "video pre-open for overlap test");

        g_video_feed_entered.store(false);
        g_video_feed_release.store(false);
        g_on_video_feed = [] {
            g_video_feed_entered.store(true);
            std::unique_lock<std::mutex> lock(g_gate_mutex);
            g_gate_cv.wait(lock, [] { return g_video_feed_release.load(); });
        };
        std::thread video_thread([&] { sink.video_frame(frame, 0, false, 0, 0); });
        check(wait_real([&] { return g_video_feed_entered.load(); }, 2000),
              "video feed entered gate");

        std::atomic<bool> audio_open_entered{false};
        std::atomic<bool> audio_attempted{false};
        std::atomic<bool> audio_done{false};
        bool audio_ok = false;
        g_on_audio_open = [&] { audio_open_entered.store(true); };
        std::thread audio_thread([&] {
            audio_attempted.store(true);
            audio_ok = sink.audio_packet(frame, 0, 0, 0);
            audio_done.store(true);
        });
        check(wait_real([&] { return audio_attempted.load(); }, 2000), "audio thread started");
        check(!wait_real([&] { return audio_open_entered.load(); }, 40),
              "audio open waits while video feed is active");
        check(!audio_done.load(), "audio packet waits while video feed is active");
        {
            std::lock_guard<std::mutex> lock(g_gate_mutex);
            g_video_feed_release.store(true);
        }
        g_gate_cv.notify_all();
        video_thread.join();
        audio_thread.join();
        g_on_video_feed = nullptr;
        g_on_audio_open = nullptr;
        check(audio_open_entered.load() && audio_ok && audio_done.load(),
              "audio opens after video feed releases");
        check(!g_ss4s_overlapped.load(), "video feed never overlaps audio open");

        // Audio feed active: video open and close must wait for the hardware lock.
        g_video_feed_entered.store(false);
        g_video_feed_release.store(false);
        g_audio_feed_entered.store(false);
        g_audio_feed_release.store(false);
        FakeDecoder second_decoder;
        second_decoder.emit_pcm = true;
        xs::Ss4sSink second_sink(player, second_decoder);
        g_on_audio_feed = [] {
            g_audio_feed_entered.store(true);
            std::unique_lock<std::mutex> lock(g_gate_mutex);
            g_gate_cv.wait(lock, [] { return g_audio_feed_release.load(); });
        };
        std::thread audio_block([&] { second_sink.audio_packet(frame, 0, 0, 0); });
        check(wait_real([&] { return g_audio_feed_entered.load(); }, 2000),
              "audio feed entered gate");

        std::atomic<bool> video_open_entered{false};
        std::atomic<bool> video_attempted{false};
        std::atomic<bool> video_done{false};
        bool video_ok = false;
        g_on_video_open = [&] { video_open_entered.store(true); };
        std::thread video_open_thread([&] {
            video_attempted.store(true);
            video_ok = second_sink.video_frame(frame, 0, true, 0, 0);
            video_done.store(true);
        });
        check(wait_real([&] { return video_attempted.load(); }, 2000), "video thread started");
        check(!wait_real([&] { return video_open_entered.load(); }, 40),
              "video open waits while audio feed is active");
        check(!video_done.load(), "video frame waits while audio feed is active");
        {
            std::lock_guard<std::mutex> lock(g_gate_mutex);
            g_audio_feed_release.store(true);
        }
        g_gate_cv.notify_all();
        audio_block.join();
        video_open_thread.join();
        g_on_audio_feed = nullptr;
        g_on_video_open = nullptr;
        check(video_open_entered.load() && video_ok && video_done.load(),
              "video opens after audio feed releases");
        check(!g_ss4s_overlapped.load(), "audio feed never overlaps video open");

        // A close while the video feed is blocked must also wait for the hardware lock.
        g_video_feed_entered.store(false);
        g_video_feed_release.store(false);
        g_on_video_feed = [] {
            g_video_feed_entered.store(true);
            std::unique_lock<std::mutex> lock(g_gate_mutex);
            g_gate_cv.wait(lock, [] { return g_video_feed_release.load(); });
        };
        std::thread video_block([&] { second_sink.video_frame(frame, 0, false, 0, 0); });
        check(wait_real([&] { return g_video_feed_entered.load(); }, 2000),
              "video feed entered close gate");
        std::atomic<bool> close_attempted{false};
        std::atomic<bool> close_done{false};
        std::thread close_thread([&] {
            close_attempted.store(true);
            second_sink.close();
            close_done.store(true);
        });
        check(wait_real([&] { return close_attempted.load(); }, 2000), "close thread started");
        check(!wait_real([&] { return close_done.load(); }, 40),
              "close waits while video feed is active");
        {
            std::lock_guard<std::mutex> lock(g_gate_mutex);
            g_video_feed_release.store(true);
        }
        g_gate_cv.notify_all();
        video_block.join();
        close_thread.join();
        g_on_video_feed = nullptr;
        check(close_done.load(), "close completes after video feed releases");
        check(!g_ss4s_overlapped.load(), "video feed never overlaps close");
    }
    g_video_open_ok = g_video_feed_ok = false;
    g_audio_open_ok = g_audio_feed_ok = false;

    // Truthful return values: dropped or failed video/audio feeds must report false.
    {
        SS4S_Player *player = reinterpret_cast<SS4S_Player *>(g_fake_player);
        FakeDecoder truth_decoder;
        xs::Ss4sSink sink(player, truth_decoder);

        g_video_open_ok = g_video_feed_ok = false;
        check(!sink.video_frame(frame, 0, false, 0, 0),
              "pre-open delta frame reports dropped");
        check(!sink.video_frame(frame, 0, true, 0, 0),
              "video decoder open failure reports false");
        check(sink.fed() == 0, "failed open does not increment video fed count");

        g_video_open_ok = true;
        g_video_feed_ok = false;
        check(!sink.video_frame(frame, 0, true, 0, 0),
              "video feed error reports false");
        check(sink.fed() == 0 && sink.errors() == 1,
              "video feed error increments errors without counting fed");
        check(!sink.video_frame(frame, 0, false, 0, 0),
              "delta dropped while awaiting keyframe reports false");

        g_video_feed_ok = true;
        check(sink.video_frame(frame, 0, true, 0, 0),
              "successful keyframe feed reports true");
        check(sink.fed() == 1, "successful keyframe feed increments fed");

        // Audio: open failure, persistent audio_failed_, no-PCM decode, trim drop and feed error.
        g_audio_open_ok = false;
        truth_decoder.emit_pcm = true;
        check(!sink.audio_packet(frame, 0, 0, 0),
              "audio open failure reports false");
        check(!sink.audio_packet(frame, 0, 0, 0),
              "subsequent audio packet after open failure reports false");
        sink.close();

        g_audio_open_ok = true;
        g_audio_feed_ok = true;
        truth_decoder.emit_pcm = false;
        check(!sink.audio_packet(frame, 0, 0, 0),
              "audio packet producing no PCM reports false");

        truth_decoder.emit_pcm = true;
        sink.set_audio_target_ms(1);
        g_ndl_audio_buffered_rc = 0;
        g_ndl_audio_buffered_bytes = 100000;
        check(!sink.audio_packet(frame, 0, 0, 0),
              "audio packet dropped by buffer trim reports false");
        check(sink.audio_dropped() == 2,
              "audio buffer trim drop increments dropped sample count");

        g_ndl_audio_buffered_rc = -1;
        g_ndl_audio_buffered_bytes = 0;
        g_audio_feed_ok = false;
        check(!sink.audio_packet(frame, 0, 0, 0),
              "audio feed error reports false");
        check(sink.audio_feed_errors() == 1,
              "audio feed error increments audio_feed_errors");

        g_audio_feed_ok = true;
        check(sink.audio_packet(frame, 0, 0, 0),
              "successful audio feed reports true");
        sink.close();
    }
    g_video_open_ok = g_video_feed_ok = false;
    g_audio_open_ok = g_audio_feed_ok = false;

    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
