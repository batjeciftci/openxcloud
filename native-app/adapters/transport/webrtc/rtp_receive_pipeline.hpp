// Offloads incoming RTP/RTCP from the libdatachannel receive thread into a bounded,
// pause-aware worker. The receive callback timestamps and enqueues raw packets; ordering,
// RTX/NACK/PLI recovery, RTCP RR/REMB and depacketization run on the worker in chain order.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include <rtc/rtc.hpp>

#include "adapters/transport/webrtc/rtp_recovery.hpp"

namespace xs {

class RtpReceivePipeline final : public rtc::MediaHandler {
public:
    struct Config {
        std::shared_ptr<RtpRecovery> recovery;              // optional
        std::shared_ptr<rtc::RtcpReceivingSession> rtcp;     // optional
        std::shared_ptr<rtc::MediaHandler> depacketizer;    // required for frame output
        // Recreates the depacketizer after pause so partial pre-pause access units are dropped.
        // Optional; without it the existing depacketizer instance is retained.
        std::function<std::shared_ptr<rtc::MediaHandler>()> make_depacketizer;
        std::function<void(rtc::binary, rtc::FrameInfo)> on_frame;
        size_t max_queued_packets = 512;
        size_t max_queued_bytes = 2u * 1024u * 1024u;
        size_t max_batch_packets = 64;
        bool start_paused = false;
        // Receive-thread timestamp hook (steady-clock milliseconds) for deterministic tests.
        std::function<int64_t()> now_ms_fn;
    };

    explicit RtpReceivePipeline(Config config);
    ~RtpReceivePipeline() override;

    RtpReceivePipeline(const RtpReceivePipeline &) = delete;
    RtpReceivePipeline &operator=(const RtpReceivePipeline &) = delete;

    void incoming(rtc::message_vector &messages, const rtc::message_callback &send) override;
    void media(const rtc::Description::Media &desc) override;
    bool requestKeyframe(const std::vector<rtc::SSRC> &targetSSRCs, bool retransmit,
                         const rtc::message_callback &send) override;
    bool requestBitrate(unsigned int bitrate, const rtc::message_callback &send) override;

    // Pause/background: drop queued and incoming raw packets, reset recovery ordering and mark
    // the depacketizer for reset before the next resumed batch. Does not wait for the worker.
    void set_paused(bool paused, int64_t now_ms);
    bool paused() const { return paused_.load(std::memory_order_acquire); }
    bool stopping() const { return stopping_.load(std::memory_order_acquire); }
    void stop();

    uint64_t dropped_packets() const { return dropped_packets_.load(std::memory_order_relaxed); }
    uint64_t dropped_bytes() const { return dropped_bytes_.load(std::memory_order_relaxed); }
    uint64_t processed_packets() const { return processed_packets_.load(std::memory_order_relaxed); }
    uint64_t resets() const { return resets_.load(std::memory_order_relaxed); }

private:
    struct OutFrame {
        rtc::binary data;
        rtc::FrameInfo info;
    };
    struct QueuedPacket {
        rtc::message_ptr message;
        int64_t arrival_ms = 0;
    };

    void worker_loop();
    void process_messages_locked(rtc::message_vector &messages, const rtc::message_callback &send,
                                 const std::vector<int64_t> &arrival_ms,
                                 std::vector<OutFrame> &frames);
    void reset_depacketizer_locked();

    Config config_;
    std::thread thread_;

    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<QueuedPacket> pending_;
    size_t pending_bytes_ = 0;
    rtc::message_callback send_;
    bool reset_pending_ = false;
    mutable std::atomic<bool> paused_{false};
    std::atomic<bool> stopping_{false};
    std::atomic<uint64_t> epoch_{0};

    std::mutex pause_mutex_;
    std::mutex chain_mutex_;
    std::optional<rtc::Description::Media> desc_;
    std::shared_ptr<rtc::MediaHandler> depacketizer_;

    std::atomic<uint64_t> dropped_packets_{0};
    std::atomic<uint64_t> dropped_bytes_{0};
    std::atomic<uint64_t> processed_packets_{0};
    std::atomic<uint64_t> resets_{0};
};

}  // namespace xs
