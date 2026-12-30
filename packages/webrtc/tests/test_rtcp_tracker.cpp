// Deterministic host tests for pure C++17 RFC 3550 RtcpReceiverTracker and RR wire serialization:
//  - First-packet base_seq init (zero bogus initial loss at seq=40000)
//  - 16-bit sequence wraparound (65535 -> 0, cycles=1, extended highest 0x00010000)
//  - Interval fraction_lost, cumulative_lost (positive, negative duplicates, 24-bit clamping)
//  - Interarrival jitter at 90 kHz (video) and 48 kHz (audio)
//  - Single & compound RTCP SR parsing, SSRC preference, LSR (middle 32 NTP bits) and DLSR math
//  - Exact 32-byte RFC 3550 Section 6.4.2 RR wire serialization and periodic/SR rate limiting
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "rtcp_receiver_tracker.hpp"

using namespace xs;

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
            std::fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                               \
    } while (0)

uint16_t read_be16(const uint8_t *p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

uint32_t read_be32(const uint8_t *p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

void append_be16(std::vector<uint8_t> &out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void append_be32(std::vector<uint8_t> &out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void append_be64(std::vector<uint8_t> &out, uint64_t v) {
    append_be32(out, static_cast<uint32_t>(v >> 32));
    append_be32(out, static_cast<uint32_t>(v & 0xFFFFFFFFu));
}

std::vector<uint8_t> make_sr_bytes(uint32_t ssrc, uint64_t ntp, uint32_t rtp_ts, uint32_t pkt_cnt,
                                   uint32_t oct_cnt) {
    std::vector<uint8_t> out;
    out.reserve(28);
    out.push_back(0x80u);  // V=2, P=0, RC=0
    out.push_back(200u);   // PT=SR
    append_be16(out, 6u);  // length = 6 words -> 28 bytes
    append_be32(out, ssrc);
    append_be64(out, ntp);
    append_be32(out, rtp_ts);
    append_be32(out, pkt_cnt);
    append_be32(out, oct_cnt);
    return out;
}

void test_first_packet_high_seq_zero_loss() {
    RtcpReceiverTracker tracker(90000, 0xCAFEBABEu);
    CHECK(!tracker.has_rtp());
    CHECK(!tracker.should_send_sr_rr(1000000));
    CHECK(!tracker.should_send_periodic_rr(1000000));

    // Xbox starts RTP at a random 16-bit sequence number (e.g. 40000). Must report 0 loss.
    tracker.on_rtp_packet(0x11223344u, 40000, 900000, 1000000);
    CHECK(tracker.has_rtp());
    CHECK_EQ(tracker.media_ssrc(), 0x11223344u);
    CHECK_EQ(tracker.received_packets(), 1u);
    CHECK_EQ(tracker.extended_highest_seq(), 40000u);

    const RtcpReportBlockData block = tracker.build_report_block(1000000);
    CHECK_EQ(block.source_ssrc, 0x11223344u);
    CHECK_EQ(block.fraction_lost, uint8_t{0});
    CHECK_EQ(block.cumulative_lost, 0);
    CHECK_EQ(block.extended_highest_seq, 40000u);
    CHECK_EQ(block.jitter, 0u);
    CHECK_EQ(block.lsr, 0u);
    CHECK_EQ(block.dlsr, 0u);
}

void test_sequence_wraparound_and_wire_encoding() {
    RtcpReceiverTracker tracker(90000, 0x01020304u);
    tracker.on_rtp_packet(0xAABBCCDDu, 65534, 1000, 0);
    tracker.on_rtp_packet(0xAABBCCDDu, 65535, 2800, 20000);
    tracker.on_rtp_packet(0xAABBCCDDu, 0, 4600, 40000);

    CHECK_EQ(tracker.received_packets(), 3u);
    CHECK_EQ(tracker.extended_highest_seq(), 0x00010000u);

    const auto pkt = tracker.build_rr_packet(40000);
    CHECK_EQ(pkt.size(), kRtcpRrPacketBytes);
    CHECK_EQ(pkt[0], uint8_t{0x81});  // V=2, P=0, RC=1
    CHECK_EQ(pkt[1], uint8_t{201});   // PT=RR
    CHECK_EQ(read_be16(pkt.data() + 2), uint16_t{7});
    CHECK_EQ(read_be32(pkt.data() + 4), 0x01020304u);
    CHECK_EQ(read_be32(pkt.data() + 8), 0xAABBCCDDu);
    CHECK_EQ(pkt[12], uint8_t{0});  // fraction_lost
    CHECK_EQ(read_be32(pkt.data() + 12) & 0x00FFFFFFu, 0u);  // cumulative_lost = 0
    // Critical RFC 3550 layout: cycles (0x0001) in bytes 16..17, max_seq (0x0000) in bytes 18..19.
    CHECK_EQ(read_be16(pkt.data() + 16), uint16_t{1});
    CHECK_EQ(read_be16(pkt.data() + 18), uint16_t{0});
    CHECK_EQ(read_be32(pkt.data() + 16), 0x00010000u);
    CHECK_EQ(read_be32(pkt.data() + 20), 0u);  // zero jitter on exact 20ms cadence
    CHECK_EQ(read_be32(pkt.data() + 24), 0u);  // LSR=0 before SR
    CHECK_EQ(read_be32(pkt.data() + 28), 0u);  // DLSR=0 before SR

    // Advance past wraparound to seq=1 and verify extended highest = 0x00010001.
    tracker.on_rtp_packet(0xAABBCCDDu, 1, 6400, 60000);
    const RtcpReportBlockData b2 = tracker.build_report_block(60000);
    CHECK_EQ(b2.extended_highest_seq, 0x00010001u);
    CHECK_EQ(b2.fraction_lost, uint8_t{0});
    CHECK_EQ(b2.cumulative_lost, 0);
}

void test_wraparound_late_reorder_and_bad_seq_resync() {
    // Late out-of-order packet 65535 arriving after wraparound to 0 must NOT double-increment cycles.
    RtcpReceiverTracker reorder(90000, 1u);
    reorder.on_rtp_packet(0x1111u, 65534, 1000, 0);
    reorder.on_rtp_packet(0x1111u, 0, 4600, 40000);
    CHECK_EQ(reorder.extended_highest_seq(), 0x00010000u);
    reorder.on_rtp_packet(0x1111u, 65535, 2800, 45000);  // late packet from previous cycle
    CHECK_EQ(reorder.extended_highest_seq(), 0x00010000u);
    CHECK_EQ(reorder.received_packets(), 3u);
    reorder.on_rtp_packet(0x1111u, 1, 6400, 60000);
    CHECK_EQ(reorder.extended_highest_seq(), 0x00010001u);
    CHECK_EQ(reorder.received_packets(), 4u);
    const RtcpReportBlockData rb = reorder.build_report_block(60000);
    CHECK_EQ(rb.extended_highest_seq, 0x00010001u);
    CHECK_EQ(rb.fraction_lost, uint8_t{0});
    CHECK_EQ(rb.cumulative_lost, 0);

    // Two-packet bad_seq resync across a jump larger than kMaxDropout (3000).
    RtcpReceiverTracker resync(90000, 1u);
    resync.on_rtp_packet(0x2222u, 100, 0, 0);
    resync.on_rtp_packet(0x2222u, 101, 1800, 20000);
    resync.on_rtp_packet(0x2222u, 102, 3600, 40000);
    // First rogue jump packet (> kMaxDropout) arms bad_seq without mutating received/max_seq.
    resync.on_rtp_packet(0x2222u, 10000, 900000, 60000);
    CHECK_EQ(resync.extended_highest_seq(), 102u);
    CHECK_EQ(resync.received_packets(), 3u);
    // Second sequential jump packet confirms sender restart and resets base_seq/cycles/jitter.
    resync.on_rtp_packet(0x2222u, 10001, 901800, 80000);
    CHECK_EQ(resync.extended_highest_seq(), 10001u);
    CHECK_EQ(resync.received_packets(), 1u);
    CHECK_EQ(resync.jitter(), 0u);
    resync.on_rtp_packet(0x2222u, 10002, 903600, 100000);
    const RtcpReportBlockData post = resync.build_report_block(100000);
    CHECK_EQ(post.extended_highest_seq, 10002u);
    CHECK_EQ(post.fraction_lost, uint8_t{0});
    CHECK_EQ(post.cumulative_lost, 0);
}

void test_loss_fraction_cumulative_and_negative_clamping() {
    RtcpReceiverTracker tracker(90000, 1u);
    // Interval 1: seq 100..109 with 103 and 107 missing -> 10 expected, 8 received, 2 lost.
    for (uint16_t seq = 100; seq <= 109; ++seq) {
        if (seq == 103 || seq == 107) continue;
        tracker.on_rtp_packet(0x5555u, seq, static_cast<uint32_t>(seq) * 1800u,
                              static_cast<int64_t>(seq - 100) * 20000);
    }
    const RtcpReportBlockData b1 = tracker.build_report_block(200000);
    CHECK_EQ(b1.extended_highest_seq, 109u);
    CHECK_EQ(b1.cumulative_lost, 2);
    // (2 * 256) / 10 = 51.
    CHECK_EQ(b1.fraction_lost, uint8_t{51});

    // Interval 2: clean seq 110..119 -> 10 expected, 10 received -> interval fraction=0, cumulative=2.
    for (uint16_t seq = 110; seq <= 119; ++seq) {
        tracker.on_rtp_packet(0x5555u, seq, static_cast<uint32_t>(seq) * 1800u,
                              static_cast<int64_t>(seq - 100) * 20000);
    }
    const RtcpReportBlockData b2 = tracker.build_report_block(400000);
    CHECK_EQ(b2.fraction_lost, uint8_t{0});
    CHECK_EQ(b2.cumulative_lost, 2);

    // Duplicate packets can make cumulative_lost negative; verify two's-complement 24-bit wire encoding.
    RtcpReceiverTracker dup_tracker(48000, 7u);
    dup_tracker.on_rtp_packet(0x7777u, 500, 0, 0);
    dup_tracker.on_rtp_packet(0x7777u, 500, 0, 1000);
    dup_tracker.on_rtp_packet(0x7777u, 500, 0, 2000);
    const RtcpReportBlockData dup_block = dup_tracker.build_report_block(2000);
    CHECK_EQ(dup_block.fraction_lost, uint8_t{0});
    CHECK_EQ(dup_block.cumulative_lost, -2);
    const auto dup_pkt = build_rtcp_rr_packet(7u, dup_block);
    CHECK_EQ(dup_pkt[12], uint8_t{0});
    CHECK_EQ(read_be32(dup_pkt.data() + 12) & 0x00FFFFFFu, 0x00FFFFFEu);

    // Verify 24-bit saturation on extreme positive and negative cumulative_lost.
    RtcpReportBlockData hi{};
    hi.source_ssrc = 1u;
    hi.fraction_lost = 255u;
    hi.cumulative_lost = 0x1000000;
    const auto hi_pkt = build_rtcp_rr_packet(1u, hi);
    CHECK_EQ(read_be32(hi_pkt.data() + 12), 0xFF7FFFFFu);

    RtcpReportBlockData lo{};
    lo.source_ssrc = 1u;
    lo.fraction_lost = 0u;
    lo.cumulative_lost = -0x1000000;
    const auto lo_pkt = build_rtcp_rr_packet(1u, lo);
    CHECK_EQ(read_be32(lo_pkt.data() + 12), 0x00800000u);
}

void test_interarrival_jitter_video_and_audio() {
    // Video 90000 Hz: 20 ms cadence = 1800 RTP ticks.
    RtcpReceiverTracker video(90000, 1u);
    video.on_rtp_packet(0x100u, 1, 0, 0);
    video.on_rtp_packet(0x100u, 2, 1800, 20000);
    CHECK_EQ(video.jitter(), 0u);
    // Packet 3 arrives 10 ms late (+900 ticks): J = 0 + (900 - 0)/16 = 56.25 -> 56.
    video.on_rtp_packet(0x100u, 3, 3600, 50000);
    CHECK_EQ(video.jitter(), 56u);
    // Packet 4 returns on time (|D| = 900): J = 56.25 + (900 - 56.25)/16 = 108.984 -> 108.
    video.on_rtp_packet(0x100u, 4, 5400, 60000);
    CHECK_EQ(video.jitter(), 108u);

    // Audio 48000 Hz: 20 ms Opus cadence = 960 RTP ticks.
    RtcpReceiverTracker audio(48000, 1u);
    audio.on_rtp_packet(0x200u, 10, 0, 0);
    audio.on_rtp_packet(0x200u, 11, 960, 20000);
    CHECK_EQ(audio.jitter(), 0u);
    // Packet 12 arrives 10 ms late (+480 ticks): J = 0 + 480/16 = 30.
    audio.on_rtp_packet(0x200u, 12, 1920, 50000);
    CHECK_EQ(audio.jitter(), 30u);

    // Multi-frame 30 fps batch with accurate per-packet arrival times keeps jitter near 0,
    // whereas stamping all frames with one batch timestamp inflates jitter above 300 ticks.
    RtcpReceiverTracker accurate(90000, 1u);
    RtcpReceiverTracker batched(90000, 1u);
    for (int i = 0; i < 6; ++i) {
        const uint16_t seq = static_cast<uint16_t>(100 + i);
        const uint32_t ts = static_cast<uint32_t>(i) * 3000u;
        const int64_t exact_us = (static_cast<int64_t>(i) * 1000000) / 30;
        accurate.on_rtp_packet(0x300u, seq, ts, exact_us);
        batched.on_rtp_packet(0x300u, seq, ts, 200000);
    }
    CHECK(accurate.jitter() <= 1u);
    CHECK(batched.jitter() > 300u);
}

void test_sr_parsing_lsr_dlsr_and_compound_packets() {
    // NTP timestamp 0x123456789ABCDEF0 -> middle 32 bits LSR = 0x56789ABC.
    constexpr uint64_t kNtp1 = 0x123456789ABCDEF0ull;
    constexpr uint32_t kExpectedLsr1 = 0x56789ABCu;
    constexpr uint64_t kNtp2 = 0xAABBCCDDEEFF0011ull;
    constexpr uint32_t kExpectedLsr2 = 0xCCDDEEFFu;

    const auto sr_other = make_sr_bytes(0x9999u, kNtp2, 1234, 10, 500);
    const auto sr_match = make_sr_bytes(0x1234u, kNtp1, 5678, 20, 1000);

    // Compound RTCP: 8-byte SDES (PT=202, len=1) + unrelated SR + matching SR.
    std::vector<uint8_t> compound = {0x81u, 202u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u};
    compound.insert(compound.end(), sr_other.begin(), sr_other.end());
    compound.insert(compound.end(), sr_match.begin(), sr_match.end());

    ParsedRtcpSr parsed{};
    CHECK(parse_rtcp_sr(compound.data(), compound.size(), parsed, 0x1234u));
    CHECK_EQ(parsed.sender_ssrc, 0x1234u);
    CHECK_EQ(parsed.ntp_timestamp, kNtp1);
    CHECK_EQ(parsed.rtp_timestamp, 5678u);
    CHECK_EQ(parsed.packet_count, 20u);
    CHECK_EQ(parsed.octet_count, 1000u);

    // Without preferred_ssrc match, falls back to first SR in compound packet.
    ParsedRtcpSr fallback{};
    CHECK(parse_rtcp_sr(compound.data(), compound.size(), fallback, 0xDEADu));
    CHECK_EQ(fallback.sender_ssrc, 0x9999u);
    CHECK_EQ(fallback.ntp_timestamp, kNtp2);

    // Malformed / truncated SR is rejected.
    std::vector<uint8_t> bad_sr = sr_match;
    bad_sr.resize(20);
    CHECK(!parse_rtcp_sr(bad_sr.data(), bad_sr.size(), parsed, 0x1234u));
    std::vector<uint8_t> bad_ver = sr_match;
    bad_ver[0] = 0x40u;  // V=1
    CHECK(!parse_rtcp_sr(bad_ver.data(), bad_ver.size(), parsed, 0x1234u));

    // Tracker LSR and DLSR computation.
    RtcpReceiverTracker tracker(90000, 0x00000042u);
    tracker.on_rtp_packet(0x1234u, 1000, 90000, 1000000);
    CHECK(tracker.on_rtcp_sr(parsed, 1100000));
    CHECK(tracker.has_sr());
    CHECK_EQ(tracker.last_sr_lsr(), kExpectedLsr1);

    // Unrelated RTX SR after a matched media SR must not clobber LSR/DLSR.
    CHECK(!tracker.on_rtcp_sr(fallback, 1150000));
    CHECK_EQ(tracker.last_sr_lsr(), kExpectedLsr1);

    // RR emitted immediately at SR time -> DLSR = 0.
    const auto rr0 = tracker.build_rr_packet(1100000);
    CHECK_EQ(read_be32(rr0.data() + 24), kExpectedLsr1);
    CHECK_EQ(read_be32(rr0.data() + 28), 0u);

    // RR emitted 250 ms after SR -> DLSR = 0.25 * 65536 = 16384 (0x00004000).
    const auto rr250 = tracker.build_rr_packet(1350000);
    CHECK_EQ(read_be32(rr250.data() + 24), kExpectedLsr1);
    CHECK_EQ(read_be32(rr250.data() + 28), 16384u);

    // RR emitted 1500 ms after SR -> DLSR = 1.5 * 65536 = 98304 (0x00018000).
    const auto rr1500 = tracker.build_rr_packet(2600000);
    CHECK_EQ(read_be32(rr1500.data() + 24), kExpectedLsr1);
    CHECK_EQ(read_be32(rr1500.data() + 28), 98304u);

    // Unmatched RTX/other SSRC SR after RTP has arrived must be ignored and never pollute LSR.
    RtcpReceiverTracker strict_tracker(48000, 1u);
    strict_tracker.on_rtp_packet(0x1234u, 50, 48000, 0);
    CHECK(!strict_tracker.on_rtcp_sr(fallback, 10000));
    CHECK(!strict_tracker.has_sr());
    CHECK_EQ(strict_tracker.last_sr_lsr(), 0u);
    const RtcpReportBlockData before_match = strict_tracker.build_report_block(20000);
    CHECK_EQ(before_match.lsr, 0u);
    CHECK_EQ(before_match.dlsr, 0u);
    CHECK(strict_tracker.on_rtcp_sr(parsed, 20000));
    CHECK(strict_tracker.has_sr());
    CHECK_EQ(strict_tracker.last_sr_lsr(), kExpectedLsr1);
    // Subsequent RTX SR must not overwrite matched LSR or SR arrival timestamp.
    CHECK(!strict_tracker.on_rtcp_sr(fallback, 50000));
    CHECK_EQ(strict_tracker.last_sr_lsr(), kExpectedLsr1);
    const RtcpReportBlockData after_rtx = strict_tracker.build_report_block(270000);
    CHECK_EQ(after_rtx.lsr, kExpectedLsr1);
    CHECK_EQ(after_rtx.dlsr, 16384u);  // 250 ms from matched SR at 20000 us, not 50000 us

    // Pre-RTP RTX SR is discarded once primary RTP establishes a different media SSRC.
    RtcpReceiverTracker pre_rtp_tracker(90000, 1u);
    CHECK(pre_rtp_tracker.on_rtcp_sr(fallback, 5000));
    CHECK(pre_rtp_tracker.has_sr());
    CHECK_EQ(pre_rtp_tracker.last_sr_lsr(), kExpectedLsr2);
    pre_rtp_tracker.on_rtp_packet(0x1234u, 100, 90000, 10000);
    CHECK(!pre_rtp_tracker.has_sr());
    CHECK_EQ(pre_rtp_tracker.last_sr_lsr(), 0u);
    const RtcpReportBlockData clean_block = pre_rtp_tracker.build_report_block(20000);
    CHECK_EQ(clean_block.lsr, 0u);
    CHECK_EQ(clean_block.dlsr, 0u);
}

void test_periodic_and_sr_rate_limiting_and_rtp_parser() {
    RtcpReceiverTracker tracker(90000, 1u, 1000000, 50000);
    tracker.on_rtp_packet(0x1234u, 1, 90000, 1000000);

    // Periodic RR waits 1000 ms from first RTP.
    CHECK(!tracker.should_send_periodic_rr(1999999));
    CHECK(tracker.should_send_periodic_rr(2000000));
    (void)tracker.build_rr_packet(2000000);
    CHECK(!tracker.should_send_periodic_rr(2500000));
    CHECK(!tracker.should_send_periodic_rr(2999999));
    CHECK(tracker.should_send_periodic_rr(3000000));

    // SR flood guard blocks back-to-back RRs within min_rr_interval_us (50 ms).
    CHECK(!tracker.should_send_sr_rr(2010000));
    CHECK(!tracker.should_send_sr_rr(2049999));
    CHECK(tracker.should_send_sr_rr(2050000));

    // Reset clears all baselines cleanly.
    tracker.reset();
    CHECK(!tracker.has_rtp());
    CHECK(!tracker.has_sr());
    CHECK_EQ(tracker.received_packets(), 0u);

    // RTP header validation.
    uint8_t valid_rtp[12] = {0x80, 0xE3, 0x9C, 0x40, 0x00, 0x01, 0x5F, 0x90, 0x11, 0x22, 0x33, 0x44};
    ParsedRtpHeader hdr{};
    CHECK(parse_rtp_header(valid_rtp, sizeof(valid_rtp), hdr));
    CHECK_EQ(hdr.payload_type, uint8_t{99});
    CHECK_EQ(hdr.seq, uint16_t{40000});
    CHECK_EQ(hdr.timestamp, 90000u);
    CHECK_EQ(hdr.ssrc, 0x11223344u);

    // Reject RTCP payload type (200 -> masked 72, 201 -> masked 73), bad version, and short CSRC.
    uint8_t rtcp_disguised[12];
    std::memcpy(rtcp_disguised, valid_rtp, sizeof(valid_rtp));
    rtcp_disguised[1] = 200u;
    CHECK(!parse_rtp_header(rtcp_disguised, sizeof(rtcp_disguised), hdr));
    rtcp_disguised[1] = 201u;
    CHECK(!parse_rtp_header(rtcp_disguised, sizeof(rtcp_disguised), hdr));
    uint8_t bad_csrc[12];
    std::memcpy(bad_csrc, valid_rtp, sizeof(valid_rtp));
    bad_csrc[0] = 0x82u;  // CC=2 -> needs 20 bytes
    CHECK(!parse_rtp_header(bad_csrc, sizeof(bad_csrc), hdr));
}

}  // namespace

int main() {
    test_first_packet_high_seq_zero_loss();
    test_sequence_wraparound_and_wire_encoding();
    test_wraparound_late_reorder_and_bad_seq_resync();
    test_loss_fraction_cumulative_and_negative_clamping();
    test_interarrival_jitter_video_and_audio();
    test_sr_parsing_lsr_dlsr_and_compound_packets();
    test_periodic_and_sr_rate_limiting_and_rtp_parser();
    if (g_fail != 0) {
        std::fprintf(stderr, "rtcp-tracker: %d/%d checks FAILED\n", g_fail, g_checks);
        return 1;
    }
    std::printf("rtcp-tracker: %d checks passed\n", g_checks);
    return 0;
}
