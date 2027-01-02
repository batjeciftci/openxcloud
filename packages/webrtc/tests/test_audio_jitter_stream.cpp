// Falsifying host integration tests for adaptive Opus jitter wired into Stream's real audio
// worker pipeline (AudioRtpHandoff -> AudioQueue -> audio_media_thread_ -> MediaSinkPort):
//  - AudioRtpHandoff::incoming() on receive thread never calls MediaSinkPort::set_audio_target_ms
//  - Jitter/loss bursts processed on the audio worker thread expand MediaSinkPort target above floor
//  - Stream::set_background(true/false) resets jitter state and restores floor_ms cleanly
//  - Stale pre-pause packets do not pollute post-resume jitter or target
//  - Runtime Stream::set_audio_target_ms() updates floor and sink target thread-safely
//  - Stream::stop() restores floor_ms cleanly after joining the audio worker
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "atomic64.hpp"
#include "stream.hpp"

namespace xs {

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

class StubSessionAuth : public ports::SessionAuthPort {
public:
    void begin_session() override {}
    void end_session() override {}
    std::vector<ports::CloudCredential> cloud_credentials() override { return {cloud_credential()}; }
    ports::CloudCredential cloud_credential() override {
        ports::CloudCredential c;
        c.token = "test-cloud-token";
        c.base_uri = "https://example.invalid";
        return c;
    }
    ports::XhomeCredential xhome_credential() override {
        ports::XhomeCredential c;
        c.token = "test-console-token";
        c.base_uri = "https://console.invalid";
        return c;
    }
    std::string transfer_token() override { return {}; }
};

class RecordingMediaSinkPort : public ports::MediaSinkPort {
public:
    bool video_frame(const std::byte *, size_t, bool, uint32_t, uint64_t) override { return true; }
    bool audio_packet(const std::byte *, size_t, uint32_t, uint64_t) override {
        std::lock_guard<std::mutex> lock(mutex_);
        ++audio_packets_;
        cv_.notify_all();
        return true;
    }
    void set_video_info(int, int, int) override {}
    void set_audio_target_ms(int ms) override {
        std::lock_guard<std::mutex> lock(mutex_);
        target_history_.push_back(ms);
        target_threads_.push_back(std::this_thread::get_id());
        last_target_ms_ = ms;
        cv_.notify_all();
    }
    void set_background(bool) override {}
    void set_display_area(int, int, int, int) override {}
    bool take_pip_failure() override { return false; }
    bool take_keyframe_request() override { return false; }
    bool failed() const override { return false; }
    uint64_t fed() const override { return 0; }
    uint64_t errors() const override { return 0; }
    uint64_t audio_feed_errors() const override { return 0; }
    uint64_t audio_dropped() const override { return 0; }
    uint64_t audio_decoded() const override { return 0; }
    uint64_t audio_concealed() const override { return 0; }
    uint64_t audio_decode_errors() const override { return 0; }
    double audio_feed_rate() const override { return 0.0; }
    std::pair<unsigned, unsigned> take_buffer_range() override { return {0, 0}; }
    std::string video_backend() const override { return "test"; }
    void close() override {}

    bool wait_audio_packets(uint64_t count, int timeout_ms = 2000) {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                            [&] { return audio_packets_ >= count; });
    }

    int last_target_ms() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return last_target_ms_;
    }

    std::vector<int> target_history() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return target_history_;
    }

    std::vector<std::thread::id> target_threads() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return target_threads_;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    uint64_t audio_packets_ = 0;
    int last_target_ms_ = 0;
    std::vector<int> target_history_;
    std::vector<std::thread::id> target_threads_;
};

rtc::message_ptr make_opus_rtp(uint16_t seq, uint32_t ts, uint32_t ssrc = 0x55667788u) {
    rtc::binary pkt(16);
    auto *b = reinterpret_cast<uint8_t *>(pkt.data());
    b[0] = 0x80u;  // V=2
    b[1] = 111u;   // Opus PT
    b[2] = static_cast<uint8_t>((seq >> 8) & 0xFFu);
    b[3] = static_cast<uint8_t>(seq & 0xFFu);
    b[4] = static_cast<uint8_t>((ts >> 24) & 0xFFu);
    b[5] = static_cast<uint8_t>((ts >> 16) & 0xFFu);
    b[6] = static_cast<uint8_t>((ts >> 8) & 0xFFu);
    b[7] = static_cast<uint8_t>(ts & 0xFFu);
    b[8] = static_cast<uint8_t>((ssrc >> 24) & 0xFFu);
    b[9] = static_cast<uint8_t>((ssrc >> 16) & 0xFFu);
    b[10] = static_cast<uint8_t>((ssrc >> 8) & 0xFFu);
    b[11] = static_cast<uint8_t>(ssrc & 0xFFu);
    // Minimal valid 4-byte Opus frame payload.
    b[12] = 0xF8u;
    b[13] = 0xFFu;
    b[14] = 0xFEu;
    b[15] = 0x01u;
    return rtc::make_message(std::move(pkt), rtc::Message::Binary);
}

}  // namespace

struct StreamAudioJitterTestAccess {
    static std::shared_ptr<AudioRtpHandoff> attach_audio_pipeline(
        Stream &stream, std::function<int64_t()> now_us_fn) {
        RtcpFeedbackHandler::Config acfg;
        acfg.clock_rate_hz = 48000;
        acfg.local_ssrc = 0x10101010u;
        acfg.enable_video_feedback = false;
        acfg.now_us_fn = std::move(now_us_fn);
        auto audio_rtcp = std::make_shared<RtcpFeedbackHandler>(std::move(acfg));
        stream.audio_depacketizer_ = std::make_shared<rtc::OpusRtpDepacketizer>();
        stream.audio_handoff_ = std::make_shared<AudioRtpHandoff>(
            stream.pause_control_, std::move(audio_rtcp),
            [&stream](AudioIncomingPacket packet) { stream.enqueue_audio_rtp(std::move(packet)); });
        stream.start_media_worker();
        return stream.audio_handoff_;
    }
};

static void test_stream_audio_jitter_worker_pause_resume_and_stop() {
    StubSessionAuth auth;
    RecordingMediaSinkPort sink;
    StreamOptions opts;
    opts.audio_target_ms = 20;

    Stream stream(auth, sink, opts);
    AtomicI64 fake_us{1000000};
    auto handoff = StreamAudioJitterTestAccess::attach_audio_pipeline(
        stream, [&] { return fake_us.load(std::memory_order_acquire); });

    // Start applied configured floor (20 ms).
    CHECK_EQ(sink.last_target_ms(), 20);
    CHECK_EQ(stream.effective_audio_target_ms(), 20);
    const size_t calls_after_start = sink.target_history().size();
    CHECK_EQ(calls_after_start, size_t(1));

    const auto recv_thread = std::this_thread::get_id();
    auto send_rtp = [&](uint16_t seq, uint32_t ts, int64_t arrival_us) {
        fake_us.store(arrival_us, std::memory_order_release);
        rtc::message_vector msgs = {make_opus_rtp(seq, ts)};
        handoff->incoming(msgs, rtc::message_callback{});
        CHECK(msgs.empty());
    };

    // 1. Clean baseline packets stay at floor 20 ms with zero extra sink updates.
    uint16_t seq = 100;
    uint32_t ts = 48000;
    int64_t t_us = 1000000;
    for (int i = 0; i < 4; ++i) {
        send_rtp(seq++, ts, t_us);
        ts += 960;
        t_us += 20000;
    }
    CHECK(sink.wait_audio_packets(4));
    CHECK_EQ(sink.target_history().size(), calls_after_start);
    CHECK_EQ(stream.effective_audio_target_ms(), 20);

    // 2. Wi-Fi jitter + sequence-gap burst must expand target on the audio worker thread (never
    // synchronously on incoming()/recv_thread).
    seq = static_cast<uint16_t>(seq + 2);  // 2 lost packets
    ts += 2u * 960u;
    t_us += 2 * 20000 + 30000;  // +30 ms arrival spike
    send_rtp(seq++, ts, t_us);
    CHECK(sink.wait_audio_packets(5));
    CHECK(stream.effective_audio_target_ms() >= 45);
    CHECK(stream.effective_audio_target_ms() <= 80);
    CHECK_EQ(sink.last_target_ms(), stream.effective_audio_target_ms());
    {
        const auto threads = sink.target_threads();
        CHECK(threads.size() > calls_after_start);
        if (threads.size() > calls_after_start) {
            CHECK(threads.back() != recv_thread);
        }
    }

    // 3. Pause/resume resets jitter controller and restores floor_ms (20 ms) cleanly.
    stream.set_background(true);
    CHECK_EQ(stream.effective_audio_target_ms(), 20);
    CHECK_EQ(sink.last_target_ms(), 20);

    // Packets arriving while paused are dropped before enqueueing.
    send_rtp(static_cast<uint16_t>(seq + 50), ts + 96000u, t_us + 500000);

    stream.set_background(false);
    CHECK_EQ(stream.effective_audio_target_ms(), 20);
    CHECK_EQ(sink.last_target_ms(), 20);

    // Post-resume packet with jumped seq/ts starts fresh baseline at floor 20 ms (no bogus bump).
    t_us += 1500000;
    ts += 480000u;
    seq = static_cast<uint16_t>(seq + 200u);
    send_rtp(seq++, ts, t_us);
    CHECK(sink.wait_audio_packets(6));
    CHECK_EQ(stream.effective_audio_target_ms(), 20);
    CHECK_EQ(sink.last_target_ms(), 20);

    // 4. Runtime floor update 20 -> 60 ms propagates immediately to sink.
    stream.set_audio_target_ms(60);
    CHECK_EQ(stream.effective_audio_target_ms(), 60);
    CHECK_EQ(sink.last_target_ms(), 60);

    // Trigger another loss bump above 60 ms, then verify stop() joins worker and restores 60 ms.
    seq = static_cast<uint16_t>(seq + 2u);
    ts += 3u * 960u;
    t_us += 3 * 20000;
    send_rtp(seq++, ts, t_us);
    CHECK(sink.wait_audio_packets(7));
    CHECK_EQ(stream.effective_audio_target_ms(), 80);
    CHECK_EQ(sink.last_target_ms(), 80);

    stream.stop();
    CHECK_EQ(stream.effective_audio_target_ms(), 60);
    CHECK_EQ(sink.last_target_ms(), 60);
}

static void test_unset_floor_preserves_preconfigured_sink_and_explicit_floor_adapts_and_decays() {
    // Part A: options.audio_target_ms == 0 with sink pre-configured to 80 ms must NEVER mutate
    // the sink on Wi-Fi jitter spikes, packet loss, pause/resume, invalid floor <= 0, or stop.
    {
        StubSessionAuth auth;
        RecordingMediaSinkPort sink;
        sink.set_audio_target_ms(80);
        CHECK_EQ(sink.target_history().size(), size_t(1));
        CHECK_EQ(sink.last_target_ms(), 80);

        StreamOptions opts;  // audio_target_ms == 0 (unset)
        Stream stream(auth, sink, opts);
        AtomicI64 fake_us{1000000};
        auto handoff = StreamAudioJitterTestAccess::attach_audio_pipeline(
            stream, [&] { return fake_us.load(std::memory_order_acquire); });

        auto send_rtp = [&](uint16_t seq, uint32_t ts, int64_t arrival_us) {
            fake_us.store(arrival_us, std::memory_order_release);
            rtc::message_vector msgs = {make_opus_rtp(seq, ts)};
            handoff->incoming(msgs, rtc::message_callback{});
            CHECK(msgs.empty());
        };

        uint16_t seq = 1;
        uint32_t ts = 48000;
        int64_t t_us = 1000000;
        send_rtp(seq++, ts, t_us);
        // Severe Wi-Fi jitter spike + 2 lost packets.
        seq = static_cast<uint16_t>(seq + 2u);
        ts += 3u * 960u;
        t_us += 3 * 20000 + 35000;
        send_rtp(seq++, ts, t_us);
        // Another clean packet.
        ts += 960u;
        t_us += 20000;
        send_rtp(seq++, ts, t_us);
        CHECK(sink.wait_audio_packets(3));

        // Non-positive runtime floor calls must remain no-ops.
        stream.set_audio_target_ms(0);
        stream.set_audio_target_ms(-10);
        stream.set_background(true);
        stream.set_background(false);
        stream.stop();

        CHECK_EQ(sink.target_history().size(), size_t(1));
        CHECK_EQ(sink.last_target_ms(), 80);
    }

    // Part B: explicit options.audio_target_ms == 60 adapts upward on jitter/loss and decays
    // cleanly back down to 60 ms on sustained clean traffic.
    {
        StubSessionAuth auth;
        RecordingMediaSinkPort sink;
        StreamOptions opts;
        opts.audio_target_ms = 60;
        Stream stream(auth, sink, opts);
        AtomicI64 fake_us{2000000};
        auto handoff = StreamAudioJitterTestAccess::attach_audio_pipeline(
            stream, [&] { return fake_us.load(std::memory_order_acquire); });

        CHECK_EQ(sink.last_target_ms(), 60);
        CHECK_EQ(stream.effective_audio_target_ms(), 60);

        auto send_rtp = [&](uint16_t seq, uint32_t ts, int64_t arrival_us) {
            fake_us.store(arrival_us, std::memory_order_release);
            rtc::message_vector msgs = {make_opus_rtp(seq, ts)};
            handoff->incoming(msgs, rtc::message_callback{});
            CHECK(msgs.empty());
        };

        uint64_t sent_pkts = 0;
        uint16_t seq = 10;
        uint32_t ts = 96000;
        int64_t t_us = 2000000;
        send_rtp(seq++, ts, t_us);
        ++sent_pkts;
        CHECK(sink.wait_audio_packets(sent_pkts));

        // 1-packet loss bump: 60 -> 70 ms.
        seq = static_cast<uint16_t>(seq + 1u);
        ts += 2u * 960u;
        t_us += 2 * 20000;
        send_rtp(seq++, ts, t_us);
        ++sent_pkts;
        CHECK(sink.wait_audio_packets(sent_pkts));
        CHECK_EQ(stream.effective_audio_target_ms(), 70);
        CHECK_EQ(sink.last_target_ms(), 70);

        // Sustained 10 s of clean 20 ms packets (sent in small batches so the bounded audio queue
        // never overflows) decays 70 -> 65 -> 60 ms cleanly.
        for (int batch = 0; batch < 25; ++batch) {
            for (int i = 0; i < 20; ++i) {
                ts += 960u;
                t_us += 20000;
                send_rtp(seq++, ts, t_us);
                ++sent_pkts;
            }
            CHECK(sink.wait_audio_packets(sent_pkts));
        }
        CHECK_EQ(stream.effective_audio_target_ms(), 60);
        CHECK_EQ(sink.last_target_ms(), 60);
        stream.stop();
    }

    // Part C: starting unset (audio_target_ms == 0) then enabling via runtime set_audio_target_ms(60)
    // immediately applies 60 ms and enables adaptation upward from 60 ms.
    {
        StubSessionAuth auth;
        RecordingMediaSinkPort sink;
        sink.set_audio_target_ms(80);
        StreamOptions opts;  // unset (0)
        Stream stream(auth, sink, opts);
        AtomicI64 fake_us{3000000};
        auto handoff = StreamAudioJitterTestAccess::attach_audio_pipeline(
            stream, [&] { return fake_us.load(std::memory_order_acquire); });

        CHECK_EQ(sink.last_target_ms(), 80);
        stream.set_audio_target_ms(60);
        CHECK_EQ(sink.last_target_ms(), 60);
        CHECK_EQ(stream.effective_audio_target_ms(), 60);

        auto send_rtp = [&](uint16_t seq, uint32_t ts, int64_t arrival_us) {
            fake_us.store(arrival_us, std::memory_order_release);
            rtc::message_vector msgs = {make_opus_rtp(seq, ts)};
            handoff->incoming(msgs, rtc::message_callback{});
            CHECK(msgs.empty());
        };

        uint16_t seq = 200;
        uint32_t ts = 144000;
        int64_t t_us = 3000000;
        send_rtp(seq++, ts, t_us);
        seq = static_cast<uint16_t>(seq + 2u);
        ts += 3u * 960u;
        t_us += 3 * 20000;
        send_rtp(seq++, ts, t_us);
        CHECK(sink.wait_audio_packets(2));
        CHECK_EQ(stream.effective_audio_target_ms(), 80);
        CHECK_EQ(sink.last_target_ms(), 80);

        stream.stop();
        CHECK_EQ(stream.effective_audio_target_ms(), 60);
        CHECK_EQ(sink.last_target_ms(), 60);
    }
}

}  // namespace xs

int main() {
    xs::test_stream_audio_jitter_worker_pause_resume_and_stop();
    xs::test_unset_floor_preserves_preconfigured_sink_and_explicit_floor_adapts_and_decays();
    std::printf("%d checks, %d failures\n", xs::g_checks, xs::g_fail);
    return xs::g_fail == 0 ? 0 : 1;
}
