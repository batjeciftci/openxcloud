#include "rtcp_feedback_handler.hpp"

#include <algorithm>
#include <cstring>
#include <exception>
#include <utility>

#include "stream_clock.hpp"
#include "ports/log_port.hpp"

namespace xs {

RtcpFeedbackHandler::RtcpFeedbackHandler(Config config)
    : config_(std::move(config)),
      tracker_(config_.clock_rate_hz, config_.local_ssrc, config_.periodic_rr_interval_us,
               config_.min_rr_interval_us) {}

int64_t RtcpFeedbackHandler::now_us() const {
    return config_.now_us_fn ? config_.now_us_fn() : stream_detail::steady_us();
}

void RtcpFeedbackHandler::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    tracker_.reset();
}

void RtcpFeedbackHandler::media(const rtc::Description::Media &desc) {
    if (!config_.enable_video_feedback) return;
    bool supports_fir = false;
    for (const int pt : desc.payloadTypes()) {
        const rtc::Description::Media::RtpMap *rtp_map = desc.rtpMap(pt);
        if (rtp_map && rtp_map->hasFeedback("ccm fir")) {
            supports_fir = true;
            break;
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    supports_fir_ = supports_fir;
}

rtc::message_ptr RtcpFeedbackHandler::make_rr_message(
    const std::array<uint8_t, kRtcpRrPacketBytes> &bytes) {
    rtc::binary pkt(bytes.size());
    std::memcpy(pkt.data(), bytes.data(), bytes.size());
    return rtc::make_message(std::move(pkt), rtc::Message::Control);
}

rtc::message_ptr RtcpFeedbackHandler::make_remb_message(uint32_t sender_ssrc, uint32_t media_ssrc,
                                                        uint32_t bitrate) {
    auto message = rtc::make_message(rtc::RtcpRemb::SizeWithSSRCs(1), rtc::Message::Control);
    auto *remb = reinterpret_cast<rtc::RtcpRemb *>(message->data());
    remb->preparePacket(sender_ssrc, 1, bitrate);
    remb->setSSRC(0, media_ssrc);
    return message;
}

rtc::message_ptr RtcpFeedbackHandler::make_pli_message(uint32_t sender_ssrc, uint32_t media_ssrc) {
    auto message = rtc::make_message(rtc::RtcpPli::Size(), rtc::Message::Control);
    auto *pli = reinterpret_cast<rtc::RtcpPli *>(message->data());
    pli->header.header.prepareHeader(206, 1, 2);
    pli->header.setPacketSenderSSRC(sender_ssrc);
    pli->header.setMediaSourceSSRC(media_ssrc);
    return message;
}

rtc::message_ptr RtcpFeedbackHandler::make_fir_message(uint32_t sender_ssrc,
                                                       const std::vector<rtc::RtcpFirFci> &fcis) {
    auto message =
        rtc::make_message(rtc::RtcpFir::SizeWithFcis(static_cast<int>(fcis.size())), rtc::Message::Control);
    auto *fir = reinterpret_cast<rtc::RtcpFir *>(message->data());
    fir->preparePacket(sender_ssrc, fcis);
    return message;
}

bool RtcpFeedbackHandler::try_send(const rtc::message_callback &send, rtc::message_ptr message,
                                   const char *what) {
    if (!send || !message) return false;
    try {
        send(std::move(message));
        return true;
    } catch (const std::exception &e) {
        LOGW("rtcp", "%s send failed: %s", what ? what : "RTCP", e.what());
        return false;
    }
}

void RtcpFeedbackHandler::incoming(rtc::message_vector &messages, const rtc::message_callback &send) {
    incoming(messages, send, nullptr, 0, std::nullopt);
}

void RtcpFeedbackHandler::incoming(rtc::message_vector &messages, const rtc::message_callback &send,
                                   const int64_t *arrival_us, size_t arrival_count,
                                   std::optional<int64_t> send_time_us) {
    if (messages.empty()) return;

    rtc::message_vector forward;
    forward.reserve(messages.size());
    std::vector<rtc::message_ptr> outgoing_ctrl;

    const bool have_arrivals = arrival_us != nullptr && arrival_count >= messages.size();
    int64_t base_tx_us = 0;
    if (send_time_us.has_value()) {
        base_tx_us = *send_time_us;
    } else if (have_arrivals && !config_.now_us_fn) {
        base_tx_us = arrival_us[messages.size() - 1];
    } else {
        base_tx_us = now_us();
    }
    int64_t max_pkt_us = base_tx_us;
    bool emitted_rr = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (size_t i = 0; i < messages.size(); ++i) {
            auto &message = messages[i];
            if (!message) continue;
            const int64_t pkt_us = have_arrivals ? arrival_us[i] : base_tx_us;
            if (pkt_us > max_pkt_us) max_pkt_us = pkt_us;
            if (message->type == rtc::Message::Binary) {
                ParsedRtpHeader rtp{};
                if (!parse_rtp_header(reinterpret_cast<const uint8_t *>(message->data()), message->size(),
                                      rtp)) {
                    continue;
                }
                tracker_.on_rtp_packet(rtp.ssrc, rtp.seq, rtp.timestamp, pkt_us);
                forward.push_back(std::move(message));
            } else if (message->type == rtc::Message::Control) {
                ParsedRtcpSr sr{};
                const uint32_t preferred_ssrc = tracker_.has_rtp() ? tracker_.media_ssrc() : 0u;
                if (parse_rtcp_sr(reinterpret_cast<const uint8_t *>(message->data()), message->size(), sr,
                                  preferred_ssrc)) {
                    const int64_t rr_tx_us = std::max(base_tx_us, pkt_us);
                    if (tracker_.on_rtcp_sr(sr, pkt_us) && tracker_.should_send_sr_rr(rr_tx_us)) {
                        outgoing_ctrl.push_back(make_rr_message(tracker_.build_rr_packet(rr_tx_us)));
                        emitted_rr = true;
                        if (config_.enable_video_feedback) {
                            const uint32_t bitrate = requested_bitrate_.load(std::memory_order_acquire);
                            if (bitrate > 0 && tracker_.media_ssrc() != 0) {
                                outgoing_ctrl.push_back(
                                    make_remb_message(config_.local_ssrc, tracker_.media_ssrc(), bitrate));
                            }
                        }
                    }
                }
            }
        }
        const int64_t periodic_tx_us = std::max(base_tx_us, max_pkt_us);
        if (!emitted_rr && tracker_.should_send_periodic_rr(periodic_tx_us)) {
            outgoing_ctrl.push_back(make_rr_message(tracker_.build_rr_packet(periodic_tx_us)));
        }
    }

    messages.swap(forward);
    for (auto &ctrl : outgoing_ctrl) {
        (void)try_send(send, std::move(ctrl), "RTCP RR/REMB");
    }
}

bool RtcpFeedbackHandler::requestKeyframe(const std::vector<rtc::SSRC> &targetSSRCs, bool retransmit,
                                          const rtc::message_callback &send) {
    if (!config_.enable_video_feedback || !send) return false;
    rtc::message_ptr pkt;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const uint32_t media_ssrc = tracker_.media_ssrc();
        if (supports_fir_) {
            std::vector<rtc::RtcpFirFci> fcis;
            if (!targetSSRCs.empty()) {
                for (rtc::SSRC ssrc : targetSSRCs) {
                    const rtc::SSRC target = ssrc != 0 ? ssrc : media_ssrc;
                    if (target == 0) continue;
                    if (!retransmit) ++fir_seq_nums_[target];
                    rtc::RtcpFirFci fci{};
                    fci.preparePacket(target, static_cast<uint8_t>(fir_seq_nums_[target] & 0xFFu));
                    fcis.push_back(fci);
                }
            } else if (media_ssrc != 0) {
                if (!retransmit) ++fir_seq_nums_[media_ssrc];
                rtc::RtcpFirFci fci{};
                fci.preparePacket(media_ssrc, static_cast<uint8_t>(fir_seq_nums_[media_ssrc] & 0xFFu));
                fcis.push_back(fci);
            }
            if (fcis.empty()) return false;
            pkt = make_fir_message(config_.local_ssrc, fcis);
        } else {
            const uint32_t target =
                (!targetSSRCs.empty() && targetSSRCs[0] != 0) ? targetSSRCs[0] : media_ssrc;
            if (target == 0) return false;
            pkt = make_pli_message(config_.local_ssrc, target);
        }
    }
    return try_send(send, std::move(pkt), "RTCP PLI/FIR");
}

bool RtcpFeedbackHandler::requestBitrate(unsigned int bitrate, const rtc::message_callback &send) {
    if (!config_.enable_video_feedback || !send) return false;
    requested_bitrate_.store(static_cast<uint32_t>(bitrate), std::memory_order_release);
    uint32_t media_ssrc = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        media_ssrc = tracker_.media_ssrc();
    }
    if (media_ssrc == 0) return false;
    return try_send(send, make_remb_message(config_.local_ssrc, media_ssrc, static_cast<uint32_t>(bitrate)),
                    "RTCP REMB");
}

}  // namespace xs
