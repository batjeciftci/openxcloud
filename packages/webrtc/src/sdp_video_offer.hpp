// Pure WebRTC SDP H.264 video offer capping and RFC 6184 fmtp formatting.
// Ensures 1080p-capped sinks (such as Samsung Tizen 5.5 EMSS) never advertise H.264 Level 5.1
// (640033 / 4d0033) and signal RFC 6184-compliant Level 4.2 bounds on Cloud sessions.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "xbox_protocol.hpp"

namespace xs {

struct SdpVideoOffer {
    int pt = 0;
    int rtx = 0;
    std::string fmtp;
};

// H.264 Table A-1 Level 4.2 maximums (RFC 6184 Section 8.1 requires max-fs >= Level MaxFS
// and max-mbps >= Level MaxMBPS): covers 1920x1080@60 (8160 MBs, 489600 MB/s) while strictly
// rejecting 2560x1440 (14400 MBs, 864000 MB/s).
inline constexpr uint32_t kH264Level42MaxFs = 8704u;
inline constexpr uint32_t kH264Level42MaxMbps = 522240u;
inline constexpr uint8_t kH264Level42Idc = 42u;

inline uint8_t parse_fmtp_h264_level_idc(std::string_view fmtp) {
    constexpr std::string_view kKey = "profile-level-id=";
    const size_t pos = fmtp.find(kKey);
    if (pos == std::string_view::npos || pos + kKey.size() + 6 > fmtp.size()) return 0;
    const std::string_view hex = fmtp.substr(pos + kKey.size() + 4, 2);
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    const int hi = nibble(hex[0]);
    const int lo = nibble(hex[1]);
    if (hi < 0 || lo < 0) return 0;
    return static_cast<uint8_t>((hi << 4) | lo);
}

inline std::vector<SdpVideoOffer> build_sdp_video_h264_offers(bool capable_1080p60, int h264_profile,
                                                              int max_fps, int requested_width,
                                                              int requested_height,
                                                              bool sink_supports_1440p,
                                                              bool include_level42_bounds) {
    const bool allow_1440p =
        sink_supports_1440p && (requested_width >= 2560 || requested_height >= 1440);
    const int offer_width = allow_1440p ? requested_width : std::min(requested_width, 1920);
    const int offer_height = allow_1440p ? requested_height : std::min(requested_height, 1080);

    const std::vector<H264OfferSpec> raw =
        select_h264_offers(capable_1080p60, h264_profile, max_fps, offer_width, offer_height);
    const std::string fps_hint = max_fps > 0 ? ";max-fr=" + std::to_string(max_fps) : std::string();

    std::vector<SdpVideoOffer> out;
    out.reserve(raw.size());
    for (const auto &spec : raw) {
        const uint8_t level_idc = parse_fmtp_h264_level_idc(spec.fmtp);
        if (!allow_1440p && level_idc > kH264Level42Idc) continue;
        std::string fmtp(spec.fmtp);
        if (!allow_1440p && include_level42_bounds && level_idc == kH264Level42Idc) {
            fmtp += ";max-fs=" + std::to_string(kH264Level42MaxFs) +
                    ";max-mbps=" + std::to_string(kH264Level42MaxMbps);
        }
        fmtp += fps_hint;
        out.push_back(SdpVideoOffer{spec.pt, spec.rtx, std::move(fmtp)});
    }
    return out;
}

}  // namespace xs
