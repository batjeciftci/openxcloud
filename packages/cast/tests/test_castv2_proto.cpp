// Host unit + real loopback OpenSSL TLS E2E tests for CASTV2 protobuf codec,
// 20-byte input wire codec, LAN target validation, and CastV2Client.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cast_config.hpp"
#include "castv2_client.hpp"
#include "castv2_proto.hpp"
#include "google_cast_input_wire.hpp"
#include "domain/google_cast.hpp"

namespace {

using namespace xs;
using namespace xs::cast;

void test_cast_config_and_ip_validation() {
    assert(is_valid_cast_app_id("A1B2C3D4"));
    assert(is_valid_cast_app_id("00000000"));
    assert(is_valid_cast_app_id("DEADBEEF"));
    assert(!is_valid_cast_app_id(""));
    assert(!is_valid_cast_app_id("a1b2c3d4"));  // lowercase rejected
    assert(!is_valid_cast_app_id("A1B2C3D"));   // too short
    assert(!is_valid_cast_app_id("A1B2C3D45")); // too long
    assert(!is_valid_cast_app_id("A1B2C3DG"));  // non-hex

    assert(std::string_view(kDefaultGoogleCastAppId) == "771890A5");
    assert(resolve_cast_app_id("") == "771890A5");
    assert(resolve_cast_app_id("CAFEBABE") == "CAFEBABE");
    assert(resolve_cast_app_id("CAFEBABE", "12345678") == "CAFEBABE");
    assert(resolve_cast_app_id("invalid", "12345678") == "12345678");
    assert(resolve_cast_app_id("", "") == "");

    // RFC 1918 & IPv4 link-local allowed.
    assert(is_allowed_cast_target_ip("10.0.0.1"));
    assert(is_allowed_cast_target_ip("172.16.0.1"));
    assert(is_allowed_cast_target_ip("172.31.255.254"));
    assert(is_allowed_cast_target_ip("192.168.1.50"));
    assert(is_allowed_cast_target_ip("169.254.10.20"));

    // Public, multicast, CGNAT, malformed, and default-denied loopback rejected.
    assert(!is_allowed_cast_target_ip("8.8.8.8"));
    assert(!is_allowed_cast_target_ip("1.1.1.1"));
    assert(!is_allowed_cast_target_ip("172.32.0.1"));
    assert(!is_allowed_cast_target_ip("100.64.0.1"));
    assert(!is_allowed_cast_target_ip("224.0.0.251"));
    assert(!is_allowed_cast_target_ip("0.0.0.0"));
    assert(!is_allowed_cast_target_ip("192.168.01.1"));  // leading zero rejected
    assert(!is_allowed_cast_target_ip("192.168.1.1:8009"));
    assert(!is_allowed_cast_target_ip("127.0.0.1", false));
    assert(is_allowed_cast_target_ip("127.0.0.1", true));
    assert(!is_allowed_cast_target_ip("127.0.0.2", true));
}

void test_castv2_protobuf_and_framing() {
    // 1. Round-trip STRING message verifying required 0-value fields 1 (0x08 0x00) and 5 (0x28 0x00)
    // are explicitly emitted on the wire per proto2 CastMessage.
    const CastMessage ping = make_ping_message();
    std::vector<uint8_t> raw;
    assert(encode_cast_message(ping, raw));
    assert(raw.size() >= 6);
    assert(raw[0] == 0x08u && raw[1] == 0x00u);  // field 1 = protocol_version 0
    bool saw_field5_zero = false;
    for (size_t i = 0; i + 1 < raw.size(); ++i) {
        if (raw[i] == 0x28u && raw[i + 1] == 0x00u) saw_field5_zero = true;
    }
    assert(saw_field5_zero);

    CastMessage decoded;
    assert(decode_cast_message(raw.data(), raw.size(), decoded));
    assert(decoded.protocol_version == 0);
    assert(decoded.source_id == kCastPlatformSenderId);
    assert(decoded.destination_id == kCastPlatformReceiverId);
    assert(decoded.ns == kCastNamespaceHeartbeat);
    assert(decoded.payload_type == CastPayloadType::String);
    assert(decoded.payload_utf8 == R"({"type":"PING"})");

    // 2. Round-trip BINARY payload (field 5 = 1, field 7 = bytes).
    CastMessage bin;
    bin.source_id = "sender-1";
    bin.destination_id = "web-9";
    bin.ns = kCastNamespaceOpenXCloud;
    bin.payload_type = CastPayloadType::Binary;
    bin.payload_binary = {0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x42};
    std::vector<uint8_t> bin_raw;
    assert(encode_cast_message(bin, bin_raw));
    CastMessage bin_dec;
    assert(decode_cast_message(bin_raw.data(), bin_raw.size(), bin_dec));
    assert(bin_dec.payload_type == CastPayloadType::Binary);
    assert(bin_dec.payload_binary == bin.payload_binary);

    // 3. Unknown fields (varint, fixed64, len-delim, fixed32) skipped safely.
    std::vector<uint8_t> with_unknowns = raw;
    // field 10 varint = 150
    with_unknowns.push_back((10u << 3) | 0u);
    with_unknowns.push_back(0x96u);
    with_unknowns.push_back(0x01u);
    // field 11 fixed64 = 8 bytes
    with_unknowns.push_back((11u << 3) | 1u);
    for (int i = 0; i < 8; ++i) with_unknowns.push_back(static_cast<uint8_t>(i));
    // field 12 length-delimited = 3 bytes
    with_unknowns.push_back((12u << 3) | 2u);
    with_unknowns.push_back(3u);
    with_unknowns.insert(with_unknowns.end(), {'x', 'y', 'z'});
    // field 13 fixed32 = 4 bytes
    with_unknowns.push_back((13u << 3) | 5u);
    for (int i = 0; i < 4; ++i) with_unknowns.push_back(0xAAu);

    CastMessage unk_dec;
    assert(decode_cast_message(with_unknowns.data(), with_unknowns.size(), unk_dec));
    assert(unk_dec.payload_utf8 == ping.payload_utf8);

    // 4. Deprecated group wire type (3 or 4) MUST be rejected.
    std::vector<uint8_t> with_group = raw;
    with_group.push_back((14u << 3) | 3u);
    assert(!decode_cast_message(with_group.data(), with_group.size(), unk_dec));

    // 5. Truncated varint / truncated payload MUST be rejected.
    std::vector<uint8_t> trunc_varint = raw;
    trunc_varint.push_back((15u << 3) | 0u);
    trunc_varint.push_back(0x80u);  // unfinished varint
    assert(!decode_cast_message(trunc_varint.data(), trunc_varint.size(), unk_dec));

    // 5b. Protobuf field number > 2^29 - 1 (536870911) MUST be rejected (prevents 32-bit aliasing).
    std::vector<uint8_t> huge_field = raw;
    // Encode tag = ((1ULL << 32) | 1ULL) << 3 | 0 -> aliases field 1 if narrowed to uint32_t.
    uint64_t bad_tag = (((uint64_t{1} << 32) | 1ull) << 3);
    do {
        uint8_t b = static_cast<uint8_t>(bad_tag & 0x7Fu);
        bad_tag >>= 7;
        if (bad_tag != 0u) b |= 0x80u;
        huge_field.push_back(b);
    } while (bad_tag != 0u);
    huge_field.push_back(0u);
    assert(!decode_cast_message(huge_field.data(), huge_field.size(), unk_dec));

    // 6. Framing: 4-byte BE length prefix, 0-length & >65536 rejected, partial returns NeedMore.
    std::vector<uint8_t> framed;
    assert(frame_cast_message(ping, framed));
    assert(framed.size() == 4 + raw.size());
    size_t consumed = 0;
    CastMessage unframed;
    assert(try_unframe_cast_message(framed.data(), 3, unframed, consumed) ==
           FrameParseStatus::NeedMore);
    assert(try_unframe_cast_message(framed.data(), framed.size() - 1, unframed, consumed) ==
           FrameParseStatus::NeedMore);
    assert(try_unframe_cast_message(framed.data(), framed.size(), unframed, consumed) ==
           FrameParseStatus::Ok);
    assert(consumed == framed.size());
    assert(unframed.payload_utf8 == ping.payload_utf8);

    const uint8_t zero_hdr[4] = {0, 0, 0, 0};
    assert(try_unframe_cast_message(zero_hdr, 4, unframed, consumed) == FrameParseStatus::Invalid);

    const uint8_t oversize_hdr[4] = {0x00, 0x01, 0x00, 0x01};  // 65537 > 65536
    assert(try_unframe_cast_message(oversize_hdr, 4, unframed, consumed) ==
           FrameParseStatus::Invalid);

    // 7. RECEIVER_STATUS and LAUNCH_ERROR parsing.
    CastMessage status_msg;
    status_msg.source_id = kCastPlatformReceiverId;
    status_msg.destination_id = kCastPlatformSenderId;
    status_msg.ns = kCastNamespaceReceiver;
    status_msg.payload_utf8 =
        R"({"type":"RECEIVER_STATUS","requestId":2,"status":{"applications":[)"
        R"({"appId":"A1B2C3D4","displayName":"OpenXCloud","sessionId":"sess-99",)"
        R"("transportId":"web-42","namespaces":[{"name":"urn:x-cast:io.github.batjeciftci.openxcloud"}]}]}})";
    const auto status_ev = parse_cast_control_message(status_msg);
    assert(status_ev.kind == CastControlEvent::Kind::ReceiverStatus);
    assert(status_ev.request_id == 2);
    const CastRunningApp *app = status_ev.find_app("A1B2C3D4");
    assert(app != nullptr);
    assert(app->transport_id == "web-42");
    assert(app->session_id == "sess-99");
    assert(app->has_namespace(kCastNamespaceOpenXCloud));

    CastMessage err_msg = status_msg;
    err_msg.payload_utf8 = R"({"type":"LAUNCH_ERROR","requestId":3,"reason":"NOT_ALLOWED"})";
    const auto err_ev = parse_cast_control_message(err_msg);
    assert(err_ev.kind == CastControlEvent::Kind::LaunchError);
    assert(err_ev.error_reason == "NOT_ALLOWED");

    // 8. HIGH-1 regression: null and wrong-type JSON wire fields MUST NEVER throw type_error.
    {
        CastMessage m = status_msg;
        m.payload_utf8 =
            R"({"type":"RECEIVER_STATUS","requestId":"bad","status":{"applications":[)"
            R"({"appId":"A1B2C3D4","displayName":null,"sessionId":null,"transportId":123,)"
            R"("namespaces":[{"name":null},{"name":42},{"name":"urn:x-cast:io.github.batjeciftci.openxcloud"}]},)"
            R"({"appId":null,"displayName":true,"sessionId":[],"transportId":{}}]}})";
        const auto ev = parse_cast_control_message(m);
        assert(ev.kind == CastControlEvent::Kind::ReceiverStatus);
        assert(ev.applications.size() == 1);
        assert(ev.applications[0].app_id == "A1B2C3D4");
        assert(ev.applications[0].display_name.empty());
        assert(ev.applications[0].session_id.empty());
        assert(ev.applications[0].transport_id.empty());
        assert(ev.applications[0].has_namespace(kCastNamespaceOpenXCloud));

        m.payload_utf8 = R"({"type":null})";
        assert(parse_cast_control_message(m).kind == CastControlEvent::Kind::Unknown);

        m.payload_utf8 = R"({"type":123})";
        assert(parse_cast_control_message(m).kind == CastControlEvent::Kind::Unknown);

        m.payload_utf8 = R"({"type":"LAUNCH_ERROR","reason":null})";
        const auto le_null = parse_cast_control_message(m);
        assert(le_null.kind == CastControlEvent::Kind::LaunchError);
        assert(le_null.error_reason == "UNKNOWN");

        m.payload_utf8 = R"({"type":"LAUNCH_ERROR","reason":99})";
        assert(parse_cast_control_message(m).error_reason == "UNKNOWN");

        // Custom namespace with null type never throws.
        CastMessage custom = make_openxcloud_message("web-1", "sender-1", R"({"type":null})");
        assert(parse_cast_control_message(custom).kind == CastControlEvent::Kind::Unknown);
    }
}

void test_input_wire_codecs() {
    CastInputPacket in;
    in.seq = 0x12345678u;
    in.state.buttons = GamepadButton::kA | GamepadButton::kRB | GamepadButton::kUp;
    in.state.lt = 40000;
    in.state.rt = 65535;
    in.state.lx = -32767;
    in.state.ly = 16384;
    in.state.rx = 32767;
    in.state.ry = -1234;
    in.flags = kCastInputFlagKeepalive | kCastInputFlagKeyframe;

    // Route B 20-byte LE round-trip and exact byte layout verification.
    auto bin = encode_cast_input_binary(in);
    assert(bin.size() == 20);
    assert(bin[0] == 0x78u && bin[1] == 0x56u && bin[2] == 0x34u && bin[3] == 0x12u);
    assert(bin[18] == 0x03u && bin[19] == 0x00u);

    CastInputPacket dec_bin;
    assert(decode_cast_input_binary(bin.data(), bin.size(), dec_bin));
    assert(dec_bin.seq == in.seq);
    assert(gamepad_equal(dec_bin.state, in.state));
    assert(dec_bin.flags == in.flags);

    // Reject wrong length, unknown flags, or nonzero reserved byte.
    assert(!decode_cast_input_binary(bin.data(), 19, dec_bin));
    auto bad = bin;
    bad[18] = 0x04u;
    assert(!decode_cast_input_binary(bad.data(), bad.size(), dec_bin));
    bad = bin;
    bad[19] = 0x01u;
    assert(!decode_cast_input_binary(bad.data(), bad.size(), dec_bin));

    // Route A JSON fallback round-trip.
    const std::string js = encode_cast_input_json(in);
    CastInputPacket dec_js;
    assert(decode_cast_input_json(js, dec_js));
    assert(dec_js.seq == in.seq);
    assert(gamepad_equal(dec_js.state, in.state));
    assert(dec_js.flags == in.flags);

    assert(!decode_cast_input_json(R"({"type":"other","seq":1})", dec_js));
    assert(!decode_cast_input_json(R"({"type":"input","seq":-1,"b":0,"lt":0,"rt":0,"lx":0,"ly":0,"rx":0,"ry":0})", dec_js));
    // HIGH-1 regression: null and wrong-type fields in Route A JSON must return false, never throw.
    assert(!decode_cast_input_json(R"({"type":null,"seq":1,"b":0,"lt":0,"rt":0,"lx":0,"ly":0,"rx":0,"ry":0})", dec_js));
    assert(!decode_cast_input_json(R"({"type":42,"seq":1,"b":0,"lt":0,"rt":0,"lx":0,"ly":0,"rx":0,"ry":0})", dec_js));
    assert(!decode_cast_input_json(R"({"type":"input","seq":1,"b":0,"lt":0,"rt":0,"lx":0,"ly":0,"rx":0,"ry":0,"ka":null})", dec_js));
    assert(!decode_cast_input_json(R"({"type":"input","seq":1,"b":0,"lt":0,"rt":0,"lx":0,"ly":0,"rx":0,"ry":0,"kf":null})", dec_js));
    assert(!decode_cast_input_json(R"({"type":"input","seq":1,"b":0,"lt":0,"rt":0,"lx":0,"ly":0,"rx":0,"ry":0,"ka":"1"})", dec_js));
    assert(!decode_cast_input_json(R"({"type":"input","seq":1,"b":0,"lt":0,"rt":0,"lx":0,"ly":0,"rx":0,"ry":0,"kf":[]})", dec_js));
    assert(decode_cast_input_json(R"({"type":"input","seq":5,"b":0,"lt":0,"rt":0,"lx":0,"ly":0,"rx":0,"ry":0,"ka":true,"kf":false})", dec_js));
    assert(dec_js.flags == kCastInputFlagKeepalive);

    // Wrap-safe monotonic sequence comparator (RFC 1982).
    assert(is_newer_input_seq(1, 0, false));
    assert(is_newer_input_seq(2, 1, true));
    assert(!is_newer_input_seq(1, 1, true));
    assert(!is_newer_input_seq(1, 2, true));
    assert(is_newer_input_seq(0, 0xFFFFFFFFu, true));
    assert(!is_newer_input_seq(0xFFFFFFFFu, 0, true));
}

// Ephemeral in-memory self-signed RSA X.509 cert + key for real loopback OpenSSL TLS E2E tests.
struct EphemeralTlsCert {
    EVP_PKEY *pkey = nullptr;
    X509 *cert = nullptr;

    bool generate() {
        EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
        if (!kctx) return false;
        const bool ok_gen = EVP_PKEY_keygen_init(kctx) == 1 &&
                            EVP_PKEY_CTX_set_rsa_keygen_bits(kctx, 2048) == 1 &&
                            EVP_PKEY_keygen(kctx, &pkey) == 1;
        EVP_PKEY_CTX_free(kctx);
        if (!ok_gen || !pkey) return false;

        cert = X509_new();
        if (!cert) return false;
        X509_set_version(cert, 2);
        ASN1_INTEGER_set(X509_get_serialNumber(cert), 1);
        X509_gmtime_adj(X509_get_notBefore(cert), -60);
        X509_gmtime_adj(X509_get_notAfter(cert), 3600);
        X509_set_pubkey(cert, pkey);
        X509_NAME *name = X509_NAME_new();
        if (!name) return false;
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char *>("cast-test-receiver"),
                                   -1, -1, 0);
        X509_set_subject_name(cert, name);
        X509_set_issuer_name(cert, name);
        X509_NAME_free(name);
        return X509_sign(cert, pkey, EVP_sha256()) > 0;
    }

    ~EphemeralTlsCert() {
        if (cert) X509_free(cert);
        if (pkey) EVP_PKEY_free(pkey);
    }
};

class MockCastTlsServer {
public:
    bool start(bool reply_to_pings = true) {
        reply_to_pings_ = reply_to_pings;
        if (!cert_.generate()) return false;

        ctx_ = SSL_CTX_new(TLS_server_method());
        if (!ctx_) return false;
        if (SSL_CTX_set_min_proto_version(ctx_, TLS1_2_VERSION) != 1) return false;
        if (SSL_CTX_use_certificate(ctx_, cert_.cert) != 1) return false;
        if (SSL_CTX_use_PrivateKey(ctx_, cert_.pkey) != 1) return false;

        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listen_fd_ < 0) return false;
        const int one = 1;
        (void)::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(listen_fd_, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
            return false;
        }
        if (::listen(listen_fd_, 4) != 0) return false;

        socklen_t len = sizeof(addr);
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr *>(&addr), &len) != 0) return false;
        port_ = ntohs(addr.sin_port);

        thread_ = std::thread(&MockCastTlsServer::run, this);
        return true;
    }

    void stop() {
        stop_.store(true, std::memory_order_release);
        if (thread_.joinable()) thread_.join();
        if (listen_fd_ >= 0) {
            ::shutdown(listen_fd_, SHUT_RDWR);
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        if (ctx_) {
            SSL_CTX_free(ctx_);
            ctx_ = nullptr;
        }
    }

    ~MockCastTlsServer() { stop(); }

    uint16_t port() const { return port_; }
    bool saw_receiver_connect() const { return saw_receiver_connect_.load(std::memory_order_acquire); }
    bool saw_app_connect() const { return saw_app_connect_.load(std::memory_order_acquire); }
    bool saw_ping() const { return saw_ping_.load(std::memory_order_acquire); }
    bool saw_stop() const { return saw_stop_.load(std::memory_order_acquire); }
    std::string last_app_payload() const {
        std::lock_guard<std::mutex> lock(mu_);
        return last_app_payload_;
    }

private:
    static bool write_all(SSL *ssl, const std::vector<uint8_t> &buf) {
        size_t off = 0;
        while (off < buf.size()) {
            const int n = SSL_write(ssl, buf.data() + off, static_cast<int>(buf.size() - off));
            if (n <= 0) return false;
            off += static_cast<size_t>(n);
        }
        return true;
    }

    void run() {
        while (!stop_.load(std::memory_order_acquire)) {
            pollfd pfd{};
            pfd.fd = listen_fd_;
            pfd.events = POLLIN;
            const int rc = ::poll(&pfd, 1, 25);
            if (rc <= 0) continue;

            const int cfd = ::accept(listen_fd_, nullptr, nullptr);
            if (cfd < 0) continue;

            timeval tv{};
            tv.tv_sec = 0;
            tv.tv_usec = 50000;
            (void)::setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

            SSL *ssl = SSL_new(ctx_);
            SSL_set_fd(ssl, cfd);
            if (SSL_accept(ssl) != 1) {
                SSL_free(ssl);
                ::close(cfd);
                continue;
            }

            std::vector<uint8_t> rx;
            while (!stop_.load(std::memory_order_acquire)) {
                uint8_t tmp[4096];
                const int n = SSL_read(ssl, tmp, static_cast<int>(sizeof(tmp)));
                if (n > 0) {
                    rx.insert(rx.end(), tmp, tmp + n);
                } else {
                    const int err = SSL_get_error(ssl, n);
                    if (err == SSL_ERROR_SYSCALL && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                        continue;
                    }
                    break;
                }

                size_t offset = 0;
                while (offset < rx.size()) {
                    CastMessage msg;
                    size_t consumed = 0;
                    const auto st =
                        try_unframe_cast_message(rx.data() + offset, rx.size() - offset, msg, consumed);
                    if (st == FrameParseStatus::NeedMore) break;
                    if (st == FrameParseStatus::Invalid) {
                        offset = rx.size();
                        break;
                    }
                    offset += consumed;
                    handle_message(ssl, msg);
                }
                if (offset > 0) rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(offset));
            }

            SSL_shutdown(ssl);
            SSL_free(ssl);
            ::close(cfd);
        }
    }

    void handle_message(SSL *ssl, const CastMessage &msg) {
        if (msg.ns == kCastNamespaceConnection &&
            msg.payload_utf8.find("\"CONNECT\"") != std::string::npos) {
            if (msg.destination_id == kCastPlatformReceiverId) {
                saw_receiver_connect_.store(true, std::memory_order_release);
            } else if (msg.destination_id == "web-oxc-7") {
                saw_app_connect_.store(true, std::memory_order_release);
                // Immediately send receiver_ready back on OpenXCloud namespace!
                CastMessage ready = make_openxcloud_message(
                    "web-oxc-7", msg.source_id,
                    R"({"type":"receiver_ready","proto":1,"screenW":1920,"screenH":1080})");
                std::vector<uint8_t> framed;
                if (frame_cast_message(ready, framed)) (void)write_all(ssl, framed);
            }
            return;
        }
        if (msg.ns == kCastNamespaceHeartbeat &&
            msg.payload_utf8.find("\"PING\"") != std::string::npos) {
            saw_ping_.store(true, std::memory_order_release);
            if (reply_to_pings_) {
                std::vector<uint8_t> framed;
                if (frame_cast_message(make_pong_message(kCastPlatformReceiverId, msg.source_id),
                                       framed)) {
                    (void)write_all(ssl, framed);
                }
            }
            return;
        }
        if (msg.ns == kCastNamespaceReceiver &&
            msg.payload_utf8.find("\"LAUNCH\"") != std::string::npos) {
            CastMessage reply;
            reply.source_id = kCastPlatformReceiverId;
            reply.destination_id = msg.source_id;
            reply.ns = kCastNamespaceReceiver;
            if (msg.payload_utf8.find("BAD00000") != std::string::npos) {
                reply.payload_utf8 = R"({"type":"LAUNCH_ERROR","requestId":1,"reason":"NOT_ALLOWED"})";
            } else {
                reply.payload_utf8 =
                    R"({"type":"RECEIVER_STATUS","requestId":1,"status":{"applications":[)"
                    R"({"appId":"A1B2C3D4","displayName":"OpenXCloud","sessionId":"sess-oxc-1",)"
                    R"("transportId":"web-oxc-7","namespaces":[{"name":"urn:x-cast:io.github.batjeciftci.openxcloud"}]}]}})";
            }
            std::vector<uint8_t> framed;
            if (frame_cast_message(reply, framed)) (void)write_all(ssl, framed);
            return;
        }
        if (msg.ns == kCastNamespaceReceiver &&
            msg.payload_utf8.find("\"STOP\"") != std::string::npos) {
            saw_stop_.store(true, std::memory_order_release);
            return;
        }
        if (msg.ns == kCastNamespaceOpenXCloud) {
            {
                std::lock_guard<std::mutex> lock(mu_);
                last_app_payload_ = msg.payload_utf8;
            }
            // Echo an acknowledgment back to the sender.
            CastMessage echo = make_openxcloud_message(
                "web-oxc-7", msg.source_id, R"({"type":"xbox_sdp_offer","sessionNonce":"n1","sdp":"v=0\r\n"})");
            std::vector<uint8_t> framed;
            if (frame_cast_message(echo, framed)) (void)write_all(ssl, framed);
        }
    }

    EphemeralTlsCert cert_;
    SSL_CTX *ctx_ = nullptr;
    int listen_fd_ = -1;
    uint16_t port_ = 0;
    bool reply_to_pings_ = true;
    std::atomic<bool> stop_{false};
    std::thread thread_;

    std::atomic<bool> saw_receiver_connect_{false};
    std::atomic<bool> saw_app_connect_{false};
    std::atomic<bool> saw_ping_{false};
    std::atomic<bool> saw_stop_{false};
    mutable std::mutex mu_;
    std::string last_app_payload_;
};

void test_loopback_tls_castv2_client_e2e() {
    // 1. Default config rejects 127.0.0.1 and public IPs before touching sockets.
    {
        CastV2Client client;
        CastConfig cfg;
        cfg.allow_loopback_for_tests = false;
        assert(client.connect("127.0.0.1", 8009, cfg).code == CastErrorCode::InvalidTarget);
        assert(client.connect("8.8.8.8", 8009, cfg).code == CastErrorCode::InvalidTarget);
    }

    // 2. Full loopback OpenSSL TLS 1.2+ lifecycle: CONNECT -> PING/PONG -> LAUNCH ->
    //    custom namespace message exchange -> STOP -> fast close <= 50 ms!
    MockCastTlsServer server;
    assert(server.start(true));

    CastV2Client client;
    std::mutex rx_mu;
    std::condition_variable rx_cv;
    std::vector<CastMessage> received;
    client.set_app_message_callback([&](const CastMessage &m) {
        std::lock_guard<std::mutex> lock(rx_mu);
        received.push_back(m);
        rx_cv.notify_all();
    });

    CastConfig cfg;
    cfg.app_id = "A1B2C3D4";
    cfg.allow_loopback_for_tests = true;
    cfg.connect_timeout_ms = 2000;
    cfg.launch_timeout_ms = 2000;
    cfg.heartbeat_interval_ms = 80;
    cfg.heartbeat_timeout_ms = 1000;

    const CastError cerr = client.connect("127.0.0.1", server.port(), cfg);
    assert(cerr.ok());
    assert(client.connected());

    // Rejected app launch reports LaunchRejected cleanly without dropping transport.
    const auto bad_launch = client.launch_app("BAD00000");
    assert(!bad_launch.ok);
    assert(bad_launch.error.code == CastErrorCode::LaunchRejected);

    // Valid app launch extracts transportId/sessionId/namespaces and CONNECTs app transport.
    const auto launch = client.launch_app("A1B2C3D4");
    assert(launch.ok);
    assert(launch.transport_id == "web-oxc-7");
    assert(launch.session_id == "sess-oxc-1");
    assert(client.transport_id() == "web-oxc-7");
    assert(client.session_id() == "sess-oxc-1");

    // Wait for receiver_ready sent automatically on app CONNECT.
    {
        std::unique_lock<std::mutex> lock(rx_mu);
        const bool got_ready = rx_cv.wait_for(lock, std::chrono::milliseconds(1000),
                                              [&]() { return !received.empty(); });
        assert(got_ready);
        assert(received[0].ns == kCastNamespaceOpenXCloud);
        assert(received[0].payload_utf8.find("receiver_ready") != std::string::npos);
    }

    // Send custom namespace message and verify echo + heartbeat PING/PONG traffic.
    assert(client.send_app_message(R"({"type":"xbox_session_init","sessionNonce":"n1"})"));
    {
        std::unique_lock<std::mutex> lock(rx_mu);
        const bool got_echo = rx_cv.wait_for(lock, std::chrono::milliseconds(1000),
                                             [&]() { return received.size() >= 2; });
        assert(got_echo);
        assert(received[1].payload_utf8.find("xbox_sdp_offer") != std::string::npos);
    }
    assert(server.last_app_payload().find("xbox_session_init") != std::string::npos);

    // Wait briefly so at least one 80 ms heartbeat PING/PONG cycle completes.
    for (int i = 0; i < 40 && !server.saw_ping(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(server.saw_receiver_connect());
    assert(server.saw_app_connect());
    assert(server.saw_ping());

    // Graceful stop_app sends STOP on receiver-0.
    assert(client.stop_app(200));
    for (int i = 0; i < 30 && !server.saw_stop(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(server.saw_stop());

    // Close must complete within <= 50 ms!
    const auto t0 = std::chrono::steady_clock::now();
    client.close();
    const auto close_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
    assert(close_ms <= 50);
    assert(!client.connected());
    server.stop();

    // 3. Heartbeat timeout detection when peer stops answering PINGs.
    MockCastTlsServer silent_server;
    assert(silent_server.start(false));
    CastV2Client hb_client;
    std::atomic<bool> got_hb_timeout{false};
    hb_client.set_disconnect_callback([&](const CastError &err) {
        if (err.code == CastErrorCode::HeartbeatTimeout) {
            got_hb_timeout.store(true, std::memory_order_release);
        }
    });
    CastConfig hb_cfg;
    hb_cfg.allow_loopback_for_tests = true;
    hb_cfg.connect_timeout_ms = 2000;
    hb_cfg.heartbeat_interval_ms = 40;
    hb_cfg.heartbeat_timeout_ms = 140;
    assert(hb_client.connect("127.0.0.1", silent_server.port(), hb_cfg).ok());
    for (int i = 0; i < 50 && !got_hb_timeout.load(std::memory_order_acquire); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(got_hb_timeout.load(std::memory_order_acquire));
    assert(hb_client.last_error().code == CastErrorCode::HeartbeatTimeout);
    hb_client.close();
    silent_server.stop();

    // 4. HIGH-2 regression (TSan): concurrent close() while connect() is stalled in TLS handshake
    //    must cleanly cancel within <= 50 ms with zero UAF / data races and record last_error().
    {
        const int stall_listen = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        assert(stall_listen >= 0);
        const int one = 1;
        (void)::setsockopt(stall_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in saddr{};
        saddr.sin_family = AF_INET;
        saddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        saddr.sin_port = 0;
        assert(::bind(stall_listen, reinterpret_cast<const sockaddr *>(&saddr), sizeof(saddr)) == 0);
        assert(::listen(stall_listen, 2) == 0);
        socklen_t slen = sizeof(saddr);
        assert(::getsockname(stall_listen, reinterpret_cast<sockaddr *>(&saddr), &slen) == 0);
        const uint16_t stall_port = ntohs(saddr.sin_port);

        std::atomic<bool> accepted{false};
        std::atomic<bool> stop_stall{false};
        std::thread stall_server([&]() {
            pollfd pfd{stall_listen, POLLIN, 0};
            if (::poll(&pfd, 1, 2000) > 0) {
                const int cfd = ::accept(stall_listen, nullptr, nullptr);
                if (cfd >= 0) {
                    accepted.store(true, std::memory_order_release);
                    while (!stop_stall.load(std::memory_order_acquire)) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                    ::close(cfd);
                }
            }
        });

        CastV2Client race_client;
        CastConfig stall_cfg;
        stall_cfg.allow_loopback_for_tests = true;
        stall_cfg.connect_timeout_ms = 5000;

        CastError connect_res;
        std::thread connect_thread([&]() {
            connect_res = race_client.connect("127.0.0.1", stall_port, stall_cfg);
        });

        // Wait until TCP accepted and connect() is stalled inside TLS handshake.
        for (int i = 0; i < 100 && !accepted.load(std::memory_order_acquire); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        assert(accepted.load(std::memory_order_acquire));
        std::this_thread::sleep_for(std::chrono::milliseconds(15));

        const auto tc0 = std::chrono::steady_clock::now();
        race_client.close();
        const auto cancel_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - tc0)
                                   .count();
        connect_thread.join();
        stop_stall.store(true, std::memory_order_release);
        stall_server.join();
        ::close(stall_listen);

        assert(cancel_ms <= 50);
        assert(connect_res.code == CastErrorCode::Cancelled);
        assert(race_client.last_error().code == CastErrorCode::Cancelled);
        assert(!race_client.connected());
    }
}

}  // namespace

int main() {
    test_cast_config_and_ip_validation();
    test_castv2_protobuf_and_framing();
    test_input_wire_codecs();
    test_loopback_tls_castv2_client_e2e();
    std::printf("test_castv2_proto: all assertions passed\n");
    return 0;
}
