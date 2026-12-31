// Deterministic host tests for WebRTC SDP H.264 video offer capping and RFC 6184 fmtp bounds.
#include <cstdio>
#include <string>
#include <vector>

#include "sdp_video_offer.hpp"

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

bool contains(const std::string &haystack, const char *needle) {
    return haystack.find(needle) != std::string::npos;
}

void test_parse_fmtp_level_idc() {
    CHECK_EQ(parse_fmtp_h264_level_idc("packetization-mode=1;profile-level-id=640033"), uint8_t{51});
    CHECK_EQ(parse_fmtp_h264_level_idc("packetization-mode=1;profile-level-id=4d0033"), uint8_t{51});
    CHECK_EQ(parse_fmtp_h264_level_idc("packetization-mode=1;profile-level-id=64002a"), uint8_t{42});
    CHECK_EQ(parse_fmtp_h264_level_idc("packetization-mode=1;profile-level-id=4D002A"), uint8_t{42});
    CHECK_EQ(parse_fmtp_h264_level_idc("packetization-mode=1;profile-level-id=42e01f"), uint8_t{31});
    CHECK_EQ(parse_fmtp_h264_level_idc("packetization-mode=1"), uint8_t{0});
    CHECK_EQ(parse_fmtp_h264_level_idc("profile-level-id=6400"), uint8_t{0});
    CHECK_EQ(parse_fmtp_h264_level_idc("profile-level-id=6400zz"), uint8_t{0});
}

void test_tizen55_cloud_1080p_and_clamped_1440p_offers() {
    // Tizen 5.5 Cloud 1080p60: ZERO Level 5.1 (640033/4d0033), Level 4.2 advertises RFC 6184
    // max-fs=8704;max-mbps=522240, Level 3.1 stays untouched (never widened to L4.2 max-fs).
    const auto cloud_1080 = build_sdp_video_h264_offers(
        /*capable_1080p60=*/true, /*h264_profile=*/0, /*max_fps=*/60, 1920, 1080,
        /*sink_supports_1440p=*/false, /*include_level42_bounds=*/true);
    CHECK(!cloud_1080.empty());
    bool saw_high42 = false;
    bool saw_main42 = false;
    bool saw_base31 = false;
    for (const auto &o : cloud_1080) {
        CHECK(parse_fmtp_h264_level_idc(o.fmtp) <= kH264Level42Idc);
        CHECK(!contains(o.fmtp, "640033"));
        CHECK(!contains(o.fmtp, "4d0033"));
        CHECK(contains(o.fmtp, ";max-fr=60"));
        if (contains(o.fmtp, "profile-level-id=64002a")) {
            saw_high42 = true;
            CHECK(contains(o.fmtp, ";max-fs=8704;max-mbps=522240"));
        } else if (contains(o.fmtp, "profile-level-id=4d002a")) {
            saw_main42 = true;
            CHECK(contains(o.fmtp, ";max-fs=8704;max-mbps=522240"));
        } else {
            saw_base31 = true;
            CHECK(!contains(o.fmtp, "max-fs="));
            CHECK(!contains(o.fmtp, "max-mbps="));
        }
    }
    CHECK(saw_high42);
    CHECK(saw_main42);
    CHECK(saw_base31);

    // Even if 2560x1440 is requested on a 1080p-capped sink (Tizen 5.5), Level 5.1 is strictly excluded.
    const auto clamped_1440 = build_sdp_video_h264_offers(
        /*capable_1080p60=*/true, /*h264_profile=*/0, /*max_fps=*/60, 2560, 1440,
        /*sink_supports_1440p=*/false, /*include_level42_bounds=*/true);
    CHECK(!clamped_1440.empty());
    CHECK_EQ(clamped_1440.size(), cloud_1080.size());
    for (const auto &o : clamped_1440) {
        CHECK(parse_fmtp_h264_level_idc(o.fmtp) <= kH264Level42Idc);
        CHECK(!contains(o.fmtp, "640033"));
        CHECK(!contains(o.fmtp, "4d0033"));
    }
}

void test_remote_play_parity_and_tizen60_1440p_offers() {
    // Remote Play (include_level42_bounds=false): preserves exact historical 73901ec fmtp without
    // extra max-fs/max-mbps while still excluding Level 5.1 when sink rejects 1440p.
    const auto rplay = build_sdp_video_h264_offers(
        /*capable_1080p60=*/true, /*h264_profile=*/0, /*max_fps=*/60, 2560, 1440,
        /*sink_supports_1440p=*/false, /*include_level42_bounds=*/false);
    CHECK(!rplay.empty());
    for (const auto &o : rplay) {
        CHECK(parse_fmtp_h264_level_idc(o.fmtp) <= kH264Level42Idc);
        CHECK(!contains(o.fmtp, "max-fs="));
        CHECK(!contains(o.fmtp, "max-mbps="));
        CHECK(contains(o.fmtp, ";max-fr=60"));
    }

    // Modern Tizen 6.0+ / webOS 5+ / Android sink requesting 1440p keeps Level 5.1 first without L4.2 cap.
    const auto modern_1440 = build_sdp_video_h264_offers(
        /*capable_1080p60=*/true, /*h264_profile=*/0, /*max_fps=*/60, 2560, 1440,
        /*sink_supports_1440p=*/true, /*include_level42_bounds=*/true);
    CHECK(modern_1440.size() >= 4u);
    CHECK(contains(modern_1440[0].fmtp, "profile-level-id=640033"));
    CHECK(contains(modern_1440[1].fmtp, "profile-level-id=4d0033"));
    for (const auto &o : modern_1440) {
        CHECK(!contains(o.fmtp, "max-fs="));
        CHECK(!contains(o.fmtp, "max-mbps="));
    }

    // Compatibility profile (h264_profile == 1) offers only Baseline L3.1 with no L4.2 bounds.
    const auto compat = build_sdp_video_h264_offers(
        /*capable_1080p60=*/true, /*h264_profile=*/1, /*max_fps=*/0, 1920, 1080,
        /*sink_supports_1440p=*/false, /*include_level42_bounds=*/true);
    CHECK_EQ(compat.size(), size_t{2});
    for (const auto &o : compat) {
        CHECK_EQ(parse_fmtp_h264_level_idc(o.fmtp), uint8_t{31});
        CHECK(!contains(o.fmtp, "max-fs="));
        CHECK(!contains(o.fmtp, "max-fr="));
    }
}

void test_patch_sdp_video_imageattr() {
    // Multi-PT SDP with audio section, H.264 PTs (with and without fmtp), and RTX PTs.
    const std::string crlf_sdp =
        "v=0\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "a=fmtp:111 minptime=10;useinbandfec=1\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 96 98 100 97 99\r\n"
        "a=rtpmap:96 H264/90000\r\n"
        "a=fmtp:96 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=64002a;max-fs=8704;max-mbps=522240\r\n"
        "a=rtpmap:98 h264/90000\r\n"
        "a=rtpmap:100 VP8/90000\r\n"
        "a=rtpmap:97 rtx/90000\r\n"
        "a=fmtp:97 apt=96\r\n"
        "a=rtpmap:99 rtx/90000\r\n"
        "a=fmtp:99 apt=98\r\n";

    const std::string patched_1080 = patch_sdp_video_imageattr(crlf_sdp, 1920, 1080);
    const std::string expected_1080 =
        "v=0\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=rtpmap:111 opus/48000/2\r\n"
        "a=fmtp:111 minptime=10;useinbandfec=1\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 96 98 100 97 99\r\n"
        "a=rtpmap:96 H264/90000\r\n"
        "a=fmtp:96 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=64002a;max-fs=8704;max-mbps=522240\r\n"
        "a=imageattr:96 recv [x=[16:1920],y=[16:1080]]\r\n"
        "a=rtpmap:98 h264/90000\r\n"
        "a=imageattr:98 recv [x=[16:1920],y=[16:1080]]\r\n"
        "a=rtpmap:100 VP8/90000\r\n"
        "a=rtpmap:97 rtx/90000\r\n"
        "a=fmtp:97 apt=96\r\n"
        "a=rtpmap:99 rtx/90000\r\n"
        "a=fmtp:99 apt=98\r\n";
    CHECK_EQ(patched_1080, expected_1080);
    CHECK(!contains(patched_1080, "a=imageattr:111"));
    CHECK(!contains(patched_1080, "a=imageattr:100"));
    CHECK(!contains(patched_1080, "a=imageattr:97"));
    CHECK(!contains(patched_1080, "a=imageattr:99"));

    // Replacing existing/duplicate a=imageattr lines for H.264 PTs and capping to 720p (LF endings).
    const std::string dup_sdp =
        "v=0\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102 103\n"
        "a=rtpmap:102 H264/90000\n"
        "a=imageattr:102 recv [x=[16:2560],y=[16:1440]]\n"
        "a=fmtp:102 packetization-mode=1;profile-level-id=42e01f\n"
        "a=imageattr:102 recv [x=[16:1920],y=[16:1080]]\n"
        "a=rtpmap:103 rtx/90000\n"
        "a=fmtp:103 apt=102";
    const std::string expected_720 =
        "v=0\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 102 103\n"
        "a=rtpmap:102 H264/90000\n"
        "a=fmtp:102 packetization-mode=1;profile-level-id=42e01f\n"
        "a=imageattr:102 recv [x=[16:1280],y=[16:720]]\n"
        "a=rtpmap:103 rtx/90000\n"
        "a=fmtp:103 apt=102";
    CHECK_EQ(patch_sdp_video_imageattr(dup_sdp, 1280, 720), expected_720);

    // Audio-only SDP, invalid/degenerate RFC 6236 xyrange bounds (min < max required), or empty SDP
    // remain byte-for-byte unchanged.
    const std::string audio_only = "v=0\nm=audio 9 RTP/AVP 111\na=rtpmap:111 opus/48000/2\n";
    CHECK_EQ(patch_sdp_video_imageattr(audio_only, 1920, 1080), audio_only);
    CHECK_EQ(patch_sdp_video_imageattr(crlf_sdp, 0, 1080), crlf_sdp);
    CHECK_EQ(patch_sdp_video_imageattr(crlf_sdp, 16, 1080), crlf_sdp);
    CHECK_EQ(patch_sdp_video_imageattr(crlf_sdp, 1920, 16), crlf_sdp);
    CHECK_EQ(patch_sdp_video_imageattr(crlf_sdp, 15, 1080), crlf_sdp);
    CHECK_EQ(patch_sdp_video_imageattr(std::string(), 1920, 1080), std::string());
}

}  // namespace

int main() {
    test_parse_fmtp_level_idc();
    test_tizen55_cloud_1080p_and_clamped_1440p_offers();
    test_remote_play_parity_and_tizen60_1440p_offers();
    test_patch_sdp_video_imageattr();
    if (g_fail != 0) {
        std::fprintf(stderr, "sdp-video-offer: %d/%d checks FAILED\n", g_fail, g_checks);
        return 1;
    }
    std::printf("sdp-video-offer: %d checks passed\n", g_checks);
    return 0;
}
