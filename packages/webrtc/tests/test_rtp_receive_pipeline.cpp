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

#include "audio_rtp_handoff.hpp"
#include "rtcp_feedback_handler.hpp"
#include "rtp_receive_pipeline.hpp"
#include "rtp_recovery.hpp"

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

rtc::message_ptr make_rtcp_sr(uint32_t sender_ssrc, uint64_t ntp_ts = 0x1122334455667788ull) {
    rtc::binary data(28, std::byte{0});
    auto *p = reinterpret_cast<uint8_t *>(data.data());
    p[0] = 0x80;
    p[1] = 200;
    const uint16_t len_be = htons(6);
    memcpy(p + 2, &len_be, sizeof len_be);
    const uint32_t ssrc_be = htonl(sender_ssrc);
    memcpy(p + 4, &ssrc_be, sizeof ssrc_be);
    const uint32_t ntp_hi = htonl(static_cast<uint32_t>(ntp_ts >> 32));
    const uint32_t ntp_lo = htonl(static_cast<uint32_t>(ntp_ts & 0xFFFFFFFFu));
    memcpy(p + 8, &ntp_hi, sizeof ntp_hi);
    memcpy(p + 12, &ntp_lo, sizeof ntp_lo);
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

    std::vector<rtc::message_ptr> messages_with_pt(uint8_t pt) const {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<rtc::message_ptr> out;
        for (const auto &message : messages) {
            if (!message || message->type != rtc::Message::Control || message->size() < 2) continue;
            const auto *p = reinterpret_cast<const uint8_t *>(message->data());
            if (p[1] == pt) out.push_back(message);
        }
        return out;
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
    RtcpFeedbackHandler::Config rtcp_cfg;
    rtcp_cfg.clock_rate_hz = 90000;
    rtcp_cfg.enable_video_feedback = true;
    auto rtcp = std::make_shared<RtcpFeedbackHandler>(std::move(rtcp_cfg));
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

    // Unmatched RTX SR (sender_ssrc != media_ssrc) must be ignored and emit no RR.
    feed({make_rtcp_sr(0x55667788, 0x9988776655443322ull)});
    // Matching media RTCP SR on the receive chain produces a 32-byte RFC 3550 RR with real
    // extended seq and LSR (not polluted by the preceding unmatched SR).
    feed({make_rtcp_sr(0x1234u, 0x1122334455667788ull)});
    CHECK(sent.wait_pt(201, 1));
    const auto rr_threads = sent.thread_snapshot();
    CHECK(!rr_threads.empty() && rr_threads.back() != main_thread);
    const auto rrs = sent.messages_with_pt(201);
    CHECK_EQ(rrs.size(), size_t(1));
    if (!rrs.empty()) {
        CHECK_EQ(rrs[0]->size(), kRtcpRrPacketBytes);
        const auto *b = reinterpret_cast<const uint8_t *>(rrs[0]->data());
        uint32_t src_ssrc = 0, ext_seq = 0, lsr = 0;
        memcpy(&src_ssrc, b + 8, 4);
        memcpy(&ext_seq, b + 16, 4);
        memcpy(&lsr, b + 24, 4);
        CHECK_EQ(ntohl(src_ssrc), 0x1234u);
        CHECK_EQ(b[12], uint8_t{0});
        CHECK_EQ(ntohl(ext_seq), 12u);
        CHECK_EQ(ntohl(lsr), 0x33445566u);
    }

    // Outgoing RTCP requests are forwarded to RtcpFeedbackHandler with the caller's callback.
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

void test_rtcp_feedback_handler_video_and_audio() {
    // Video handler: rejects SSRC-0 feedback before RTP, emits periodic & SR RRs with real DLSR,
    // and refreshes REMB on incoming SR.
    int64_t fake_us = 1000000;
    RtcpFeedbackHandler::Config vcfg;
    vcfg.clock_rate_hz = 90000;
    vcfg.local_ssrc = 0x10101010u;
    vcfg.enable_video_feedback = true;
    vcfg.now_us_fn = [&] { return fake_us; };
    RtcpFeedbackHandler video_rtcp(std::move(vcfg));
    SentCapture vsent;

    CHECK(!video_rtcp.requestKeyframe({}, false, vsent.callback()));
    CHECK(!video_rtcp.requestBitrate(8000000, vsent.callback()));
    CHECK_EQ(vsent.count_pt(206), size_t(0));

    // First RTP starts at high seq=40000 (0 initial loss).
    {
        rtc::message_vector msgs = {make_rtp(40000, 99, 90000, 0x2222u, true, {0x65, 0x01})};
        video_rtcp.incoming(msgs, vsent.callback());
        CHECK_EQ(msgs.size(), size_t(1));
        CHECK_EQ(vsent.count_pt(201), size_t(0));
    }
    CHECK(video_rtcp.requestBitrate(8000000, vsent.callback()));
    CHECK_EQ(vsent.count_pt(206), size_t(1));
    CHECK(video_rtcp.requestKeyframe({}, false, vsent.callback()));
    CHECK_EQ(vsent.count_pt(206), size_t(2));

    // Throwing transport send must return false so Stream REMB (250 ms) and keyframe (20 ms)
    // retry loops stay armed instead of falsely marking the send as succeeded.
    const rtc::message_callback throwing_send = [](rtc::message_ptr) {
        throw std::runtime_error("Track is not open");
    };
    CHECK(!video_rtcp.requestBitrate(8000000, throwing_send));
    CHECK(!video_rtcp.requestKeyframe({}, false, throwing_send));

    // SR at t+100 ms emits RR #1 (LSR set, DLSR=0) and refreshes REMB.
    fake_us = 1100000;
    {
        rtc::message_vector msgs = {make_rtcp_sr(0x2222u, 0xAABBCCDDEEFF0011ull)};
        video_rtcp.incoming(msgs, vsent.callback());
        CHECK(msgs.empty());  // control consumed
    }
    CHECK_EQ(vsent.count_pt(201), size_t(1));
    CHECK_EQ(vsent.count_pt(206), size_t(3));

    // Periodic RR fires 1000 ms later on incoming RTP with DLSR = 1.0 s (65536).
    fake_us = 2100000;
    {
        rtc::message_vector msgs = {make_rtp(40001, 99, 180000, 0x2222u, true, {0x41, 0x02})};
        video_rtcp.incoming(msgs, vsent.callback());
    }
    const auto vrrs = vsent.messages_with_pt(201);
    CHECK_EQ(vrrs.size(), size_t(2));
    if (vrrs.size() == 2) {
        const auto *b = reinterpret_cast<const uint8_t *>(vrrs[1]->data());
        uint32_t ext_seq = 0, lsr = 0, dlsr = 0;
        memcpy(&ext_seq, b + 16, 4);
        memcpy(&lsr, b + 24, 4);
        memcpy(&dlsr, b + 28, 4);
        CHECK_EQ(ntohl(ext_seq), 40001u);
        CHECK_EQ(ntohl(lsr), 0xCCDDEEFFu);
        CHECK_EQ(ntohl(dlsr), 65536u);
    }

    // Audio handler (48 kHz): emits periodic and SR RRs with wraparound & rejects video feedback.
    int64_t audio_us = 500000;
    RtcpFeedbackHandler::Config acfg;
    acfg.clock_rate_hz = 48000;
    acfg.local_ssrc = 0x20202020u;
    acfg.enable_video_feedback = false;
    acfg.now_us_fn = [&] { return audio_us; };
    RtcpFeedbackHandler audio_rtcp(std::move(acfg));
    SentCapture asent;

    {
        rtc::message_vector msgs = {make_rtp(65535, 111, 48000, 0x3333u, false, {0xF8, 0xFF})};
        audio_rtcp.incoming(msgs, asent.callback());
        CHECK_EQ(msgs.size(), size_t(1));
    }
    CHECK(!audio_rtcp.requestKeyframe({}, false, asent.callback()));
    CHECK(!audio_rtcp.requestBitrate(64000, asent.callback()));

    audio_us = 1500000;  // +1000 ms -> periodic audio RR with seq wraparound 65535 -> 0
    {
        rtc::message_vector msgs = {make_rtp(0, 111, 96000, 0x3333u, false, {0xF8, 0xFE})};
        audio_rtcp.incoming(msgs, asent.callback());
        CHECK_EQ(msgs.size(), size_t(1));
    }
    const auto arrs = asent.messages_with_pt(201);
    CHECK_EQ(arrs.size(), size_t(1));
    if (arrs.size() == 1) {
        CHECK_EQ(arrs[0]->size(), kRtcpRrPacketBytes);
        const auto *b = reinterpret_cast<const uint8_t *>(arrs[0]->data());
        uint32_t sender = 0, source = 0, ext_seq = 0;
        memcpy(&sender, b + 4, 4);
        memcpy(&source, b + 8, 4);
        memcpy(&ext_seq, b + 16, 4);
        CHECK_EQ(ntohl(sender), 0x20202020u);
        CHECK_EQ(ntohl(source), 0x3333u);
        CHECK_EQ(b[12], uint8_t{0});
        CHECK_EQ(ntohl(ext_seq), 0x00010000u);
    }
}

void test_audio_handoff_resets_rtcp_across_silent_pause() {
    StreamPauseControl pause_control;
    AtomicI64 fake_us{1000000};
    RtcpFeedbackHandler::Config acfg;
    acfg.clock_rate_hz = 48000;
    acfg.local_ssrc = 0x30303030u;
    acfg.enable_video_feedback = false;
    acfg.now_us_fn = [&] { return fake_us.load(std::memory_order_acquire); };
    auto audio_rtcp = std::make_shared<RtcpFeedbackHandler>(std::move(acfg));

    std::vector<AudioIncomingPacket> queued;
    AudioRtpHandoff handoff(pause_control, audio_rtcp, [&](AudioIncomingPacket pkt) {
        queued.push_back(std::move(pkt));
    });
    SentCapture sent;
    const auto recv_thread = std::this_thread::get_id();

    auto drain_on_worker = [&]() -> size_t {
        size_t forwarded_rtp = 0;
        std::vector<AudioIncomingPacket> batch = std::move(queued);
        queued.clear();
        std::thread worker([&] {
            for (auto &pkt : batch) {
                if (auto rtp = handoff.process_packet(pkt)) {
                    CHECK(rtp->type == rtc::Message::Binary);
                    ++forwarded_rtp;
                }
            }
        });
        worker.join();
        return forwarded_rtp;
    };

    // Pre-pause audio RTP + SR: incoming() on receive thread MUST NOT emit RTCP synchronously.
    {
        rtc::message_vector msgs = {
            make_rtp(100, 111, 48000, 0x4444u, false, {0xF8, 0x01}),
            make_rtp(101, 111, 48960, 0x4444u, false, {0xF8, 0x02}),
            make_rtp(102, 111, 49920, 0x4444u, false, {0xF8, 0x03}),
            make_rtcp_sr(0x4444u, 0xAABBCCDDEEFF0011ull),
        };
        handoff.incoming(msgs, sent.callback());
        CHECK(msgs.empty());
    }
    CHECK_EQ(queued.size(), size_t(4));
    CHECK_EQ(sent.count_pt(201), size_t(0));  // zero inline SRTCP sends on doRecv()

    // Worker processes queued audio packets 25 ms later: emits RR off receive thread with DLSR.
    fake_us.store(1025000, std::memory_order_release);
    CHECK_EQ(drain_on_worker(), size_t(3));
    CHECK_EQ(sent.count_pt(201), size_t(1));
    const auto first_threads = sent.thread_snapshot();
    CHECK(!first_threads.empty() && first_threads[0] != recv_thread);
    {
        const auto rrs = sent.messages_with_pt(201);
        CHECK_EQ(rrs.size(), size_t(1));
        if (rrs.size() == 1) {
            const auto *b = reinterpret_cast<const uint8_t *>(rrs[0]->data());
            uint32_t lsr = 0, dlsr = 0;
            memcpy(&lsr, b + 24, 4);
            memcpy(&dlsr, b + 28, 4);
            CHECK_EQ(ntohl(lsr), 0xCCDDEEFFu);
            // 25 ms queue delay -> 0.025 * 65536 = 1638
            CHECK_EQ(ntohl(dlsr), 1638u);
        }
    }

    // Enqueue a pre-pause packet that will still be in the queue across pause/resume.
    fake_us.store(1045000, std::memory_order_release);
    {
        rtc::message_vector msgs = {make_rtp(103, 111, 50880, 0x4444u, false, {0xF8, 0x07})};
        handoff.incoming(msgs, sent.callback());
    }
    CHECK_EQ(queued.size(), size_t(1));

    // Pause and resume with ZERO packets arriving while paused.
    CHECK(pause_control.set_background(true) == StreamPauseControl::Transition::Paused);
    CHECK(pause_control.set_background(false) == StreamPauseControl::Transition::Resumed);

    // Stale pre-pause packet must be dropped by worker without forwarding or polluting RTCP.
    fake_us.store(1500000, std::memory_order_release);
    CHECK_EQ(drain_on_worker(), size_t(0));
    CHECK_EQ(sent.count_pt(201), size_t(1));

    // Post-resume RTP jumps across a 397-packet gap; RTCP must have reset cleanly (0 loss, LSR/DLSR=0).
    fake_us.store(2000000, std::memory_order_release);
    {
        rtc::message_vector msgs = {make_rtp(500, 111, 240000, 0x4444u, false, {0xF8, 0x04})};
        handoff.incoming(msgs, sent.callback());
    }
    CHECK_EQ(drain_on_worker(), size_t(1));
    CHECK_EQ(sent.count_pt(201), size_t(1));

    fake_us.store(3000000, std::memory_order_release);  // +1000 ms -> triggers periodic audio RR #2
    {
        rtc::message_vector msgs = {make_rtp(501, 111, 240960, 0x4444u, false, {0xF8, 0x05})};
        handoff.incoming(msgs, sent.callback());
    }
    CHECK_EQ(sent.count_pt(201), size_t(1));  // still zero inline sends on receive thread
    CHECK_EQ(drain_on_worker(), size_t(1));
    const auto rrs = sent.messages_with_pt(201);
    CHECK_EQ(rrs.size(), size_t(2));
    if (rrs.size() == 2) {
        CHECK_EQ(rrs[1]->size(), kRtcpRrPacketBytes);
        const auto *b = reinterpret_cast<const uint8_t *>(rrs[1]->data());
        uint32_t source = 0, lost_word = 0, ext_seq = 0, lsr = 0, dlsr = 0;
        memcpy(&source, b + 8, 4);
        memcpy(&lost_word, b + 12, 4);
        memcpy(&ext_seq, b + 16, 4);
        memcpy(&lsr, b + 24, 4);
        memcpy(&dlsr, b + 28, 4);
        CHECK_EQ(ntohl(source), 0x4444u);
        CHECK_EQ(ntohl(lost_word), 0u);  // fraction_lost=0 and cumulative_lost=0
        CHECK_EQ(ntohl(ext_seq), 501u);
        CHECK_EQ(ntohl(lsr), 0u);
        CHECK_EQ(ntohl(dlsr), 0u);
    }

    // Packets arriving while paused are dropped on incoming() without queueing or emitting RRs.
    CHECK(pause_control.set_background(true) == StreamPauseControl::Transition::Paused);
    fake_us.store(5000000, std::memory_order_release);
    {
        rtc::message_vector msgs = {make_rtp(600, 111, 300000, 0x4444u, false, {0xF8, 0x06})};
        handoff.incoming(msgs, sent.callback());
    }
    CHECK(queued.empty());
    CHECK_EQ(sent.count_pt(201), size_t(2));
}

void test_rtcp_batch_timestamps_prevent_jitter_inflation_and_dlsr_skew() {
    RtpRecovery::Config rc;
    rc.rtx_to_media = {{100, 99}};
    rc.max_wait = 200ms;
    rc.nack_retry = 50ms;
    rc.max_nacks = 3;
    rc.max_queue_packets = 64;
    rc.max_missing_packets = 64;
    auto recovery = std::make_shared<RtpRecovery>(rc);

    RtcpFeedbackHandler::Config rtcp_cfg;
    rtcp_cfg.clock_rate_hz = 90000;
    rtcp_cfg.local_ssrc = 0x50505050u;
    rtcp_cfg.enable_video_feedback = true;
    auto rtcp = std::make_shared<RtcpFeedbackHandler>(std::move(rtcp_cfg));

    auto gate = std::make_shared<Gate>();
    AtomicI64 fake_us{1000000};
    RtpReceivePipeline::Config config;
    config.recovery = recovery;
    config.rtcp = rtcp;
    config.depacketizer = std::make_shared<BlockingPassHandler>(gate);
    config.max_batch_packets = 64;
    config.now_us_fn = [&] { return fake_us.load(std::memory_order_acquire); };
    RtpReceivePipeline pipeline(std::move(config));
    SentCapture sent;

    auto feed_one = [&](rtc::message_ptr msg, int64_t arrival_us) {
        fake_us.store(arrival_us, std::memory_order_release);
        rtc::message_vector batch;
        batch.push_back(std::move(msg));
        pipeline.incoming(batch, sent.callback());
    };

    // Frame 0 enters depacketizer and blocks worker while a multi-frame batch queues up.
    feed_one(make_rtp(10, 99, 90000, 0x1234u, true, {0x65, 0x0A}), 1000000);
    CHECK(gate->wait_entered());

    // Queue 6 steady 30 fps frames (3000 RTP ticks = 33333 us apart) plus an unmatched RTX SR
    // and a matching media SR, all drained in a single worker batch after a 25 ms queue delay.
    for (int i = 1; i <= 6; ++i) {
        const uint16_t seq = static_cast<uint16_t>(10 + i);
        const uint32_t rtp_ts = 90000u + static_cast<uint32_t>(i) * 3000u;
        const int64_t arrival_us = 1000000 + (static_cast<int64_t>(i) * 1000000) / 30;
        feed_one(make_rtp(seq, 99, rtp_ts, 0x1234u, true, {0x41, static_cast<uint8_t>(seq)}),
                 arrival_us);
    }
    feed_one(make_rtcp_sr(0x9999u, 0xDEADBEEFCAFEBABEull), 1200000);
    feed_one(make_rtcp_sr(0x1234u, 0x1122334455667788ull), 1200000);

    // Advance worker clock by 25 ms before releasing batch to verify DLSR captures queue delay.
    fake_us.store(1225000, std::memory_order_release);
    gate->release();

    CHECK(sent.wait_pt(201, 1));
    CHECK(wait_until([&] { return recovery->stats().packets.load() == uint64_t(7); }));
    const auto rrs = sent.messages_with_pt(201);
    CHECK_EQ(rrs.size(), size_t(1));
    if (rrs.size() == 1) {
        const auto *b = reinterpret_cast<const uint8_t *>(rrs[0]->data());
        uint32_t jitter = 0, lsr = 0, dlsr = 0;
        memcpy(&jitter, b + 20, 4);
        memcpy(&lsr, b + 24, 4);
        memcpy(&dlsr, b + 28, 4);
        // Accurate per-packet arrival timestamps keep jitter near 0 instead of 33+ ms spikes.
        CHECK(ntohl(jitter) <= 2u);
        // Unmatched RTX SR must not overwrite matched media SR LSR.
        CHECK_EQ(ntohl(lsr), 0x33445566u);
        // 25 ms queue delay between SR receive (1200000) and RR send (1225000) -> 1638 ticks.
        CHECK_EQ(ntohl(dlsr), 1638u);
    }
    pipeline.stop();
}

void test_peer_connection_ice_rtt_accessor() {
    rtc::Configuration cfg;
    cfg.disableAutoNegotiation = true;
    rtc::PeerConnection pc(cfg);
    CHECK(!pc.iceRtt().has_value());
    pc.close();
    CHECK(!pc.iceRtt().has_value());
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
    test_rtcp_feedback_handler_video_and_audio();
    test_audio_handoff_resets_rtcp_across_silent_pause();
    test_rtcp_batch_timestamps_prevent_jitter_inflation_and_dlsr_skew();
    test_peer_connection_ice_rtt_accessor();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
