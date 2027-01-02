#include "xbox_protocol.hpp"
#include "xbox_wire_internal.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace xs {

using xbox_detail::child_object;
using xbox_detail::string_field;

namespace {
using nlohmann::json;

int answer_version(const json &answer, const char *key) {
    auto it = answer.find(key);
    if (it == answer.end()) return 0;
    if (it->is_number_integer()) return it->get<int>();
    if (it->is_number_unsigned()) return static_cast<int>(it->get<unsigned>());
    return 0;
}

int int_field(const json &obj, const char *key, int fallback) {
    if (!obj.is_object()) return fallback;
    auto it = obj.find(key);
    if (it == obj.end()) return fallback;
    if (it->is_number_integer()) return it->get<int>();
    if (it->is_number_unsigned()) return static_cast<int>(it->get<unsigned>());
    return fallback;
}
}  // namespace

namespace {

bool starts_with(const std::string &s, const char *prefix) {
    size_t n = 0;
    while (prefix[n]) n++;
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

void split_origin_path(const std::string &url, std::string &origin, std::string &path) {
    size_t scheme = url.find("://");
    size_t host_start = scheme == std::string::npos ? 0 : scheme + 3;
    size_t slash = url.find('/', host_start);
    if (slash == std::string::npos) {
        origin = url;
        path.clear();
    } else {
        origin = url.substr(0, slash);
        path = url.substr(slash);
    }
}

std::string trim_leading_slashes(std::string s) {
    size_t i = 0;
    while (i < s.size() && s[i] == '/') i++;
    return s.substr(i);
}

}  // namespace

std::string resolve_session_url(const std::string &base_uri, const std::string &session_path,
                                const std::string &transfer_uri, const std::string &suffix) {
    std::string base = trim_trailing_slashes(base_uri);
    std::string sp = session_path;
    std::string transfer = trim_trailing_slashes(transfer_uri);
    std::string session_base;
    if (!transfer.empty()) {
        std::string origin, path;
        split_origin_path(transfer, origin, path);
        if (!path.empty() && path != "/") {
            session_base = transfer;  // full session URL replaces host + path
        } else {
            std::string sp_path = sp;
            if (starts_with(sp_path, "http://") || starts_with(sp_path, "https://")) {
                std::string o, p;
                split_origin_path(sp_path, o, p);
                sp_path = p;
            }
            session_base = origin + "/" + trim_leading_slashes(sp_path);
        }
    } else if (starts_with(sp, "http://") || starts_with(sp, "https://")) {
        session_base = sp;
    } else {
        session_base = base + "/" + trim_leading_slashes(sp);
    }
    if (suffix.empty()) return session_base;
    if (suffix[0] == '/') return session_base + suffix;
    return session_base + "/" + suffix;
}

std::string uuid4() {
    static std::mt19937_64 rng{std::random_device{}()};
    uint64_t a = rng(), b = rng();
    a = (a & 0xffffffffffff0fffULL) | 0x0000000000004000ULL;
    b = (b & 0x3fffffffffffffffULL) | 0x8000000000000000ULL;
    char s[37];
    snprintf(s, sizeof(s), "%08x-%04x-%04x-%04x-%012llx", static_cast<unsigned>(a >> 32),
             static_cast<unsigned>((a >> 16) & 0xffff), static_cast<unsigned>(a & 0xffff),
             static_cast<unsigned>(b >> 48), static_cast<unsigned long long>(b & 0xffffffffffffULL));
    return s;
}

std::string message_envelope(const std::string &target, const json &content) {
    return json{{"type", "Message"}, {"content", content.dump()}, {"id", uuid4()},
                {"target", target}, {"cv", ""}}.dump();
}

// xHome console candidates can be Teredo IPv6 addresses; decode the embedded client IPv4/port
// into host candidates as the reference clients do.
std::string candidate_endpoint(const std::string &cand) {
    std::vector<std::string> parts;
    size_t pos = 0, next;
    while ((next = cand.find(' ', pos)) != std::string::npos) {
        parts.push_back(cand.substr(pos, next - pos));
        pos = next + 1;
    }
    parts.push_back(cand.substr(pos));
    if (parts.size() >= 8) return parts[4] + ":" + parts[5] + "/" + parts[7];
    return cand.substr(0, 48);
}

std::string join_limited(const std::vector<std::string> &items, size_t max_items) {
    std::string out;
    for (size_t i = 0; i < items.size() && i < max_items; i++) {
        if (!out.empty()) out += ", ";
        out += items[i];
    }
    if (items.size() > max_items) out += ", +" + std::to_string(items.size() - max_items) + " more";
    return out;
}

namespace {

constexpr uint32_t kConsoleLanHostPriorityBase = 2130706431u;
constexpr uint32_t kConsolePublicHostPriorityBase = 2122260223u;
constexpr uint32_t kConsolePriorityStep = 1000u;
constexpr uint32_t kTeredoDecodedPrimaryPriority = 1850000000u;
constexpr uint32_t kTeredoDecodedSecondaryPriority = 1849000000u;
constexpr uint32_t kDemotedTeredoIpv6Priority = 1000000u;

bool is_rfc1918_ipv4(const in_addr &addr) {
    const uint32_t ip = ntohl(addr.s_addr);
    return (ip & 0xFF000000u) == 0x0A000000u || (ip & 0xFFF00000u) == 0xAC100000u ||
           (ip & 0xFFFF0000u) == 0xC0A80000u;
}

bool is_ula_ipv6(const in6_addr &addr) {
    return (addr.s6_addr[0] & 0xFEu) == 0xFCu;
}

bool is_teredo_ipv6_addr(const in6_addr &addr) {
    const uint8_t *b = addr.s6_addr;
    return b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x00 && b[3] == 0x00;
}

bool parse_decimal_u32_exact(const std::string &s, uint32_t &out) {
    if (s.empty()) return false;
    uint64_t value = 0;
    for (char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        const unsigned digit = static_cast<unsigned>(c - '0');
        if (value > (0xFFFFFFFFull - digit) / 10) return false;
        value = value * 10 + digit;
    }
    out = static_cast<uint32_t>(value);
    return true;
}

struct ParsedCandidateInfo {
    bool valid = false;
    uint32_t priority = 0;
    std::string canonical_key;
    std::string type;
    bool is_ipv4 = false;
    bool is_ipv6 = false;
    bool is_private_lan = false;
    bool is_teredo = false;
};

ParsedCandidateInfo parse_candidate_info(const std::string &cand) {
    ParsedCandidateInfo info;
    if (cand.empty() || cand.find('\0') != std::string::npos) return info;
    std::istringstream iss(cand);
    std::vector<std::string> parts;
    for (std::string tok; iss >> tok;) parts.push_back(std::move(tok));
    if (parts.size() < 6) return info;
    if (!parse_decimal_u32_exact(parts[3], info.priority)) return info;

    const std::string &ip = parts[4];
    const std::string &port = parts[5];
    in_addr v4{};
    in6_addr v6{};
    if (inet_pton(AF_INET, ip.c_str(), &v4) == 1) {
        char norm[INET_ADDRSTRLEN] = {};
        inet_ntop(AF_INET, &v4, norm, sizeof(norm));
        info.is_ipv4 = true;
        info.is_private_lan = is_rfc1918_ipv4(v4);
        info.canonical_key = std::string(norm) + ":" + port;
    } else if (inet_pton(AF_INET6, ip.c_str(), &v6) == 1) {
        char norm[INET6_ADDRSTRLEN] = {};
        inet_ntop(AF_INET6, &v6, norm, sizeof(norm));
        info.is_ipv6 = true;
        info.is_private_lan = is_ula_ipv6(v6);
        info.is_teredo = is_teredo_ipv6_addr(v6);
        info.canonical_key = "[" + std::string(norm) + "]:" + port;
    } else {
        std::string lower_ip = ip;
        for (char &c : lower_ip) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        info.canonical_key = lower_ip + ":" + port;
    }

    for (size_t i = 6; i + 1 < parts.size(); ++i) {
        if (parts[i] == "typ") {
            std::string t = parts[i + 1];
            for (char &c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            info.type = std::move(t);
            break;
        }
    }
    info.valid = !info.canonical_key.empty();
    return info;
}

const char *sanitized_candidate_type(const std::string &type) {
    if (type == "host") return "host";
    if (type == "srflx") return "srflx";
    if (type == "prflx") return "prflx";
    if (type == "relay") return "relay";
    return "unknown";
}

int xhome_candidate_tier(const ParsedCandidateInfo &info, bool prefer_ipv6) {
    if (!info.valid) return 7;
    if (!prefer_ipv6) {
        if (info.is_teredo) return 6;
        if (info.type == "host") {
            if (info.is_private_lan && info.is_ipv4) return 0;
            if (info.is_private_lan && info.is_ipv6) return 1;
            if (!info.is_ipv6) return 2;
            return 3;
        }
        if (info.type == "srflx" || info.type == "prflx") return 4;
        if (info.type == "relay") return 5;
        return 7;
    }
    if (info.type == "host") {
        if (info.is_private_lan && info.is_ipv6) return 0;
        if (info.is_private_lan && info.is_ipv4) return 1;
        if (info.is_ipv6) return 2;
        return 3;
    }
    if (info.type == "srflx" || info.type == "prflx") return 4;
    if (info.type == "relay") return 5;
    return 7;
}

// Rewrites xHome remote priorities strictly by tier. Tier 0 stays above libjuice's local
// host priority (~2.116e9 for AF_INET6 / ~2.115e9 for AF_INET), while Tier 1+ stays below
// the RFC 8445 host type-preference floor (126 << 24 = 2113929216) so AF_INET6's +8191
// local-preference bonus cannot outrank an RFC1918 IPv4 LAN pair when prefer_ipv6 is false.
uint32_t xhome_tier_priority(int tier, size_t index_in_tier) {
    struct TierRange {
        uint32_t base;
        uint32_t floor;
        uint32_t step;
    };
    static constexpr TierRange kRanges[8] = {
        {2130706431u, 2120000000u, 1000u},                 // Tier 0: preferred private LAN host
        {2000000000u, 1950000000u, 1000u},                 // Tier 1: secondary private LAN host
        {1850000000u, 1800000000u, 1000u},                 // Tier 2: preferred public host
        {1750000000u, 1700000000u, 1000u},                 // Tier 3: secondary public host
        {1690000000u, 1600000000u, 1000u},                 // Tier 4: srflx / prflx
        {41800000u, 10000000u, 1000u},                     // Tier 5: relay
        {kDemotedTeredoIpv6Priority, 600000u, 100u},       // Tier 6: demoted Teredo IPv6
        {500000u, 1u, 100u},                               // Tier 7: other / unknown
    };
    const int clamped = std::clamp(tier, 0, 7);
    const TierRange r = kRanges[clamped];
    const uint64_t drop = static_cast<uint64_t>(index_in_tier) * static_cast<uint64_t>(r.step);
    const uint64_t span = static_cast<uint64_t>(r.base - r.floor);
    return drop >= span ? r.floor : static_cast<uint32_t>(r.base - drop);
}

}  // namespace

std::vector<std::string> teredo_candidates(const std::string &cand) {
    std::vector<std::string> parts;
    size_t pos = 0, next;
    while ((next = cand.find(' ', pos)) != std::string::npos) {
        parts.push_back(cand.substr(pos, next - pos));
        pos = next + 1;
    }
    parts.push_back(cand.substr(pos));
    if (parts.size() <= 4 || parts[4].find('\0') != std::string::npos) return {};
    in6_addr a6{};
    if (inet_pton(AF_INET6, parts[4].c_str(), &a6) != 1) return {};
    if (!is_teredo_ipv6_addr(a6)) return {};
    const uint8_t *b = a6.s6_addr;
    in_addr a4{};
    uint8_t client[4] = {static_cast<uint8_t>(~b[12]), static_cast<uint8_t>(~b[13]),
                         static_cast<uint8_t>(~b[14]), static_cast<uint8_t>(~b[15])};
    memcpy(&a4, client, 4);
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a4, ip, sizeof(ip));
    unsigned port = (static_cast<unsigned>(b[10]) << 8 | b[11]) ^ 0xffff;
    return {std::string("candidate:10 1 UDP ") + std::to_string(kTeredoDecodedPrimaryPriority) + " " + ip +
                " 9002 typ host",
            std::string("candidate:11 1 UDP ") + std::to_string(kTeredoDecodedSecondaryPriority) + " " + ip + " " +
                std::to_string(port) + " typ host"};
}

// Exchange responses are usually a JSON string inside exchangeResponse, sometimes the object/array
// directly, and some endpoints return the answer straight from POST. Returns null when pending/empty.
json parse_exchange_payload(const json &body) {
    if (!body.is_object() && !body.is_array()) return nullptr;
    if (body.is_array()) return body;
    auto it = body.find("exchangeResponse");
    if (it != body.end()) {
        if (it->is_string()) {
            const std::string &s = it->get_ref<const std::string &>();
            if (s.empty()) return nullptr;
            json parsed = json::parse(s, nullptr, false);
            if (parsed.is_discarded() || parsed.is_null()) return nullptr;
            return parsed;
        }
        if (it->is_object() || it->is_array()) {
            if (it->is_object() && it->empty()) return nullptr;
            return *it;
        }
        return nullptr;
    }
    if (body.contains("sdp") || body.contains("status") || body.contains("candidates")) return body;
    return nullptr;
}


namespace {

bool parse_decimal_u32_prefix(const std::string &s, size_t pos, uint32_t &out, size_t &end) {
    if (pos >= s.size() || !std::isdigit(static_cast<unsigned char>(s[pos]))) return false;
    uint64_t value = 0;
    size_t i = pos;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
        const unsigned digit = static_cast<unsigned>(s[i] - '0');
        if (value > (0xFFFFFFFFull - digit) / 10) return false;
        value = value * 10 + digit;
        ++i;
    }
    out = static_cast<uint32_t>(value);
    end = i;
    return true;
}

}  // namespace

// libdatachannel routes incoming RTP by explicit a=ssrc lines (Media::getSSRCs) but only stores
// a=ssrc-group:FID in its RTX map. Add the missing explicit a=ssrc:<rtx> line inside each media
// section so incoming RTX packets reach the video track before RtpRecovery unwraps them.
std::string ensure_rtx_ssrc_lines(const std::string &sdp) {
    if (sdp.empty()) return sdp;
    const std::string eol = sdp.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    const bool trailing_eol =
        sdp.size() >= eol.size() && sdp.compare(sdp.size() - eol.size(), eol.size(), eol) == 0;
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < sdp.size()) {
        const size_t nl = sdp.find('\n', pos);
        const size_t line_end = nl == std::string::npos ? sdp.size() : nl;
        std::string line = sdp.substr(pos, line_end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    bool changed = false;
    size_t i = 0;
    while (i < lines.size()) {
        if (lines[i].rfind("m=", 0) != 0) {
            ++i;
            continue;
        }
        size_t end = i + 1;
        while (end < lines.size() && lines[end].rfind("m=", 0) != 0) ++end;
        std::set<uint32_t> explicit_ssrcs;
        std::vector<uint32_t> rtx_ssrcs;
        for (size_t j = i + 1; j < end; ++j) {
            const std::string &line = lines[j];
            if (line.rfind("a=ssrc:", 0) == 0) {
                uint32_t ssrc = 0;
                size_t digit_end = 0;
                if (parse_decimal_u32_prefix(line, 7, ssrc, digit_end) &&
                    (digit_end == line.size() || line[digit_end] == ' '))
                    explicit_ssrcs.insert(ssrc);
            } else if (line.rfind("a=ssrc-group:FID ", 0) == 0) {
                static constexpr size_t kPrefix = 17;  // strlen("a=ssrc-group:FID ")
                uint32_t primary = 0, rtx = 0;
                size_t primary_end = 0, rtx_end = 0;
                if (!parse_decimal_u32_prefix(line, kPrefix, primary, primary_end)) continue;
                size_t next = primary_end;
                while (next < line.size() && line[next] == ' ') ++next;
                if (parse_decimal_u32_prefix(line, next, rtx, rtx_end)) rtx_ssrcs.push_back(rtx);
            }
        }
        std::vector<std::string> insert;
        for (uint32_t rtx : rtx_ssrcs) {
            if (explicit_ssrcs.insert(rtx).second)
                insert.push_back("a=ssrc:" + std::to_string(rtx));
        }
        if (!insert.empty()) {
            lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(end), insert.begin(), insert.end());
            end += insert.size();
            changed = true;
        }
        i = end;
    }
    if (!changed) return sdp;
    std::string out;
    for (size_t k = 0; k < lines.size(); ++k) {
        if (k) out += eol;
        out += lines[k];
    }
    if (trailing_eol) out += eol;
    return out;
}

// Extract a compact H.264 profile/level label from the SDP answer (e.g. "H.264 Main L4.2").
std::string parse_h264_info(const std::string &sdp) {
    size_t pos = 0;
    while ((pos = sdp.find("profile-level-id=", pos)) != std::string::npos) {
        pos += 17;
        if (pos + 6 > sdp.size()) break;
        std::string id = sdp.substr(pos, 6);
        bool hex = true;
        for (char c : id)
            if (!std::isxdigit(static_cast<unsigned char>(c))) hex = false;
        if (!hex) continue;
        unsigned long val = 31;
        try {
            val = std::stoul(id.substr(4, 2), nullptr, 16);
        } catch (...) {
        }
        std::string prefix = id.substr(0, 2);
        for (char &c : prefix) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        std::string profile = prefix == "64" ? "High" : prefix == "4d" ? "Main" : "Baseline";
        unsigned level = static_cast<unsigned>(val);
        char lv[16];
        snprintf(lv, sizeof lv, "L%u.%u", level / 10, level % 10);
        return "H.264 " + profile + " " + lv;
    }
    return "H.264";
}

std::vector<H264OfferSpec> select_h264_offers(bool capable_1080p60, int h264_profile, int max_fps,
                                              int width, int height) {
    static constexpr H264OfferSpec kBaseline420{
        99, 100, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42001f"};
    static constexpr H264OfferSpec kBaseline42e{
        101, 102, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f"};
    // Main and High profile L4.2 cover 1080p30, 1080p60 and 720p60 (Baseline L3.1 maxes out at
    // 3600 macroblocks / 720p30). High profile and Level 5.1 (14,400 macroblocks / 864k MB/s for
    // 2560x1440@60) stay gated to modern 1080p60-capable decoders so legacy webOS 4 decoders only
    // ever receive Baseline/Main offers.
    static constexpr H264OfferSpec kMain42{
        103, 104, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d002a"};
    static constexpr H264OfferSpec kHigh42{
        105, 106, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=64002a"};
    static constexpr H264OfferSpec kMain51{
        107, 108, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d0033"};
    static constexpr H264OfferSpec kHigh51{
        109, 110, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640033"};

    std::vector<H264OfferSpec> offers;
    offers.reserve(6);
    if (h264_profile == 1) {
        offers.push_back(kBaseline420);
        offers.push_back(kBaseline42e);
        return offers;
    }
    const bool needs_level_51 = width >= 2560 || height >= 1440;
    const bool needs_level_42 = width >= 1920 || height >= 1080;
    const bool prefer_higher =
        (h264_profile == 2) || (h264_profile == 0 && (max_fps >= 60 || needs_level_42));
    if (capable_1080p60 && prefer_higher) {
        if (needs_level_51) {
            offers.push_back(kHigh51);
            offers.push_back(kMain51);
        }
        offers.push_back(kHigh42);
        offers.push_back(kMain42);
        offers.push_back(kBaseline42e);
        offers.push_back(kBaseline420);
    } else if (prefer_higher) {
        offers.push_back(kMain42);
        offers.push_back(kBaseline42e);
        offers.push_back(kBaseline420);
    } else {
        offers.push_back(kBaseline42e);
        offers.push_back(kBaseline420);
        offers.push_back(kMain42);
    }
    return offers;
}


// Short readable form of the console's disconnect message content (JSON fields flattened).
std::string describe_console_disconnect(const std::string &raw) {
    if (raw.empty() || raw == "\"\"" || raw == "{}") return "";
    json j = json::parse(raw, nullptr, false);
    if (j.is_object() && j.contains("reason") && j["reason"].is_string()) {
        // Reasons seen so far; anything else is shown as the console sent it.
        static const std::pair<const char *, const char *> known[] = {
            {"KickByNewSession", "another device started streaming from this Xbox."},
            {"KickForNoClientConnection", "the Xbox stopped hearing from this TV."},
            {"KickForStopCommand", "the stream was stopped."},
            {"KickForBeingIdle", "no controller input for a while."},
            {"KickForServerShutdown", "the Xbox was turned off."},
            {"KickForOutOfStreamingTime",
             "your Xbox Cloud Gaming streaming time limit was reached."},
        };
        std::string code = j["reason"];
        for (const auto &[k, text] : known)
            if (code == k) return std::string(text) + " (" + code + ")";
    }
    std::string out;
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (!out.empty()) out += ", ";
            out += it.key() + " " + (it->is_string() ? it->get<std::string>() : it->dump());
        }
    } else {
        out = raw;
    }
    if (out.size() > 160) out = out.substr(0, 157) + "...";
    return out;
}

application::DisconnectReason classify_console_disconnect_reason(const std::string &raw) {
    using application::DisconnectReason;
    if (raw.empty() || raw == "\"\"" || raw == "{}") return DisconnectReason::RemoteEnded;
    json j = json::parse(raw, nullptr, false);
    if (j.is_object() && j.contains("reason") && j["reason"].is_string()) {
        const std::string code = j["reason"].get<std::string>();
        if (code == "KickByNewSession") return DisconnectReason::KickedByNewSession;
        if (code == "KickForBeingIdle") return DisconnectReason::KickedForIdle;
        if (code == "KickForStopCommand") return DisconnectReason::KickedForStop;
        if (code == "KickForServerShutdown") return DisconnectReason::KickedForServerShutdown;
        if (code == "KickForOutOfStreamingTime") return DisconnectReason::KickedForPlaytimeLimit;
    }
    return DisconnectReason::RemoteEnded;
}




std::string candidate_with_priority(const std::string &candidate, uint32_t priority) {
    std::istringstream iss(candidate);
    std::vector<std::string> fields;
    for (std::string field; iss >> field;) fields.push_back(std::move(field));
    if (fields.size() < 5) return candidate;
    fields[3] = std::to_string(priority);
    std::string out;
    for (size_t i = 0; i < fields.size(); i++) {
        if (i) out += ' ';
        out += fields[i];
    }
    return out;
}


std::vector<Console> parse_consoles(const json &body) {
    std::vector<Console> out;
    if (!body.is_object() || !body.contains("results") || !body["results"].is_array()) return out;
    for (const auto &c : body["results"]) {
        if (!c.is_object()) continue;
        std::string name = string_field(c, "deviceName");
        std::string power = string_field(c, "powerState");
        ConsoleStatus status = ConsoleStatus::Unavailable;
        if (power.find("On") != std::string::npos) status = ConsoleStatus::Online;
        else if (power.find("Standby") != std::string::npos) status = ConsoleStatus::Standby;
        else if (power.find("Off") != std::string::npos) status = ConsoleStatus::Offline;
        out.push_back({string_field(c, "serverId"), name, string_field(c, "consoleType"), status});
    }
    return out;
}

json make_console_play_body(const std::string &console_id, const std::string &os_name, const std::string &locale,
                            int tz_offset_minutes, bool modern_web) {
    return json{{"titleId", ""},
                {"systemUpdateGroup", ""},
                {"clientSessionId", modern_web ? make_modern_client_session_id() : std::string()},
                {"settings", {{"nanoVersion", "V3;WebrtcTransport.dll"}, {"enableTextToSpeech", false},
                              {"highContrast", 0}, {"locale", locale}, {"useIceConnection", false},
                              {"timezoneOffsetMinutes", tz_offset_minutes}, {"sdkType", "web"},
                              {"osName", os_name}}},
                {"serverId", console_id},
                {"fallbackRegionNames", json::array()}};
}

json make_restart_console_body(const std::string &console_id, const std::string &session_id) {
    return json{{"destination", "Xbox"},
                {"type", "Power"},
                {"command", "Reboot"},
                {"sessionId", session_id},
                {"sourceId", "com.microsoft.smartglass"},
                {"parameters", json::array({json::object()})},
                {"linkedXboxId", console_id}};
}

RestartConsoleStatus parse_restart_console_response(long http_status, const json &body) {
    RestartConsoleStatus out;
    const json *status = child_object(body, "status");
    std::string code = status ? string_field(*status, "errorCode") : "";
    if (code.empty() && status) code = string_field(*status, "error_code");
    if (code.empty()) code = string_field(body, "errorCode");
    if (code.empty()) code = string_field(body, "error_code");
    std::string message = status ? string_field(*status, "errorMessage") : "";
    if (message.empty() && status) message = string_field(*status, "error_message");
    if (message.empty() && status) message = string_field(*status, "message");
    if (message.empty()) message = string_field(body, "errorMessage");
    if (message.empty()) message = string_field(body, "error_message");
    if (message.empty()) message = string_field(body, "message");
    out.code = code;
    auto fail_with = [&](std::string detail) {
        if (detail.size() > 240) detail = detail.substr(0, 237) + "...";
        out.detail = std::move(detail);
        return out;
    };
    if (http_status < 200 || http_status >= 300) {
        if (http_status == 0)
            return fail_with("Xbox did not respond. Check the connection and try again.");
        std::string detail = "Xbox returned HTTP " + std::to_string(http_status) +
                             (code.empty() ? "." : " (" + code + ").");
        if (!message.empty()) detail += " " + message;
        return fail_with(std::move(detail));
    }
    if (http_status == 204) {
        out.ok = true;
        return out;
    }
    if (!body.is_object() || code.empty()) return fail_with("Xbox returned an unexpected response.");
    if (code.size() == 2 && (code[0] == 'O' || code[0] == 'o') && (code[1] == 'K' || code[1] == 'k')) {
        out.ok = true;
        return out;
    }
    std::string detail = "Xbox declined the restart (" + code + ")";
    detail += message.empty() ? "." : ": " + message;
    return fail_with(std::move(detail));
}

std::string parse_session_path(const json &body) {
    return body.is_object() ? string_field(body, "sessionPath") : "";
}

SessionStatus parse_session_status(const json &state, const std::string &raw) {
    SessionStatus out;
    if (!state.is_object()) return out;
    std::string wire_state = string_field(state, "state");
    if (wire_state == "Provisioning") {
        out.phase = SessionPhase::Starting;
        out.queue_detail = queue_detail(state);
    } else if (wire_state == "WaitingForResources") {
        out.phase = SessionPhase::Queued;
        out.queue_detail = queue_detail(state);
        if (out.queue_detail.empty()) out.queue_detail = format_wait_time(state);
    } else if (wire_state == "ReadyToConnect") out.phase = SessionPhase::Connecting;
    else if (wire_state == "Provisioned") out.phase = SessionPhase::Ready;
    else if (wire_state == "Failed") {
        out.phase = SessionPhase::Failed;
        out.failure = describe_session_failure(state, raw);
    }
    if (state.contains("transferUri") && state["transferUri"].is_string())
        out.transfer_uri = state["transferUri"].get<std::string>();
    out.remaining_playtime_seconds = parse_remaining_playtime_seconds(state);
    return out;
}

int parse_keepalive_seconds(const json &configuration, int fallback) {
    if (!configuration.is_object() || !configuration.contains("keepAlivePulseInSeconds")) return fallback;
    int ka = fallback;
    const auto &v = configuration["keepAlivePulseInSeconds"];
    if (v.is_number()) ka = v.get<int>();
    else if (v.is_string()) {
        try {
            ka = std::stoi(v.get<std::string>());
        } catch (...) {
        }
    }
    return std::min(120, std::max(5, ka));
}

bool keepalive_reports_session_ended(long status, const std::string &body) {
    return status == 404 || body.find("SessionNotActive") != std::string::npos ||
           body.find("SessionNotFound") != std::string::npos;
}

InputOfferConfig parse_input_offer_config(const json &configuration) {
    InputOfferConfig out;
    if (!configuration.is_object()) return out;
    auto overrides_it = configuration.find("clientStreamingConfigOverrides");
    if (overrides_it == configuration.end()) return out;
    json overrides = nullptr;
    if (overrides_it->is_string()) {
        overrides = json::parse(overrides_it->get<std::string>(), nullptr, false);
    } else if (overrides_it->is_object()) {
        overrides = *overrides_it;
    }
    if (!overrides.is_object()) return out;
    auto input_it = overrides.find("inputConfiguration");
    if (input_it == overrides.end() || !input_it->is_object()) return out;
    const json &input = *input_it;
    auto unreliable_it = input.find("useUnreliableInput");
    if (unreliable_it != input.end() && unreliable_it->is_boolean())
        out.use_unreliable = unreliable_it->get<bool>();
    auto version_it = input.find("inputChannelMaxVersion");
    if (version_it != input.end() && version_it->is_number_integer()) {
        const int version = version_it->get<int>();
        if (version >= 9 && version <= 10) out.max_version = version;
    }
    return out;
}

json make_sdp_offer_body(const std::string &offer_sdp, const InputOfferConfig &input) {
    // The service advertises V2 input through /configuration; without that override stay on
    // the legacy ordered input channel (max version 8) like the browser home client.
    const bool modern_input = input.use_unreliable;
    const int max_version = modern_input
                                ? (input.max_version >= 9 && input.max_version <= 10 ? input.max_version : 10)
                                : 8;
    json configuration = {
        {"chatConfiguration", {{"bytesPerSample", 2}, {"expectedClipDurationMs", 20},
                               {"format", {{"codec", "opus"}, {"container", "webm"}}},
                               {"numChannels", 1}, {"sampleFrequencyHz", 24000}}},
        {"chat", {{"minVersion", 1}, {"maxVersion", 1}}},
        {"control", {{"minVersion", 1}, {"maxVersion", 3}}},
        {"input", {{"minVersion", 1}, {"maxVersion", max_version}}},
        {"message", {{"minVersion", 1}, {"maxVersion", 1}}},
        {"useUnreliableInput", modern_input}};
    if (modern_input) {
        configuration["reliableinput"] = {{"minVersion", 9}, {"maxVersion", max_version}};
        configuration["unreliableinput"] = {{"minVersion", 9}, {"maxVersion", max_version}};
    }
    return {{"messageType", "offer"}, {"sdp", offer_sdp}, {"requestId", "1"}, {"configuration", configuration}};
}

json make_connect_body(const std::string &transfer_token) {
    return json{{"userToken", transfer_token}};
}

std::vector<std::string> console_server_candidates(const json &configuration) {
    std::vector<std::string> out;
    if (!configuration.is_object()) return out;
    auto server_it = configuration.find("serverDetails");
    if (server_it == configuration.end() || !server_it->is_object()) return out;
    const auto &details = *server_it;
    struct AddressField {
        const char *ip;
        const char *port;
    };
    static constexpr AddressField kFields[] = {{"ipAddress", "port"},
                                               {"ipV4Address", "ipV4Port"},
                                               {"ipV6Address", "ipV6Port"}};
    static constexpr unsigned kDefaultPort = 9002;
    std::set<std::string> seen;
    unsigned foundation = 12;
    uint32_t lan_index = 0;
    uint32_t public_index = 0;
    auto add_port = [&](const std::string &ip, long long port, bool private_lan) {
        if (port <= 0 || port > 65535) return false;
        const std::string key = ip + ":" + std::to_string(port);
        if (!seen.insert(key).second) return false;
        const uint32_t base = private_lan ? kConsoleLanHostPriorityBase : kConsolePublicHostPriorityBase;
        uint32_t &index = private_lan ? lan_index : public_index;
        const uint32_t offset = index * kConsolePriorityStep;
        const uint32_t priority = base > offset + 1u ? base - offset : 1u;
        index++;
        out.push_back("candidate:" + std::to_string(foundation) + " 1 UDP " + std::to_string(priority) + " " + ip +
                      " " + std::to_string(port) + " typ host");
        foundation++;
        return true;
    };
    for (const auto &field : kFields) {
        auto ip_it = details.find(field.ip);
        if (ip_it == details.end() || !ip_it->is_string()) continue;
        const std::string ip = ip_it->get<std::string>();
        if (ip.empty() || ip.find('\0') != std::string::npos) continue;
        in_addr v4{};
        in6_addr v6{};
        const bool is_v4 = inet_pton(AF_INET, ip.c_str(), &v4) == 1;
        if (!is_v4 && inet_pton(AF_INET6, ip.c_str(), &v6) != 1) continue;
        const bool private_lan = is_v4 ? is_rfc1918_ipv4(v4) : is_ula_ipv6(v6);
        long long port = 0;
        auto port_it = details.find(field.port);
        if (port_it != details.end()) {
            if (port_it->is_number_unsigned()) {
                const uint64_t value = port_it->get<uint64_t>();
                if (value > 0 && value <= 65535) port = static_cast<long long>(value);
            } else if (port_it->is_number_integer()) {
                const int64_t value = port_it->get<int64_t>();
                if (value > 0 && value <= 65535) port = value;
            } else if (port_it->is_number_float()) {
                const double value = port_it->get<double>();
                if (std::isfinite(value) && value > 0.0 && value <= 65535.0)
                    port = static_cast<long long>(value);
            } else if (port_it->is_string()) {
                try {
                    const std::string s = port_it->get<std::string>();
                    size_t used = 0;
                    const long long value = std::stoll(s, &used, 10);
                    if (used == s.size() && value > 0 && value <= 65535) port = value;
                } catch (...) {
                    port = 0;
                }
            }
        }
        add_port(ip, port, private_lan);
        if (port != static_cast<long long>(kDefaultPort)) add_port(ip, kDefaultPort, private_lan);
    }
    return out;
}

ControlEvent parse_control_message(const std::string &raw) {
    ControlEvent event;
    json data = json::parse(raw, nullptr, false);
    if (!data.is_object()) return event;
    std::string type = string_field(data, "type"), target = string_field(data, "target");
    event.id = string_field(data, "id");
    if (type == "HandshakeAck") {
        event.kind = ControlEvent::Kind::HandshakeAck;
    } else if (type == "TransactionStart" && target.find("serverInitiatedDisconnect") != std::string::npos) {
        event.content = data.contains("content")
                            ? (data["content"].is_string() ? data["content"].get<std::string>() : data["content"].dump())
                            : "";
        json reason = json::parse(event.content, nullptr, false);
        if (reason.is_object() && string_field(reason, "reason").rfind("WarningFor", 0) == 0) {
            event.kind = ControlEvent::Kind::DisconnectWarning;
            event.seconds_until_kick = int_field(reason, "secondsUntilKick", 120);
        } else {
            event.kind = ControlEvent::Kind::Disconnect;
        }
    } else if (type == "TransactionStart" && target.find("ShowMessageDialog") != std::string::npos) {
        event.kind = ControlEvent::Kind::ShowMessageDialog;
    }
    return event;
}

std::string make_handshake_message() {
    return json{{"type", "Handshake"}, {"version", "messageV1"}, {"id", uuid4()}, {"cv", "0"}}.dump();
}

std::string make_gamepad_changed_message(int index, bool added) {
    return json{{"message", "gamepadChanged"}, {"gamepadIndex", index}, {"wasAdded", added}}.dump();
}

std::string make_transaction_complete_message(const std::string &id, const std::string &content_json) {
    return json{{"type", "TransactionComplete"}, {"content", content_json}, {"id", id}, {"cv", ""}}.dump();
}

std::string make_authorization_request_message() {
    return json{{"message", "authorizationRequest"}, {"accessKey", "4BDB3609-C1F1-4195-9B37-FEFF45DA8B8E"}}.dump();
}

std::string make_video_preference_message(int width, int height, int max_fps) {
    const int fps = max_fps > 0 ? max_fps : 60;
    const json size = {{"width", width}, {"height", height}};
    return json{{"message", "VideoPreference"},
                {"type", "VideoPreference"},
                {"resolution", size},
                {"dimensions", size},
                {"maxFPS", fps}}
        .dump();
}

std::vector<std::string> make_handshake_ack_messages(int width, int height, const std::string &install_id) {
    return {
        message_envelope("/streaming/systemUi/configuration",
                         {{"version", {0, 2, 0}}, {"systemUis", json::array()}}),
        message_envelope("/streaming/properties/clientappinstallidchanged", {{"clientAppInstallId", install_id}}),
        message_envelope("/streaming/characteristics/orientationchanged", {{"orientation", 0}}),
        message_envelope("/streaming/characteristics/touchinputenabledchanged", {{"touchInputEnabled", false}}),
        message_envelope("/streaming/characteristics/clientdevicecapabilities", json::object()),
        message_envelope("/streaming/characteristics/dimensionschanged",
                         {{"horizontal", width}, {"vertical", height}, {"preferredWidth", width},
                          {"preferredHeight", height}, {"safeAreaLeft", 0}, {"safeAreaTop", 0},
                          {"safeAreaRight", width}, {"safeAreaBottom", height},
                          {"supportsCustomResolution", true}}),
    };
}


Headers make_api_headers(const std::string &bearer_token, const std::string &os_name, int width, int height,
                         bool modern_web) {
    Headers h = {{"Authorization", "Bearer " + bearer_token},
                 {"Accept", "application/json"},
                 {"X-Gssv-Client", "XboxComBrowser"},
                 {"X-MS-Device-Info", make_device_info(os_name, width, height, modern_web).dump()}};
    if (modern_web) h.emplace("User-Agent", modern_web_user_agent());
    return h;
}

SdpAnswer parse_sdp_answer(const json &answer) {
    SdpAnswer out;
    if (!answer.is_object()) return out;
    out.ok = !answer.contains("status") || answer["status"] == "success";
    out.sdp = string_field(answer, "sdp");
    out.input_version = answer_version(answer, "input");
    out.unreliable_input_version = answer_version(answer, "unreliableinput");
    out.reliable_input_version = answer_version(answer, "reliableinput");
    return out;
}

std::vector<RemoteCandidate> parse_remote_candidates(const json &remote) {
    std::vector<RemoteCandidate> out;
    json list = remote;
    if (list.is_object() && list.contains("candidates") && list["candidates"].is_array()) list = list["candidates"];
    if (!list.is_array()) return out;
    for (const auto &c : list) {
        RemoteCandidate rc;
        rc.mid = "0";
        if (c.is_string()) {
            std::string s = c.get<std::string>();
            json parsed = json::parse(s, nullptr, false);
            if (parsed.is_object()) {
                rc.candidate = string_field(parsed, "candidate");
                if (parsed.contains("sdpMid"))
                    rc.mid = parsed["sdpMid"].is_string() ? parsed["sdpMid"].get<std::string>() : parsed["sdpMid"].dump();
            } else {
                rc.candidate = s;
            }
        } else if (c.is_object()) {
            rc.candidate = string_field(c, "candidate");
            if (c.contains("sdpMid"))
                rc.mid = c["sdpMid"].is_string() ? c["sdpMid"].get<std::string>() : c["sdpMid"].dump();
        }
        if (rc.candidate.empty() || rc.candidate.find("end-of-candidates") != std::string::npos) continue;
        if (rc.candidate.rfind("a=", 0) == 0) rc.candidate = rc.candidate.substr(2);
        out.push_back(std::move(rc));
    }
    return out;
}


std::vector<RemoteCandidate> order_xhome_remote_candidates(
    const std::vector<RemoteCandidate> &ice_candidates,
    const std::vector<std::string> &console_candidates, bool prefer_ipv6) {
    struct Entry {
        RemoteCandidate rc;
        ParsedCandidateInfo info;
        int tier = 7;
    };
    std::vector<Entry> entries;
    entries.reserve(ice_candidates.size() * 2 + console_candidates.size());

    auto push_candidate = [&](std::string cand, std::string mid) {
        if (cand.empty()) return;
        if (cand.rfind("a=", 0) == 0) cand = cand.substr(2);
        if (mid.empty()) mid = "0";
        ParsedCandidateInfo info = parse_candidate_info(cand);
        const int tier = xhome_candidate_tier(info, prefer_ipv6);
        if (info.valid) {
            for (auto &existing : entries) {
                if (existing.info.valid && existing.info.canonical_key == info.canonical_key) {
                    if (info.priority > existing.info.priority) {
                        existing.rc = {std::move(cand), std::move(mid)};
                        existing.info = std::move(info);
                        existing.tier = tier;
                    }
                    return;
                }
            }
        } else {
            for (const auto &existing : entries) {
                if (existing.rc.candidate == cand && existing.rc.mid == mid) return;
            }
        }
        entries.push_back({{std::move(cand), std::move(mid)}, std::move(info), tier});
    };

    for (const auto &cand : console_candidates) push_candidate(cand, "0");
    for (const auto &rc : ice_candidates) {
        for (const auto &expanded : teredo_candidates(rc.candidate)) push_candidate(expanded, rc.mid);
        push_candidate(rc.candidate, rc.mid);
    }

    std::stable_sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        if (a.tier != b.tier) return a.tier < b.tier;
        return a.info.priority > b.info.priority;
    });

    size_t tier_counts[8] = {};
    std::vector<RemoteCandidate> out;
    out.reserve(entries.size());
    for (auto &e : entries) {
        if (e.info.valid) {
            const int clamped_tier = std::clamp(e.tier, 0, 7);
            const uint32_t rewritten = xhome_tier_priority(clamped_tier, tier_counts[clamped_tier]++);
            e.rc.candidate = candidate_with_priority(e.rc.candidate, rewritten);
        }
        out.push_back(std::move(e.rc));
    }
    return out;
}

SelectedCandidatePairInfo classify_selected_candidate_pair(const std::string &local_candidate,
                                                           const std::string &remote_candidate) {
    SelectedCandidatePairInfo out;
    const ParsedCandidateInfo local = parse_candidate_info(local_candidate);
    const ParsedCandidateInfo remote = parse_candidate_info(remote_candidate);
    if (!local.valid || !remote.valid) return out;

    out.valid = true;
    const bool same_family = (local.is_ipv4 && remote.is_ipv4) || (local.is_ipv6 && remote.is_ipv6);
    out.direct_lan = same_family && local.type == "host" && remote.type == "host" && local.is_private_lan &&
                     remote.is_private_lan && !local.is_teredo && !remote.is_teredo;
    if (local.type == "relay" || remote.type == "relay") {
        out.path_type = StreamPathType::Relay;
    } else if (out.direct_lan) {
        out.path_type = StreamPathType::Lan;
    } else {
        out.path_type = StreamPathType::Wan;
    }

    const char *family_label = "unknown";
    if (local.is_ipv4 && remote.is_ipv4) {
        family_label = out.direct_lan ? "IPv4 LAN" : "IPv4";
    } else if (local.is_ipv6 && remote.is_ipv6) {
        if (local.is_teredo || remote.is_teredo) family_label = "IPv6 Teredo";
        else if (out.direct_lan) family_label = "IPv6 LAN";
        else family_label = "IPv6";
    } else if ((local.is_ipv4 || local.is_ipv6) && (remote.is_ipv4 || remote.is_ipv6)) {
        family_label = "mixed";
    }

    out.summary = std::string(sanitized_candidate_type(local.type)) + " -> " +
                  sanitized_candidate_type(remote.type) + " (" + family_label + ")";
    return out;
}

std::string make_local_candidate_json(const std::string &candidate, const std::string &mid, int mid_index,
                                      const std::string &ufrag) {
    return json{{"candidate", candidate}, {"sdpMid", mid}, {"sdpMLineIndex", mid_index},
                {"usernameFragment", ufrag}}.dump();
}

json make_ice_candidates_body(const std::vector<std::string> &candidates_json) {
    return json{{"candidates", candidates_json}};
}

}  // namespace xs
