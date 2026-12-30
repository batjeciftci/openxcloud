// Deterministic loopback E2E tests for GoogleCastService:
// - App ID & LAN target validation, MulticastLock RAII on cancel
// - Real OpenSSL TLS mock CASTV2 server + mock Xbox split-signaling (Cloud & Remote Play xHome)
// - Zero secrets leaked over Cast channel
// - Route B real libdatachannel P2P 20-byte LE UDP input delivery
// - Automatic Route A Cast JSON fallback when Route B is blocked
// - Rumble forwarding callback & <= 50 ms cancel / clean DELETE teardown
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <rtc/rtc.hpp>

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <thread>
#include <vector>

#include "cast_config.hpp"
#include "castv2_proto.hpp"
#include "google_cast_input_wire.hpp"
#include "google_cast_service.hpp"
#include "domain/google_cast.hpp"
#include "ports/log_port.hpp"
#include "ports/session_auth_port.hpp"

namespace {

using namespace xs;
using namespace xs::cast;
using json = nlohmann::json;

int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

struct FakeSessionAuth : ports::SessionAuthPort {
    std::atomic<int> begin_count{0};
    std::atomic<int> end_count{0};
    bool prefer_system_tls = false;

    std::vector<ports::CloudCredential> cloud_credentials() override { return {cloud_credential()}; }
    ports::CloudCredential cloud_credential() override {
        ports::CloudCredential c;
        c.token = "SECRET_CLOUD_TOKEN_DO_NOT_LEAK";
        c.base_uri = "https://mock-cloud.xbox.test";
        c.region = "weu";
        c.expires = 9999999999.0;
        c.prefer_system_tls = prefer_system_tls;
        return c;
    }
    ports::XhomeCredential xhome_credential() override {
        ports::XhomeCredential c;
        c.token = "SECRET_XHOME_TOKEN_DO_NOT_LEAK";
        c.base_uri = "https://mock-xhome.xbox.test";
        c.region = "weu";
        c.expires = 9999999999.0;
        return c;
    }
    std::string transfer_token() override { return "SECRET_TRANSFER_TOKEN_DO_NOT_LEAK"; }
    void begin_session() override { begin_count.fetch_add(1, std::memory_order_acq_rel); }
    void end_session() override { end_count.fetch_add(1, std::memory_order_acq_rel); }
};

struct EphemeralTlsCert {
    EVP_PKEY *pkey = nullptr;
    X509 *cert = nullptr;

    EphemeralTlsCert() {
        EVP_PKEY_CTX *pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
        assert(pctx != nullptr);
        assert(EVP_PKEY_keygen_init(pctx) == 1);
        assert(EVP_PKEY_CTX_set_rsa_keygen_bits(pctx, 2048) == 1);
        assert(EVP_PKEY_keygen(pctx, &pkey) == 1);
        EVP_PKEY_CTX_free(pctx);

        cert = X509_new();
        assert(cert != nullptr);
        ASN1_INTEGER_set(X509_get_serialNumber(cert), 42);
        X509_gmtime_adj(X509_get_notBefore(cert), -60);
        X509_gmtime_adj(X509_get_notAfter(cert), 3600);
        X509_set_pubkey(cert, pkey);
        X509_NAME *name = X509_NAME_new();
        assert(name != nullptr);
        X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                                   reinterpret_cast<const unsigned char *>("mock-cast-device"), -1,
                                   -1, 0);
        X509_set_subject_name(cert, name);
        X509_set_issuer_name(cert, name);
        X509_NAME_free(name);
        assert(X509_sign(cert, pkey, EVP_sha256()) > 0);
    }

    ~EphemeralTlsCert() {
        if (cert) X509_free(cert);
        if (pkey) EVP_PKEY_free(pkey);
    }
};

// Mock loopback CASTV2 TLS receiver capable of answering both Route B (real libdatachannel
// PeerConnection) and Route A (Cast JSON) input and emitting xbox_rumble frames.
class MockCastReceiverServer {
public:
    bool stall_launch = false;
    bool stall_sdp_offer = false;
    std::string stage4_xbox_error;
    bool answer_route_b = true;
    bool send_early_route_b_ice = false;
    int screen_w = 1920;
    int screen_h = 1080;
    bool can_display_1080p = true;
    bool is_touch_display = false;
    std::string expected_app_id = "A1B2C3D4";

    std::mutex mutex;
    std::condition_variable cv;
    bool saw_launch = false;
    bool saw_session_init = false;
    int last_init_width = 0;
    int last_init_height = 0;
    int last_init_max_kbps = -1;
    std::string last_init_resolution_alias;
    bool saw_sdp_answer = false;
    bool saw_session_stop = false;
    bool saw_receiver_stop = false;
    bool leaked_secret = false;
    std::string last_session_nonce;
    std::vector<std::string> remote_candidates_received;
    std::vector<CastInputPacket> route_b_inputs;
    std::vector<CastInputPacket> route_a_inputs;

    explicit MockCastReceiverServer(const EphemeralTlsCert &cert) : cert_(cert) {
        ctx_ = SSL_CTX_new(TLS_server_method());
        assert(ctx_ != nullptr);
        assert(SSL_CTX_use_certificate(ctx_, cert_.cert) == 1);
        assert(SSL_CTX_use_PrivateKey(ctx_, cert_.pkey) == 1);

        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        assert(listen_fd_ >= 0);
        int one = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        assert(::bind(listen_fd_, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) == 0);
        assert(::listen(listen_fd_, 4) == 0);
        socklen_t len = sizeof(addr);
        assert(::getsockname(listen_fd_, reinterpret_cast<sockaddr *>(&addr), &len) == 0);
        port_ = ntohs(addr.sin_port);
        assert(::fcntl(listen_fd_, F_SETFL, O_NONBLOCK) == 0);
    }

    ~MockCastReceiverServer() { stop(); }

    uint16_t port() const { return port_; }

    void start() {
        stop_flag_.store(false, std::memory_order_release);
        thread_ = std::thread([this]() { run(); });
    }

    void queue_app_json(const json &obj) {
        std::lock_guard<std::mutex> lock(mutex);
        CastMessage m;
        m.source_id = "web-77";
        m.destination_id = app_sender_id_.empty() ? "sender-0" : app_sender_id_;
        m.ns = kCastNamespaceOpenXCloud;
        m.payload_type = CastPayloadType::String;
        m.payload_utf8 = obj.dump();
        outbox_.push_back(std::move(m));
    }

    void queue_app_close() {
        std::lock_guard<std::mutex> lock(mutex);
        CastMessage m;
        m.source_id = "web-77";
        m.destination_id = app_sender_id_.empty() ? "sender-0" : app_sender_id_;
        m.ns = kCastNamespaceConnection;
        m.payload_type = CastPayloadType::String;
        m.payload_utf8 = R"({"type":"CLOSE"})";
        outbox_.push_back(std::move(m));
    }

    void stop() {
        stop_flag_.store(true, std::memory_order_release);
        if (thread_.joinable()) thread_.join();
        close_route_b_peer();
        if (listen_fd_ >= 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        if (ctx_) {
            SSL_CTX_free(ctx_);
            ctx_ = nullptr;
        }
    }

private:
    void close_route_b_peer() {
        std::shared_ptr<rtc::PeerConnection> pc;
        std::shared_ptr<rtc::DataChannel> dc;
        {
            std::lock_guard<std::mutex> lock(peer_mutex_);
            dc = std::move(route_b_dc_);
            pc = std::move(route_b_pc_);
        }
        if (dc) {
            try {
                dc->resetCallbacks();
                dc->close();
            } catch (...) {
            }
        }
        if (pc) {
            try {
                pc->resetCallbacks();
                pc->close();
            } catch (...) {
            }
        }
    }

    void handle_route_b_offer(const std::string &nonce, const std::string &sdp,
                              const json &cands) {
        close_route_b_peer();
        rtc::Configuration cfg;
        auto pc = std::make_shared<rtc::PeerConnection>(cfg);
        {
            std::lock_guard<std::mutex> lock(peer_mutex_);
            route_b_pc_ = pc;
        }
        pc->onDataChannel([this](std::shared_ptr<rtc::DataChannel> dc) {
            if (!dc || dc->label() != "oxc-input") return;
            {
                std::lock_guard<std::mutex> lock(peer_mutex_);
                route_b_dc_ = dc;
            }
            dc->onMessage([this](rtc::message_variant data) {
                if (auto *bin = std::get_if<rtc::binary>(&data)) {
                    CastInputPacket pkt;
                    if (decode_cast_input_binary(reinterpret_cast<const uint8_t *>(bin->data()),
                                                 bin->size(), pkt)) {
                        std::lock_guard<std::mutex> lock(mutex);
                        route_b_inputs.push_back(pkt);
                        cv.notify_all();
                    }
                }
            });
        });
        pc->onLocalDescription([this, nonce](rtc::Description desc) {
            if (send_early_route_b_ice) {
                // Inject an early trickle candidate BEFORE local_input_answer to verify
                // GoogleCastService queues it until setRemoteDescription() runs.
                queue_app_json({{"type", "local_input_ice"},
                                {"sessionNonce", nonce},
                                {"candidates",
                                 json::array({{{"candidate",
                                                "candidate:99 1 udp 2122260223 127.0.0.1 9 typ host"},
                                               {"sdpMid", "0"},
                                               {"sdpMLineIndex", 0}}})}});
            }
            queue_app_json({{"type", "local_input_answer"},
                            {"sessionNonce", nonce},
                            {"sdp", std::string(desc)},
                            {"candidates", json::array()}});
        });
        pc->onLocalCandidate([this, nonce](rtc::Candidate cand) {
            queue_app_json({{"type", "local_input_ice"},
                            {"sessionNonce", nonce},
                            {"candidates", json::array({{{"candidate", cand.candidate()},
                                                         {"sdpMid", cand.mid()},
                                                         {"sdpMLineIndex", 0}}})}});
        });
        pc->setRemoteDescription(rtc::Description(sdp, rtc::Description::Type::Offer));
        if (cands.is_array()) {
            for (const auto &c : cands) {
                if (c.is_object() && c.contains("candidate") && c["candidate"].is_string()) {
                    const std::string cand = c["candidate"].get<std::string>();
                    const std::string mid =
                        c.contains("sdpMid") && c["sdpMid"].is_string() ? c["sdpMid"].get<std::string>() : "0";
                    if (!cand.empty()) {
                        try {
                            pc->addRemoteCandidate(rtc::Candidate(cand, mid));
                        } catch (...) {
                        }
                    }
                }
            }
        }
    }

    static bool send_all_ssl(SSL *ssl, const std::vector<uint8_t> &buf) {
        size_t off = 0;
        while (off < buf.size()) {
            int n = SSL_write(ssl, buf.data() + off, static_cast<int>(buf.size() - off));
            if (n > 0) {
                off += static_cast<size_t>(n);
                continue;
            }
            int err = SSL_get_error(ssl, n);
            if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            return false;
        }
        return true;
    }

    void run() {
        int client_fd = -1;
        while (!stop_flag_.load(std::memory_order_acquire) && client_fd < 0) {
            pollfd pfd{listen_fd_, POLLIN, 0};
            if (::poll(&pfd, 1, 20) > 0 && (pfd.revents & POLLIN)) {
                client_fd = ::accept(listen_fd_, nullptr, nullptr);
            }
        }
        if (client_fd < 0) return;
        ::fcntl(client_fd, F_SETFL, O_NONBLOCK);

        SSL *ssl = SSL_new(ctx_);
        SSL_set_fd(ssl, client_fd);
        while (!stop_flag_.load(std::memory_order_acquire)) {
            int rc = SSL_accept(ssl);
            if (rc == 1) break;
            int err = SSL_get_error(ssl, rc);
            if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
                SSL_free(ssl);
                ::close(client_fd);
                return;
            }
            pollfd pfd{client_fd, POLLIN, 0};
            ::poll(&pfd, 1, 10);
        }

        std::vector<uint8_t> rx;
        uint8_t tmp[4096];
        while (!stop_flag_.load(std::memory_order_acquire)) {
            // Flush queued outgoing messages.
            std::deque<CastMessage> to_send;
            {
                std::lock_guard<std::mutex> lock(mutex);
                to_send.swap(outbox_);
            }
            for (const auto &m : to_send) {
                std::vector<uint8_t> framed;
                if (frame_cast_message(m, framed)) {
                    if (!send_all_ssl(ssl, framed)) {
                        stop_flag_.store(true, std::memory_order_release);
                        break;
                    }
                }
            }
            if (stop_flag_.load(std::memory_order_acquire)) break;

            pollfd pfd{client_fd, POLLIN, 0};
            ::poll(&pfd, 1, 10);
            int n = SSL_read(ssl, tmp, static_cast<int>(sizeof(tmp)));
            if (n > 0) {
                rx.insert(rx.end(), tmp, tmp + n);
                while (!rx.empty()) {
                    CastMessage msg;
                    size_t consumed = 0;
                    const auto st = try_unframe_cast_message(rx.data(), rx.size(), msg, consumed);
                    if (st == FrameParseStatus::NeedMore) break;
                    if (st == FrameParseStatus::Invalid) {
                        stop_flag_.store(true, std::memory_order_release);
                        break;
                    }
                    rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(consumed));
                    handle_incoming(msg);
                }
            } else if (n == 0) {
                break;
            } else {
                int err = SSL_get_error(ssl, n);
                if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) break;
            }
        }

        SSL_shutdown(ssl);
        SSL_free(ssl);
        ::close(client_fd);
    }

    void handle_incoming(const CastMessage &msg) {
        if (msg.payload_type != CastPayloadType::String) return;
        // Security invariant: check that NO Xbox auth secret ever crosses Cast!
        if (msg.payload_utf8.find("SECRET_CLOUD_TOKEN") != std::string::npos ||
            msg.payload_utf8.find("SECRET_XHOME_TOKEN") != std::string::npos ||
            msg.payload_utf8.find("SECRET_TRANSFER_TOKEN") != std::string::npos ||
            msg.payload_utf8.find("sessions/cloud") != std::string::npos ||
            msg.payload_utf8.find("sessions/home") != std::string::npos) {
            std::lock_guard<std::mutex> lock(mutex);
            leaked_secret = true;
        }
        const json obj = json::parse(msg.payload_utf8, nullptr, false);
        if (!obj.is_object() || !obj.contains("type") || !obj["type"].is_string()) return;
        const std::string type = obj["type"].get<std::string>();

        if (msg.ns == kCastNamespaceHeartbeat && type == "PING") {
            std::lock_guard<std::mutex> lock(mutex);
            CastMessage pong;
            pong.source_id = kCastPlatformReceiverId;
            pong.destination_id = msg.source_id;
            pong.ns = kCastNamespaceHeartbeat;
            pong.payload_type = CastPayloadType::String;
            pong.payload_utf8 = R"({"type":"PONG"})";
            outbox_.push_back(std::move(pong));
            return;
        }

        if (msg.ns == kCastNamespaceConnection && type == "CONNECT" &&
            msg.destination_id == "web-77") {
            {
                std::lock_guard<std::mutex> lock(mutex);
                app_sender_id_ = msg.source_id;
            }
            queue_app_json({{"type", "receiver_ready"},
                            {"proto", 1},
                            {"screenW", screen_w},
                            {"screenH", screen_h},
                            {"canDisplay1080p", can_display_1080p},
                            {"isTouchDisplay", is_touch_display}});
            return;
        }

        if (msg.ns == kCastNamespaceReceiver && type == "LAUNCH") {
            const int req_id = obj.value("requestId", 1);
            const std::string app_id = obj.value("appId", "");
            {
                std::lock_guard<std::mutex> lock(mutex);
                saw_launch = true;
                cv.notify_all();
            }
            if (stall_launch) return;
            assert(app_id == expected_app_id);
            CastMessage st;
            st.source_id = kCastPlatformReceiverId;
            st.destination_id = msg.source_id;
            st.ns = kCastNamespaceReceiver;
            st.payload_type = CastPayloadType::String;
            st.payload_utf8 =
                json({{"type", "RECEIVER_STATUS"},
                      {"requestId", req_id},
                      {"status",
                       {{"applications",
                         json::array({{{"appId", app_id},
                                       {"displayName", "OpenXCloud"},
                                       {"sessionId", "sess-77"},
                                       {"transportId", "web-77"},
                                       {"namespaces",
                                        json::array({{{"name", kCastNamespaceOpenXCloud}}})}}})}}}})
                    .dump();
            std::lock_guard<std::mutex> lock(mutex);
            outbox_.push_back(std::move(st));
            return;
        }

        if (msg.ns == kCastNamespaceReceiver && type == "STOP") {
            std::lock_guard<std::mutex> lock(mutex);
            saw_receiver_stop = true;
            cv.notify_all();
            return;
        }

        if (msg.ns == kCastNamespaceOpenXCloud) {
            if (type == "xbox_session_init") {
                const std::string nonce = obj.value("sessionNonce", "");
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    saw_session_init = true;
                    last_session_nonce = nonce;
                    last_init_width = obj.value("width", 0);
                    last_init_height = obj.value("height", 0);
                    last_init_max_kbps = obj.value("maxKbps", -1);
                    last_init_resolution_alias = obj.value("resolutionAlias", "");
                    app_sender_id_ = msg.source_id;
                    cv.notify_all();
                }
                if (!stage4_xbox_error.empty()) {
                    queue_app_json({{"type", "xbox_error"},
                                    {"sessionNonce", nonce},
                                    {"error", stage4_xbox_error}});
                    return;
                }
                if (stall_sdp_offer) {
                    return;
                }
                queue_app_json(
                    {{"type", "xbox_sdp_offer"},
                     {"sessionNonce", nonce},
                     {"sdp", "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\na=ice-ufrag:ufrg\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\n"},
                     {"iceUfrag", "ufrg"},
                     {"candidates",
                      json::array({{{"candidate", "candidate:1 1 udp 2122260223 192.168.1.42 50000 typ host"},
                                    {"sdpMid", "0"},
                                    {"sdpMLineIndex", 0}}})}});
                return;
            }
            if (type == "xbox_sdp_answer") {
                std::lock_guard<std::mutex> lock(mutex);
                saw_sdp_answer = true;
                if (obj.contains("remoteCandidates") && obj["remoteCandidates"].is_array()) {
                    for (const auto &c : obj["remoteCandidates"]) {
                        if (c.is_object() && c.contains("candidate") && c["candidate"].is_string()) {
                            remote_candidates_received.push_back(c["candidate"].get<std::string>());
                        }
                    }
                }
                cv.notify_all();
                return;
            }
            if (type == "local_input_offer") {
                if (answer_route_b) {
                    handle_route_b_offer(obj.value("sessionNonce", ""), obj.value("sdp", ""),
                                         obj.value("candidates", json::array()));
                }
                return;
            }
            if (type == "input") {
                CastInputPacket pkt;
                if (decode_cast_input_json(msg.payload_utf8, pkt)) {
                    std::lock_guard<std::mutex> lock(mutex);
                    route_a_inputs.push_back(pkt);
                    cv.notify_all();
                }
                return;
            }
            if (type == "xbox_session_stop") {
                std::lock_guard<std::mutex> lock(mutex);
                saw_session_stop = true;
                cv.notify_all();
                return;
            }
        }
    }

    const EphemeralTlsCert &cert_;
    SSL_CTX *ctx_ = nullptr;
    int listen_fd_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> stop_flag_{false};
    std::thread thread_;
    std::string app_sender_id_;
    std::deque<CastMessage> outbox_;

    std::mutex peer_mutex_;
    std::shared_ptr<rtc::PeerConnection> route_b_pc_;
    std::shared_ptr<rtc::DataChannel> route_b_dc_;
};

struct MockXboxSignaling {
    std::mutex mutex;
    std::condition_variable cv;
    bool saw_cloud_play = false;
    bool saw_home_play = false;
    bool saw_connect = false;
    bool saw_sdp_post = false;
    bool saw_ice_post = false;
    bool saw_delete = false;
    bool saw_keepalive = false;
    bool verify_fallback_content_type = false;
    int stall_keepalive_ms = 0;
    int stall_play_ms = 0;
    int state_polls = 0;

    GoogleCastServiceOptions::HttpFn make_handler() {
        return [this](const std::string &method, const std::string &url, const Headers &,
                      const std::string &body, const http::RequestOptions &opt) -> Response {
            if (verify_fallback_content_type && method == "POST" && opt.prefer_system_tls) {
                auto it = opt.fallback_headers.find("Content-Type");
                assert(it != opt.fallback_headers.end());
                assert(it->second == "application/json");
            }
            if (method == "POST" && url.find("/v5/sessions/cloud/play") != std::string::npos &&
                stall_play_ms > 0) {
                const int64_t end = steady_ms() + stall_play_ms;
                while (steady_ms() < end) {
                    if (opt.cancelled && opt.cancelled()) {
                        Response r;
                        r.status = 0;
                        r.error = "cancelled";
                        return r;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            }
            if (method == "POST" && url.find("/keepalive") != std::string::npos &&
                stall_keepalive_ms > 0) {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    saw_keepalive = true;
                    cv.notify_all();
                }
                // Deliberately sleep without checking opt.cancelled to simulate blocking DNS
                // resolution inside libcurl's getaddrinfo().
                std::this_thread::sleep_for(std::chrono::milliseconds(stall_keepalive_ms));
                Response r;
                r.status = 200;
                r.body = "{}";
                return r;
            }
            std::lock_guard<std::mutex> lock(mutex);
            Response r;
            r.status = 200;
            if (method == "POST" && url.find("/v5/sessions/cloud/play") != std::string::npos) {
                saw_cloud_play = true;
                r.body = R"({"sessionPath":"v5/sessions/cloud/mock-sess-1"})";
                return r;
            }
            if (method == "POST" && url.find("/v5/sessions/home/play") != std::string::npos) {
                saw_home_play = true;
                r.body = R"({"sessionPath":"v5/sessions/home/mock-sess-2"})";
                return r;
            }
            if (method == "GET" && url.find("/state") != std::string::npos) {
                ++state_polls;
                if (state_polls == 1) {
                    r.body = R"({"state":"WaitingForResources"})";
                } else if (state_polls == 2 && !saw_connect) {
                    r.body = R"({"state":"ReadyToConnect"})";
                } else {
                    r.body = R"({"state":"Provisioned"})";
                }
                return r;
            }
            if (method == "POST" && url.find("/connect") != std::string::npos) {
                assert(body.find("SECRET_TRANSFER_TOKEN_DO_NOT_LEAK") != std::string::npos);
                saw_connect = true;
                r.status = 202;
                r.body = "{}";
                return r;
            }
            if (method == "GET" && url.find("/configuration") != std::string::npos) {
                r.body =
                    R"({"keepAlivePulseInSeconds":30,)"
                    R"("clientStreamingConfigOverrides":{"inputConfiguration":{"enableUnreliableInput":true,"maxVersion":9}},)"
                    R"("serverDetails":{"ipV4Address":"192.168.1.90","ipV4Port":9002}})";
                return r;
            }
            if (method == "POST" && url.find("/sdp") != std::string::npos) {
                saw_sdp_post = true;
                r.status = 202;
                r.body = "{}";
                return r;
            }
            if (method == "GET" && url.find("/sdp") != std::string::npos) {
                r.body =
                    R"({"exchangeResponse":"{\"sdp\":\"v=0\\r\\no=- 2 2 IN IP4 127.0.0.1\\r\\ns=-\\r\\nt=0 0\\r\\n\",\"sdpType\":\"answer\",\"chat\":{\"version\":1},\"control\":{\"version\":1},\"message\":{\"version\":1},\"input\":{\"version\":8},\"unreliableinput\":{\"version\":9},\"reliableinput\":{\"version\":9}}"})";
                return r;
            }
            if (method == "POST" && url.find("/ice") != std::string::npos) {
                saw_ice_post = true;
                r.status = 202;
                r.body = "{}";
                return r;
            }
            if (method == "GET" && url.find("/ice") != std::string::npos) {
                r.body =
                    R"({"exchangeResponse":"[{\"candidate\":\"candidate:1 1 udp 2122260223 203.0.113.10 9002 typ host\",\"sdpMid\":\"0\",\"sdpMLineIndex\":0}]"})";
                return r;
            }
            if (method == "POST" && url.find("/keepalive") != std::string::npos) {
                r.body = "{}";
                return r;
            }
            if (method == "DELETE") {
                saw_delete = true;
                cv.notify_all();
                r.status = 204;
                return r;
            }
            r.status = 404;
            return r;
        };
    }
};

void test_validation_and_multicast_lock_raii() {
    FakeSessionAuth auth;
    std::vector<bool> lock_events;
    GoogleCastServiceOptions opts;
    opts.set_multicast_lock = [&](bool active) { lock_events.push_back(active); };
    GoogleCastService svc(auth, opts);

    CastSessionRequest req;
    req.device.id = "dev1";
    req.device.friendly_name = "Nest Hub";
    req.device.ip = "192.168.1.42";
    req.device.port = 8009;
    req.device.capabilities = caps::kVideoOut;
    req.target_id = "TITLE1";
    req.title = "Halo Infinite";

    CastConfig empty_cfg;
    auto r1 = svc.start_session(req, empty_cfg);
    assert(!r1 && r1.error().code == "not_configured");

    CastConfig bad_cfg;
    bad_cfg.app_id = "lowercase";
    auto r2 = svc.start_session(req, bad_cfg);
    assert(!r2 && r2.error().code == "invalid_app_id");

    CastConfig good_cfg;
    good_cfg.app_id = "A1B2C3D4";
    req.device.ip = "8.8.8.8";
    auto r3 = svc.start_session(req, good_cfg);
    assert(!r3 && r3.error().code == "invalid_target");

    req.device.ip = "127.0.0.1";
    good_cfg.allow_loopback_for_tests = false;
    auto r4 = svc.start_session(req, good_cfg);
    assert(!r4 && r4.error().code == "invalid_target");

    // MulticastLock RAII: must acquire(true) and release(false) even when cancelled immediately.
    auto devs = svc.discover_devices(500, []() { return true; });
    (void)devs;
    assert(lock_events.size() == 2);
    assert(lock_events[0] == true);
    assert(lock_events[1] == false);
}

void test_loopback_cloud_route_b_rumble_and_teardown(const EphemeralTlsCert &cert) {
    MockCastReceiverServer server(cert);
    server.answer_route_b = true;
    server.send_early_route_b_ice = true;
    server.start();

    FakeSessionAuth auth;
    auth.prefer_system_tls = true;
    MockXboxSignaling xbox;
    xbox.verify_fallback_content_type = true;
    GoogleCastServiceOptions opts;
    opts.http_fn = xbox.make_handler();
    opts.receiver_ready_wait_ms = 500;
    opts.signaling_timeout_ms = 5000;

    GoogleCastService svc(auth, std::move(opts));

    std::mutex cb_mutex;
    std::condition_variable cb_cv;
    bool got_rumble = false;
    RumbleState last_rumble{};
    svc.set_rumble_callback([&](const RumbleState &r) {
        std::lock_guard<std::mutex> lock(cb_mutex);
        last_rumble = r;
        got_rumble = true;
        cb_cv.notify_all();
    });

    CastSessionRequest req;
    req.device.id = "nest-hub-1";
    req.device.friendly_name = "Nest Hub";
    req.device.model_name = "Google Nest Hub";
    req.device.ip = "127.0.0.1";
    req.device.port = server.port();
    req.device.capabilities = caps::kVideoOut;
    req.target_id = "TITLE_HALO";
    req.title = "Halo Infinite";
    req.home_mode = false;

    CastConfig cfg;
    cfg.app_id = "A1B2C3D4";
    cfg.allow_loopback_for_tests = true;
    cfg.local_input_timeout_ms = 3000;

    const Result<void> started = svc.start_session(req, cfg);
    assert(started);
    assert(svc.active());
    assert(auth.begin_count.load() == 1);

    {
        std::lock_guard<std::mutex> lock(xbox.mutex);
        assert(xbox.saw_cloud_play);
        assert(xbox.saw_connect);
        assert(xbox.saw_sdp_post);
        assert(xbox.saw_ice_post);
    }
    {
        std::lock_guard<std::mutex> lock(server.mutex);
        assert(server.saw_launch);
        assert(server.saw_session_init);
        assert(server.saw_sdp_answer);
        assert(!server.leaked_secret);
    }

    // Push gameplay input and wait for real Route B libdatachannel 20-byte LE UDP delivery!
    GamepadState pad{};
    pad.buttons = GamepadButton::kA | GamepadButton::kRB | GamepadButton::kUp;
    pad.lt = 12345;
    pad.rt = 54321;
    pad.lx = 16000;
    pad.ly = -12000;
    pad.rx = -8000;
    pad.ry = 4000;
    svc.send_input(pad, true);

    bool received_route_b = false;
    {
        std::unique_lock<std::mutex> lock(server.mutex);
        received_route_b = server.cv.wait_for(lock, std::chrono::seconds(4), [&]() {
            for (const auto &p : server.route_b_inputs) {
                if (p.state.buttons == pad.buttons && p.state.lx == pad.lx && p.state.rt == pad.rt) {
                    return true;
                }
            }
            return false;
        });
    }
    assert(received_route_b);
    assert(svc.status().input_route == CastInputRoute::LocalUdp);

    // Trigger xbox_rumble from Receiver and verify rumble callback fires with clamped values.
    {
        std::string nonce;
        {
            std::lock_guard<std::mutex> lock(server.mutex);
            nonce = server.last_session_nonce;
        }
        server.queue_app_json({{"type", "xbox_rumble"},
                               {"sessionNonce", nonce},
                               {"gamepadIndex", 0},
                               {"leftMotor", 80},
                               {"rightMotor", 140},  // clamped to 100
                               {"leftTrigger", 25},
                               {"rightTrigger", 50},
                               {"durationMs", 250},
                               {"delayMs", 10},
                               {"repeat", 2}});
    }
    {
        std::unique_lock<std::mutex> lock(cb_mutex);
        assert(cb_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return got_rumble; }));
        assert(last_rumble.left_motor == 80);
        assert(last_rumble.right_motor == 100);
        assert(last_rumble.left_trigger == 25);
        assert(last_rumble.right_trigger == 50);
        assert(last_rumble.duration_ms == 250);
        assert(last_rumble.delay_ms == 10);
        assert(last_rumble.repeat == 2);
    }

    // Stop cleanly and verify DELETE + xbox_session_stop + auth.end_session().
    const int64_t t0 = steady_ms();
    svc.stop_session();
    const int64_t stop_ms = steady_ms() - t0;
    std::printf("  stop_session elapsed: %lld ms\n", static_cast<long long>(stop_ms));
    assert(!svc.active());
    assert(auth.end_count.load() == 1);

    {
        std::unique_lock<std::mutex> lock(xbox.mutex);
        assert(xbox.cv.wait_for(lock, std::chrono::seconds(2), [&]() { return xbox.saw_delete; }));
    }
    {
        std::unique_lock<std::mutex> lock(server.mutex);
        assert(server.cv.wait_for(lock, std::chrono::seconds(1),
                                  [&]() { return server.saw_session_stop; }));
    }
    server.stop();
}

void test_loopback_xhome_and_route_a_fallback(const EphemeralTlsCert &cert) {
    MockCastReceiverServer server(cert);
    server.answer_route_b = false;  // Simulate AP client isolation blocking LAN UDP P2P.
    server.start();

    FakeSessionAuth auth;
    MockXboxSignaling xbox;
    GoogleCastServiceOptions opts;
    opts.http_fn = xbox.make_handler();
    opts.receiver_ready_wait_ms = 500;
    opts.signaling_timeout_ms = 5000;

    GoogleCastService svc(auth, std::move(opts));

    std::mutex st_mutex;
    std::condition_variable st_cv;
    bool observed_fallback_status = false;
    svc.set_status_callback([&](const CastSessionStatus &st) {
        if (st.state == CastSessionState::Streaming &&
            st.input_route == CastInputRoute::CastFallback) {
            std::lock_guard<std::mutex> lock(st_mutex);
            observed_fallback_status = true;
            st_cv.notify_all();
        }
    });

    CastSessionRequest req;
    req.device.id = "tv-1";
    req.device.friendly_name = "Living Room TV";
    req.device.ip = "127.0.0.1";
    req.device.port = server.port();
    req.device.capabilities = caps::kVideoOut;
    req.target_id = "CONSOLE_F001";
    req.title = "Xbox Series X";
    req.home_mode = true;

    CastConfig cfg;
    cfg.app_id = "A1B2C3D4";
    cfg.allow_loopback_for_tests = true;
    cfg.local_input_timeout_ms = 250;  // Fast deterministic fallback for test.

    const Result<void> started = svc.start_session(req, cfg);
    assert(started);

    // Verify xHome Remote Play endpoint + console LAN candidate merging.
    {
        std::lock_guard<std::mutex> lock(xbox.mutex);
        assert(xbox.saw_home_play);
    }
    {
        std::lock_guard<std::mutex> lock(server.mutex);
        assert(!server.leaked_secret);
        bool has_lan_console = false;
        for (const auto &c : server.remote_candidates_received) {
            if (c.find("192.168.1.90") != std::string::npos) has_lan_console = true;
        }
        assert(has_lan_console);
    }

    // Send input -> must automatically fall back to Route A Cast JSON within ~250 ms!
    GamepadState pad{};
    pad.buttons = GamepadButton::kX | GamepadButton::kLB;
    pad.lx = -24000;
    svc.send_input(pad);

    {
        std::unique_lock<std::mutex> lock(st_mutex);
        assert(st_cv.wait_for(lock, std::chrono::seconds(2),
                              [&]() { return observed_fallback_status; }));
    }
    assert(svc.status().input_route == CastInputRoute::CastFallback);

    bool received_route_a = false;
    {
        std::unique_lock<std::mutex> lock(server.mutex);
        received_route_a = server.cv.wait_for(lock, std::chrono::seconds(2), [&]() {
            for (const auto &p : server.route_a_inputs) {
                if (p.state.buttons == pad.buttons && p.state.lx == pad.lx) return true;
            }
            return false;
        });
    }
    assert(received_route_a);

    svc.stop_session();
    server.stop();
}

void test_fast_cancel_during_launch(const EphemeralTlsCert &cert) {
    MockCastReceiverServer server(cert);
    server.stall_launch = true;
    server.start();

    FakeSessionAuth auth;
    MockXboxSignaling xbox;
    GoogleCastServiceOptions opts;
    opts.http_fn = xbox.make_handler();
    GoogleCastService svc(auth, std::move(opts));

    CastSessionRequest req;
    req.device.id = "stall-tv";
    req.device.friendly_name = "Stall TV";
    req.device.ip = "127.0.0.1";
    req.device.port = server.port();
    req.device.capabilities = caps::kVideoOut;
    req.target_id = "TITLE1";
    req.title = "Test Game";

    CastConfig cfg;
    cfg.app_id = "A1B2C3D4";
    cfg.allow_loopback_for_tests = true;
    cfg.launch_timeout_ms = 10000;

    std::atomic<bool> cancel{false};
    std::thread canceller([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        cancel.store(true, std::memory_order_release);
    });

    const int64_t t0 = steady_ms();
    const Result<void> res =
        svc.start_session(req, cfg, [&]() { return cancel.load(std::memory_order_acquire); });
    const int64_t elapsed = steady_ms() - t0;
    canceller.join();
    std::printf("  cancelled launch elapsed: %lld ms\n", static_cast<long long>(elapsed));
    assert(!res);
    assert(res.error().code == "cancelled");
    assert(elapsed < 400);  // 80 ms delay + <= 50 ms cancel latency (generous margin for TSAN/CI)
    assert(!svc.active());

    server.stop();
}

// P1-1: Multi-writer AtomicCastPad stress test + concurrent send_input/stop_session/start_session.
void test_atomic_cast_pad_and_concurrent_session_stress(const EphemeralTlsCert &cert) {
    // 1. Direct multi-writer + reader stress on AtomicCastPad: zero torn snapshots and zero wedging.
    {
        AtomicCastPad pad;
        std::atomic<bool> stop{false};
        auto writer_fn = [&](uint16_t mask, int16_t axis) {
            GamepadState st{};
            st.buttons = mask;
            st.lt = static_cast<uint16_t>(mask * 3u);
            st.rt = static_cast<uint16_t>(mask * 5u);
            st.lx = axis;
            st.ly = static_cast<int16_t>(-axis);
            st.rx = static_cast<int16_t>(axis / 2);
            st.ry = static_cast<int16_t>(-axis / 2);
            for (int i = 0; i < 4000; ++i) {
                pad.store(st, (i % 50) == 0);
                if ((i % 250) == 0) pad.reset();
            }
        };
        std::thread w1(writer_fn, uint16_t{0x0011u}, int16_t{10000});
        std::thread w2(writer_fn, uint16_t{0x0022u}, int16_t{20000});
        std::thread w3(writer_fn, uint16_t{0x0044u}, int16_t{-15000});
        std::thread reader([&]() {
            while (!stop.load(std::memory_order_acquire)) {
                bool kf = false;
                const GamepadState s = pad.load(kf);
                // Every observed state must be either reset (all zero) or one coherent writer state.
                if (s.buttons == 0u) {
                    assert(s.lx == 0 && s.ly == 0 && s.lt == 0 && s.rt == 0);
                } else if (s.buttons == 0x0011u) {
                    assert(s.lx == 10000 && s.ly == -10000 && s.lt == 0x0033u && s.rt == 0x0055u);
                } else if (s.buttons == 0x0022u) {
                    assert(s.lx == 20000 && s.ly == -20000 && s.lt == 0x0066u && s.rt == 0x00AAu);
                } else if (s.buttons == 0x0044u) {
                    assert(s.lx == -15000 && s.ly == 15000 && s.lt == 0x00CCu && s.rt == 0x0154u);
                } else {
                    assert(false && "Torn GamepadState observed in AtomicCastPad");
                }
            }
        });
        w1.join();
        w2.join();
        w3.join();
        stop.store(true, std::memory_order_release);
        reader.join();

        // Final store/load must still succeed cleanly (never wedged).
        GamepadState final_st{};
        final_st.buttons = GamepadButton::kA;
        final_st.lx = 12345;
        pad.store(final_st, true);
        bool kf = false;
        const GamepadState out = pad.load(kf);
        assert(kf);
        assert(out.buttons == GamepadButton::kA && out.lx == 12345);
    }

    // 2. Concurrent send_input() + stop_session() + subsequent start_session() under TSan.
    {
        MockCastReceiverServer server(cert);
        server.answer_route_b = false;
        server.start();

        FakeSessionAuth auth;
        MockXboxSignaling xbox;
        GoogleCastServiceOptions opts;
        opts.http_fn = xbox.make_handler();
        opts.disable_route_b_for_tests = true;
        opts.receiver_ready_wait_ms = 200;
        GoogleCastService svc(auth, std::move(opts));

        CastSessionRequest req;
        req.device.id = "stress-tv";
        req.device.friendly_name = "Stress TV";
        req.device.ip = "127.0.0.1";
        req.device.port = server.port();
        req.device.capabilities = caps::kVideoOut;
        req.target_id = "TITLE1";
        req.title = "Stress Game";

        CastConfig cfg;
        cfg.app_id = "A1B2C3D4";
        cfg.allow_loopback_for_tests = true;

        assert(svc.start_session(req, cfg));
        std::atomic<bool> stop_input{false};
        std::thread input_spammer([&]() {
            for (int i = 0; !stop_input.load(std::memory_order_acquire) && i < 2000; ++i) {
                GamepadState g{};
                g.buttons = (i & 1) ? GamepadButton::kA : GamepadButton::kB;
                g.lx = static_cast<int16_t>((i % 200) * 100);
                svc.send_input(g);
                std::this_thread::yield();
            }
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        svc.stop_session();
        stop_input.store(true, std::memory_order_release);
        input_spammer.join();
        assert(!svc.active());
        server.stop();
    }
}

// P1-2: Verify Route A rapid stick motion does NOT busy-spin CPU and button edges still wake immediately.
void test_route_a_no_busy_spin_and_urgent_button_wake(const EphemeralTlsCert &cert) {
    MockCastReceiverServer server(cert);
    server.answer_route_b = false;
    server.start();

    FakeSessionAuth auth;
    MockXboxSignaling xbox;
    GoogleCastServiceOptions opts;
    opts.http_fn = xbox.make_handler();
    opts.disable_route_b_for_tests = true;
    opts.receiver_ready_wait_ms = 200;
    GoogleCastService svc(auth, std::move(opts));

    CastSessionRequest req;
    req.device.id = "spin-tv";
    req.device.friendly_name = "Spin Check TV";
    req.device.ip = "127.0.0.1";
    req.device.port = server.port();
    req.device.capabilities = caps::kVideoOut;
    req.target_id = "TITLE1";
    req.title = "Spin Game";

    CastConfig cfg;
    cfg.app_id = "A1B2C3D4";
    cfg.allow_loopback_for_tests = true;

    assert(svc.start_session(req, cfg));

    // Wait for initial neutral input packet so Route A is active.
    {
        std::unique_lock<std::mutex> lock(server.mutex);
        assert(server.cv.wait_for(lock, std::chrono::seconds(2),
                                  [&]() { return !server.route_a_inputs.empty(); }));
    }

    const uint32_t iters_before = svc.debug_worker_iterations();
    size_t sent_before = 0;
    {
        std::lock_guard<std::mutex> lock(server.mutex);
        sent_before = server.route_a_inputs.size();
    }

    // Feed 45 rapid stick-only motion updates over ~135 ms (3 ms cadence).
    // A busy-spinning loop would execute 100,000+ iterations; bounded waiting stays < 120!
    for (int i = 1; i <= 45; ++i) {
        GamepadState g{};
        g.lx = static_cast<int16_t>(i * 500);
        svc.send_input(g);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }

    const uint32_t iters_delta = svc.debug_worker_iterations() - iters_before;
    size_t sent_delta = 0;
    {
        std::lock_guard<std::mutex> lock(server.mutex);
        sent_delta = server.route_a_inputs.size() - sent_before;
    }
    std::printf("  Route A stick spam: %u worker iterations, %zu JSON packets sent in ~135 ms\n",
                iters_delta, sent_delta);
    assert(iters_delta < 120u);
    assert(sent_delta >= 2u && sent_delta <= 10u);

    // Button edge during motion cooldown must still wake immediately (urgent_gen_).
    GamepadState btn{};
    btn.buttons = GamepadButton::kY;
    btn.lx = 22500;
    const int64_t btn_t0 = steady_ms();
    svc.send_input(btn);
    bool got_btn = false;
    {
        std::unique_lock<std::mutex> lock(server.mutex);
        got_btn = server.cv.wait_for(lock, std::chrono::milliseconds(150), [&]() {
            for (const auto &p : server.route_a_inputs) {
                if (p.state.buttons == GamepadButton::kY) return true;
            }
            return false;
        });
    }
    const int64_t btn_ms = steady_ms() - btn_t0;
    std::printf("  Route A urgent button wake elapsed: %lld ms\n", static_cast<long long>(btn_ms));
    assert(got_btn);

    svc.stop_session();
    server.stop();
}

// P1-3: Verify stop_session() returns promptly even when Xbox /keepalive or /play HTTP stalls.
void test_nonblocking_stop_during_stalled_http(const EphemeralTlsCert &cert) {
    // Part A: Stalled /keepalive (350 ms DNS-like stall) must NOT block stop_session().
    {
        MockCastReceiverServer server(cert);
        server.answer_route_b = false;
        server.start();

        FakeSessionAuth auth;
        MockXboxSignaling xbox;
        xbox.stall_keepalive_ms = 350;
        GoogleCastServiceOptions opts;
        opts.http_fn = xbox.make_handler();
        opts.disable_route_b_for_tests = true;
        opts.receiver_ready_wait_ms = 200;
        opts.keepalive_interval_override_ms = 30;
        GoogleCastService svc(auth, std::move(opts));

        CastSessionRequest req;
        req.device.id = "ka-stall";
        req.device.friendly_name = "Keepalive Stall TV";
        req.device.ip = "127.0.0.1";
        req.device.port = server.port();
        req.device.capabilities = caps::kVideoOut;
        req.target_id = "TITLE1";
        req.title = "Keepalive Game";

        CastConfig cfg;
        cfg.app_id = "A1B2C3D4";
        cfg.allow_loopback_for_tests = true;

        assert(svc.start_session(req, cfg));
        {
            std::unique_lock<std::mutex> lock(xbox.mutex);
            assert(xbox.cv.wait_for(lock, std::chrono::seconds(2),
                                    [&]() { return xbox.saw_keepalive; }));
        }
        const int64_t t0 = steady_ms();
        svc.stop_session();
        const int64_t elapsed = steady_ms() - t0;
        std::printf("  stop_session during 350 ms stalled /keepalive: %lld ms\n",
                    static_cast<long long>(elapsed));
        assert(elapsed < 120);
        assert(!svc.active());
        server.stop();
    }

    // Part B: Concurrent stop_session() while start_session() is stalled inside /play returns fast.
    {
        MockCastReceiverServer server(cert);
        server.start();

        FakeSessionAuth auth;
        MockXboxSignaling xbox;
        xbox.stall_play_ms = 800;
        GoogleCastServiceOptions opts;
        opts.http_fn = xbox.make_handler();
        opts.receiver_ready_wait_ms = 100;
        GoogleCastService svc(auth, std::move(opts));

        CastSessionRequest req;
        req.device.id = "play-stall";
        req.device.friendly_name = "Play Stall TV";
        req.device.ip = "127.0.0.1";
        req.device.port = server.port();
        req.device.capabilities = caps::kVideoOut;
        req.target_id = "TITLE1";
        req.title = "Play Game";

        CastConfig cfg;
        cfg.app_id = "A1B2C3D4";
        cfg.allow_loopback_for_tests = true;

        Result<void> start_res;
        std::thread starter([&]() { start_res = svc.start_session(req, cfg); });
        std::this_thread::sleep_for(std::chrono::milliseconds(150));

        const int64_t t0 = steady_ms();
        svc.stop_session();
        const int64_t stop_ms = steady_ms() - t0;
        std::printf("  stop_session during stalled start_session(/play): %lld ms\n",
                    static_cast<long long>(stop_ms));
        assert(stop_ms < 80);

        starter.join();
        assert(!start_res);
        assert(!svc.active());
        server.stop();
    }
}

// P1-4 + P2-2: App-level tp.connection CLOSE transitions to Error and cleans up resources
// (auth_.end_session() + Xbox DELETE) automatically even before an external stop_session() call.
void test_app_connection_close_and_remote_cleanup(const EphemeralTlsCert &cert) {
    MockCastReceiverServer server(cert);
    server.answer_route_b = false;
    server.start();

    FakeSessionAuth auth;
    MockXboxSignaling xbox;
    GoogleCastServiceOptions opts;
    opts.http_fn = xbox.make_handler();
    opts.disable_route_b_for_tests = true;
    opts.receiver_ready_wait_ms = 200;
    GoogleCastService svc(auth, std::move(opts));

    std::mutex cb_mutex;
    std::condition_variable cb_cv;
    bool got_error = false;
    CastSessionStatus last_err_status;
    svc.set_status_callback([&](const CastSessionStatus &st) {
        if (st.state == CastSessionState::Error) {
            std::lock_guard<std::mutex> lock(cb_mutex);
            got_error = true;
            last_err_status = st;
            cb_cv.notify_all();
        }
    });

    CastSessionRequest req;
    req.device.id = "close-tv";
    req.device.friendly_name = "Close TV";
    req.device.ip = "127.0.0.1";
    req.device.port = server.port();
    req.device.capabilities = caps::kVideoOut;
    req.target_id = "TITLE1";
    req.title = "Close Game";

    CastConfig cfg;
    cfg.app_id = "A1B2C3D4";
    cfg.allow_loopback_for_tests = true;

    assert(svc.start_session(req, cfg));
    assert(auth.begin_count.load() == 1);
    assert(auth.end_count.load() == 0);

    // Receiver app closes while platform TLS stays connected.
    server.queue_app_close();

    {
        std::unique_lock<std::mutex> lock(cb_mutex);
        assert(cb_cv.wait_for(lock, std::chrono::seconds(2), [&]() { return got_error; }));
        assert(last_err_status.error.code == CastErrorCode::Disconnected);
        assert(last_err_status.error.detail == "Cast receiver app closed");
    }
    assert(!svc.active());
    // Remote-end cleanup must have already released auth session and enqueued Xbox DELETE!
    assert(auth.end_count.load() == 1);
    {
        std::unique_lock<std::mutex> lock(xbox.mutex);
        assert(xbox.cv.wait_for(lock, std::chrono::seconds(2), [&]() { return xbox.saw_delete; }));
    }

    // Subsequent stop_session() must NOT double-call auth.end_session().
    svc.stop_session();
    assert(auth.end_count.load() == 1);
    server.stop();
}

// PR 145 P1 + P2 regression test:
// Stage 4 xbox_error and SDP offer timeout must release mutex_ before fail_and_cleanup()
// (preventing deterministic self-deadlock on set_status_and_notify() and AB-BA deadlock with
// cast_client_.close()) and redact sensitive text / control chars before logging err.detail.
void test_stage4_sdp_offer_failure_no_deadlock_and_redacted_log(const EphemeralTlsCert &cert) {
    struct CaptureLogPort final : ports::LogPort {
        std::mutex m;
        std::vector<std::string> warnings;
        void log(ports::LogLevel level, const char *tag, const std::string &message) override {
            if (level == ports::LogLevel::Warn && tag && std::string(tag) == "cast") {
                std::lock_guard<std::mutex> lock(m);
                warnings.push_back(message);
            }
        }
    };

    // Part A: Receiver replies with xbox_error containing sensitive URI/token + newline in Stage 4.
    {
        CaptureLogPort log_sink;
        ports::LogPort *prev_sink = ports::log_port();
        ports::set_log_port(&log_sink);

        MockCastReceiverServer server(cert);
        server.answer_route_b = false;
        server.stage4_xbox_error =
            "Offer failed transferUri=https://xbox.example/s?tok=SECRET_QUERY_999\nforged_log";
        server.start();

        FakeSessionAuth auth;
        MockXboxSignaling xbox;
        GoogleCastServiceOptions opts;
        opts.http_fn = xbox.make_handler();
        opts.disable_route_b_for_tests = true;
        opts.receiver_ready_wait_ms = 200;
        opts.signaling_timeout_ms = 1000;
        GoogleCastService svc(auth, std::move(opts));

        CastSessionRequest req;
        req.device.id = "stage4-err";
        req.device.friendly_name = "Stage 4 Error TV";
        req.device.ip = "127.0.0.1";
        req.device.port = server.port();
        req.device.capabilities = caps::kVideoOut;
        req.target_id = "TITLE1";
        req.title = "Stage 4 Error Game";

        CastConfig cfg;
        cfg.app_id = "A1B2C3D4";
        cfg.allow_loopback_for_tests = true;

        const int64_t t0 = steady_ms();
        const Result<void> res = svc.start_session(req, cfg);
        const int64_t elapsed = steady_ms() - t0;
        ports::set_log_port(prev_sink);

        assert(!res);
        assert(elapsed < 2000);
        assert(!svc.active());
        const CastSessionStatus st = svc.status();
        assert(st.state == CastSessionState::Error);
        assert(st.error.code == CastErrorCode::SessionFailed);
        assert(auth.begin_count.load() == 1);
        assert(auth.end_count.load() == 1);
        {
            std::unique_lock<std::mutex> lock(xbox.mutex);
            assert(xbox.cv.wait_for(lock, std::chrono::seconds(2), [&]() { return xbox.saw_delete; }));
        }

        // Verify logged warning redacted sensitive query/transferUri and flattened newlines.
        bool saw_session_fail_log = false;
        {
            std::lock_guard<std::mutex> lock(log_sink.m);
            for (const std::string &w : log_sink.warnings) {
                if (w.find("Cast session failed") != std::string::npos) {
                    saw_session_fail_log = true;
                    assert(w.find("SECRET_QUERY_999") == std::string::npos);
                    assert(w.find("xbox.example/s") == std::string::npos);
                    assert(w.find('\n') == std::string::npos);
                    assert(w.find('\r') == std::string::npos);
                    assert(w.find("[redacted]") != std::string::npos);
                }
            }
        }
        assert(saw_session_fail_log);

        svc.stop_session();
        server.stop();
    }

    // Part B: Receiver stalls without sending xbox_sdp_offer -> Stage 4 timeout returns cleanly.
    {
        MockCastReceiverServer server(cert);
        server.answer_route_b = false;
        server.stall_sdp_offer = true;
        server.start();

        FakeSessionAuth auth;
        MockXboxSignaling xbox;
        GoogleCastServiceOptions opts;
        opts.http_fn = xbox.make_handler();
        opts.disable_route_b_for_tests = true;
        opts.receiver_ready_wait_ms = 200;
        opts.signaling_timeout_ms = 1000;
        GoogleCastService svc(auth, std::move(opts));

        CastSessionRequest req;
        req.device.id = "stage4-timeout";
        req.device.friendly_name = "Stage 4 Timeout TV";
        req.device.ip = "127.0.0.1";
        req.device.port = server.port();
        req.device.capabilities = caps::kVideoOut;
        req.target_id = "TITLE1";
        req.title = "Stage 4 Timeout Game";

        CastConfig cfg;
        cfg.app_id = "A1B2C3D4";
        cfg.allow_loopback_for_tests = true;

        const int64_t t0 = steady_ms();
        const Result<void> res = svc.start_session(req, cfg);
        const int64_t elapsed = steady_ms() - t0;

        assert(!res);
        assert(elapsed >= 900 && elapsed < 3000);
        assert(!svc.active());
        const CastSessionStatus st = svc.status();
        assert(st.state == CastSessionState::Error);
        assert(st.error.code == CastErrorCode::Timeout);
        assert(auth.begin_count.load() == 1);
        assert(auth.end_count.load() == 1);
        svc.stop_session();
        server.stop();
    }
}

void test_receiver_display_cap_and_stats(const EphemeralTlsCert &cert) {
    // 1. Pure unit assertions for apply_receiver_display_cap().
    {
        // Standard 1080p/4K Chromecast reports a 1280x720 CSS viewport with canDisplay1080p=true,
        // isTouchDisplay=false: MUST stay uncapped!
        CastSessionRequest req;
        req.width = 2560;
        req.height = 1440;
        req.max_kbps = 20000;
        req.resolution_alias = "1440";
        bool modern_web = true;
        assert(!apply_receiver_display_cap(1280, 720, req, modern_web, true, false));
        assert(req.width == 2560 && req.height == 1440);
        assert(req.resolution_alias == "1440");
        assert(req.max_kbps == 20000);
        assert(modern_web);
    }
    {
        // Sub-720p smart display (Nest Hub 1024x600) is capped even if booleans are omitted/default.
        CastSessionRequest req;
        req.width = 2560;
        req.height = 1440;
        req.max_kbps = 0;  // Auto
        req.resolution_alias = "1440";
        bool modern_web = true;
        assert(apply_receiver_display_cap(1024, 600, req, modern_web, true, false));
        assert(req.width == 1280 && req.height == 720);
        assert(req.resolution_alias == "720");
        assert(!modern_web);
        assert(req.max_kbps == 8000);
    }
    {
        // Touch smart display <= 1280x800 (Nest Hub Max) is capped, preserving lower manual kbps.
        CastSessionRequest req;
        req.width = 1920;
        req.height = 1080;
        req.max_kbps = 5000;  // Manual lower cap preserved.
        req.resolution_alias = "1080";
        bool modern_web = true;
        assert(apply_receiver_display_cap(1280, 800, req, modern_web, true, true));
        assert(req.width == 1280 && req.height == 720);
        assert(req.resolution_alias == "720");
        assert(!modern_web);
        assert(req.max_kbps == 5000);
    }
    {
        // Hardware reporting canDisplay1080p=false is capped even on a 1280x720 non-touch receiver.
        CastSessionRequest req;
        req.width = 1920;
        req.height = 1080;
        req.max_kbps = 15000;
        req.resolution_alias = "1080";
        bool modern_web = true;
        assert(apply_receiver_display_cap(1280, 720, req, modern_web, false, false));
        assert(req.width == 1280 && req.height == 720);
        assert(req.resolution_alias == "720");
        assert(!modern_web);
        assert(req.max_kbps == 8000);
    }
    {
        // 1080p and 4K Cast TVs (and unknown 0x0 dims with default caps) must NOT be capped.
        CastSessionRequest req;
        req.width = 2560;
        req.height = 1440;
        req.max_kbps = 20000;
        req.resolution_alias = "1440";
        bool modern_web = true;
        assert(!apply_receiver_display_cap(1920, 1080, req, modern_web, true, false));
        assert(!apply_receiver_display_cap(3840, 2160, req, modern_web, true, false));
        assert(!apply_receiver_display_cap(0, 0, req, modern_web, true, false));
        assert(req.width == 2560 && req.height == 1440);
        assert(req.max_kbps == 20000);
        assert(modern_web);
    }

    // 1b. Full loopback E2E: 1080p/4K Chromecast with 1280x720 CSS viewport stays UNCAPPED.
    {
        MockCastReceiverServer server(cert);
        server.answer_route_b = false;
        server.screen_w = 1280;
        server.screen_h = 720;
        server.can_display_1080p = true;
        server.is_touch_display = false;
        server.start();

        FakeSessionAuth auth;
        MockXboxSignaling xbox;
        GoogleCastServiceOptions opts;
        opts.http_fn = xbox.make_handler();
        opts.disable_route_b_for_tests = true;
        opts.receiver_ready_wait_ms = 500;
        GoogleCastService svc(auth, std::move(opts));

        CastSessionRequest req;
        req.device.id = "cc-4k";
        req.device.friendly_name = "Chromecast 4K";
        req.device.ip = "127.0.0.1";
        req.device.port = server.port();
        req.device.capabilities = caps::kVideoOut;
        req.target_id = "TITLE_4K";
        req.title = "4K Test";
        req.width = 2560;
        req.height = 1440;
        req.max_kbps = 20000;
        req.resolution_alias = "1440";

        CastConfig cfg;
        cfg.app_id = "A1B2C3D4";
        cfg.allow_loopback_for_tests = true;

        assert(svc.start_session(req, cfg));
        {
            std::lock_guard<std::mutex> lock(server.mutex);
            assert(server.saw_session_init);
            assert(server.last_init_width == 2560);
            assert(server.last_init_height == 1440);
            assert(server.last_init_max_kbps == 20000);
            assert(server.last_init_resolution_alias == "1440");
        }
        svc.stop_session();
        server.stop();
    }

    // 2. Full loopback E2E: Nest Hub 1024x600 receiver triggers 720p/8000kbps cap and logs PII-free stats.
    struct CaptureInfoLog final : ports::LogPort {
        std::mutex m;
        std::condition_variable cv;
        std::vector<std::string> infos;
        void log(ports::LogLevel level, const char *tag, const std::string &message) override {
            if (level == ports::LogLevel::Info && tag && std::string(tag) == "cast") {
                std::lock_guard<std::mutex> lock(m);
                infos.push_back(message);
                cv.notify_all();
            }
        }
    };

    CaptureInfoLog log_sink;
    ports::LogPort *prev_sink = ports::log_port();
    ports::set_log_port(&log_sink);

    MockCastReceiverServer server(cert);
    server.answer_route_b = false;
    server.screen_w = 1024;
    server.screen_h = 600;
    server.start();

    FakeSessionAuth auth;
    MockXboxSignaling xbox;
    GoogleCastServiceOptions opts;
    opts.http_fn = xbox.make_handler();
    opts.disable_route_b_for_tests = true;
    opts.receiver_ready_wait_ms = 500;
    GoogleCastService svc(auth, std::move(opts));

    CastSessionRequest req;
    req.device.id = "nest-hub";
    req.device.friendly_name = "Nest Hub";
    req.device.ip = "127.0.0.1";
    req.device.port = server.port();
    req.device.capabilities = caps::kVideoOut;
    req.target_id = "TITLE_CAP";
    req.title = "Cap Test";
    req.width = 2560;
    req.height = 1440;
    req.max_kbps = 20000;
    req.resolution_alias = "1440";

    CastConfig cfg;
    cfg.app_id = "A1B2C3D4";
    cfg.allow_loopback_for_tests = true;

    assert(svc.start_session(req, cfg));
    std::string nonce;
    {
        std::lock_guard<std::mutex> lock(server.mutex);
        assert(server.saw_session_init);
        assert(server.last_init_width == 1280);
        assert(server.last_init_height == 720);
        assert(server.last_init_max_kbps == 8000);
        assert(server.last_init_resolution_alias == "720");
        nonce = server.last_session_nonce;
    }

    // Send malformed receiver_stats (wrong types / nulls) followed by valid receiver_stats.
    server.queue_app_json({{"type", "receiver_stats"},
                           {"sessionNonce", nonce},
                           {"decoder", nullptr},
                           {"fps", "not-a-number"},
                           {"width", nullptr}});
    server.queue_app_json({{"type", "receiver_stats"},
                           {"sessionNonce", nonce},
                           {"decoder", "MediaCodec\nHW"},
                           {"fps", 59.8},
                           {"width", 1280},
                           {"height", 720},
                           {"decodeMs", 1.4},
                           {"videoJbMs", 8.2},
                           {"audioJbMs", 35.0},
                           {"xboxRttMs", 18.5},
                           {"lanRttMs", 0.6}});

    bool saw_cap_log = false;
    bool saw_stats_log = false;
    {
        std::unique_lock<std::mutex> lock(log_sink.m);
        log_sink.cv.wait_for(lock, std::chrono::seconds(2), [&]() {
            for (const auto &line : log_sink.infos) {
                if (line.find("Capping Cast stream to 720p for 1024x600 receiver") != std::string::npos) {
                    saw_cap_log = true;
                }
                if (line.find("Cast receiver stats: 1280x720") != std::string::npos &&
                    line.find("decoder=MediaCodecHW") != std::string::npos) {
                    saw_stats_log = true;
                }
            }
            return saw_cap_log && saw_stats_log;
        });
    }

    ports::set_log_port(prev_sink);
    assert(saw_cap_log);
    assert(saw_stats_log);

    svc.stop_session();
    server.stop();
}

void test_send_input_prompt_wakeup_route_b(const EphemeralTlsCert &cert) {
    MockCastReceiverServer server(cert);
    server.answer_route_b = true;
    server.start();

    FakeSessionAuth auth;
    MockXboxSignaling xbox;
    GoogleCastServiceOptions opts;
    opts.http_fn = xbox.make_handler();
    opts.receiver_ready_wait_ms = 500;
    GoogleCastService svc(auth, std::move(opts));

    CastSessionRequest req;
    req.device.id = "wake-hub";
    req.device.friendly_name = "Wake Hub";
    req.device.ip = "127.0.0.1";
    req.device.port = server.port();
    req.device.capabilities = caps::kVideoOut;
    req.target_id = "TITLE_WAKE";
    req.title = "Wake Test";

    CastConfig cfg;
    cfg.app_id = "A1B2C3D4";
    cfg.allow_loopback_for_tests = true;
    cfg.local_input_timeout_ms = 3000;

    assert(svc.start_session(req, cfg));

    // Wait for Route B channel to open and receive the first input packet.
    GamepadState init_pad{};
    init_pad.buttons = GamepadButton::kA;
    svc.send_input(init_pad);
    {
        std::unique_lock<std::mutex> lock(server.mutex);
        assert(server.cv.wait_for(lock, std::chrono::seconds(4), [&]() {
            return !server.route_b_inputs.empty();
        }));
    }

    // Send 25 sequential distinct states and wait for each echo; synchronized notify prevents
    // repeated 10 ms lost-wakeup stalls from accumulating.
    int slow_wakes = 0;
    for (int i = 1; i <= 25; ++i) {
        GamepadState g{};
        g.buttons = (i & 1) ? GamepadButton::kX : GamepadButton::kY;
        g.lx = static_cast<int16_t>(i * 1000);
        const int64_t t0 = steady_ms();
        svc.send_input(g);
        bool got = false;
        {
            std::unique_lock<std::mutex> lock(server.mutex);
            got = server.cv.wait_for(lock, std::chrono::milliseconds(250), [&]() {
                return !server.route_b_inputs.empty() &&
                       server.route_b_inputs.back().state.lx == g.lx;
            });
        }
        const int64_t dt = steady_ms() - t0;
        assert(got);
        if (dt >= 25) ++slow_wakes;
    }
    assert(slow_wakes <= 2);

    svc.stop_session();
    server.stop();
}

}  // namespace

int main() {
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif
    EphemeralTlsCert cert;
    test_validation_and_multicast_lock_raii();
    test_loopback_cloud_route_b_rumble_and_teardown(cert);
    test_loopback_xhome_and_route_a_fallback(cert);
    test_fast_cancel_during_launch(cert);
    test_atomic_cast_pad_and_concurrent_session_stress(cert);
    test_route_a_no_busy_spin_and_urgent_button_wake(cert);
    test_nonblocking_stop_during_stalled_http(cert);
    test_app_connection_close_and_remote_cleanup(cert);
    test_stage4_sdp_offer_failure_no_deadlock_and_redacted_log(cert);
    test_receiver_display_cap_and_stats(cert);
    test_send_input_prompt_wakeup_route_b(cert);
    std::printf("google-cast-service: all tests passed\n");
    return 0;
}
