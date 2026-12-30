#include "rtcp_receiver_tracker.hpp"

#include <algorithm>

namespace xs {

namespace {

uint16_t read_be16(const uint8_t *p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

uint32_t read_be32(const uint8_t *p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint64_t read_be64(const uint8_t *p) {
    return (static_cast<uint64_t>(read_be32(p)) << 32) | static_cast<uint64_t>(read_be32(p + 4));
}

void write_be16(uint8_t *p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

void write_be32(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[3] = static_cast<uint8_t>(v & 0xFFu);
}

}  // namespace

bool parse_rtp_header(const uint8_t *data, size_t size, ParsedRtpHeader &out) {
    if (!data || size < 12) return false;
    const uint8_t version = static_cast<uint8_t>(data[0] >> 6);
    if (version != 2) return false;
    const uint8_t csrc_count = static_cast<uint8_t>(data[0] & 0x0Fu);
    const size_t min_header = 12u + static_cast<size_t>(csrc_count) * 4u;
    if (size < min_header) return false;
    const uint8_t pt = static_cast<uint8_t>(data[1] & 0x7Fu);
    // RFC 5761 Section 4: payload types 64..95 are reserved for RTCP when muxed with RTP.
    if (pt >= 64 && pt <= 95) return false;
    out.payload_type = pt;
    out.seq = read_be16(data + 2);
    out.timestamp = read_be32(data + 4);
    out.ssrc = read_be32(data + 8);
    return true;
}

bool parse_rtcp_sr(const uint8_t *data, size_t size, ParsedRtcpSr &out, uint32_t preferred_ssrc) {
    if (!data || size < 4) return false;
    size_t offset = 0;
    bool found_any = false;
    ParsedRtcpSr first_sr{};
    while (offset + 4 <= size) {
        const uint8_t version = static_cast<uint8_t>(data[offset] >> 6);
        if (version != 2) break;
        const uint8_t pt = data[offset + 1];
        const uint16_t words = read_be16(data + offset + 2);
        const size_t pkt_bytes = (static_cast<size_t>(words) + 1u) * 4u;
        if (pkt_bytes < 4 || pkt_bytes > size - offset) break;
        if (pt == kRtcpPtSr && pkt_bytes >= 28) {
            ParsedRtcpSr sr{};
            sr.sender_ssrc = read_be32(data + offset + 4);
            sr.ntp_timestamp = read_be64(data + offset + 8);
            sr.rtp_timestamp = read_be32(data + offset + 16);
            sr.packet_count = read_be32(data + offset + 20);
            sr.octet_count = read_be32(data + offset + 24);
            if (preferred_ssrc != 0 && sr.sender_ssrc == preferred_ssrc) {
                out = sr;
                return true;
            }
            if (!found_any) {
                first_sr = sr;
                found_any = true;
            }
        }
        offset += pkt_bytes;
    }
    if (found_any) {
        out = first_sr;
        return true;
    }
    return false;
}

std::array<uint8_t, kRtcpRrPacketBytes> build_rtcp_rr_packet(uint32_t sender_ssrc,
                                                             const RtcpReportBlockData &block) {
    std::array<uint8_t, kRtcpRrPacketBytes> pkt{};
    // RFC 3550 Section 6.4.2: V=2, P=0, RC=1, PT=201, length=7 (8 32-bit words = 32 bytes).
    pkt[0] = 0x81u;
    pkt[1] = kRtcpPtRr;
    write_be16(pkt.data() + 2, 7u);
    write_be32(pkt.data() + 4, sender_ssrc);

    const int32_t clamped_lost =
        std::clamp<int32_t>(block.cumulative_lost, RtcpReceiverTracker::kMinCumulativeLost,
                            RtcpReceiverTracker::kMaxCumulativeLost);
    const uint32_t lost_word =
        (static_cast<uint32_t>(block.fraction_lost) << 24) | (static_cast<uint32_t>(clamped_lost) & 0x00FFFFFFu);

    write_be32(pkt.data() + 8, block.source_ssrc);
    write_be32(pkt.data() + 12, lost_word);
    write_be32(pkt.data() + 16, block.extended_highest_seq);
    write_be32(pkt.data() + 20, block.jitter);
    write_be32(pkt.data() + 24, block.lsr);
    write_be32(pkt.data() + 28, block.dlsr);
    return pkt;
}

RtcpReceiverTracker::RtcpReceiverTracker(uint32_t clock_rate_hz, uint32_t local_ssrc,
                                         int64_t periodic_rr_interval_us, int64_t min_rr_interval_us)
    : clock_rate_hz_(clock_rate_hz),
      local_ssrc_(local_ssrc),
      periodic_rr_interval_us_(periodic_rr_interval_us > 0 ? periodic_rr_interval_us
                                                           : kDefaultPeriodicRrIntervalUs),
      min_rr_interval_us_(min_rr_interval_us >= 0 ? min_rr_interval_us : 0) {
    reset();
}

void RtcpReceiverTracker::reset() {
    has_rtp_ = false;
    media_ssrc_ = 0;
    base_seq_ = 0;
    max_seq_ = 0;
    cycles_ = 0;
    bad_seq_ = kRtpSeqMod + 1u;
    received_ = 0;
    expected_prior_ = 0;
    received_prior_ = 0;
    have_transit_ = false;
    last_transit_ = 0;
    jitter_ = 0.0;
    has_sr_ = false;
    sr_matched_media_ = false;
    sr_ssrc_ = 0;
    lsr_ = 0;
    last_sr_rx_us_ = 0;
    first_rtp_rx_us_ = 0;
    has_sent_rr_ = false;
    last_rr_tx_us_ = 0;
}

void RtcpReceiverTracker::init_seq(uint16_t seq) {
    base_seq_ = seq;
    max_seq_ = seq;
    bad_seq_ = kRtpSeqMod + 1u;
    cycles_ = 0;
    received_ = 0;
    expected_prior_ = 0;
    received_prior_ = 0;
}

uint32_t RtcpReceiverTracker::arrival_to_rtp_ticks(int64_t arrival_us) const {
    if (clock_rate_hz_ == 0) return 0;
    const int64_t sec = arrival_us / 1000000;
    const int64_t rem_us = arrival_us % 1000000;
    const int64_t ticks = sec * static_cast<int64_t>(clock_rate_hz_) +
                          (rem_us * static_cast<int64_t>(clock_rate_hz_)) / 1000000;
    return static_cast<uint32_t>(ticks);
}

uint32_t RtcpReceiverTracker::compute_dlsr(int64_t now_us) const {
    if (!has_sr_ || now_us <= last_sr_rx_us_) return 0;
    const uint64_t elapsed_us = static_cast<uint64_t>(now_us - last_sr_rx_us_);
    const uint64_t sec = elapsed_us / 1000000ull;
    if (sec >= 0x10000ull) return 0xFFFFFFFFu;
    const uint64_t rem_us = elapsed_us % 1000000ull;
    const uint64_t dlsr = sec * 65536ull + (rem_us * 65536ull) / 1000000ull;
    return dlsr > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<uint32_t>(dlsr);
}

void RtcpReceiverTracker::on_rtp_packet(uint32_t ssrc, uint16_t seq, uint32_t rtp_ts, int64_t arrival_us) {
    if (!has_rtp_) {
        has_rtp_ = true;
        media_ssrc_ = ssrc;
        init_seq(seq);
        received_ = 1;
        first_rtp_rx_us_ = arrival_us;
        last_transit_ = arrival_to_rtp_ticks(arrival_us) - rtp_ts;
        have_transit_ = true;
        jitter_ = 0.0;
        if (has_sr_) {
            if (sr_ssrc_ == media_ssrc_) {
                sr_matched_media_ = true;
            } else {
                has_sr_ = false;
                sr_matched_media_ = false;
                sr_ssrc_ = 0;
                lsr_ = 0;
                last_sr_rx_us_ = 0;
            }
        }
        return;
    }

    if (ssrc != media_ssrc_) return;

    // RFC 3550 Appendix A.1 sequence number tracking.
    const uint16_t udelta = static_cast<uint16_t>(seq - max_seq_);
    if (udelta < kMaxDropout) {
        if (seq < max_seq_) cycles_ += kRtpSeqMod;
        max_seq_ = seq;
    } else if (udelta <= static_cast<uint16_t>(kRtpSeqMod - kMaxMisorder)) {
        if (static_cast<uint32_t>(seq) == bad_seq_) {
            init_seq(seq);
            have_transit_ = false;
            jitter_ = 0.0;
        } else {
            bad_seq_ = (static_cast<uint32_t>(seq) + 1u) & (kRtpSeqMod - 1u);
            return;
        }
    }
    ++received_;

    // RFC 3550 Appendix A.8 interarrival jitter estimation.
    const uint32_t transit = arrival_to_rtp_ticks(arrival_us) - rtp_ts;
    if (!have_transit_) {
        last_transit_ = transit;
        have_transit_ = true;
    } else {
        const int32_t d = static_cast<int32_t>(transit - last_transit_);
        last_transit_ = transit;
        const double abs_d = d < 0 ? -static_cast<double>(d) : static_cast<double>(d);
        jitter_ += (abs_d - jitter_) / 16.0;
    }
}

bool RtcpReceiverTracker::on_rtcp_sr(const ParsedRtcpSr &sr, int64_t arrival_us) {
    if (has_rtp_) {
        if (sr.sender_ssrc != media_ssrc_) return false;
        sr_matched_media_ = true;
    } else if (has_sr_) {
        if (sr.sender_ssrc != sr_ssrc_) return false;
    }
    has_sr_ = true;
    sr_ssrc_ = sr.sender_ssrc;
    // RFC 3550 Section 6.4.1: middle 32 bits of 64-bit NTP timestamp.
    lsr_ = static_cast<uint32_t>((sr.ntp_timestamp >> 16) & 0xFFFFFFFFull);
    last_sr_rx_us_ = arrival_us;
    return true;
}

bool RtcpReceiverTracker::should_send_sr_rr(int64_t now_us) const {
    if (!has_rtp_) return false;
    if (!has_sent_rr_) return true;
    if (now_us < last_rr_tx_us_) return false;
    return (now_us - last_rr_tx_us_) >= min_rr_interval_us_;
}

bool RtcpReceiverTracker::should_send_periodic_rr(int64_t now_us) const {
    if (!has_rtp_) return false;
    const int64_t ref_us = has_sent_rr_ ? last_rr_tx_us_ : first_rtp_rx_us_;
    if (now_us < ref_us) return false;
    return (now_us - ref_us) >= periodic_rr_interval_us_;
}

RtcpReportBlockData RtcpReceiverTracker::build_report_block(int64_t now_us) {
    RtcpReportBlockData out;
    if (!has_rtp_) return out;

    const uint32_t extended_max = cycles_ + static_cast<uint32_t>(max_seq_);
    const uint32_t expected = extended_max - base_seq_ + 1u;
    const int64_t lost_signed = static_cast<int64_t>(expected) - static_cast<int64_t>(received_);
    const int32_t cumulative_lost =
        static_cast<int32_t>(std::clamp<int64_t>(lost_signed, kMinCumulativeLost, kMaxCumulativeLost));

    const uint32_t expected_interval = expected - expected_prior_;
    expected_prior_ = expected;
    const uint32_t received_interval = received_ - received_prior_;
    received_prior_ = received_;
    const int64_t lost_interval =
        static_cast<int64_t>(expected_interval) - static_cast<int64_t>(received_interval);

    uint8_t fraction_lost = 0;
    if (expected_interval > 0 && lost_interval > 0) {
        const uint64_t frac = (static_cast<uint64_t>(lost_interval) << 8) / expected_interval;
        fraction_lost = static_cast<uint8_t>(std::min<uint64_t>(frac, 255u));
    }

    out.source_ssrc = media_ssrc_;
    out.fraction_lost = fraction_lost;
    out.cumulative_lost = cumulative_lost;
    out.extended_highest_seq = extended_max;
    out.jitter = jitter();
    out.lsr = has_sr_ ? lsr_ : 0u;
    out.dlsr = compute_dlsr(now_us);

    has_sent_rr_ = true;
    last_rr_tx_us_ = now_us;
    return out;
}

std::array<uint8_t, kRtcpRrPacketBytes> RtcpReceiverTracker::build_rr_packet(int64_t now_us) {
    const RtcpReportBlockData block = build_report_block(now_us);
    return build_rtcp_rr_packet(local_ssrc_, block);
}

}  // namespace xs
