#include "mdns_parser.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>

#include "cast_config.hpp"

namespace xs::cast {
namespace {

constexpr size_t kMaxMdnsTableEntries = 128;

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

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (unsigned char c : sv) {
        if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else out.push_back(static_cast<char>(c));
    }
    return out;
}

bool ends_with_ci(std::string_view text, std::string_view suffix) {
    if (text.size() < suffix.size()) return false;
    const size_t offset = text.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        unsigned char a = static_cast<unsigned char>(text[offset + i]);
        unsigned char b = static_cast<unsigned char>(suffix[i]);
        if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

bool is_googlecast_instance(std::string_view lower_name) {
    static constexpr std::string_view kSuffix = "._googlecast._tcp.local";
    return lower_name.size() > kSuffix.size() && ends_with_ci(lower_name, kSuffix);
}

bool parse_uint32_decimal(std::string_view text, uint32_t &out) {
    if (text.empty() || text.size() > 10) return false;
    uint64_t acc = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') return false;
        acc = acc * 10u + static_cast<uint64_t>(ch - '0');
        if (acc > 0xFFFFFFFFull) return false;
    }
    out = static_cast<uint32_t>(acc);
    return true;
}

std::string sanitize_device_id(std::string_view raw) {
    std::string out;
    out.reserve(raw.size() < kMaxCastDeviceIdBytes ? raw.size() : kMaxCastDeviceIdBytes);
    for (unsigned char c : raw) {
        if (out.size() >= kMaxCastDeviceIdBytes) break;
        if (c >= 0x21u && c <= 0x7Eu) out.push_back(static_cast<char>(c));
    }
    return out;
}

std::string format_ipv4(const uint8_t bytes[4]) {
    char buf[16] = {};
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", static_cast<unsigned>(bytes[0]),
                  static_cast<unsigned>(bytes[1]), static_cast<unsigned>(bytes[2]),
                  static_cast<unsigned>(bytes[3]));
    return std::string(buf);
}

bool encode_dns_name(std::string_view qname, std::vector<uint8_t> &out) {
    while (!qname.empty() && qname.back() == '.') qname.remove_suffix(1);
    if (qname.empty() || qname.size() > kMaxDnsNameLen) return false;
    size_t pos = 0;
    size_t wire_bytes = 0;
    while (pos < qname.size()) {
        size_t dot = qname.find('.', pos);
        if (dot == std::string_view::npos) dot = qname.size();
        const size_t label_len = dot - pos;
        if (label_len == 0 || label_len > kMaxDnsLabelLen) return false;
        wire_bytes += 1 + label_len;
        if (wire_bytes + 1 > kMaxDnsNameLen) return false;
        out.push_back(static_cast<uint8_t>(label_len));
        for (size_t i = pos; i < dot; ++i) {
            out.push_back(static_cast<uint8_t>(qname[i]));
        }
        pos = (dot < qname.size()) ? (dot + 1) : dot;
    }
    out.push_back(0);
    return true;
}

}  // namespace

std::vector<uint8_t> build_mdns_query(std::string_view qname, uint16_t qtype,
                                      bool unicast_response) {
    std::vector<uint8_t> pkt;
    pkt.reserve(12 + qname.size() + 6);
    // RFC 6762 header: ID=0, FLAGS=0 (standard query), QDCOUNT=1, AN/NS/AR=0.
    append_be16(pkt, 0x0000u);
    append_be16(pkt, 0x0000u);
    append_be16(pkt, 0x0001u);
    append_be16(pkt, 0x0000u);
    append_be16(pkt, 0x0000u);
    append_be16(pkt, 0x0000u);
    if (!encode_dns_name(qname, pkt)) return {};
    append_be16(pkt, qtype);
    append_be16(pkt, unicast_response ? kDnsClassUnicastResponse : kDnsClassIn);
    return pkt;
}

std::vector<uint8_t> build_mdns_googlecast_query(bool unicast_response) {
    return build_mdns_query(kGoogleCastServiceName, kDnsTypePtr, unicast_response);
}

bool decode_dns_name(const uint8_t *packet, size_t packet_len, size_t offset, std::string &out_name,
                     size_t &next_offset) {
    out_name.clear();
    if (!packet || offset >= packet_len) return false;

    size_t cur = offset;
    size_t jumps = 0;
    bool jumped = false;
    std::array<size_t, kMaxDnsPointerJumps> visited{};

    while (cur < packet_len) {
        const uint8_t len = packet[cur];
        if (len == 0u) {
            if (!jumped) next_offset = cur + 1;
            return true;
        }
        const uint8_t tag = static_cast<uint8_t>(len & 0xC0u);
        if (tag == 0xC0u) {
            if (cur + 1 >= packet_len) return false;
            const size_t ptr =
                (static_cast<size_t>(len & 0x3Fu) << 8) | static_cast<size_t>(packet[cur + 1]);
            if (ptr >= packet_len || ptr == cur) return false;
            if (jumps >= kMaxDnsPointerJumps) return false;
            for (size_t i = 0; i < jumps; ++i) {
                if (visited[i] == ptr) return false;
            }
            visited[jumps++] = ptr;
            if (!jumped) {
                next_offset = cur + 2;
                jumped = true;
            }
            cur = ptr;
            continue;
        }
        if (tag != 0x00u) {
            // Reserved EDNS/extended label types (0x40, 0x80) are rejected.
            return false;
        }
        if (len > kMaxDnsLabelLen) return false;
        if (cur + 1 + len > packet_len) return false;
        if (!out_name.empty()) {
            if (out_name.size() + 1 > kMaxDnsNameLen) return false;
            out_name.push_back('.');
        }
        if (out_name.size() + len > kMaxDnsNameLen) return false;
        for (size_t i = 0; i < len; ++i) {
            out_name.push_back(static_cast<char>(packet[cur + 1 + i]));
        }
        cur += 1 + len;
    }
    return false;
}

MdnsCastAccumulator::MdnsCastAccumulator(bool allow_loopback_for_tests)
    : allow_loopback_(allow_loopback_for_tests) {}

void MdnsCastAccumulator::clear() {
    instances_.clear();
    srv_records_.clear();
    txt_records_.clear();
    a_records_.clear();
}

bool MdnsCastAccumulator::ingest_packet(const uint8_t *data, size_t len) {
    if (!data || len < 12) return false;

    const uint16_t flags = read_be16(data + 2);
    const bool is_response = (flags & 0x8000u) != 0u;
    const uint16_t rcode = static_cast<uint16_t>(flags & 0x000Fu);
    if (!is_response || rcode != 0u) return false;

    const uint16_t qdcount = read_be16(data + 4);
    const uint16_t ancount = read_be16(data + 6);
    const uint16_t nscount = read_be16(data + 8);
    const uint16_t arcount = read_be16(data + 10);

    size_t offset = 12;
    for (uint16_t i = 0; i < qdcount; ++i) {
        std::string qname;
        if (!decode_dns_name(data, len, offset, qname, offset)) return false;
        if (offset + 4 > len) return false;
        offset += 4;  // QTYPE + QCLASS
    }

    const uint32_t total_rr =
        static_cast<uint32_t>(ancount) + static_cast<uint32_t>(nscount) +
        static_cast<uint32_t>(arcount);
    const uint32_t authority_start = static_cast<uint32_t>(ancount);
    const uint32_t additional_start = authority_start + static_cast<uint32_t>(nscount);

    struct StagedPtr {
        std::string instance;
        bool goodbye = false;
    };
    struct StagedSrv {
        std::string instance;
        SrvRecord rec;
        bool goodbye = false;
    };
    struct StagedTxt {
        std::string instance;
        TxtRecord rec;
        bool goodbye = false;
    };
    struct StagedA {
        std::string host;
        std::string ip;
        bool goodbye = false;
    };

    std::vector<StagedPtr> staged_ptrs;
    std::vector<StagedSrv> staged_srvs;
    std::vector<StagedTxt> staged_txts;
    std::vector<StagedA> staged_as;
    std::set<std::string> packet_instances;

    // Validate and stage the entire packet before mutating accumulator state.
    for (uint32_t i = 0; i < total_rr; ++i) {
        std::string rr_name;
        if (!decode_dns_name(data, len, offset, rr_name, offset)) return false;
        if (offset + 10 > len) return false;

        const uint16_t rr_type = read_be16(data + offset);
        const uint16_t rr_class = static_cast<uint16_t>(read_be16(data + offset + 2) & 0x7FFFu);
        const uint32_t rr_ttl = read_be32(data + offset + 4);
        const uint16_t rdlength = read_be16(data + offset + 8);
        offset += 10;

        if (offset + rdlength > len) return false;
        const size_t rdata_offset = offset;
        offset += rdlength;

        // Ignore Authority section records (process Answers + Additional only).
        const bool in_authority = (i >= authority_start && i < additional_start);
        if (in_authority || rr_class != kDnsClassIn) continue;

        const bool is_goodbye = (rr_ttl == 0u);
        const std::string lower_name = to_lower_ascii(rr_name);

        if (rr_type == kDnsTypePtr) {
            if (lower_name != kGoogleCastServiceName) continue;
            std::string ptr_target;
            size_t ptr_next = 0;
            if (!decode_dns_name(data, len, rdata_offset, ptr_target, ptr_next)) return false;
            if (ptr_next != rdata_offset + rdlength) return false;
            const std::string lower_inst = to_lower_ascii(ptr_target);
            if (!lower_inst.empty()) {
                staged_ptrs.push_back(StagedPtr{lower_inst, is_goodbye});
                if (!is_goodbye) packet_instances.insert(lower_inst);
            }
        } else if (rr_type == kDnsTypeSrv) {
            if (rdlength < 6) return false;
            const uint16_t port = read_be16(data + rdata_offset + 4);
            std::string target;
            size_t target_next = 0;
            if (!decode_dns_name(data, len, rdata_offset + 6, target, target_next)) return false;
            if (target_next != rdata_offset + rdlength) return false;
            if (!is_googlecast_instance(lower_name) &&
                instances_.find(lower_name) == instances_.end() &&
                packet_instances.find(lower_name) == packet_instances.end()) {
                continue;
            }
            if (is_goodbye) {
                staged_srvs.push_back(StagedSrv{lower_name, SrvRecord{}, true});
                continue;
            }
            if (port == 0u || target.empty()) continue;
            staged_srvs.push_back(StagedSrv{lower_name, SrvRecord{port, to_lower_ascii(target)}, false});
        } else if (rr_type == kDnsTypeTxt) {
            TxtRecord txt;
            size_t pos = rdata_offset;
            const size_t end = rdata_offset + rdlength;
            while (pos < end) {
                const uint8_t entry_len = data[pos++];
                if (pos + entry_len > end) return false;
                const std::string_view entry(reinterpret_cast<const char *>(data + pos), entry_len);
                pos += entry_len;
                const size_t eq = entry.find('=');
                if (eq == std::string_view::npos || eq == 0) continue;
                const std::string_view key = entry.substr(0, eq);
                const std::string_view val = entry.substr(eq + 1);
                if (key == "id") {
                    txt.id = sanitize_device_id(val);
                } else if (key == "fn") {
                    txt.friendly_name = sanitize_cast_label(val, kMaxCastFriendlyNameBytes);
                } else if (key == "md") {
                    txt.model_name = sanitize_cast_label(val, kMaxCastModelNameBytes);
                } else if (key == "ca") {
                    uint32_t ca_val = 0;
                    if (parse_uint32_decimal(val, ca_val)) {
                        txt.capabilities = ca_val;
                        txt.has_ca = true;
                    }
                }
            }
            if (!is_googlecast_instance(lower_name) &&
                instances_.find(lower_name) == instances_.end() &&
                packet_instances.find(lower_name) == packet_instances.end()) {
                continue;
            }
            staged_txts.push_back(StagedTxt{lower_name, std::move(txt), is_goodbye});
        } else if (rr_type == kDnsTypeA) {
            if (rdlength != 4) return false;
            const std::string ip = format_ipv4(data + rdata_offset);
            if (is_goodbye) {
                staged_as.push_back(StagedA{lower_name, ip, true});
            } else if (is_allowed_cast_target_ip(ip, allow_loopback_)) {
                staged_as.push_back(StagedA{lower_name, ip, false});
            }
        }
    }

    // Commit staged records with strict per-table entry cap (kMaxMdnsTableEntries = 128).
    for (const auto &p : staged_ptrs) {
        if (p.goodbye) {
            instances_.erase(p.instance);
            srv_records_.erase(p.instance);
            txt_records_.erase(p.instance);
        } else if (instances_.find(p.instance) != instances_.end() ||
                   instances_.size() < kMaxMdnsTableEntries) {
            instances_.insert(p.instance);
        }
    }
    for (auto &s : staged_srvs) {
        if (s.goodbye) {
            srv_records_.erase(s.instance);
            continue;
        }
        if (is_googlecast_instance(s.instance) &&
            (instances_.find(s.instance) != instances_.end() ||
             instances_.size() < kMaxMdnsTableEntries)) {
            instances_.insert(s.instance);
        }
        if (srv_records_.find(s.instance) != srv_records_.end() ||
            srv_records_.size() < kMaxMdnsTableEntries) {
            srv_records_[s.instance] = std::move(s.rec);
        }
    }
    for (auto &t : staged_txts) {
        if (t.goodbye) {
            txt_records_.erase(t.instance);
            continue;
        }
        if (is_googlecast_instance(t.instance) &&
            (instances_.find(t.instance) != instances_.end() ||
             instances_.size() < kMaxMdnsTableEntries)) {
            instances_.insert(t.instance);
        }
        if (txt_records_.find(t.instance) != txt_records_.end() ||
            txt_records_.size() < kMaxMdnsTableEntries) {
            txt_records_[t.instance] = std::move(t.rec);
        }
    }
    for (auto &a : staged_as) {
        if (a.goodbye) {
            a_records_.erase(a.host);
        } else if (a_records_.find(a.host) != a_records_.end() ||
                   a_records_.size() < kMaxMdnsTableEntries) {
            a_records_[a.host] = std::move(a.ip);
        }
    }

    return true;
}

std::vector<CastDevice> MdnsCastAccumulator::video_devices() const {
    std::map<std::string, CastDevice> dedup;
    for (const std::string &inst : instances_) {
        const auto srv_it = srv_records_.find(inst);
        const auto txt_it = txt_records_.find(inst);
        if (srv_it == srv_records_.end() || txt_it == txt_records_.end()) continue;

        const TxtRecord &txt = txt_it->second;
        // Strict video-out filter: exclude audio-only receivers (Nest Mini, Chromecast Audio).
        if (!txt.has_ca || (txt.capabilities & caps::kVideoOut) == 0u) continue;
        if (txt.id.empty()) continue;

        const auto a_it = a_records_.find(srv_it->second.target);
        if (a_it == a_records_.end() || a_it->second.empty()) continue;

        CastDevice dev;
        dev.id = txt.id;
        dev.friendly_name =
            txt.friendly_name.empty() ? sanitize_cast_label(inst, kMaxCastFriendlyNameBytes)
                                      : txt.friendly_name;
        dev.model_name = txt.model_name;
        dev.ip = a_it->second;
        dev.port = srv_it->second.port;
        dev.capabilities = txt.capabilities;
        if (!dev.valid() || !dev.supports_video()) continue;

        dedup[dev.id] = std::move(dev);
    }

    std::vector<CastDevice> out;
    out.reserve(dedup.size());
    for (auto &kv : dedup) {
        out.push_back(std::move(kv.second));
    }
    std::sort(out.begin(), out.end(), [](const CastDevice &a, const CastDevice &b) {
        if (a.friendly_name != b.friendly_name) return a.friendly_name < b.friendly_name;
        return a.id < b.id;
    });
    if (out.size() > kMaxCastDiscoveredDevices) out.resize(kMaxCastDiscoveredDevices);
    return out;
}

std::vector<std::string> MdnsCastAccumulator::unresolved_instances() const {
    std::vector<std::string> out;
    for (const std::string &inst : instances_) {
        if (srv_records_.find(inst) == srv_records_.end() ||
            txt_records_.find(inst) == txt_records_.end()) {
            out.push_back(inst);
        }
    }
    return out;
}

std::vector<std::string> MdnsCastAccumulator::unresolved_targets() const {
    std::set<std::string> missing;
    for (const auto &kv : srv_records_) {
        if (!kv.second.target.empty() && a_records_.find(kv.second.target) == a_records_.end()) {
            missing.insert(kv.second.target);
        }
    }
    return std::vector<std::string>(missing.begin(), missing.end());
}

std::vector<CastDevice> parse_mdns_cast_packet(const uint8_t *data, size_t len,
                                               bool allow_loopback_for_tests) {
    MdnsCastAccumulator acc(allow_loopback_for_tests);
    if (!acc.ingest_packet(data, len)) return {};
    return acc.video_devices();
}

}  // namespace xs::cast
