// Host unit tests for RFC 1035/6762 mDNS Google Cast query builder and response parser.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "cast_config.hpp"
#include "mdns_parser.hpp"

namespace {

using namespace xs::cast;

void append_be16(std::vector<uint8_t> &b, uint16_t v) {
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    b.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void append_be32(std::vector<uint8_t> &b, uint32_t v) {
    b.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    b.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void append_raw_name(std::vector<uint8_t> &b, const std::string &name) {
    size_t pos = 0;
    while (pos < name.size()) {
        size_t dot = name.find('.', pos);
        if (dot == std::string::npos) dot = name.size();
        const size_t len = dot - pos;
        b.push_back(static_cast<uint8_t>(len));
        for (size_t i = pos; i < dot; ++i) b.push_back(static_cast<uint8_t>(name[i]));
        pos = dot < name.size() ? dot + 1 : dot;
    }
    b.push_back(0);
}

void append_rr_header(std::vector<uint8_t> &b, const std::string &name, uint16_t type,
                      uint16_t rr_class, uint32_t ttl, const std::vector<uint8_t> &rdata) {
    append_raw_name(b, name);
    append_be16(b, type);
    append_be16(b, rr_class);
    append_be32(b, ttl);
    append_be16(b, static_cast<uint16_t>(rdata.size()));
    b.insert(b.end(), rdata.begin(), rdata.end());
}

std::vector<uint8_t> make_txt_rdata(const std::vector<std::string> &entries) {
    std::vector<uint8_t> out;
    for (const auto &e : entries) {
        out.push_back(static_cast<uint8_t>(e.size()));
        out.insert(out.end(), e.begin(), e.end());
    }
    return out;
}

std::vector<uint8_t> make_srv_rdata(uint16_t prio, uint16_t weight, uint16_t port,
                                    const std::string &target) {
    std::vector<uint8_t> out;
    append_be16(out, prio);
    append_be16(out, weight);
    append_be16(out, port);
    append_raw_name(out, target);
    return out;
}

std::vector<uint8_t> make_dns_header(uint16_t flags, uint16_t qd, uint16_t an, uint16_t ns,
                                     uint16_t ar) {
    std::vector<uint8_t> out;
    append_be16(out, 0x0000u);
    append_be16(out, flags);
    append_be16(out, qd);
    append_be16(out, an);
    append_be16(out, ns);
    append_be16(out, ar);
    return out;
}

void test_query_builders() {
    const auto q_qu = build_mdns_googlecast_query(true);
    assert(q_qu.size() == 12 + 24 + 4);
    assert(q_qu[0] == 0 && q_qu[1] == 0);
    assert(q_qu[2] == 0 && q_qu[3] == 0);
    assert(q_qu[4] == 0 && q_qu[5] == 1);  // QDCOUNT = 1

    std::string decoded;
    size_t next = 0;
    assert(decode_dns_name(q_qu.data(), q_qu.size(), 12, decoded, next));
    assert(decoded == "_googlecast._tcp.local");
    assert(next + 4 == q_qu.size());
    assert(q_qu[next] == 0x00 && q_qu[next + 1] == 12);     // QTYPE = PTR
    assert(q_qu[next + 2] == 0x80 && q_qu[next + 3] == 0x01);  // QCLASS = IN + QU

    const auto q_mc = build_mdns_googlecast_query(false);
    assert(q_mc.size() == q_qu.size());
    assert(q_mc[next + 2] == 0x00 && q_mc[next + 3] == 0x01);  // multicast response

    // Invalid empty name fails cleanly.
    assert(build_mdns_query("", kDnsTypePtr, true).empty());
}

void test_chromecast_and_nest_hub_video_devices_and_audio_filter() {
    // Packet containing 3 real-world Cast device responses:
    // 1. Chromecast with Google TV (ca=4101 -> bit 0 set: VIDEO_OUT, port=8009)
    // 2. Google Nest Hub (ca=4101 -> bit 0 set: VIDEO_OUT, non-default port=8010)
    // 3. Google Nest Mini (ca=4100 -> bit 0 clear: AUDIO_OUT only -> MUST BE FILTERED OUT!)
    auto pkt = make_dns_header(0x8400u, 0, 3, 0, 9);

    const std::string inst_cc = "Chromecast-aaa111._googlecast._tcp.local";
    const std::string inst_hub = "Google-Nest-Hub-bbb222._googlecast._tcp.local";
    const std::string inst_mini = "Google-Nest-Mini-ccc333._googlecast._tcp.local";

    // Answers: 3 PTR records
    for (const auto &inst : {inst_cc, inst_hub, inst_mini}) {
        std::vector<uint8_t> rdata;
        append_raw_name(rdata, inst);
        append_rr_header(pkt, "_googlecast._tcp.local", kDnsTypePtr, kDnsClassIn, 120, rdata);
    }

    // Additional: SRV + TXT + A for each device
    append_rr_header(pkt, inst_cc, kDnsTypeSrv, 0x8001u, 120,
                     make_srv_rdata(0, 0, 8009, "aaa111.local"));
    append_rr_header(pkt, inst_cc, kDnsTypeTxt, 0x8001u, 120,
                     make_txt_rdata({"id=a1b2c3d4e5f60718293a4b5c6d7e8f90",
                                     "fn=Living Room TV", "md=Chromecast", "ca=4101"}));
    append_rr_header(pkt, "aaa111.local", kDnsTypeA, 0x8001u, 120, {192, 168, 1, 42});

    append_rr_header(pkt, inst_hub, kDnsTypeSrv, 0x8001u, 120,
                     make_srv_rdata(0, 0, 8010, "bbb222.local"));
    append_rr_header(pkt, inst_hub, kDnsTypeTxt, 0x8001u, 120,
                     make_txt_rdata({"id=11223344556677889900aabbccddeeff",
                                     "fn=Kitchen Display", "md=Google Nest Hub", "ca=200709"}));
    append_rr_header(pkt, "bbb222.local", kDnsTypeA, 0x8001u, 120, {10, 0, 0, 55});

    // Nest Mini: ca=4100 (0x1004 = AUDIO_OUT, NO VIDEO_OUT!)
    append_rr_header(pkt, inst_mini, kDnsTypeSrv, 0x8001u, 120,
                     make_srv_rdata(0, 0, 8009, "ccc333.local"));
    append_rr_header(pkt, inst_mini, kDnsTypeTxt, 0x8001u, 120,
                     make_txt_rdata({"id=deadbeef00112233445566778899aabb",
                                     "fn=Bedroom Speaker", "md=Google Nest Mini", "ca=4100"}));
    append_rr_header(pkt, "ccc333.local", kDnsTypeA, 0x8001u, 120, {192, 168, 1, 99});

    const auto devices = parse_mdns_cast_packet(pkt.data(), pkt.size());
    assert(devices.size() == 2);

    // Sorted alphabetically by friendly_name.
    assert(devices[0].friendly_name == "Kitchen Display");
    assert(devices[0].model_name == "Google Nest Hub");
    assert(devices[0].id == "11223344556677889900aabbccddeeff");
    assert(devices[0].ip == "10.0.0.55");
    assert(devices[0].port == 8010);
    assert(devices[0].supports_video());

    assert(devices[1].friendly_name == "Living Room TV");
    assert(devices[1].model_name == "Chromecast");
    assert(devices[1].id == "a1b2c3d4e5f60718293a4b5c6d7e8f90");
    assert(devices[1].ip == "192.168.1.42");
    assert(devices[1].port == 8009);
    assert(devices[1].supports_video());
}

void test_compression_pointers_and_loop_dos_rejection() {
    // 1. Valid compressed packet: PTR + SRV + TXT + A using RFC 1035 compression pointers.
    auto pkt = make_dns_header(0x8400u, 0, 1, 0, 3);
    const size_t svc_off = pkt.size();  // 12
    append_raw_name(pkt, "_googlecast._tcp.local");
    append_be16(pkt, kDnsTypePtr);
    append_be16(pkt, kDnsClassIn);
    append_be32(pkt, 120);
    // PTR rdata: "TV-1" + pointer to svc_off (0xC00C)
    std::vector<uint8_t> ptr_rdata = {4, 'T', 'V', '-', '1', 0xC0u, static_cast<uint8_t>(svc_off)};
    append_be16(pkt, static_cast<uint16_t>(ptr_rdata.size()));
    const size_t inst_off = pkt.size();
    pkt.insert(pkt.end(), ptr_rdata.begin(), ptr_rdata.end());

    // SRV using pointer to inst_off
    pkt.push_back(0xC0u);
    pkt.push_back(static_cast<uint8_t>(inst_off));
    append_be16(pkt, kDnsTypeSrv);
    append_be16(pkt, 0x8001u);
    append_be32(pkt, 120);
    std::vector<uint8_t> srv_rdata;
    append_be16(srv_rdata, 0);
    append_be16(srv_rdata, 0);
    append_be16(srv_rdata, 8009);
    // target: "tv1" + pointer to ".local" inside svc_off ("_googlecast"(12) + "_tcp"(5) = +17)
    const size_t local_off = svc_off + 12 + 5;
    srv_rdata.push_back(3);
    srv_rdata.push_back('t');
    srv_rdata.push_back('v');
    srv_rdata.push_back('1');
    srv_rdata.push_back(0xC0u);
    srv_rdata.push_back(static_cast<uint8_t>(local_off));
    append_be16(pkt, static_cast<uint16_t>(srv_rdata.size()));
    const size_t target_off = pkt.size() + 6;
    pkt.insert(pkt.end(), srv_rdata.begin(), srv_rdata.end());

    // TXT using pointer to inst_off
    pkt.push_back(0xC0u);
    pkt.push_back(static_cast<uint8_t>(inst_off));
    append_be16(pkt, kDnsTypeTxt);
    append_be16(pkt, 0x8001u);
    append_be32(pkt, 120);
    const auto txt_rdata = make_txt_rdata({"id=fedcba9876543210", "fn=Compressed TV", "md=LG webOS", "ca=1"});
    append_be16(pkt, static_cast<uint16_t>(txt_rdata.size()));
    pkt.insert(pkt.end(), txt_rdata.begin(), txt_rdata.end());

    // A using pointer to target_off
    pkt.push_back(0xC0u);
    pkt.push_back(static_cast<uint8_t>(target_off));
    append_be16(pkt, kDnsTypeA);
    append_be16(pkt, 0x8001u);
    append_be32(pkt, 120);
    append_be16(pkt, 4);
    pkt.insert(pkt.end(), {172, 16, 4, 20});

    const auto devs = parse_mdns_cast_packet(pkt.data(), pkt.size());
    assert(devs.size() == 1);
    assert(devs[0].friendly_name == "Compressed TV");
    assert(devs[0].ip == "172.16.4.20");
    assert(devs[0].port == 8009);

    // 2. Direct self-pointer loop (0xC0 0x0C at offset 12) MUST be rejected.
    auto self_loop = make_dns_header(0x8400u, 0, 1, 0, 0);
    self_loop.push_back(0xC0u);
    self_loop.push_back(0x0Cu);
    std::string name;
    size_t next = 0;
    assert(!decode_dns_name(self_loop.data(), self_loop.size(), 12, name, next));

    // 3. Two-node mutual pointer cycle (12 -> 14 -> 12) MUST be rejected.
    auto mutual_loop = make_dns_header(0x8400u, 0, 1, 0, 0);
    mutual_loop.insert(mutual_loop.end(), {0xC0u, 0x0Eu, 0xC0u, 0x0Cu});
    assert(!decode_dns_name(mutual_loop.data(), mutual_loop.size(), 12, name, next));

    // 4. Chain exceeding 16 pointer jumps (17 jumps) MUST be rejected.
    auto long_chain = make_dns_header(0x8400u, 0, 1, 0, 0);
    for (int i = 0; i < 17; ++i) {
        const uint8_t target = static_cast<uint8_t>(12 + (i + 1) * 2);
        long_chain.push_back(0xC0u);
        long_chain.push_back(target);
    }
    long_chain.push_back(0x00u);  // terminator after 17th hop
    assert(!decode_dns_name(long_chain.data(), long_chain.size(), 12, name, next));

    // 5. Chain of exactly 16 pointer jumps succeeds cleanly.
    auto ok_chain = make_dns_header(0x8400u, 0, 1, 0, 0);
    for (int i = 0; i < 16; ++i) {
        const uint8_t target = static_cast<uint8_t>(12 + (i + 1) * 2);
        ok_chain.push_back(0xC0u);
        ok_chain.push_back(target);
    }
    ok_chain.insert(ok_chain.end(), {2, 'o', 'k', 0});
    assert(decode_dns_name(ok_chain.data(), ok_chain.size(), 12, name, next));
    assert(name == "ok");
    assert(next == 14);
}

void test_sanitization_truncation_and_public_ip_rejection() {
    // 1. TXT sanitization: strips control chars and caps fn/md to 64 bytes.
    const std::string long_fn(100, 'A');
    const std::string dirty_md = std::string("Nest\x01\x02\r\nHub\x7f") + std::string(80, 'B');
    auto pkt = make_dns_header(0x8400u, 0, 1, 0, 3);
    const std::string inst = "Dev-1._googlecast._tcp.local";
    std::vector<uint8_t> ptr_rdata;
    append_raw_name(ptr_rdata, inst);
    append_rr_header(pkt, "_googlecast._tcp.local", kDnsTypePtr, kDnsClassIn, 120, ptr_rdata);
    append_rr_header(pkt, inst, kDnsTypeSrv, 0x8001u, 120,
                     make_srv_rdata(0, 0, 8009, "dev1.local"));
    append_rr_header(pkt, inst, kDnsTypeTxt, 0x8001u, 120,
                     make_txt_rdata({"id=abc123", "fn=\x1b[31m" + long_fn, "md=" + dirty_md, "ca=5"}));
    append_rr_header(pkt, "dev1.local", kDnsTypeA, 0x8001u, 120, {169, 254, 12, 34});

    const auto devs = parse_mdns_cast_packet(pkt.data(), pkt.size());
    assert(devs.size() == 1);
    assert(devs[0].friendly_name.size() == kMaxCastFriendlyNameBytes);
    assert(devs[0].model_name.size() == kMaxCastModelNameBytes);
    for (unsigned char c : devs[0].friendly_name) assert(c >= 0x20u && c != 0x7Fu);
    for (unsigned char c : devs[0].model_name) assert(c >= 0x20u && c != 0x7Fu);
    assert(devs[0].ip == "169.254.12.34");

    // 2. Public IPv4 in A record MUST be rejected (LAN/link-local only!).
    auto pub_pkt = make_dns_header(0x8400u, 0, 1, 0, 3);
    append_rr_header(pub_pkt, "_googlecast._tcp.local", kDnsTypePtr, kDnsClassIn, 120, ptr_rdata);
    append_rr_header(pub_pkt, inst, kDnsTypeSrv, 0x8001u, 120,
                     make_srv_rdata(0, 0, 8009, "dev1.local"));
    append_rr_header(pub_pkt, inst, kDnsTypeTxt, 0x8001u, 120,
                     make_txt_rdata({"id=abc123", "fn=Spoofed", "md=Fake", "ca=1"}));
    append_rr_header(pub_pkt, "dev1.local", kDnsTypeA, 0x8001u, 120, {8, 8, 8, 8});
    assert(parse_mdns_cast_packet(pub_pkt.data(), pub_pkt.size()).empty());

    // 3. Truncated packets fail cleanly without out-of-bounds reads (verified under ASan).
    for (size_t cut = 0; cut < pkt.size(); ++cut) {
        MdnsCastAccumulator acc;
        (void)acc.ingest_packet(pkt.data(), cut);
    }

    // 4. Multi-packet split delivery (PTR in pkt1, SRV+TXT+A in pkt2) resolves cleanly.
    auto p1 = make_dns_header(0x8400u, 0, 1, 0, 0);
    append_rr_header(p1, "_googlecast._tcp.local", kDnsTypePtr, kDnsClassIn, 120, ptr_rdata);
    auto p2 = make_dns_header(0x8400u, 0, 3, 0, 0);
    append_rr_header(p2, inst, kDnsTypeSrv, 0x8001u, 120,
                     make_srv_rdata(0, 0, 8009, "dev1.local"));
    append_rr_header(p2, inst, kDnsTypeTxt, 0x8001u, 120,
                     make_txt_rdata({"id=split123", "fn=Split TV", "md=Google TV", "ca=1"}));
    append_rr_header(p2, "dev1.local", kDnsTypeA, 0x8001u, 120, {192, 168, 50, 10});

    MdnsCastAccumulator acc;
    assert(acc.ingest_packet(p1.data(), p1.size()));
    assert(acc.video_devices().empty());
    assert(acc.unresolved_instances().size() == 1);
    assert(acc.ingest_packet(p2.data(), p2.size()));
    assert(acc.unresolved_instances().empty());
    assert(acc.unresolved_targets().empty());
    const auto resolved = acc.video_devices();
    assert(resolved.size() == 1);
    assert(resolved[0].friendly_name == "Split TV");
    assert(resolved[0].ip == "192.168.50.10");

    // 5. Queries (QR=0) are rejected cleanly.
    const auto query = build_mdns_googlecast_query(true);
    assert(!acc.ingest_packet(query.data(), query.size()));
}

void test_non_cast_filter_goodbye_ttl_and_table_cap() {
    // 1. Non-Cast mDNS service (_airplay._tcp.local) MUST NOT pollute unresolved_targets() or instances.
    MdnsCastAccumulator acc;
    auto airplay = make_dns_header(0x8400u, 0, 2, 0, 0);
    const std::string ap_inst = "Apple-TV._airplay._tcp.local";
    append_rr_header(airplay, ap_inst, kDnsTypeSrv, 0x8001u, 120,
                     make_srv_rdata(0, 0, 7000, "appletv.local"));
    append_rr_header(airplay, ap_inst, kDnsTypeTxt, 0x8001u, 120,
                     make_txt_rdata({"id=ap1", "fn=Apple TV", "md=AppleTV", "ca=1"}));
    assert(acc.ingest_packet(airplay.data(), airplay.size()));
    assert(acc.unresolved_instances().empty());
    assert(acc.unresolved_targets().empty());
    assert(acc.video_devices().empty());

    // 2. RFC 6762 TTL == 0 goodbye record evicts an existing device and never advertises a new one.
    const std::string inst = "Nest-Hub-1._googlecast._tcp.local";
    std::vector<uint8_t> ptr_rdata;
    append_raw_name(ptr_rdata, inst);
    auto live = make_dns_header(0x8400u, 0, 1, 0, 3);
    append_rr_header(live, "_googlecast._tcp.local", kDnsTypePtr, kDnsClassIn, 120, ptr_rdata);
    append_rr_header(live, inst, kDnsTypeSrv, 0x8001u, 120,
                     make_srv_rdata(0, 0, 8009, "nesthub1.local"));
    append_rr_header(live, inst, kDnsTypeTxt, 0x8001u, 120,
                     make_txt_rdata({"id=hub01", "fn=Nest Hub", "md=Google Nest Hub", "ca=1"}));
    append_rr_header(live, "nesthub1.local", kDnsTypeA, 0x8001u, 120, {192, 168, 1, 77});
    assert(acc.ingest_packet(live.data(), live.size()));
    assert(acc.video_devices().size() == 1);

    auto goodbye = make_dns_header(0x8400u, 0, 1, 0, 0);
    append_rr_header(goodbye, "_googlecast._tcp.local", kDnsTypePtr, kDnsClassIn, 0, ptr_rdata);
    assert(acc.ingest_packet(goodbye.data(), goodbye.size()));
    assert(acc.video_devices().empty());

    // Goodbye-only packet for a new device must not register it.
    auto goodbye_only = make_dns_header(0x8400u, 0, 1, 0, 3);
    append_rr_header(goodbye_only, "_googlecast._tcp.local", kDnsTypePtr, kDnsClassIn, 0, ptr_rdata);
    append_rr_header(goodbye_only, inst, kDnsTypeSrv, 0x8001u, 0,
                     make_srv_rdata(0, 0, 8009, "nesthub1.local"));
    append_rr_header(goodbye_only, inst, kDnsTypeTxt, 0x8001u, 0,
                     make_txt_rdata({"id=hub01", "fn=Nest Hub", "md=Google Nest Hub", "ca=1"}));
    append_rr_header(goodbye_only, "nesthub1.local", kDnsTypeA, 0x8001u, 0, {192, 168, 1, 77});
    assert(acc.ingest_packet(goodbye_only.data(), goodbye_only.size()));
    assert(acc.video_devices().empty());

    // 3. Partial-packet atomicity: malformed 2nd RR must not commit 1st RR.
    MdnsCastAccumulator atomic_acc;
    auto bad_second = make_dns_header(0x8400u, 0, 2, 0, 0);
    append_rr_header(bad_second, "_googlecast._tcp.local", kDnsTypePtr, kDnsClassIn, 120, ptr_rdata);
    // Append truncated SRV record (rdlength=2 < 6).
    append_rr_header(bad_second, inst, kDnsTypeSrv, 0x8001u, 120, {0x00u, 0x01u});
    assert(!atomic_acc.ingest_packet(bad_second.data(), bad_second.size()));
    assert(atomic_acc.unresolved_instances().empty());

    // 4. Per-accumulator cap bounds map growth to <= 128 entries under noisy LAN flood.
    MdnsCastAccumulator flood_acc;
    for (int i = 0; i < 200; ++i) {
        auto flood = make_dns_header(0x8400u, 0, 1, 0, 0);
        std::vector<uint8_t> r;
        append_raw_name(r, "Flood-" + std::to_string(i) + "._googlecast._tcp.local");
        append_rr_header(flood, "_googlecast._tcp.local", kDnsTypePtr, kDnsClassIn, 120, r);
        assert(flood_acc.ingest_packet(flood.data(), flood.size()));
    }
    assert(flood_acc.unresolved_instances().size() == 128);
}

}  // namespace

int main() {
    test_query_builders();
    test_chromecast_and_nest_hub_video_devices_and_audio_filter();
    test_compression_pointers_and_loop_dos_rejection();
    test_sanitization_truncation_and_public_ip_rejection();
    test_non_cast_filter_goodbye_ttl_and_table_cap();
    std::printf("test_mdns_parser: all assertions passed\n");
    return 0;
}
