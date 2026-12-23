// Deterministic host tests for RtpReceivePipeline: receive-thread offload, bounded queue drops,
// FIFO ordering, pause/reset epoch handling, stop, and preserved recovery/RTCP depacketization.
#include <arpa/inet.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <rtc/rtc.hpp>

#include "adapters/transport/webrtc/rtp_receive_pipeline.hpp"
#include "adapters/transport/webrtc/rtp_recovery.hpp"

using namespace xs;
using namespace std::chrono_literals;

namespace {

int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        g_checks++;                                                              \
        auto _a = (a);                                                           \
        auto _b = (b);                                                           \
        if (!(_a == _b)) {                                                       \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                        \
    } while (0)

template <typename Pred>
bool wait_until(Pred pred, std::chrono::milliseconds timeout = 2000ms) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::yield();
    }
    return true;
}

struct Gate {
    std::mutex mutex;
    std::condition_variable cv;
    bool entered = false;
    bool released = false;

    void wait() {
        std::unique_lock<std::mutex> lock(mutex);
        entered = true;
        cv.notify_all();
        cv.wait(lock, [this] { return released; });
    }

    bool wait_entered(std::chrono::milliseconds timeout = 2000ms) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, timeout, [this] { return entered; });
    }

    void release() {
        std::lock_guard<std::mutex> lock(mutex);
        released = true;
        cv.notify_all();
    }
};

rtc::message_ptr make_payload(const std::string &text) {
    rtc::binary data;
    data.reserve(text.size());
    for (char c : text) data.push_back(static_cast<std::byte>(static_cast<unsigned char>(c)));
    return rtc::make_message(std::move(data), rtc::Message::Binary);
}

rtc::message_ptr make_rtp(uint16_t seq, uint8_t pt, uint32_t ts, uint32_t ssrc, bool marker,
                          const std::vector<uint8_t> &payload) {
    rtc::binary data(12 + payload.size(), std::byte{0});
    auto *p = reinterpret_cast<uint8_t *>(data.data());
    p[0] = 0x80;
    p[1] = static_cast<uint8_t>((marker ? 0x80 : 0) | (pt & 0x7f));
    const uint16_t seq_be = htons(seq);
    memcpy(p + 2, &seq_be, sizeof seq_be);
    const uint32_t ts_be = htonl(ts);
    memcpy(p + 4, &ts_be, sizeof ts_be);
    const uint32_t ssrc_be = htonl(ssrc);
    memcpy(p + 8, &ssrc_be, sizeof ssrc_be);
    if (!payload.empty()) memcpy(p + 12, payload.data(), payload.size());
    return rtc::make_message(std::move(data), rtc::Message::Binary);
}

rtc::message_ptr make_rtcp_sr(uint32_t sender_ssrc) {
    rtc::binary data(28, std::byte{0});
    auto *p = reinterpret_cast<uint8_t *>(data.data());
    p[0] = 0x80;
    p[1] = 200;
    const uint16_t len_be = htons(6);
    memcpy(p + 2, &len_be, sizeof len_be);
    const uint32_t ssrc_be = htonl(sender_ssrc);
    memcpy(p + 4, &ssrc_be, sizeof ssrc_be);
    return rtc::make_message(std::move(data), rtc::Message::Control);
}

struct FrameOut {
    rtc::binary data;
    rtc::FrameInfo info;
    std::thread::id thread;
};

struct FrameCollector {
    mutable std::mutex mutex;
    std::condition_variable cv;
    std::vector<FrameOut> frames;

    std::function<void(rtc::binary, rtc::FrameInfo)> callback() {
        return [this](rtc::binary data, rtc::FrameInfo info) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                frames.push_back(FrameOut{std::move(data), std::move(info), std::this_thread::get_id()});
            }
            cv.notify_all();
        };
    }

    bool wait_count(size_t count, std::chrono::milliseconds timeout = 2000ms) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, timeout, [this, count] { return frames.size() >= count; });
    }

    std::vector<FrameOut> snapshot() const {
        std::lock_guard<std::mutex> lock(mutex);
        return frames;
    }
};

struct SentCapture {
    mutable std::mutex mutex;
    std::condition_variable cv;
    std::vector<rtc::message_ptr> messages;
    std::vector<std::thread::id> threads;

    rtc::message_callback callback() {
        return [this](rtc::message_ptr message) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                messages.push_back(std::move(message));
                threads.push_back(std::this_thread::get_id());
            }
            cv.notify_all();
        };
    }

    size_t count_pt(uint8_t pt) const {
        std::lock_guard<std::mutex> lock(mutex);
        size_t count = 0;
        for (const auto &message : messages) {
            if (!message || message->type != rtc::Message::Control || message->size() < 2) continue;
            const auto *p = reinterpret_cast<const uint8_t *>(message->data());
            if (p[1] == pt) count++;
        }
        return count;
    }

    bool wait_pt(uint8_t pt, size_t count, std::chrono::milliseconds timeout = 2000ms) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, timeout, [this, pt, count] {
            size_t found = 0;
            for (const auto &message : messages) {
                if (!message || message->type != rtc::Message::Control || message->size() < 2)
                    continue;
                const auto *p = reinterpret_cast<const uint8_t *>(message->data());
                if (p[1] == pt) found++;
            }
            return found >= count;
        });
    }

    std::vector<std::thread::id> thread_snapshot() const {
        std::lock_guard<std::mutex> lock(mutex);
        return threads;
    }
};

class CollectHandler final : public rtc::MediaHandler {
public:
    explicit CollectHandler(std::shared_ptr<Gate> gate = nullptr) : gate_(std::move(gate)) {}

    void incoming(rtc::message_vector &messages, const rtc::message_callback &) override {
        if (gate_) gate_->wait();
        std::vector<std::string> tags;
        for (auto &message : messages) {
            if (!message || message->type != rtc::Message::Binary) continue;
            tags.emplace_back(reinterpret_cast<const char *>(message->data()), message->size());
        }
        std::vector<std::string> complete;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++calls_;
            for (auto &tag : tags) {
                seen_.push_back(tag);
                pending_ += tag;
                if (!tag.empty() && tag.back() == '|') {
                    complete.push_back(pending_);
                    pending_.clear();
                }
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cv_.notify_all();
        }
        messages.clear();
        for (const auto &payload : complete) {
            rtc::binary bytes;
            bytes.reserve(payload.size());
            for (char c : payload)
                bytes.push_back(static_cast<std::byte>(static_cast<unsigned char>(c)));
            auto info = std::make_shared<rtc::FrameInfo>(next_ts_++);
            messages.push_back(rtc::make_message(std::move(bytes), std::move(info)));
        }
    }

    int calls() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return calls_;
    }

    bool wait_calls(int count, std::chrono::milliseconds timeout = 2000ms) {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, timeout, [this, count] { return calls_ >= count; });
    }

    std::string pending() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return pending_;
    }

private:
    std::shared_ptr<Gate> gate_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    int calls_ = 0;
    std::string pending_;
    std::vector<std::string> seen_;
    uint32_t next_ts_ = 0;
};

class BlockingPassHandler final : public rtc::MediaHandler {
public:
    explicit BlockingPassHandler(std::shared_ptr<Gate> gate) : gate_(std::move(gate)) {}
    void incoming(rtc::message_vector &messages, const rtc::message_callback &) override {
        if (gate_) gate_->wait();
        messages.clear();
    }

private:
    std::shared_ptr<Gate> gate_;
};

std::string frame_text(const FrameOut &frame) {
    std::string out;
    out.resize(frame.data.size());
    for (size_t i = 0; i < frame.data.size(); ++i)
        out[i] = static_cast<char>(static_cast<unsigned char>(frame.data[i]));
    return out;
}

void test_receive_thread_only_enqueues() {
    auto gate = std::make_shared<Gate>();
    auto handler = std::make_shared<CollectHandler>(gate);
    FrameCollector frames;
    RtpReceivePipeline::Config config;
    config.depacketizer = handler;
    config.on_frame = frames.callback();
    config.max_batch_packets = 8;
    RtpReceivePipeline pipeline(std::move(config));
    SentCapture sent;

    rtc::message_vector messages;
    messages.push_back(make_payload("A|"));
    messages.push_back(make_payload("B|"));
    std::atomic<bool> returned{false};
    std::thread receiver([&] {
        pipeline.incoming(messages, sent.callback());
        returned.store(true);
    });
    CHECK(wait_until([&] { return returned.load(); }, 1500ms));
    CHECK(gate->wait_entered());
    gate->release();
    receiver.join();
    CHECK(frames.wait_count(2));
    const auto out = frames.snapshot();
    CHECK(out.size() == 2 && frame_text(out[0]) == "A|" && frame_text(out[1]) == "B|");
    CHECK_EQ(pipeline.processed_packets(), uint64_t(2));
    CHECK_EQ(pipeline.dropped_packets(), uint64_t(0));
    CHECK(out[0].thread != std::this_thread::get_id());
    pipeline.stop();
}

void test_bounded_queue_drops_newest_and_preserves_order() {
    auto gate = std::make_shared<Gate>();
    auto handler = std::make_shared<CollectHandler>(gate);
    FrameCollector frames;
    RtpReceivePipeline::Config config;
    config.depacketizer = handler;
    config.on_frame = frames.callback();
    config.max_queued_packets = 3;
    config.max_batch_packets = 1;
    RtpReceivePipeline pipeline(std::move(config));
    SentCapture sent;

    auto feed = [&](const std::vector<std::string> &tags) {
        rtc::message_vector messages;
        for (const auto &tag : tags) messages.push_back(make_payload(tag));
        pipeline.incoming(messages, sent.callback());
    };

    feed({"1|"});
    CHECK(gate->wait_entered());
    feed({"2|", "3|", "4|", "5|"});
    CHECK_EQ(pipeline.dropped_packets(), uint64_t(1));
    CHECK_EQ(pipeline.dropped_bytes(), uint64_t(2));
    gate->release();
    CHECK(frames.wait_count(4));
    const auto out = frames.snapshot();
    CHECK(out.size() == 4);
    CHECK(out.size() >= 4 && frame_text(out[0]) == "1|" && frame_text(out[1]) == "2|" &&
          frame_text(out[2]) == "3|" && frame_text(out[3]) == "4|");
    pipeline.stop();
}

void test_pause_clears_queue_and_resets_depacketizer() {
    std::atomic<int> created{0};
    auto make_handler = [&]() {
        created.fetch_add(1);
        return std::make_shared<CollectHandler>();
    };
    FrameCollector frames;
    SentCapture sent;
    RtpReceivePipeline::Config config;
    auto initial = make_handler();
    config.depacketizer = initial;
    config.make_depacketizer = make_handler;
    config.on_frame = frames.callback();
    config.max_batch_packets = 8;
    RtpReceivePipeline pipeline(std::move(config));

    auto feed = [&](const std::string &tag) {
        rtc::message_vector messages;
        messages.push_back(make_payload(tag));
        pipeline.incoming(messages, sent.callback());
    };

    feed("A");
    CHECK(initial->wait_calls(1));
    CHECK_EQ(initial->pending(), std::string("A"));
    // The partial pre-pause access unit is held inside the initial depacketizer instance.
    pipeline.set_paused(true, 1000);
    CHECK(pipeline.paused());
    feed("X|");
    CHECK_EQ(pipeline.dropped_packets(), uint64_t(1));
    CHECK(frames.snapshot().empty());
    pipeline.set_paused(false, 2000);
    CHECK(!pipeline.paused());
    feed("B|");
    CHECK(frames.wait_count(1));
    const auto out = frames.snapshot();
    CHECK(out.size() == 1 && frame_text(out[0]) == "B|");
    CHECK(created.load() == 2);
    CHECK_EQ(pipeline.resets(), uint64_t(1));
    pipeline.stop();
}

void test_pause_discards_inflight_batch() {
    auto gate = std::make_shared<Gate>();
    auto handler = std::make_shared<CollectHandler>(gate);
    FrameCollector frames;
    RtpReceivePipeline::Config config;
    config.depacketizer = handler;
    config.on_frame = frames.callback();
    config.max_batch_packets = 4;
    RtpReceivePipeline pipeline(std::move(config));
    SentCapture sent;

    auto feed = [&](const std::string &tag) {
        rtc::message_vector messages;
        messages.push_back(make_payload(tag));
        pipeline.incoming(messages, sent.callback());
    };

    feed("A|");
    CHECK(gate->wait_entered());
    pipeline.set_paused(true, 1000);
    gate->release();
    pipeline.set_paused(false, 2000);
    feed("B|");
    CHECK(frames.wait_count(1));
    const auto out = frames.snapshot();
    CHECK(out.size() == 1 && frame_text(out[0]) == "B|");
    pipeline.stop();
}

void test_stop_clears_queue_and_rejects_incoming() {
    auto gate = std::make_shared<Gate>();
    auto handler = std::make_shared<CollectHandler>(gate);
    FrameCollector frames;
    RtpReceivePipeline::Config config;
    config.depacketizer = handler;
    config.on_frame = frames.callback();
    config.max_batch_packets = 1;
    RtpReceivePipeline pipeline(std::move(config));
    SentCapture sent;

    auto feed = [&](const std::string &tag) {
        rtc::message_vector messages;
        messages.push_back(make_payload(tag));
        pipeline.incoming(messages, sent.callback());
    };

    feed("A|");
    CHECK(gate->wait_entered());
    feed("B|");
    std::thread stopper([&] { pipeline.stop(); });
    CHECK(wait_until([&] { return pipeline.stopping(); }));
    feed("C|");
    gate->release();
    stopper.join();
    CHECK(frames.snapshot().empty());
    feed("D|");
    CHECK_EQ(pipeline.dropped_packets(), uint64_t(3));
    CHECK(frames.snapshot().empty());
    pipeline.stop();
}

void test_real_chain_order_nack_rtcp_and_pause() {
    RtpRecovery::Config rc;
    rc.rtx_to_media = {{100, 99}};
    rc.max_wait = 200ms;
    rc.nack_retry = 50ms;
    rc.max_nacks = 3;
    rc.max_queue_packets = 32;
    rc.max_missing_packets = 64;
    auto recovery = std::make_shared<RtpRecovery>(rc);
    auto rtcp = std::make_shared<rtc::RtcpReceivingSession>();
    FrameCollector frames;
    RtpReceivePipeline::Config config;
    config.recovery = recovery;
    config.rtcp = rtcp;
    config.depacketizer = std::make_shared<rtc::H264RtpDepacketizer>();
    config.make_depacketizer = [] { return std::make_shared<rtc::H264RtpDepacketizer>(); };
    config.on_frame = frames.callback();
    config.max_batch_packets = 8;
    RtpReceivePipeline pipeline(std::move(config));
    SentCapture sent;
    const auto main_thread = std::this_thread::get_id();

    auto feed = [&](std::vector<rtc::message_ptr> messages) {
        rtc::message_vector batch;
        batch.reserve(messages.size());
        for (auto &message : messages) batch.push_back(std::move(message));
        pipeline.incoming(batch, sent.callback());
    };

    // RTP 10 -> complete frame, then out-of-order 12 -> NACK gap 11, then 11 recovers in order.
    feed({make_rtp(10, 99, 90000, 0x1234, true, {0x65, 0x10})});
    CHECK(frames.wait_count(1));
    feed({make_rtp(12, 99, 93000, 0x1234, true, {0x65, 0x12})});
    CHECK(sent.wait_pt(205, 1));
    feed({make_rtp(11, 99, 91000, 0x1234, true, {0x65, 0x11})});
    CHECK(frames.wait_count(3));
    const auto frame_list = frames.snapshot();
    CHECK(frame_list.size() == 3);
    if (frame_list.size() == 3) {
        const uint32_t ts[] = {90000, 91000, 93000};
        const uint8_t nal[] = {0x10, 0x11, 0x12};
        for (int i = 0; i < 3; ++i) {
            CHECK_EQ(frame_list[i].info.timestamp, ts[i]);
            CHECK(frame_list[i].data.size() == 6);
            CHECK(frame_list[i].data.size() == 6 && frame_list[i].data[0] == std::byte{0} &&
                  frame_list[i].data[1] == std::byte{0} && frame_list[i].data[2] == std::byte{0} &&
                  frame_list[i].data[3] == std::byte{1} && frame_list[i].data[4] == std::byte{0x65} &&
                  frame_list[i].data[5] == std::byte{nal[i]});
            CHECK(frame_list[i].thread != main_thread);
        }
    }
    CHECK_EQ(recovery->stats().missing.load(), uint64_t(1));
    CHECK_EQ(recovery->stats().recovered.load(), uint64_t(1));
    const auto sent_threads = sent.thread_snapshot();
    CHECK(!sent_threads.empty() && sent_threads[0] != main_thread);

    // RTCP SR on the receive chain still produces an RR through the worker send callback.
    feed({make_rtcp_sr(0x55667788)});
    CHECK(sent.wait_pt(201, 1));
    const auto rr_threads = sent.thread_snapshot();
    CHECK(!rr_threads.empty() && rr_threads.back() != main_thread);

    // Outgoing RTCP requests are forwarded to RtcpReceivingSession with the caller's callback.
    SentCapture keyframe_sent;
    CHECK(pipeline.requestKeyframe({}, false, keyframe_sent.callback()));
    CHECK_EQ(keyframe_sent.count_pt(206), size_t(1));
    SentCapture bitrate_sent;
    CHECK(pipeline.requestBitrate(500000, bitrate_sent.callback()));
    CHECK_EQ(bitrate_sent.count_pt(206), size_t(1));

    // Pause resets recovery ordering state and drops packets while paused; resume starts cleanly.
    pipeline.set_paused(true, 5000);
    CHECK(recovery->paused());
    feed({make_rtp(13, 99, 94000, 0x1234, true, {0x65, 0x13})});
    CHECK_EQ(recovery->stats().packets.load(), uint64_t(3));
    pipeline.set_paused(false, 6000);
    CHECK(!recovery->paused());
    feed({make_rtp(20, 99, 100000, 0x1234, true, {0x65, 0x20})});
    CHECK(frames.wait_count(4));
    const auto after_resume = frames.snapshot();
    CHECK(after_resume.size() == 4 && after_resume.back().info.timestamp == 100000);
    pipeline.stop();
}

void test_receive_timestamps_preserved_across_batches() {
    RtpRecovery::Config rc;
    rc.metrics_enabled = true;
    rc.max_wait = 200ms;
    rc.nack_retry = 50ms;
    rc.max_nacks = 3;
    rc.max_queue_packets = 16;
    rc.max_missing_packets = 32;
    auto recovery = std::make_shared<RtpRecovery>(rc);
    recovery->set_metrics_enabled(true, 1000);

    auto gate = std::make_shared<Gate>();
    FrameCollector frames;
    int64_t fake_ms = 1000;
    RtpReceivePipeline::Config config;
    config.recovery = recovery;
    config.depacketizer = std::make_shared<BlockingPassHandler>(gate);
    config.on_frame = frames.callback();
    config.max_batch_packets = 64;
    config.now_ms_fn = [&] { return fake_ms; };
    RtpReceivePipeline pipeline(std::move(config));
    SentCapture sent;

    auto feed = [&](uint16_t seq, uint32_t ts, int64_t arrival_ms) {
        fake_ms = arrival_ms;
        rtc::message_vector messages;
        messages.push_back(make_rtp(seq, 99, ts, 0x1234, true, {0x65, static_cast<uint8_t>(seq)}));
        pipeline.incoming(messages, sent.callback());
    };

    // First packet is processed and blocks in the depacketizer; the next two arrive and queue as
    // a multi-packet worker batch with receive-thread timestamps 1100 and 1200.
    feed(10, 90000, 1000);
    CHECK(gate->wait_entered());
    feed(11, 99000, 1100);
    feed(12, 108000, 1200);
    gate->release();
    CHECK(wait_until([&] { return recovery->stats().packets.load() == uint64_t(3); }));
    const RecoverySnapshot snap = recovery->snapshot(1300);
    CHECK_EQ(snap.window.arrival_packets, 3u);
    CHECK_EQ(snap.window.packets, 3u);
    CHECK_EQ(snap.window.max_gap_ms, 100u);
    CHECK_EQ(snap.window.p95_gap_ms, 100u);
    CHECK(snap.window.jitter_ms <= 1u);
    CHECK_EQ(recovery->stats().missing.load(), uint64_t(0));
    pipeline.stop();
}

}  // namespace

int main() {
    test_receive_thread_only_enqueues();
    test_bounded_queue_drops_newest_and_preserves_order();
    test_pause_clears_queue_and_resets_depacketizer();
    test_pause_discards_inflight_batch();
    test_stop_clears_queue_and_rejects_incoming();
    test_receive_timestamps_preserved_across_batches();
    test_real_chain_order_nack_rtcp_and_pause();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
