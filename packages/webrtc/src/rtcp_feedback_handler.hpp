// RFC 3550 RTCP feedback handler for both video (90 kHz + PLI/FIR/REMB) and audio (48 kHz) tracks.
// Replaces vendored libdatachannel RtcpReceivingSession with accurate sequence wraparound,
// loss, interarrival jitter, SR LSR/DLSR tracking, and periodic + SR-triggered RR emission.
// Uses zero 64-bit atomics (Tizen 5.5 WASM safe).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include <rtc/rtc.hpp>

#include "rtcp_receiver_tracker.hpp"

namespace xs {

class RtcpFeedbackHandler final : public rtc::MediaHandler {
public:
    struct Config {
        uint32_t clock_rate_hz = 90000;
        uint32_t local_ssrc = kDefaultRtcpLocalSsrc;
        int64_t periodic_rr_interval_us = kDefaultPeriodicRrIntervalUs;
        int64_t min_rr_interval_us = kDefaultMinRrIntervalUs;
        bool enable_video_feedback = false;
        std::function<int64_t()> now_us_fn;  // optional deterministic steady-clock hook for tests
    };

    explicit RtcpFeedbackHandler(Config config);

    void media(const rtc::Description::Media &desc) override;
    void incoming(rtc::message_vector &messages, const rtc::message_callback &send) override;
    // Same as incoming() with per-message receive-thread steady-clock timestamps (microseconds)
    // to prevent batch-drain jitter inflation and post-queue DLSR skew.
    void incoming(rtc::message_vector &messages, const rtc::message_callback &send,
                  const int64_t *arrival_us, size_t arrival_count,
                  std::optional<int64_t> send_time_us = std::nullopt);
    bool requestKeyframe(const std::vector<rtc::SSRC> &targetSSRCs, bool retransmit,
                         const rtc::message_callback &send) override;
    bool requestBitrate(unsigned int bitrate, const rtc::message_callback &send) override;

    // Resets sequence/jitter/SR baselines (e.g., on pause/background) so resume starts cleanly.
    void reset();
    int64_t now_us() const;

private:
    static rtc::message_ptr make_rr_message(const std::array<uint8_t, kRtcpRrPacketBytes> &bytes);
    static rtc::message_ptr make_remb_message(uint32_t sender_ssrc, uint32_t media_ssrc,
                                              uint32_t bitrate);
    static rtc::message_ptr make_pli_message(uint32_t sender_ssrc, uint32_t media_ssrc);
    static rtc::message_ptr make_fir_message(uint32_t sender_ssrc,
                                             const std::vector<rtc::RtcpFirFci> &fcis);
    static bool try_send(const rtc::message_callback &send, rtc::message_ptr message,
                         const char *what);

    Config config_;
    mutable std::mutex mutex_;
    RtcpReceiverTracker tracker_;
    bool supports_fir_ = false;
    std::unordered_map<rtc::SSRC, uint32_t> fir_seq_nums_;
    std::atomic<uint32_t> requested_bitrate_{0};
};

}  // namespace xs
