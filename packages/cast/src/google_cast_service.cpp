#include "google_cast_service.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/rand.h>
#include <rtc/rtc.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <nlohmann/json.hpp>
#include <set>
#include <utility>

#include "google_cast_input_wire.hpp"
#include "mdns_parser.hpp"
#include "companion_lan_addrs.hpp"
#include "xbox_protocol.hpp"
#include "application/diagnostics_redaction.hpp"
#include "ports/log_port.hpp"

namespace xs::cast {
namespace {

using json = nlohmann::json;

constexpr int kInputTickMs = 10;
constexpr int kInputKeepaliveMs = 200;
constexpr int kRouteAMotionIntervalMs = 30;
constexpr int kRouteBOfferGatherMs = 150;
constexpr int kMaxXboxStatePolls = 300;
constexpr int kXboxExchangeTimeoutMs = 15000;

int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string make_session_nonce() {
    uint8_t raw[8] = {};
    if (RAND_bytes(raw, sizeof(raw)) != 1) {
        const uint32_t t = static_cast<uint32_t>(steady_now_ms() & 0xFFFFFFFFu);
        for (size_t i = 0; i < sizeof(raw); ++i) {
            raw[i] = static_cast<uint8_t>((t >> ((i % 4) * 8)) ^ static_cast<uint32_t>(i * 37u));
        }
    }
    char hex[17] = {};
    for (size_t i = 0; i < sizeof(raw); ++i) {
        std::snprintf(hex + i * 2, 3, "%02x", raw[i]);
    }
    return std::string(hex, 16);
}

bool set_nonblocking_cloexec(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) return false;
#ifdef FD_CLOEXEC
    const int fd_flags = ::fcntl(fd, F_GETFD, 0);
    if (fd_flags >= 0) (void)::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC);
#endif
    return true;
}

std::string read_string_field(const json &obj, const char *key) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return {};
    return it->get<std::string>();
}

int read_int_field(const json &obj, const char *key, int fallback = 0) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_number_integer()) return fallback;
    const int64_t v = it->get<int64_t>();
    if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max()) return fallback;
    return static_cast<int>(v);
}

int clamp_percent_u8(int v) { return std::clamp(v, 0, 100); }

uint16_t clamp_u16(int v) { return static_cast<uint16_t>(std::clamp(v, 0, 65535)); }

uint8_t clamp_u8(int v) { return static_cast<uint8_t>(std::clamp(v, 0, 255)); }

struct MulticastLockGuard {
    std::function<void(bool)> fn;
    bool held = false;
    explicit MulticastLockGuard(std::function<void(bool)> lock_fn) : fn(std::move(lock_fn)) {
        if (fn) {
            fn(true);
            held = true;
        }
    }
    ~MulticastLockGuard() {
        if (held && fn) {
            fn(false);
            held = false;
        }
    }
};

void send_mdns_query_to_interfaces(int sock_fd, const std::vector<uint8_t> &packet,
                                   const std::vector<std::string> &iface_ips) {
    if (sock_fd < 0 || packet.empty()) return;
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(kMdnsPort);
    if (::inet_pton(AF_INET, kMdnsMulticastIpv4, &dst.sin_addr) != 1) return;

    if (iface_ips.empty()) {
        (void)::sendto(sock_fd, packet.data(), packet.size(), 0,
                       reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
        return;
    }
    for (const std::string &ip : iface_ips) {
        in_addr if_addr{};
        if (::inet_pton(AF_INET, ip.c_str(), &if_addr) != 1) continue;
        (void)::setsockopt(sock_fd, IPPROTO_IP, IP_MULTICAST_IF, &if_addr, sizeof(if_addr));
        (void)::sendto(sock_fd, packet.data(), packet.size(), 0,
                       reinterpret_cast<const sockaddr *>(&dst), sizeof(dst));
    }
}

CastError make_cast_error(CastErrorCode code, std::string detail) {
    CastError e;
    e.code = code;
    e.detail = std::move(detail);
    return e;
}

DomainError to_result_error(const CastError &err) {
    return DomainError{cast_error_code_name(err.code),
                       err.detail.empty() ? std::string("Google Cast session failed") : err.detail};
}

std::string sanitize_cast_log_text(const std::string &text, size_t max_len = 240) {
    std::string safe = application::redact_secrets(text);
    for (char &ch : safe) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        if (uch < 0x20u || uch == 0x7fu) ch = ' ';
    }
    if (safe.size() > max_len) {
        safe.resize(max_len);
        safe += "...";
    }
    return safe;
}

}  // namespace

// ---- AtomicCastPad ---------------------------------------------------------------------------

void AtomicCastPad::store(const GamepadState &state, bool request_keyframe) {
    bool urgent = request_keyframe;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state.buttons != state_.buttons) urgent = true;
        state_ = state;
        if (request_keyframe) keyframe_pending_ = true;
    }
    change_gen_.fetch_add(1u, std::memory_order_acq_rel);
    if (urgent) {
        urgent_gen_.fetch_add(1u, std::memory_order_acq_rel);
    }
}

GamepadState AtomicCastPad::load(bool &request_keyframe_out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    request_keyframe_out = keyframe_pending_;
    keyframe_pending_ = false;
    return state_;
}

GamepadState AtomicCastPad::peek(bool &request_keyframe_out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    request_keyframe_out = keyframe_pending_;
    return state_;
}

void AtomicCastPad::clear_keyframe() const {
    std::lock_guard<std::mutex> lock(mutex_);
    keyframe_pending_ = false;
}

void AtomicCastPad::reset() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        state_ = GamepadState{};
        keyframe_pending_ = false;
    }
    change_gen_.fetch_add(1u, std::memory_order_acq_rel);
    urgent_gen_.fetch_add(1u, std::memory_order_acq_rel);
}

// ---- GoogleCastService -----------------------------------------------------------------------

GoogleCastService::GoogleCastService(ports::SessionAuthPort &auth,
                                     GoogleCastServiceOptions options)
    : auth_(auth),
      options_(std::move(options)),
      teardown_([this](const SessionDeleteRequest &req, const SessionTeardown::CancelCheck &cancelled) {
          if (req.url.empty()) return;
          if (cancelled && cancelled()) {
              LOGI("cast", "Skipped Xbox session DELETE during shutdown");
              return;
          }
          http::RequestOptions opt;
          opt.timeout_ms = 5000;
          opt.connect_timeout_ms = 3000;
          opt.cancelled = cancelled;
          opt.prefer_system_tls = req.prefer_system_tls;
          if (req.prefer_system_tls) {
              opt.allow_native_fallback = false;
              opt.fallback_headers = req.fallback_headers;
          }
          const Response r = perform_http("DELETE", req.url, req.headers, {}, opt);
          LOGI("cast", "Xbox Cast session DELETE -> %ld", r.status);
      }) {
    http_thread_ = std::thread([this]() { http_worker_loop(); });
}

GoogleCastService::~GoogleCastService() {
    stop_requested_.store(true, std::memory_order_release);
    session_epoch_.fetch_add(1u, std::memory_order_acq_rel);
    deactivate_http_worker();
    cv_.notify_all();
    {
        std::unique_lock<std::mutex> life_lock(lifecycle_mutex_);
        lifecycle_cv_.wait(life_lock, [this]() { return !start_in_progress_; });
    }
    stop_session_internal(false);
    {
        std::lock_guard<std::mutex> hlock(http_mutex_);
        http_shutdown_ = true;
        http_session_active_ = false;
        http_late_ice_.clear();
    }
    http_gen_.fetch_add(1u, std::memory_order_acq_rel);
    http_cv_.notify_all();
    if (http_thread_.joinable()) {
        http_thread_.join();
    }
    teardown_.shutdown();
}

void GoogleCastService::set_status_callback(StatusCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    status_cb_ = std::move(cb);
}

void GoogleCastService::set_rumble_callback(RumbleCallback cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    rumble_cb_ = std::move(cb);
}

CastSessionStatus GoogleCastService::status() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return status_;
}

bool GoogleCastService::active() const {
    return active_.load(std::memory_order_acquire);
}

Response GoogleCastService::perform_http(const std::string &method, const std::string &url,
                                         const Headers &headers, const std::string &body,
                                         const http::RequestOptions &options) const {
    if (options_.http_fn) {
        return options_.http_fn(method, url, headers, body, options);
    }
    return http::request(method, url, headers, body, options);
}

Response GoogleCastService::xbox_api(const ActiveSessionContext &ctx, const std::string &method,
                                     const std::string &path, const json &body,
                                     const CancelCheck &cancelled) const {
    const bool play = !ctx.home_mode && path == endpoints::kCloudPlay;
    GssvCloudHeaders gh;
    if (!ctx.home_mode) {
        const ports::CloudCredential cred = auth_.cloud_credential();
        gh = make_gssv_cloud_api_headers(cred.token, ctx.os_name, ctx.request.width,
                                         ctx.request.height, ctx.modern_web, play,
                                         cred.prefer_system_tls);
    } else {
        const std::string token = auth_.xhome_credential().token;
        gh.headers = make_api_headers(token, ctx.os_name, ctx.request.width, ctx.request.height,
                                      ctx.modern_web);
        gh.native_headers = gh.headers;
    }
    std::string rel = path;
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
    const std::string url = ctx.base_uri + "/" + rel;
    http::RequestOptions opt;
    opt.timeout_ms = 20000;
    opt.connect_timeout_ms = 5000;
    opt.cancelled = [this, &cancelled]() {
        return stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled());
    };
    gh.apply(opt);
    if (method == "POST") {
        Headers h = std::move(gh.headers);
        h["Content-Type"] = "application/json";
        if (opt.prefer_system_tls && !opt.fallback_headers.empty()) {
            opt.fallback_headers["Content-Type"] = "application/json";
        }
        const std::string payload = (body.is_null() ? json::object() : body).dump();
        return perform_http("POST", url, h, payload, opt);
    }
    return perform_http(method, url, gh.headers, {}, opt);
}

Response GoogleCastService::xbox_session_api(const ActiveSessionContext &ctx,
                                             const std::string &method,
                                             const std::string &suffix, const json &body,
                                             const CancelCheck &cancelled) const {
    GssvCloudHeaders gh;
    if (!ctx.home_mode) {
        const ports::CloudCredential cred = auth_.cloud_credential();
        gh = make_gssv_cloud_api_headers(cred.token, ctx.os_name, ctx.request.width,
                                         ctx.request.height, ctx.modern_web, false,
                                         cred.prefer_system_tls);
    } else {
        const std::string token = auth_.xhome_credential().token;
        gh.headers = make_api_headers(token, ctx.os_name, ctx.request.width, ctx.request.height,
                                      ctx.modern_web);
        gh.native_headers = gh.headers;
    }
    const std::string url = resolve_session_url(ctx.base_uri, ctx.session_path, ctx.transfer_uri, suffix);
    http::RequestOptions opt;
    opt.timeout_ms = 15000;
    opt.connect_timeout_ms = 5000;
    opt.cancelled = [this, &cancelled]() {
        return stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled());
    };
    gh.apply(opt);
    if (method == "POST") {
        Headers h = std::move(gh.headers);
        h["Content-Type"] = "application/json";
        if (opt.prefer_system_tls && !opt.fallback_headers.empty()) {
            opt.fallback_headers["Content-Type"] = "application/json";
        }
        const std::string payload = (body.is_null() ? json::object() : body).dump();
        return perform_http("POST", url, h, payload, opt);
    }
    return perform_http(method, url, gh.headers, {}, opt);
}

json GoogleCastService::poll_xbox_exchange(const ActiveSessionContext &ctx,
                                           const std::string &suffix, int timeout_ms,
                                           const CancelCheck &cancelled) {
    const int64_t deadline = steady_now_ms() + std::max(500, timeout_ms);
    while (steady_now_ms() < deadline) {
        if (stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled())) {
            return nullptr;
        }
        const Response r = xbox_session_api(ctx, "GET", suffix, nullptr, cancelled);
        if (stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled())) {
            return nullptr;
        }
        if (r.status == 200 && !r.body.empty()) {
            json payload = parse_exchange_payload(r.json_body());
            if (!payload.is_null()) return payload;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, std::chrono::milliseconds(50), [this, &cancelled]() {
            return stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled());
        });
    }
    return nullptr;
}

void GoogleCastService::notify_status_snapshot(const CastSessionStatus &snap) {
    StatusCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cb = status_cb_;
    }
    if (cb) cb(snap);
}

void GoogleCastService::set_status_and_notify(CastSessionState state, CastInputRoute route,
                                              const std::string &device_name,
                                              const std::string &title, int idle_warning_seconds,
                                              CastError error) {
    CastSessionStatus snap;
    StatusCallback cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_.state = state;
        status_.input_route = route;
        status_.device_name = device_name;
        status_.title = title;
        status_.idle_warning_seconds = idle_warning_seconds;
        status_.error = std::move(error);
        snap = status_;
        cb = status_cb_;
    }
    if (cb) cb(snap);
}

void GoogleCastService::update_status_locked(CastSessionState state, CastError error) {
    status_.state = state;
    status_.error = std::move(error);
}

// ---- mDNS Discovery --------------------------------------------------------------------------

std::vector<CastDevice> GoogleCastService::discover_devices(int timeout_ms, CancelCheck cancelled) {
    const int scan_ms = std::clamp(timeout_ms, 200, 10000);
    MulticastLockGuard multicast_guard(options_.set_multicast_lock);

    std::vector<std::string> iface_ips;
    for (const auto &iface : companion::enumerate_lan_ipv4_interfaces()) {
        if (!iface.is_private || iface.is_virtual || iface.ipv4.empty()) continue;
        if (std::find(iface_ips.begin(), iface_ips.end(), iface.ipv4) == iface_ips.end()) {
            iface_ips.push_back(iface.ipv4);
        }
    }

    // Socket 1: ephemeral UDP socket for QU=1 unicast responses.
    int unicast_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (unicast_fd >= 0) {
        (void)set_nonblocking_cloexec(unicast_fd);
        const unsigned char ttl = 255;
        (void)::setsockopt(unicast_fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
        sockaddr_in bind_addr{};
        bind_addr.sin_family = AF_INET;
        bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
        bind_addr.sin_port = 0;
        (void)::bind(unicast_fd, reinterpret_cast<const sockaddr *>(&bind_addr), sizeof(bind_addr));
    }

    // Socket 2: best-effort port 5353 multicast listener for devices ignoring QU=1.
    int mcast_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (mcast_fd >= 0) {
        (void)set_nonblocking_cloexec(mcast_fd);
        int one = 1;
        (void)::setsockopt(mcast_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
        (void)::setsockopt(mcast_fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
        sockaddr_in maddr{};
        maddr.sin_family = AF_INET;
        maddr.sin_addr.s_addr = htonl(INADDR_ANY);
        maddr.sin_port = htons(kMdnsPort);
        if (::bind(mcast_fd, reinterpret_cast<const sockaddr *>(&maddr), sizeof(maddr)) != 0) {
            ::close(mcast_fd);
            mcast_fd = -1;
        } else {
            ip_mreq mreq{};
            if (::inet_pton(AF_INET, kMdnsMulticastIpv4, &mreq.imr_multiaddr) == 1) {
                if (iface_ips.empty()) {
                    mreq.imr_interface.s_addr = htonl(INADDR_ANY);
                    (void)::setsockopt(mcast_fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
                } else {
                    for (const std::string &ip : iface_ips) {
                        if (::inet_pton(AF_INET, ip.c_str(), &mreq.imr_interface) == 1) {
                            (void)::setsockopt(mcast_fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq,
                                               sizeof(mreq));
                        }
                    }
                }
            }
        }
    }

    if (unicast_fd < 0 && mcast_fd < 0) {
        LOGW("cast", "mDNS discovery unavailable: failed to open UDP sockets");
        return {};
    }

    const std::vector<uint8_t> qu_query = build_mdns_googlecast_query(true);
    const std::vector<uint8_t> qm_query = build_mdns_googlecast_query(false);
    const int tx_fd = unicast_fd >= 0 ? unicast_fd : mcast_fd;
    send_mdns_query_to_interfaces(tx_fd, qu_query, iface_ips);

    MdnsCastAccumulator acc(false);
    const int64_t start_ms = steady_now_ms();
    const int64_t deadline_ms = start_ms + scan_ms;
    bool sent_qm_burst = false;
    std::set<std::string> queried_instances;
    std::set<std::string> queried_targets;

    uint8_t rx_buf[4096];
    while (steady_now_ms() < deadline_ms) {
        if (cancelled && cancelled()) break;
        const int64_t now = steady_now_ms();
        if (!sent_qm_burst && now - start_ms >= 350) {
            sent_qm_burst = true;
            send_mdns_query_to_interfaces(tx_fd, qm_query, iface_ips);
        }

        pollfd pfds[2]{};
        nfds_t nfds = 0;
        if (unicast_fd >= 0) {
            pfds[nfds].fd = unicast_fd;
            pfds[nfds].events = POLLIN;
            ++nfds;
        }
        if (mcast_fd >= 0) {
            pfds[nfds].fd = mcast_fd;
            pfds[nfds].events = POLLIN;
            ++nfds;
        }
        const int wait_ms = static_cast<int>(std::min<int64_t>(25, std::max<int64_t>(1, deadline_ms - now)));
        const int rc = ::poll(pfds, nfds, wait_ms);
        if (rc > 0) {
            for (nfds_t i = 0; i < nfds; ++i) {
                if ((pfds[i].revents & POLLIN) == 0) continue;
                for (int burst = 0; burst < 32; ++burst) {
                    const ssize_t n = ::recvfrom(pfds[i].fd, rx_buf, sizeof(rx_buf), 0, nullptr, nullptr);
                    if (n <= 0) break;
                    (void)acc.ingest_packet(rx_buf, static_cast<size_t>(n));
                }
            }
            // Issue targeted SRV/TXT and A follow-ups for partial PTR responses.
            for (const std::string &inst : acc.unresolved_instances()) {
                if (queried_instances.insert(inst).second) {
                    send_mdns_query_to_interfaces(tx_fd, build_mdns_query(inst, kDnsTypeSrv, true),
                                                  iface_ips);
                    send_mdns_query_to_interfaces(tx_fd, build_mdns_query(inst, kDnsTypeTxt, true),
                                                  iface_ips);
                }
            }
            for (const std::string &target : acc.unresolved_targets()) {
                if (queried_targets.insert(target).second) {
                    send_mdns_query_to_interfaces(tx_fd, build_mdns_query(target, kDnsTypeA, true),
                                                  iface_ips);
                }
            }
        }
    }

    if (unicast_fd >= 0) ::close(unicast_fd);
    if (mcast_fd >= 0) ::close(mcast_fd);

    std::vector<CastDevice> devices = acc.video_devices();
    LOGI("cast", "mDNS scan found %zu video-capable Google Cast receiver(s)", devices.size());
    return devices;
}

// ---- Cast App Message & Disconnect Handlers --------------------------------------------------

void GoogleCastService::handle_cast_app_message(const CastMessage &msg) {
    // Handle app-level tp.connection CLOSE forwarded by CastV2Client when the receiver app exits,
    // is replaced by another Cast app, or reloads while the platform TLS socket remains up.
    if (msg.ns == kCastNamespaceConnection &&
        parse_cast_control_message(msg).kind == CastControlEvent::Kind::Close) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            remote_disconnected_ = true;
            if (remote_disconnect_reason_.empty()) {
                remote_disconnect_reason_ = "Cast receiver app closed";
            }
        }
        cv_.notify_all();
        return;
    }
    if (msg.ns != kCastNamespaceOpenXCloud || msg.payload_type != CastPayloadType::String) return;
    const json obj = json::parse(msg.payload_utf8, nullptr, false);
    if (!obj.is_object()) return;

    const std::string type = read_string_field(obj, "type");
    if (type.empty()) return;

    if (type == "receiver_ready") {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            receiver_ready_ = true;
        }
        cv_.notify_all();
        return;
    }

    const std::string msg_nonce = read_string_field(obj, "sessionNonce");

    if (type == "xbox_sdp_offer") {
        const std::string sdp = read_string_field(obj, "sdp");
        const std::string ufrag = read_string_field(obj, "iceUfrag");
        std::vector<LocalIceCandidate> cands;
        const auto cit = obj.find("candidates");
        if (cit != obj.end() && cit->is_array()) {
            for (const auto &entry : *cit) {
                if (!entry.is_object()) continue;
                LocalIceCandidate c;
                c.candidate = read_string_field(entry, "candidate");
                c.sdp_mid = read_string_field(entry, "sdpMid");
                c.sdp_mline_index = read_int_field(entry, "sdpMLineIndex", 0);
                if (!c.candidate.empty()) cands.push_back(std::move(c));
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
            receiver_sdp_offer_ = sdp;
            receiver_ice_ufrag_ = ufrag;
            receiver_ice_candidates_ = std::move(cands);
            sdp_offer_received_ = true;
        }
        cv_.notify_all();
        return;
    }

    if (type == "xbox_ice_local") {
        const auto cit = obj.find("candidates");
        if (cit == obj.end() || !cit->is_array()) return;
        std::vector<LocalIceCandidate> cands;
        for (const auto &entry : *cit) {
            if (!entry.is_object()) continue;
            LocalIceCandidate c;
            c.candidate = read_string_field(entry, "candidate");
            c.sdp_mid = read_string_field(entry, "sdpMid");
            c.sdp_mline_index = read_int_field(entry, "sdpMLineIndex", 0);
            if (!c.candidate.empty()) cands.push_back(std::move(c));
        }
        if (cands.empty()) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
        }
        {
            std::lock_guard<std::mutex> hlock(http_mutex_);
            for (auto &c : cands) {
                if (http_late_ice_.size() < 64) {
                    http_late_ice_.push_back(std::move(c));
                }
            }
        }
        http_cv_.notify_one();
        return;
    }

    if (type == "local_input_answer") {
        const std::string sdp = read_string_field(obj, "sdp");
        std::vector<LocalIceCandidate> cands;
        const auto cit = obj.find("candidates");
        if (cit != obj.end() && cit->is_array()) {
            for (const auto &entry : *cit) {
                if (!entry.is_object()) continue;
                LocalIceCandidate c;
                c.candidate = read_string_field(entry, "candidate");
                c.sdp_mid = read_string_field(entry, "sdpMid");
                c.sdp_mline_index = read_int_field(entry, "sdpMLineIndex", 0);
                if (!c.candidate.empty()) cands.push_back(std::move(c));
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
            if (!sdp.empty()) {
                local_input_answer_sdp_ = sdp;
                local_input_answer_received_ = true;
            }
            for (auto &c : cands) {
                if (local_input_remote_ice_.size() < 64) {
                    local_input_remote_ice_.push_back(std::move(c));
                }
            }
        }
        cv_.notify_all();
        return;
    }

    if (type == "local_input_ice") {
        const auto cit = obj.find("candidates");
        if (cit == obj.end() || !cit->is_array()) return;
        std::vector<LocalIceCandidate> cands;
        for (const auto &entry : *cit) {
            if (!entry.is_object()) continue;
            LocalIceCandidate c;
            c.candidate = read_string_field(entry, "candidate");
            c.sdp_mid = read_string_field(entry, "sdpMid");
            c.sdp_mline_index = read_int_field(entry, "sdpMLineIndex", 0);
            if (!c.candidate.empty()) cands.push_back(std::move(c));
        }
        if (cands.empty()) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
            for (auto &c : cands) {
                if (local_input_remote_ice_.size() < 64) {
                    local_input_remote_ice_.push_back(std::move(c));
                }
            }
        }
        cv_.notify_all();
        return;
    }

    if (type == "xbox_rumble") {
        RumbleState rumble{};
        rumble.left_motor = static_cast<uint8_t>(clamp_percent_u8(read_int_field(obj, "leftMotor", 0)));
        rumble.right_motor = static_cast<uint8_t>(clamp_percent_u8(read_int_field(obj, "rightMotor", 0)));
        rumble.left_trigger = static_cast<uint8_t>(clamp_percent_u8(read_int_field(obj, "leftTrigger", 0)));
        rumble.right_trigger = static_cast<uint8_t>(clamp_percent_u8(read_int_field(obj, "rightTrigger", 0)));
        rumble.duration_ms = clamp_u16(read_int_field(obj, "durationMs", 0));
        rumble.delay_ms = clamp_u16(read_int_field(obj, "delayMs", 0));
        rumble.repeat = clamp_u8(read_int_field(obj, "repeat", 0));

        RumbleCallback cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
            cb = rumble_cb_;
        }
        if (cb) cb(rumble);
        return;
    }

    if (type == "xbox_idle_warning") {
        const int secs = std::max(0, read_int_field(obj, "seconds", 0));
        CastSessionStatus snap;
        StatusCallback cb;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
            status_.idle_warning_seconds = secs;
            snap = status_;
            cb = status_cb_;
        }
        if (cb) cb(snap);
        return;
    }

    if (type == "xbox_error") {
        const std::string detail = read_string_field(obj, "error");
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
            remote_error_detail_ = detail.empty() ? std::string("Cast receiver stream error") : detail;
        }
        cv_.notify_all();
        return;
    }

    if (type == "xbox_disconnected") {
        const std::string reason = read_string_field(obj, "reason");
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
            remote_disconnected_ = true;
            remote_disconnect_reason_ = reason.empty() ? std::string("Cast stream ended") : reason;
        }
        cv_.notify_all();
        return;
    }
}

void GoogleCastService::handle_cast_disconnect(const CastError &err) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        remote_disconnected_ = true;
        if (remote_disconnect_reason_.empty()) {
            remote_disconnect_reason_ =
                err.detail.empty() ? std::string("Cast device disconnected") : err.detail;
        }
    }
    cv_.notify_all();
}

// ---- Route B Local LAN UDP Input Peer --------------------------------------------------------

void GoogleCastService::start_local_input_peer(const std::string &session_nonce) {
    close_local_input_peer();
    if (options_.disable_route_b_for_tests) {
        local_input_failed_.store(true, std::memory_order_release);
        LOGI("cast", "Route B local UDP input disabled by test hook; using Cast fallback");
        return;
    }
    try {
        rtc::Configuration cfg;
        cfg.disableAutoNegotiation = true;
        // Intentionally empty iceServers: host-only LAN UDP for 1-3 ms latency without STUN overhead.

        auto pc = std::make_shared<rtc::PeerConnection>(cfg);
        rtc::DataChannelInit dc_init;
        dc_init.reliability.unordered = true;
        dc_init.reliability.maxRetransmits = 0;
        auto dc = pc->createDataChannel("oxc-input", dc_init);

        {
            std::lock_guard<std::mutex> plock(local_peer_mutex_);
            local_input_pc_ = pc;
            local_input_dc_ = dc;
            local_input_gathered_.clear();
            local_input_offer_sent_ = false;
            local_input_offer_sdp_.clear();
            local_input_open_.store(false, std::memory_order_release);
            local_input_failed_.store(false, std::memory_order_release);
        }

        dc->onOpen([this]() {
            local_input_open_.store(true, std::memory_order_release);
            cv_.notify_all();
        });
        dc->onClosed([this]() {
            local_input_open_.store(false, std::memory_order_release);
            local_input_failed_.store(true, std::memory_order_release);
            cv_.notify_all();
        });
        dc->onError([this](std::string) {
            local_input_open_.store(false, std::memory_order_release);
            local_input_failed_.store(true, std::memory_order_release);
            cv_.notify_all();
        });

        pc->onLocalDescription([this](rtc::Description desc) {
            std::lock_guard<std::mutex> plock(local_peer_mutex_);
            local_input_offer_sdp_ = std::string(desc);
        });

        pc->onLocalCandidate([this, session_nonce](rtc::Candidate cand) {
            LocalIceCandidate c;
            c.candidate = cand.candidate();
            c.sdp_mid = cand.mid();
            c.sdp_mline_index = 0;
            bool trickle = false;
            {
                std::lock_guard<std::mutex> plock(local_peer_mutex_);
                if (!local_input_offer_sent_) {
                    if (local_input_gathered_.size() < 32) {
                        local_input_gathered_.push_back(c);
                    }
                } else {
                    trickle = true;
                }
            }
            if (trickle && !stop_requested_.load(std::memory_order_acquire)) {
                json msg = {
                    {"type", "local_input_ice"},
                    {"sessionNonce", session_nonce},
                    {"candidates",
                     json::array({{{"candidate", c.candidate},
                                   {"sdpMid", c.sdp_mid},
                                   {"sdpMLineIndex", c.sdp_mline_index}}})},
                };
                (void)cast_client_.send_app_message(msg.dump());
            }
        });

        pc->onStateChange([this](rtc::PeerConnection::State st) {
            if (st == rtc::PeerConnection::State::Failed ||
                st == rtc::PeerConnection::State::Closed ||
                st == rtc::PeerConnection::State::Disconnected) {
                local_input_open_.store(false, std::memory_order_release);
                local_input_failed_.store(true, std::memory_order_release);
                cv_.notify_all();
            }
        });

        pc->setLocalDescription(rtc::Description::Type::Offer);
    } catch (const std::exception &e) {
        LOGW("cast", "Failed to create local input WebRTC peer: %s; falling back to Cast JSON",
             e.what());
        local_input_failed_.store(true, std::memory_order_release);
        close_local_input_peer();
    }
}

void GoogleCastService::close_local_input_peer() {
    std::shared_ptr<rtc::PeerConnection> pc;
    std::shared_ptr<rtc::DataChannel> dc;
    {
        std::lock_guard<std::mutex> plock(local_peer_mutex_);
        dc = std::move(local_input_dc_);
        pc = std::move(local_input_pc_);
        local_input_gathered_.clear();
        local_input_offer_sent_ = false;
        local_input_offer_sdp_.clear();
        local_input_open_.store(false, std::memory_order_release);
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

// ---- Session Start & Signaling ---------------------------------------------------------------

Result<void> GoogleCastService::start_session(const CastSessionRequest &request,
                                              const CastConfig &config, CancelCheck cancelled) {
    if (config.app_id.empty()) {
        return Result<void>::failure(
            to_result_error(make_cast_error(CastErrorCode::NotConfigured,
                                            "Google Cast App ID is not configured")));
    }
    if (!config.has_valid_app_id()) {
        return Result<void>::failure(
            to_result_error(make_cast_error(CastErrorCode::InvalidAppId,
                                            "Invalid Google Cast App ID")));
    }
    if (!request.device.valid() ||
        !is_allowed_cast_target_ip(request.device.ip, config.allow_loopback_for_tests)) {
        return Result<void>::failure(
            to_result_error(make_cast_error(CastErrorCode::InvalidTarget,
                                            "Cast target must be a valid local-network IPv4 receiver")));
    }
    if (request.target_id.empty()) {
        return Result<void>::failure(
            to_result_error(make_cast_error(CastErrorCode::SessionFailed,
                                            "Missing game or console target")));
    }

    stop_session_internal(false);

    uint32_t my_epoch = 0;
    {
        std::unique_lock<std::mutex> life_lock(lifecycle_mutex_);
        while (start_in_progress_) {
            if (cancelled && cancelled()) {
                return Result<void>::failure(
                    to_result_error(make_cast_error(CastErrorCode::Cancelled,
                                                    "Cast session cancelled")));
            }
            lifecycle_cv_.wait_for(life_lock, std::chrono::milliseconds(20));
        }
        start_in_progress_ = true;
        my_epoch = session_epoch_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
        stop_requested_.store(false, std::memory_order_release);
    }

    auto is_cancelled = [this, my_epoch, &cancelled]() -> bool {
        return stop_requested_.load(std::memory_order_acquire) ||
               session_epoch_.load(std::memory_order_acquire) != my_epoch ||
               (cancelled && cancelled());
    };

    teardown_.quiesce();
    pad_snapshot_.reset();

    const std::string device_name = request.device.friendly_name.empty()
                                        ? request.device.model_name
                                        : request.device.friendly_name;

    ActiveSessionContext ctx;
    ctx.request = request;
    ctx.config = config;
    ctx.session_nonce = make_session_nonce();
    ctx.home_mode = request.home_mode;
    ctx.modern_web = (!request.home_mode && request.height >= 1440);
    ctx.os_name = "windows";
    ctx.locale = options_.locale_provider ? options_.locale_provider() : std::string("en-US");
    if (ctx.locale.empty()) ctx.locale = "en-US";
    ctx.tz_offset_minutes = options_.tz_offset_provider ? options_.tz_offset_provider() : 0;
    ctx.prefer_ipv6 = options_.prefer_ipv6_provider ? options_.prefer_ipv6_provider() : false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        current_nonce_ = ctx.session_nonce;
        receiver_ready_ = false;
        sdp_offer_received_ = false;
        receiver_sdp_offer_.clear();
        receiver_ice_ufrag_.clear();
        receiver_ice_candidates_.clear();
        remote_error_detail_.clear();
        remote_disconnected_ = false;
        remote_disconnect_reason_.clear();
        local_input_answer_received_ = false;
        local_input_answer_sdp_.clear();
        local_input_remote_ice_.clear();
    }
    {
        std::lock_guard<std::mutex> hlock(http_mutex_);
        http_late_ice_.clear();
    }

    auto fail_and_cleanup = [&](CastError err) -> Result<void> {
        const std::string safe_detail = sanitize_cast_log_text(err.detail);
        LOGW("cast", "Cast session failed (%s): %s", cast_error_code_name(err.code),
             safe_detail.c_str());
        close_local_input_peer();
        if (!ctx.session_path.empty()) {
            enqueue_session_delete(ctx);
        }
        if (ctx.auth_session_begun) {
            auth_.end_session();
            ctx.auth_session_begun = false;
        }
        if (cast_client_.connected()) {
            json stop_msg = {{"type", "xbox_session_stop"}, {"sessionNonce", ctx.session_nonce}};
            (void)cast_client_.send_app_message(stop_msg.dump());
            (void)cast_client_.stop_app(25);
        }
        cast_client_.set_app_message_callback({});
        cast_client_.set_disconnect_callback({});
        cast_client_.close();
        active_.store(false, std::memory_order_release);
        const bool superseded = (session_epoch_.load(std::memory_order_acquire) != my_epoch);
        {
            std::lock_guard<std::mutex> life_lock(lifecycle_mutex_);
            start_in_progress_ = false;
        }
        lifecycle_cv_.notify_all();
        if (!superseded) {
            set_status_and_notify(CastSessionState::Error, CastInputRoute::LocalUdp, device_name,
                                  request.title, 0, err);
        }
        return Result<void>::failure(to_result_error(err));
    };

    if (is_cancelled()) {
        return fail_and_cleanup(make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
    }

    // 1. Connect CASTV2 TLS client and launch receiver app.
    set_status_and_notify(CastSessionState::Connecting, CastInputRoute::LocalUdp, device_name,
                          request.title, 0, {});

    cast_client_.set_app_message_callback(
        [this](const CastMessage &msg) { handle_cast_app_message(msg); });
    cast_client_.set_disconnect_callback(
        [this](const CastError &err) { handle_cast_disconnect(err); });

    const CastError conn_err =
        cast_client_.connect(request.device.ip, request.device.port, config, is_cancelled);
    if (!conn_err.ok()) {
        return fail_and_cleanup(conn_err);
    }

    set_status_and_notify(CastSessionState::Launching, CastInputRoute::LocalUdp, device_name,
                          request.title, 0, {});
    const CastLaunchResult launch = cast_client_.launch_app(config.app_id, is_cancelled);
    if (!launch.ok) {
        return fail_and_cleanup(launch.error);
    }

    // Wait briefly for receiver_ready (wakes immediately if already received).
    bool receiver_ready_seen = false;
    {
        const int wait_budget = std::clamp(options_.receiver_ready_wait_ms, 50, 5000);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_budget);
        std::unique_lock<std::mutex> lock(mutex_);
        while (!receiver_ready_ && !remote_disconnected_ && !is_cancelled()) {
            if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) break;
        }
        receiver_ready_seen = receiver_ready_;
    }
    if (is_cancelled()) {
        return fail_and_cleanup(make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
    }
    if (receiver_ready_seen) {
        LOGI("cast", "Cast receiver_ready received");
    } else {
        LOGW("cast", "Cast receiver_ready timed out");
    }

    // 2. Start Xbox HTTP session (Cloud Gaming or Remote Play) strictly on the Phone.
    set_status_and_notify(CastSessionState::Signaling, CastInputRoute::LocalUdp, device_name,
                          request.title, 0, {});
    auth_.begin_session();
    ctx.auth_session_begun = true;

    if (ctx.home_mode) {
        const ports::XhomeCredential cred = auth_.xhome_credential();
        ctx.base_uri = trim_trailing_slashes(cred.base_uri);
        if (ctx.base_uri.empty() || cred.token.empty()) {
            return fail_and_cleanup(
                make_cast_error(CastErrorCode::SessionFailed, "Remote Play credentials unavailable"));
        }
        json body = make_console_play_body(request.target_id, ctx.os_name, ctx.locale,
                                           ctx.tz_offset_minutes, ctx.modern_web);
        Response r = xbox_api(ctx, "POST", endpoints::kConsolePlay, body, is_cancelled);
        if (is_cancelled()) {
            return fail_and_cleanup(make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        if (!r.ok()) {
            return fail_and_cleanup(make_cast_error(
                CastErrorCode::SessionFailed,
                "Remote Play session start failed (" + std::to_string(r.status) + ")"));
        }
        ctx.session_path = parse_session_path(r.json_body());
    } else {
        const ports::CloudCredential cred = auth_.cloud_credential();
        ctx.base_uri = trim_trailing_slashes(cred.base_uri);
        ctx.prefer_system_tls = cred.prefer_system_tls;
        if (ctx.base_uri.empty() || cred.token.empty()) {
            return fail_and_cleanup(
                make_cast_error(CastErrorCode::SessionFailed, "Cloud Gaming credentials unavailable"));
        }
        json body = make_play_body(request.target_id, ctx.os_name, ctx.locale,
                                   ctx.tz_offset_minutes, ctx.modern_web, cred.prefer_system_tls);
        Response r = xbox_api(ctx, "POST", endpoints::kCloudPlay, body, is_cancelled);
        if (is_cancelled()) {
            return fail_and_cleanup(make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        if (!r.ok()) {
            const json err_body = r.json_body();
            const std::string raw = r.error.empty() ? r.body : r.error;
            if (should_retry_cloud_play_1080p(ctx.modern_web, r.status, err_body, raw)) {
                ctx.modern_web = false;
                ctx.request.width = 1920;
                ctx.request.height = 1080;
                ctx.request.resolution_alias.clear();
                body = make_play_body(request.target_id, ctx.os_name, ctx.locale,
                                      ctx.tz_offset_minutes, false, cred.prefer_system_tls);
                r = xbox_api(ctx, "POST", endpoints::kCloudPlay, body, is_cancelled);
                if (is_cancelled()) {
                    return fail_and_cleanup(
                        make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
                }
            }
        }
        if (!r.ok()) {
            const std::string raw = r.error.empty() ? r.body : r.error;
            return fail_and_cleanup(make_cast_error(
                CastErrorCode::SessionFailed,
                describe_cloud_failure(r.status, r.json_body(), raw)));
        }
        ctx.session_path = parse_session_path(r.json_body());
    }

    if (ctx.session_path.empty()) {
        return fail_and_cleanup(
            make_cast_error(CastErrorCode::SessionFailed, "Missing Xbox session path"));
    }
    LOGI("cast", "Xbox %s /play started", ctx.home_mode ? "Remote Play" : "Cloud Gaming");

    // Poll /state until Ready, posting /connect with transfer token when Connecting.
    bool connected_lpt = false;
    int connect_failures = 0;
    bool provisioned = false;
    for (int i = 0; i < kMaxXboxStatePolls; ++i) {
        if (is_cancelled()) {
            return fail_and_cleanup(make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        const Response r = xbox_session_api(ctx, "GET", endpoints::kState, nullptr, is_cancelled);
        if (is_cancelled()) {
            return fail_and_cleanup(make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        if (r.status == 404) {
            return fail_and_cleanup(
                make_cast_error(CastErrorCode::SessionFailed, "The session expired (404)"));
        }
        if (r.status >= 400 && r.status != 429) {
            return fail_and_cleanup(make_cast_error(
                CastErrorCode::SessionFailed,
                "Session state failed (" + std::to_string(r.status) + ")"));
        }
        const SessionStatus st = parse_session_status(r.json_body(), r.body);
        if (!st.transfer_uri.empty() && st.transfer_uri != ctx.transfer_uri) {
            ctx.transfer_uri = st.transfer_uri;
        }
        if (st.phase == SessionPhase::Connecting && !connected_lpt) {
            const std::string lpt = auth_.transfer_token();
            const Response c =
                xbox_session_api(ctx, "POST", endpoints::kConnect, make_connect_body(lpt), is_cancelled);
            if (c.ok()) {
                connected_lpt = true;
            } else if (++connect_failures >= 3) {
                return fail_and_cleanup(make_cast_error(
                    CastErrorCode::SessionFailed,
                    "Session /connect failed (" + std::to_string(c.status) + ")"));
            }
        } else if (st.phase == SessionPhase::Ready) {
            provisioned = true;
            LOGI("cast", "Xbox session /state Ready");
            break;
        } else if (st.phase == SessionPhase::Failed) {
            return fail_and_cleanup(make_cast_error(
                CastErrorCode::SessionFailed,
                st.failure.empty() ? std::string("The Xbox session failed") : st.failure));
        }

        const int sleep_ms = i < 20 ? 100 : 500;
        const auto wake_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(sleep_ms);
        std::unique_lock<std::mutex> lock(mutex_);
        while (!is_cancelled() && !remote_disconnected_) {
            if (cv_.wait_until(lock, wake_at) == std::cv_status::timeout) break;
        }
    }
    if (!provisioned) {
        return fail_and_cleanup(
            make_cast_error(CastErrorCode::Timeout, "Xbox session provisioning timed out"));
    }

    // Fetch /configuration for keepalive cadence, input offer, and xHome console server candidates.
    InputOfferConfig input_offer{};
    std::vector<std::string> console_candidates;
    {
        const Response cfg_r =
            xbox_session_api(ctx, "GET", endpoints::kConfiguration, nullptr, is_cancelled);
        if (is_cancelled()) {
            return fail_and_cleanup(make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        if (cfg_r.ok()) {
            const json cfg_json = cfg_r.json_body();
            ctx.keepalive_s = parse_keepalive_seconds(cfg_json, 20);
            input_offer = resolve_input_offer(parse_input_offer_config(cfg_json), true);
            if (ctx.home_mode) {
                console_candidates = console_server_candidates(cfg_json);
            }
        } else {
            ctx.keepalive_s = 20;
            input_offer = resolve_input_offer(InputOfferConfig{}, true);
        }
    }

    // 3. Send token-free xbox_session_init to Cast Receiver.
    const json init_msg = {
        {"type", "xbox_session_init"},
        {"sessionNonce", ctx.session_nonce},
        {"homeMode", ctx.home_mode},
        {"width", ctx.request.width > 0 ? ctx.request.width : 1920},
        {"height", ctx.request.height > 0 ? ctx.request.height : 1080},
        {"maxFps", ctx.request.max_fps > 0 ? ctx.request.max_fps : 60},
        {"maxKbps", std::max(0, ctx.request.max_kbps)},
        {"resolutionAlias", ctx.request.resolution_alias},
        {"iceServers",
         json::array({{{"urls", json::array({"stun:stun.l.google.com:19302",
                                             "stun:stun1.l.google.com:19302",
                                             "stun:stun.cloudflare.com:3478"})}}})},
    };
    if (!cast_client_.send_app_message(init_msg.dump())) {
        return fail_and_cleanup(
            make_cast_error(CastErrorCode::Disconnected, "Failed to send session init to Cast receiver"));
    }
    LOGI("cast", "Sent xbox_session_init to Cast receiver");

    // 4. Wait for Receiver's xbox_sdp_offer + local ICE candidates.
    std::string offer_sdp;
    std::string ice_ufrag;
    std::vector<LocalIceCandidate> offer_cands;
    CastError stage4_err;
    {
        const int sig_timeout = std::max(1000, options_.signaling_timeout_ms);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(sig_timeout);
        std::unique_lock<std::mutex> lock(mutex_);
        while (!sdp_offer_received_ && !remote_disconnected_ && remote_error_detail_.empty() &&
               !is_cancelled()) {
            if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) break;
        }
        if (is_cancelled()) {
            stage4_err = make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled");
        } else if (!remote_error_detail_.empty()) {
            stage4_err = make_cast_error(CastErrorCode::SessionFailed, remote_error_detail_);
        } else if (remote_disconnected_) {
            stage4_err = make_cast_error(CastErrorCode::Disconnected, remote_disconnect_reason_);
        } else if (!sdp_offer_received_ || receiver_sdp_offer_.empty()) {
            stage4_err = make_cast_error(CastErrorCode::Timeout,
                                         "Timed out waiting for Cast receiver SDP offer");
        } else {
            offer_sdp = receiver_sdp_offer_;
            ice_ufrag = receiver_ice_ufrag_;
            offer_cands = receiver_ice_candidates_;
        }
    }
    if (!stage4_err.ok()) {
        return fail_and_cleanup(std::move(stage4_err));
    }
    LOGI("cast", "Received xbox_sdp_offer (%zu candidate(s))", offer_cands.size());

    // 5. Post Xbox /sdp offer and poll /sdp answer on Phone.
    if (ctx.request.max_kbps > 0) {
        offer_sdp = patch_sdp_video_bitrate(offer_sdp, static_cast<unsigned>(ctx.request.max_kbps));
    }
    {
        const Response sdp_post = xbox_session_api(
            ctx, "POST", endpoints::kSdp, make_sdp_offer_body(offer_sdp, input_offer), is_cancelled);
        if (is_cancelled()) {
            return fail_and_cleanup(make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        if (!sdp_post.ok()) {
            return fail_and_cleanup(make_cast_error(
                CastErrorCode::SessionFailed,
                "Xbox /sdp offer rejected (" + std::to_string(sdp_post.status) + ")"));
        }
    }
    const json sdp_payload =
        poll_xbox_exchange(ctx, endpoints::kSdp, options_.signaling_timeout_ms, is_cancelled);
    if (is_cancelled()) {
        return fail_and_cleanup(make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
    }
    const SdpAnswer sdp_answer = parse_sdp_answer(sdp_payload);
    if (!sdp_answer.ok || sdp_answer.sdp.empty()) {
        return fail_and_cleanup(
            make_cast_error(CastErrorCode::SessionFailed, "Xbox /sdp answer unavailable"));
    }
    const InputModeSelection input_mode = select_input_mode(
        sdp_answer.input_version, sdp_answer.unreliable_input_version,
        sdp_answer.reliable_input_version, input_offer.use_unreliable);

    // 6. Exchange Xbox /ice candidates on Phone (including xHome LAN console ordering!).
    {
        std::vector<std::string> local_json;
        local_json.reserve(offer_cands.size());
        for (const auto &c : offer_cands) {
            local_json.push_back(make_local_candidate_json(c.candidate, c.sdp_mid,
                                                           c.sdp_mline_index, ice_ufrag));
        }
        const Response ice_post = xbox_session_api(
            ctx, "POST", endpoints::kIce, make_ice_candidates_body(local_json), is_cancelled);
        if (is_cancelled()) {
            return fail_and_cleanup(make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        if (!ice_post.ok()) {
            LOGW("cast", "Xbox /ice candidate post returned HTTP %ld", ice_post.status);
        }
    }

    const json ice_payload =
        poll_xbox_exchange(ctx, endpoints::kIce, kXboxExchangeTimeoutMs, is_cancelled);
    if (is_cancelled()) {
        return fail_and_cleanup(make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
    }
    std::vector<RemoteCandidate> remote_cands = parse_remote_candidates(ice_payload);
    if (ctx.home_mode) {
        remote_cands = order_xhome_remote_candidates(remote_cands, console_candidates, ctx.prefer_ipv6);
    }

    // 7. Send xbox_sdp_answer + remote ICE candidates to Cast Receiver.
    json remote_cands_json = json::array();
    for (const auto &rc : remote_cands) {
        if (rc.candidate.empty()) continue;
        int mline = 0;
        if (!rc.mid.empty() && rc.mid[0] >= '0' && rc.mid[0] <= '9') {
            mline = std::atoi(rc.mid.c_str());
        }
        remote_cands_json.push_back({
            {"candidate", rc.candidate},
            {"sdpMid", rc.mid.empty() ? std::string("0") : rc.mid},
            {"sdpMLineIndex", mline},
        });
    }
    const json answer_msg = {
        {"type", "xbox_sdp_answer"},
        {"sessionNonce", ctx.session_nonce},
        {"sdp", sdp_answer.sdp},
        {"inputMode",
         {{"modern", input_mode.modern},
          {"version", input_mode.version},
          {"reliableVersion", input_mode.reliable_version}}},
        {"remoteCandidates", std::move(remote_cands_json)},
    };
    if (!cast_client_.send_app_message(answer_msg.dump())) {
        return fail_and_cleanup(
            make_cast_error(CastErrorCode::Disconnected, "Failed to send SDP answer to Cast receiver"));
    }

    // 8. Start Route B local LAN UDP input peer and launch background worker thread.
    start_local_input_peer(ctx.session_nonce);

    {
        std::unique_lock<std::mutex> life_lock(lifecycle_mutex_);
        if (is_cancelled()) {
            life_lock.unlock();
            return fail_and_cleanup(
                make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        {
            std::lock_guard<std::mutex> clock(ctx_mutex_);
            active_ctx_ = ctx;
            has_active_ctx_ = true;
        }
        active_.store(true, std::memory_order_release);
        worker_loop_iterations_.store(0u, std::memory_order_release);
        activate_http_worker(ctx, ice_ufrag);

        const CastInputRoute initial_route =
            options_.disable_route_b_for_tests ? CastInputRoute::CastFallback : CastInputRoute::LocalUdp;
        set_status_and_notify(CastSessionState::Streaming, initial_route, device_name,
                              request.title, 0, {});

        session_thread_ = std::thread(
            [this, ctx]() mutable { session_worker_loop(std::move(ctx)); });
        start_in_progress_ = false;
    }
    LOGI("cast", "Cast stream active");
    lifecycle_cv_.notify_all();
    return Result<void>();
}

// ---- Dedicated Cancellable Xbox HTTP Worker (/keepalive & late /ice) -------------------------

void GoogleCastService::activate_http_worker(const ActiveSessionContext &ctx,
                                             const std::string &ice_ufrag) {
    const int64_t cadence_ms =
        options_.keepalive_interval_override_ms > 0
            ? static_cast<int64_t>(options_.keepalive_interval_override_ms)
            : static_cast<int64_t>(std::max(5, ctx.keepalive_s)) * 1000;
    {
        std::lock_guard<std::mutex> hlock(http_mutex_);
        http_gen_.fetch_add(1u, std::memory_order_acq_rel);
        http_ctx_ = ctx;
        http_ice_ufrag_ = ice_ufrag;
        http_next_keepalive_ms_ = steady_now_ms() + cadence_ms;
        http_session_active_ = true;
    }
    http_cv_.notify_all();
}

void GoogleCastService::deactivate_http_worker() {
    {
        std::lock_guard<std::mutex> hlock(http_mutex_);
        http_session_active_ = false;
        http_late_ice_.clear();
    }
    http_gen_.fetch_add(1u, std::memory_order_acq_rel);
    http_cv_.notify_all();
}

void GoogleCastService::http_worker_loop() {
    for (;;) {
        ActiveSessionContext ctx;
        std::string ufrag;
        uint32_t my_gen = 0;
        std::vector<LocalIceCandidate> late_ice;
        bool run_keepalive = false;

        {
            std::unique_lock<std::mutex> hlock(http_mutex_);
            if (http_shutdown_) return;
            if (!http_session_active_) {
                http_cv_.wait(hlock, [this]() { return http_shutdown_ || http_session_active_; });
                continue;
            }
            my_gen = http_gen_.load(std::memory_order_acquire);
            const int64_t now = steady_now_ms();
            if (http_late_ice_.empty() && now < http_next_keepalive_ms_) {
                const int64_t wait_ms = std::max<int64_t>(1, http_next_keepalive_ms_ - now);
                http_cv_.wait_for(hlock, std::chrono::milliseconds(wait_ms), [this, my_gen]() {
                    return http_shutdown_ || !http_session_active_ || !http_late_ice_.empty() ||
                           http_gen_.load(std::memory_order_acquire) != my_gen;
                });
                continue;
            }
            if (http_shutdown_ || !http_session_active_ ||
                http_gen_.load(std::memory_order_acquire) != my_gen) {
                continue;
            }
            ctx = http_ctx_;
            ufrag = http_ice_ufrag_;
            if (!http_late_ice_.empty()) {
                late_ice.assign(http_late_ice_.begin(), http_late_ice_.end());
                http_late_ice_.clear();
            } else {
                const int64_t cadence_ms =
                    options_.keepalive_interval_override_ms > 0
                        ? static_cast<int64_t>(options_.keepalive_interval_override_ms)
                        : static_cast<int64_t>(std::max(5, ctx.keepalive_s)) * 1000;
                http_next_keepalive_ms_ = steady_now_ms() + cadence_ms;
                run_keepalive = true;
            }
        }

        CancelCheck http_cancelled = [this, my_gen]() {
            return stop_requested_.load(std::memory_order_acquire) ||
                   http_gen_.load(std::memory_order_acquire) != my_gen;
        };

        if (!late_ice.empty()) {
            std::vector<std::string> cands_json;
            cands_json.reserve(late_ice.size());
            for (const auto &c : late_ice) {
                cands_json.push_back(
                    make_local_candidate_json(c.candidate, c.sdp_mid, c.sdp_mline_index, ufrag));
            }
            (void)xbox_session_api(ctx, "POST", endpoints::kIce,
                                   make_ice_candidates_body(cands_json), http_cancelled);
            continue;
        }

        if (run_keepalive && !http_cancelled()) {
            const Response kr =
                xbox_session_api(ctx, "POST", endpoints::kKeepAlive, json::object(), http_cancelled);
            if (!http_cancelled() && keepalive_reports_session_ended(kr.status, kr.body)) {
                LOGW("cast", "Xbox Cast session keepalive reported session ended (HTTP %ld)",
                     kr.status);
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    remote_disconnected_ = true;
                    if (remote_disconnect_reason_.empty()) {
                        remote_disconnect_reason_ = "Xbox session ended";
                    }
                }
                cv_.notify_all();
            }
        }
    }
}

void GoogleCastService::cleanup_remote_ended_session() {
    active_.store(false, std::memory_order_release);
    deactivate_http_worker();
    cast_client_.set_app_message_callback({});
    cast_client_.set_disconnect_callback({});
    close_local_input_peer();
    cast_client_.close();

    ActiveSessionContext ctx;
    bool had_ctx = false;
    {
        std::lock_guard<std::mutex> clock(ctx_mutex_);
        if (has_active_ctx_) {
            ctx = std::move(active_ctx_);
            has_active_ctx_ = false;
            had_ctx = true;
        }
    }
    if (had_ctx) {
        enqueue_session_delete(ctx);
        if (ctx.auth_session_begun) {
            auth_.end_session();
        }
    }
    pad_snapshot_.reset();
}

// ---- Background Input & Route B Trickle-ICE Loop ---------------------------------------------

void GoogleCastService::session_worker_loop(ActiveSessionContext ctx) {
    const int64_t session_start_ms = steady_now_ms();
    int64_t last_input_sent_ms = 0;
    int64_t last_route_a_motion_ms = 0;
    uint32_t input_seq = 1;
    uint32_t last_pad_gen = 0;
    uint32_t last_urgent_gen = 0;
    GamepadState last_sent_state{};
    bool has_sent_input = false;
    bool local_answer_applied = false;
    bool local_offer_dispatched = options_.disable_route_b_for_tests;
    CastInputRoute active_route =
        options_.disable_route_b_for_tests ? CastInputRoute::CastFallback : CastInputRoute::LocalUdp;
    bool route_logged = false;

    const std::string device_name = ctx.request.device.friendly_name.empty()
                                        ? ctx.request.device.model_name
                                        : ctx.request.device.friendly_name;

    while (!stop_requested_.load(std::memory_order_acquire)) {
        worker_loop_iterations_.fetch_add(1u, std::memory_order_release);
        const int64_t now = steady_now_ms();

        // 1. Check remote disconnect or fatal receiver error.
        bool ended = false;
        CastError end_err;
        std::string local_ans_sdp;
        std::vector<LocalIceCandidate> local_ans_ice;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!remote_error_detail_.empty()) {
                ended = true;
                end_err = make_cast_error(CastErrorCode::SessionFailed, remote_error_detail_);
            } else if (remote_disconnected_) {
                ended = true;
                end_err = make_cast_error(CastErrorCode::Disconnected, remote_disconnect_reason_);
            }
            if (local_input_answer_received_ && !local_answer_applied) {
                local_ans_sdp = local_input_answer_sdp_;
                local_answer_applied = true;
            }
            // Only drain trickled Route B ICE after local_input_answer is ready so
            // addRemoteCandidate() never runs before setRemoteDescription().
            if (local_answer_applied && !local_input_remote_ice_.empty()) {
                local_ans_ice.swap(local_input_remote_ice_);
            }
        }
        if (ended) {
            const std::string safe_reason = sanitize_cast_log_text(end_err.detail);
            LOGI("cast", "Google Cast session ended remotely: %s", safe_reason.c_str());
            cleanup_remote_ended_session();
            set_status_and_notify(CastSessionState::Error, active_route, device_name,
                                  ctx.request.title, 0, end_err);
            break;
        }

        // 2. Dispatch Route B local_input_offer once SDP is ready and initial host candidates gathered.
        if (!local_offer_dispatched && (now - session_start_ms) >= kRouteBOfferGatherMs) {
            std::string offer_sdp;
            std::vector<LocalIceCandidate> gathered;
            {
                std::lock_guard<std::mutex> plock(local_peer_mutex_);
                if (!local_input_offer_sdp_.empty()) {
                    offer_sdp = local_input_offer_sdp_;
                    gathered = local_input_gathered_;
                    local_input_offer_sent_ = true;
                    local_offer_dispatched = true;
                }
            }
            if (!offer_sdp.empty()) {
                json cands_json = json::array();
                for (const auto &c : gathered) {
                    cands_json.push_back({{"candidate", c.candidate},
                                          {"sdpMid", c.sdp_mid},
                                          {"sdpMLineIndex", c.sdp_mline_index}});
                }
                json offer_msg = {
                    {"type", "local_input_offer"},
                    {"sessionNonce", ctx.session_nonce},
                    {"sdp", offer_sdp},
                    {"candidates", std::move(cands_json)},
                };
                (void)cast_client_.send_app_message(offer_msg.dump());
            }
        }

        // 3. Apply Route B local_input_answer & ICE candidates to local_input_pc_.
        if (!local_ans_sdp.empty() || !local_ans_ice.empty()) {
            std::shared_ptr<rtc::PeerConnection> pc;
            {
                std::lock_guard<std::mutex> plock(local_peer_mutex_);
                pc = local_input_pc_;
            }
            if (pc) {
                try {
                    if (!local_ans_sdp.empty()) {
                        pc->setRemoteDescription(
                            rtc::Description(local_ans_sdp, rtc::Description::Type::Answer));
                    }
                    for (const auto &c : local_ans_ice) {
                        if (!c.candidate.empty()) {
                            pc->addRemoteCandidate(
                                rtc::Candidate(c.candidate, c.sdp_mid.empty() ? "0" : c.sdp_mid));
                        }
                    }
                } catch (const std::exception &e) {
                    LOGW("cast", "Route B local input answer/ICE error: %s", e.what());
                    local_input_failed_.store(true, std::memory_order_release);
                }
            }
        }

        // 4. Determine active input route (Route B LocalUdp vs automatic Route A CastFallback).
        const bool route_b_open = local_input_open_.load(std::memory_order_acquire);
        const bool route_b_timed_out =
            !route_b_open &&
            (local_input_failed_.load(std::memory_order_acquire) ||
             (now - session_start_ms) >= std::max(250, ctx.config.local_input_timeout_ms));

        CastInputRoute desired_route = active_route;
        if (route_b_open) {
            desired_route = CastInputRoute::LocalUdp;
        } else if (route_b_timed_out) {
            desired_route = CastInputRoute::CastFallback;
        }
        if (!route_logged && (route_b_open || route_b_timed_out)) {
            route_logged = true;
            active_route = desired_route;
            LOGI("cast", "Google Cast input route active: %s", cast_input_route_name(active_route));
            CastSessionStatus snap;
            StatusCallback cb;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                status_.input_route = active_route;
                snap = status_;
                cb = status_cb_;
            }
            if (cb) cb(snap);
        } else if (desired_route != active_route) {
            active_route = desired_route;
            LOGW("cast", "Google Cast input route switched to: %s",
                 cast_input_route_name(active_route));
            CastSessionStatus snap;
            StatusCallback cb;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                status_.input_route = active_route;
                snap = status_;
                cb = status_cb_;
            }
            if (cb) cb(snap);
        }

        // 5. Send gamepad input over active route (Route B 20-byte LE UDP or Route A Cast JSON).
        const uint32_t cur_gen = pad_snapshot_.generation();
        const uint32_t cur_urg = pad_snapshot_.urgent_generation();
        const bool pad_dirty = (cur_gen != last_pad_gen) || !has_sent_input;
        const bool keepalive_due = !has_sent_input || (now - last_input_sent_ms) >= kInputKeepaliveMs;

        bool route_ready = false;
        bool cooldown_gated = false;
        bool backpressure_gated = false;
        int wait_ms = kInputTickMs;

        if (route_b_open) {
            route_ready = true;
            if (pad_dirty || keepalive_due) {
                bool req_kf = false;
                const GamepadState st = pad_snapshot_.peek(req_kf);
                CastInputPacket pkt;
                pkt.seq = input_seq++;
                pkt.state = st;
                pkt.flags = 0;
                if (!pad_dirty && keepalive_due) pkt.flags |= kCastInputFlagKeepalive;
                if (req_kf) pkt.flags |= kCastInputFlagKeyframe;
                const auto wire = encode_cast_input_binary(pkt);

                std::shared_ptr<rtc::DataChannel> dc;
                {
                    std::lock_guard<std::mutex> plock(local_peer_mutex_);
                    dc = local_input_dc_;
                }
                if (dc && dc->isOpen()) {
                    try {
                        dc->send(reinterpret_cast<const std::byte *>(wire.data()), wire.size());
                        last_pad_gen = cur_gen;
                        last_urgent_gen = cur_urg;
                        if (req_kf) pad_snapshot_.clear_keyframe();
                        last_sent_state = st;
                        has_sent_input = true;
                        last_input_sent_ms = now;
                    } catch (...) {
                        local_input_open_.store(false, std::memory_order_release);
                        local_input_failed_.store(true, std::memory_order_release);
                        backpressure_gated = true;
                    }
                } else {
                    backpressure_gated = true;
                }
            }
        } else if (active_route == CastInputRoute::CastFallback && route_logged) {
            route_ready = true;
            if (pad_dirty || keepalive_due) {
                bool req_kf = false;
                const GamepadState st = pad_snapshot_.peek(req_kf);
                const bool buttons_changed = !has_sent_input || (st.buttons != last_sent_state.buttons);
                const int64_t motion_elapsed = now - last_route_a_motion_ms;
                const bool motion_allowed =
                    buttons_changed || req_kf || keepalive_due ||
                    motion_elapsed >= kRouteAMotionIntervalMs;
                if (motion_allowed) {
                    CastInputPacket pkt;
                    pkt.seq = input_seq++;
                    pkt.state = st;
                    pkt.flags = 0;
                    if (!pad_dirty && keepalive_due) pkt.flags |= kCastInputFlagKeepalive;
                    if (req_kf) pkt.flags |= kCastInputFlagKeyframe;
                    const std::string payload = encode_cast_input_json(pkt);
                    if (cast_client_.send_app_message(payload)) {
                        last_pad_gen = cur_gen;
                        last_urgent_gen = cur_urg;
                        if (req_kf) pad_snapshot_.clear_keyframe();
                        last_sent_state = st;
                        has_sent_input = true;
                        last_input_sent_ms = now;
                        if (!buttons_changed) last_route_a_motion_ms = now;
                    } else {
                        backpressure_gated = true;
                    }
                } else {
                    cooldown_gated = true;
                    const int64_t rem =
                        std::max<int64_t>(1, kRouteAMotionIntervalMs - motion_elapsed);
                    wait_ms = static_cast<int>(std::min<int64_t>(kInputTickMs, rem));
                }
            }
        }

        const bool allow_motion_wake = route_ready && !cooldown_gated && !backpressure_gated;
        const bool allow_urgent_wake = route_ready && !backpressure_gated;

        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(
            lock, std::chrono::milliseconds(wait_ms),
            [this, last_pad_gen, last_urgent_gen, local_answer_applied, allow_motion_wake,
             allow_urgent_wake, route_b_open, route_logged]() {
                if (stop_requested_.load(std::memory_order_acquire) ||
                    remote_disconnected_ || !remote_error_detail_.empty() ||
                    (!local_answer_applied && local_input_answer_received_) ||
                    (local_answer_applied && !local_input_remote_ice_.empty())) {
                    return true;
                }
                if ((!route_logged && (local_input_open_.load(std::memory_order_acquire) ||
                                       local_input_failed_.load(std::memory_order_acquire))) ||
                    (route_logged && !route_b_open &&
                     local_input_open_.load(std::memory_order_acquire))) {
                    return true;
                }
                if (allow_motion_wake && pad_snapshot_.generation() != last_pad_gen) {
                    return true;
                }
                if (allow_urgent_wake && pad_snapshot_.urgent_generation() != last_urgent_gen) {
                    return true;
                }
                return false;
            });
    }
}

void GoogleCastService::send_input(const GamepadState &state, bool request_keyframe) {
    if (!active_.load(std::memory_order_acquire)) return;
    pad_snapshot_.store(state, request_keyframe);
    cv_.notify_one();
}

void GoogleCastService::enqueue_session_delete(const ActiveSessionContext &ctx) {
    if (ctx.session_path.empty() || ctx.base_uri.empty()) return;
    SessionDeleteRequest req;
    req.url = resolve_session_url(ctx.base_uri, ctx.session_path, ctx.transfer_uri, "");
    req.home = ctx.home_mode;
    if (!ctx.home_mode) {
        const ports::CloudCredential cred = auth_.cloud_credential();
        GssvCloudHeaders gh = make_gssv_cloud_api_headers(
            cred.token, ctx.os_name, ctx.request.width, ctx.request.height, ctx.modern_web, false,
            cred.prefer_system_tls);
        req.headers = std::move(gh.headers);
        req.fallback_headers = std::move(gh.native_headers);
        req.prefer_system_tls = gh.prefer_system_tls;
    } else {
        const std::string token = auth_.xhome_credential().token;
        req.headers = make_api_headers(token, ctx.os_name, ctx.request.width, ctx.request.height,
                                       ctx.modern_web);
    }
    teardown_.enqueue(std::move(req));
}

void GoogleCastService::stop_session_internal(bool preserve_error_status) {
    stop_requested_.store(true, std::memory_order_release);
    session_epoch_.fetch_add(1u, std::memory_order_acq_rel);
    deactivate_http_worker();
    cv_.notify_all();

    std::lock_guard<std::mutex> life_lock(lifecycle_mutex_);
    if (start_in_progress_) {
        // An in-flight start_session() owns cast_client_ and will observe the bumped
        // session_epoch_ and clean up on its own thread without blocking this caller.
        active_.store(false, std::memory_order_release);
        pad_snapshot_.reset();
        if (!preserve_error_status) {
            set_status_and_notify(CastSessionState::Idle, CastInputRoute::LocalUdp, {}, {}, 0, {});
        }
        return;
    }

    if (session_thread_.joinable()) {
        session_thread_.join();
    }

    cast_client_.set_app_message_callback({});
    cast_client_.set_disconnect_callback({});

    close_local_input_peer();

    ActiveSessionContext ctx;
    bool had_ctx = false;
    {
        std::lock_guard<std::mutex> clock(ctx_mutex_);
        if (has_active_ctx_) {
            ctx = std::move(active_ctx_);
            has_active_ctx_ = false;
            had_ctx = true;
        }
    }

    if (had_ctx && cast_client_.connected()) {
        const json stop_msg = {{"type", "xbox_session_stop"}, {"sessionNonce", ctx.session_nonce}};
        (void)cast_client_.send_app_message(stop_msg.dump());
        (void)cast_client_.stop_app(25);
    }
    cast_client_.close();

    if (had_ctx) {
        enqueue_session_delete(ctx);
        if (ctx.auth_session_begun) {
            auth_.end_session();
        }
    }

    active_.store(false, std::memory_order_release);
    pad_snapshot_.reset();

    if (!preserve_error_status) {
        set_status_and_notify(CastSessionState::Idle, CastInputRoute::LocalUdp, {}, {}, 0, {});
    }
}

void GoogleCastService::stop_session() { stop_session_internal(false); }

}  // namespace xs::cast
