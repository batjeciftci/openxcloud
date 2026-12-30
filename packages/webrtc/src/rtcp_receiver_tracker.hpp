// Pure C++17 RFC 3550 receiver statistics and RTCP Receiver Report (PT=201) serializer.
// Host-testable with zero libdatachannel, OS, thread, or atomic dependencies.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace xs {

inline constexpr size_t kRtcpRrPacketBytes = 32;
inline constexpr uint8_t kRtcpPtSr = 200;
inline constexpr uint8_t kRtcpPtRr = 201;
inline constexpr uint32_t kDefaultRtcpLocalSsrc = 1u;
inline constexpr int64_t kDefaultPeriodicRrIntervalUs = 1000000;  // 1000 ms
inline constexpr int64_t kDefaultMinRrIntervalUs = 50000;         // 50 ms flood guard

struct ParsedRtpHeader {
    uint8_t payload_type = 0;
    uint16_t seq = 0;
    uint32_t timestamp = 0;
    uint32_t ssrc = 0;
};

struct ParsedRtcpSr {
    uint32_t sender_ssrc = 0;
    uint64_t ntp_timestamp = 0;
    uint32_t rtp_timestamp = 0;
    uint32_t packet_count = 0;
    uint32_t octet_count = 0;
};

struct RtcpReportBlockData {
    uint32_t source_ssrc = 0;
    uint8_t fraction_lost = 0;
    int32_t cumulative_lost = 0;  // RFC 3550 signed 24-bit [-8388608, +8388607]
    uint32_t extended_highest_seq = 0;
    uint32_t jitter = 0;
    uint32_t lsr = 0;
    uint32_t dlsr = 0;
};

// Parses a Version-2 RTP header (rejecting RTCP-range payload types 64..95 and truncated CSRCs).
bool parse_rtp_header(const uint8_t *data, size_t size, ParsedRtpHeader &out);

// Scans a single or compound RTCP packet for a Version-2 Sender Report (PT=200).
// If preferred_ssrc is non-zero and present in the compound packet, returns that SR; otherwise
// returns the first valid SR found.
bool parse_rtcp_sr(const uint8_t *data, size_t size, ParsedRtcpSr &out,
                   uint32_t preferred_ssrc = 0);

// Serializes an exact 32-byte RFC 3550 Section 6.4.2 RTCP Receiver Report (PT=201, RC=1, length=7).
std::array<uint8_t, kRtcpRrPacketBytes> build_rtcp_rr_packet(uint32_t sender_ssrc,
                                                             const RtcpReportBlockData &block);

// RFC 3550 receiver tracker for a single RTP media track (e.g., 90000 Hz video or 48000 Hz audio).
// Single-threaded or externally synchronized; uses zero atomics (safe on Tizen 5.5 WASM).
class RtcpReceiverTracker {
public:
    static constexpr uint32_t kRtpSeqMod = 1u << 16;
    static constexpr uint16_t kMaxDropout = 3000;
    static constexpr uint16_t kMaxMisorder = 100;
    static constexpr int32_t kMinCumulativeLost = -0x800000;
    static constexpr int32_t kMaxCumulativeLost = 0x7FFFFF;

    explicit RtcpReceiverTracker(uint32_t clock_rate_hz = 90000,
                                 uint32_t local_ssrc = kDefaultRtcpLocalSsrc,
                                 int64_t periodic_rr_interval_us = kDefaultPeriodicRrIntervalUs,
                                 int64_t min_rr_interval_us = kDefaultMinRrIntervalUs);

    void reset();

    // Records an incoming primary RTP packet (arrival_us is monotonic microseconds).
    void on_rtp_packet(uint32_t ssrc, uint16_t seq, uint32_t rtp_ts, int64_t arrival_us);

    // Records an incoming RTCP Sender Report (matching media SSRC or first SR). Returns true if
    // the SR was accepted and updated LSR/timestamp state.
    bool on_rtcp_sr(const ParsedRtcpSr &sr, int64_t arrival_us);

    // Rate-limiting gates for SR-triggered and periodic RRs.
    bool should_send_sr_rr(int64_t now_us) const;
    bool should_send_periodic_rr(int64_t now_us) const;

    // Builds the RFC 3550 report block and advances interval loss baselines + last RR timestamp.
    RtcpReportBlockData build_report_block(int64_t now_us);

    // Convenience: builds the report block and serializes the 32-byte RFC 3550 RR wire packet.
    std::array<uint8_t, kRtcpRrPacketBytes> build_rr_packet(int64_t now_us);

    bool has_rtp() const { return has_rtp_; }
    bool has_sr() const { return has_sr_; }
    uint32_t media_ssrc() const { return media_ssrc_; }
    uint32_t local_ssrc() const { return local_ssrc_; }
    uint32_t clock_rate_hz() const { return clock_rate_hz_; }
    uint32_t received_packets() const { return received_; }
    uint32_t extended_highest_seq() const { return cycles_ + static_cast<uint32_t>(max_seq_); }
    uint32_t jitter() const { return jitter_ > 0.0 ? static_cast<uint32_t>(jitter_) : 0u; }
    uint32_t last_sr_lsr() const { return lsr_; }

private:
    void init_seq(uint16_t seq);
    uint32_t arrival_to_rtp_ticks(int64_t arrival_us) const;
    uint32_t compute_dlsr(int64_t now_us) const;

    uint32_t clock_rate_hz_ = 90000;
    uint32_t local_ssrc_ = kDefaultRtcpLocalSsrc;
    int64_t periodic_rr_interval_us_ = kDefaultPeriodicRrIntervalUs;
    int64_t min_rr_interval_us_ = kDefaultMinRrIntervalUs;

    bool has_rtp_ = false;
    uint32_t media_ssrc_ = 0;
    uint32_t base_seq_ = 0;
    uint16_t max_seq_ = 0;
    uint32_t cycles_ = 0;
    uint32_t bad_seq_ = kRtpSeqMod + 1u;
    uint32_t received_ = 0;
    uint32_t expected_prior_ = 0;
    uint32_t received_prior_ = 0;

    bool have_transit_ = false;
    uint32_t last_transit_ = 0;
    double jitter_ = 0.0;

    bool has_sr_ = false;
    bool sr_matched_media_ = false;
    uint32_t sr_ssrc_ = 0;
    uint32_t lsr_ = 0;
    int64_t last_sr_rx_us_ = 0;

    int64_t first_rtp_rx_us_ = 0;
    bool has_sent_rr_ = false;
    int64_t last_rr_tx_us_ = 0;
};

}  // namespace xs
