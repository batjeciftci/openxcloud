// Pure RFC 1035 / RFC 6762 mDNS query builder and response parser for `_googlecast._tcp.local`.
// Strictly bounds-checked decompression (max 16 pointer jumps) and video-out capability filtering.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "domain/google_cast.hpp"

namespace xs::cast {

inline constexpr const char *kMdnsMulticastIpv4 = "224.0.0.251";
inline constexpr uint16_t kMdnsPort = 5353;
inline constexpr const char *kGoogleCastServiceName = "_googlecast._tcp.local";

inline constexpr uint16_t kDnsTypeA = 1;
inline constexpr uint16_t kDnsTypePtr = 12;
inline constexpr uint16_t kDnsTypeTxt = 16;
inline constexpr uint16_t kDnsTypeSrv = 33;

inline constexpr uint16_t kDnsClassIn = 0x0001u;
inline constexpr uint16_t kDnsClassUnicastResponse = 0x8001u;

inline constexpr size_t kMaxDnsPointerJumps = 16;
inline constexpr size_t kMaxDnsNameLen = 255;
inline constexpr size_t kMaxDnsLabelLen = 63;

// Builds an RFC 6762 DNS query packet for `qname` and `qtype` (e.g. PTR, SRV, TXT, A).
// Returns empty vector if `qname` is invalid or empty.
std::vector<uint8_t> build_mdns_query(std::string_view qname, uint16_t qtype,
                                      bool unicast_response = true);

// Convenience builder for `_googlecast._tcp.local` PTR query (QU=1 or multicast response).
std::vector<uint8_t> build_mdns_googlecast_query(bool unicast_response = true);

// Bounds-checked RFC 1035 DNS name decompressor with max 16 compression pointer jumps.
// On success, sets `out_name` (without trailing dot) and `next_offset` right past the encoded name.
bool decode_dns_name(const uint8_t *packet, size_t packet_len, size_t offset, std::string &out_name,
                     size_t &next_offset);

// Stateful accumulator for multi-packet or single-packet mDNS Cast discovery responses.
class MdnsCastAccumulator {
public:
    explicit MdnsCastAccumulator(bool allow_loopback_for_tests = false);

    // Parses one raw UDP mDNS response packet and merges PTR/SRV/TXT/A records.
    // Returns false if the packet is malformed, truncated, a query, or has compression loops.
    bool ingest_packet(const uint8_t *data, size_t len);

    // Returns resolved, deduplicated, video-capable (`(ca & 0x01) != 0`) Cast receivers.
    std::vector<CastDevice> video_devices() const;

    // Returns instance names announced via PTR that still lack SRV or TXT records.
    std::vector<std::string> unresolved_instances() const;

    // Returns SRV target hostnames that still lack an A (IPv4) record.
    std::vector<std::string> unresolved_targets() const;

    void clear();

private:
    struct SrvRecord {
        uint16_t port = 0;
        std::string target;
    };

    struct TxtRecord {
        std::string id;
        std::string friendly_name;
        std::string model_name;
        uint32_t capabilities = 0;
        bool has_ca = false;
    };

    bool allow_loopback_ = false;
    std::set<std::string> instances_;               // lowercased instance names
    std::map<std::string, SrvRecord> srv_records_;  // key: lowercased instance name
    std::map<std::string, TxtRecord> txt_records_;  // key: lowercased instance name
    std::map<std::string, std::string> a_records_;  // key: lowercased target host -> IPv4
};

// One-shot parser for a single complete mDNS Cast response packet.
std::vector<CastDevice> parse_mdns_cast_packet(const uint8_t *data, size_t len,
                                               bool allow_loopback_for_tests = false);

}  // namespace xs::cast
