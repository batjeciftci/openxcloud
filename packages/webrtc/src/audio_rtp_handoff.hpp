// Receive-thread endpoint for audio RTP/RTCP: strictly pause-gates, stamps receive-thread
// arrival time, and enqueues raw audio RTP and RTCP packets for the dedicated audio media
// worker without ever sending SRTCP or taking send locks on DtlsTransport::doRecv().
// Worker-side process_packet() tracks StreamPauseControl's 32-bit pause generation so RTCP
// resets reliably even when zero packets arrive while paused, drives RFC 3550 audio Receiver
// Reports off the DTLS receive thread, and returns primary audio RTP for Opus depacketization.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

#include <rtc/rtc.hpp>

#include "rtcp_feedback_handler.hpp"
#include "stream_clock.hpp"
#include "stream_pause_control.hpp"
#include "application/media_policy.hpp"

namespace xs {

struct AudioIncomingPacket {
    rtc::message_ptr message;
    rtc::message_callback send;
    int64_t arrival_us = 0;
    uint32_t pause_gen = 0;
    size_t size() const { return message ? message->size() : 0; }
};

class AudioRtpHandoff final : public rtc::MediaHandler {
public:
    using Callback = std::function<void(AudioIncomingPacket)>;

    AudioRtpHandoff(const StreamPauseControl &control, std::shared_ptr<RtcpFeedbackHandler> rtcp,
                    Callback on_packet)
        : control_(control),
          rtcp_(std::move(rtcp)),
          observed_pause_gen_(control.pause_generation()),
          on_packet_(std::move(on_packet)) {}

    void media(const rtc::Description::Media &desc) override {
        if (rtcp_) rtcp_->media(desc);
    }

    // Runs on DtlsTransport::doRecv() under mRecvMutex + mTracksMutex: never calls rtcp_ or send.
    void incoming(rtc::message_vector &messages, const rtc::message_callback &send) override {
        if (!application::media_pipeline_allowed(control_.paused())) {
            messages.clear();
            return;
        }
        const uint32_t gen = control_.pause_generation();
        const int64_t arrival_us = rtcp_ ? rtcp_->now_us() : stream_detail::steady_us();
        for (auto &message : messages) {
            if (!message) continue;
            if (message->type != rtc::Message::Binary && message->type != rtc::Message::Control)
                continue;
            if (on_packet_) {
                on_packet_(AudioIncomingPacket{std::move(message), send, arrival_us, gen});
            }
        }
        messages.clear();
    }

    // Runs on the dedicated audio media worker (never DtlsTransport::doRecv()): resets RTCP
    // across silent pauses, emits RFC 3550 audio RRs off-thread, and returns Binary RTP to decode.
    rtc::message_ptr process_packet(AudioIncomingPacket &packet) {
        if (!packet.message) return nullptr;
        if (!application::media_pipeline_allowed(control_.paused())) {
            const uint32_t gen = control_.pause_generation();
            if (rtcp_ && observed_pause_gen_.exchange(gen, std::memory_order_acq_rel) != gen) {
                rtcp_->reset();
            }
            return nullptr;
        }
        const uint32_t current_gen = control_.pause_generation();
        if (rtcp_ &&
            observed_pause_gen_.exchange(current_gen, std::memory_order_acq_rel) != current_gen) {
            rtcp_->reset();
        }
        if (packet.pause_gen != current_gen) return nullptr;
        if (!rtcp_) {
            return packet.message->type == rtc::Message::Binary ? std::move(packet.message)
                                                                : nullptr;
        }
        rtc::message_vector messages;
        messages.push_back(std::move(packet.message));
        const int64_t arrival_us = packet.arrival_us;
        const int64_t send_us = rtcp_->now_us();
        rtcp_->incoming(messages, packet.send, &arrival_us, 1, send_us);
        if (messages.empty()) return nullptr;
        rtc::message_ptr out = std::move(messages[0]);
        return (out && out->type == rtc::Message::Binary) ? std::move(out) : nullptr;
    }

private:
    const StreamPauseControl &control_;
    std::shared_ptr<RtcpFeedbackHandler> rtcp_;
    std::atomic<uint32_t> observed_pause_gen_{0};
    Callback on_packet_;
};

}  // namespace xs
