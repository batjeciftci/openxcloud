#include "adapters/transport/webrtc/stream.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "core/ports/log_port.hpp"
#include "adapters/protocol/xbox/xbox_protocol.hpp"
#include "adapters/transport/webrtc/rtp_recovery.hpp"

namespace xs {
namespace {

using namespace std::chrono_literals;

bool contains_idr(const std::byte *data, size_t size) {
    const auto *p = reinterpret_cast<const uint8_t *>(data);
    size_t i = 0;
    while (i + 3 < size) {
        const void *z = memchr(p + i, 0, size - i - 3);
        if (!z) return false;
        i = static_cast<size_t>(static_cast<const uint8_t *>(z) - p);
        if (p[i + 1] == 0 && p[i + 2] == 1) {
            uint8_t type = p[i + 3] & 0x1f;
            if (type == 5 || type == 7) return true;
            i += 4;
        } else {
            i++;
        }
    }
    return false;
}

int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

uint32_t now_ms32() { return static_cast<uint32_t>(steady_ms()); }

bool candidate_is_ipv6(const std::string &candidate) {
    std::istringstream iss(candidate);
    std::string fields[5];
    for (auto &f : fields)
        if (!(iss >> f)) return false;
    return fields[4].find(':') != std::string::npos;
}

// Tail of each media-handler chain: incomingChain runs last-to-first, so this sees packets before
// RtcpReceivingSession, RtpRecovery and the depacketizers and drops them while paused/backgrounded.
class PausedMediaGate final : public rtc::MediaHandler {
public:
    explicit PausedMediaGate(const StreamPauseControl &control) : control_(control) {}
    void incoming(rtc::message_vector &messages, const rtc::message_callback &) override {
        if (!application::media_pipeline_allowed(control_.paused())) messages.clear();
    }

private:
    const StreamPauseControl &control_;
};

}  // namespace

Stream::Stream(ports::SessionAuthPort &auth, MediaSink &sink, StreamOptions options)
    : auth_(auth), sink_(sink), options_(std::move(options)) {
    auth_.begin_session();
    auth_pinned_ = true;
    const bool capable_1080p60 =
        options_.width >= 1920 && options_.height >= 1080 && options_.max_fps >= 60;
    network_policy_.configure(options_.max_kbps, options_.link_hint,
                              application::auto_policy_for_profile(capable_1080p60));
    bitrate_cap_kbps_.store(network_policy_.effective_cap_kbps());
    cap_reason_.store(network_policy_.reason());
    const char *link_name = options_.link_hint == LinkHint::Wifi   ? "wifi"
                            : options_.link_hint == LinkHint::Ethernet ? "ethernet"
                                                                       : "unknown";
    const char *cap_source = options_.max_kbps ? "user" : "auto";
    LOGI("stream", "Initial bitrate cap %u kbit/s (target %s %s)", bitrate_cap_kbps_.load(), link_name, cap_source);
}

Stream::~Stream() { stop(); }

StreamStats Stream::stats() const {
    StreamStats out;
    {
        std::lock_guard<std::mutex> lock(stats_mutex_);
        out.video_frames = stats_.video_frames;
        out.video_bytes = stats_.video_bytes;
        out.keyframes = stats_.keyframes;
        out.audio_packets = stats_.audio_packets;
    }
    {
        std::lock_guard<std::mutex> lock(codec_mutex_);
        out.video_codec = video_codec_info_;
    }
    out.region = options_.region;
    out.backend = options_.backend;
    out.receive_buffer_kib = options_.receive_buffer_kib;
    out.link_hint = options_.link_hint;
    out.effective_cap_kbps = bitrate_cap_kbps_.load();
    out.cap_reason = cap_reason_.load();
    const int rtt = rtt_ms_.load();
    if (rtt >= 0) {
        out.rtt_valid = true;
        out.rtt_ms = static_cast<uint32_t>(rtt);
    }
    if (auto recovery = recovery_shared()) {
        RecoverySnapshot rs = recovery->snapshot(steady_ms());
        out.recovery = rs.counters;
        out.window = rs.window;
        out.reorder_buffer = rs.reorder_buffer;
        out.pending_missing = rs.pending_missing;
    }
    {
        std::lock_guard<std::mutex> lock(meta_mutex_);
        out.frame_queue = static_cast<uint32_t>(frame_meta_.size());
    }
    const int64_t key_at = last_keyframe_ms_.load();
    if (key_at > 0) {
        const int64_t age = steady_ms() - key_at;
        out.keyframe_age_valid = true;
        out.keyframe_age_ms = age > 0 ? static_cast<uint32_t>(age) : 0;
    }
    out.network_trouble = network_trouble_.load();
    return out;
}

const RecoveryStats *Stream::recovery_stats() const {
    auto recovery = recovery_shared();
    return recovery ? &recovery->stats() : nullptr;
}

std::shared_ptr<RtpRecovery> Stream::recovery_shared() const {
    std::lock_guard<std::mutex> lock(recovery_mutex_);
    return recovery_;
}

std::string Stream::video_codec_info() const {
    std::lock_guard<std::mutex> lock(codec_mutex_);
    return video_codec_info_;
}

void Stream::status(const std::string &text) {
    if (options_.on_status) {
        try {
            options_.on_status(text);
        } catch (...) {
        }
    }
}

Headers Stream::gssv_headers() {
    const std::string token = home_mode_ ? auth_.xhome_credential().token : auth_.cloud_credential().token;
    return make_api_headers(token, options_.os_name,
                            options_.width, options_.height);
}

Response Stream::api(const std::string &method, const std::string &path, const json &body,
                     const Headers &extra) {
    Headers h = gssv_headers();
    for (const auto &kv : extra) h[kv.first] = kv.second;
    std::string rel = path;
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
    std::string url = base_ + "/" + rel;
    Response r;
    if (method == "POST") r = http::post_json(url, body.is_null() ? json::object() : body, h);
    else r = http::request(method, url, h);
    LOGD("api", "%s %s -> %ld %s", method.c_str(), path.c_str(), r.status, r.body.substr(0, 200).c_str());
    return r;
}

Response Stream::session_api(const std::string &method, const std::string &suffix, const json &body,
                             const Headers &extra) {
    Headers h = gssv_headers();
    for (const auto &kv : extra) h[kv.first] = kv.second;
    std::string url = resolve_session_url(base_, session_path_, transfer_uri_, suffix);
    Response r;
    if (method == "POST") r = http::post_json(url, body.is_null() ? json::object() : body, h);
    else r = http::request(method, url, h);
    LOGD("api", "%s <session>%s -> %ld %s", method.c_str(), suffix.c_str(), r.status, r.body.substr(0, 200).c_str());
    return r;
}

json Stream::poll_exchange(const std::string &suffix, int timeout_s) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_s);
    while (std::chrono::steady_clock::now() < deadline) {
        check_cancel();
        Response r = session_api("GET", suffix);
        if (r.status == 200 && !r.body.empty()) {
            json payload = parse_exchange_payload(r.json_body());
            if (payload != nullptr) return payload;
        }
        std::this_thread::sleep_for(150ms);
    }
    throw std::runtime_error("No response on " + suffix);
}

std::vector<Console> Stream::list_consoles() {
    home_mode_ = true;
    base_ = trim_trailing_slashes(auth_.xhome_credential().base_uri);
    Response r = api("GET", endpoints::kConsoles);
    if (!r.ok())
        throw std::runtime_error("Console list failed (" + std::to_string(r.status) + "): " +
                                 (r.error.empty() ? r.body.substr(0, 200) : r.error));
    return parse_consoles(r.json_body());
}

void Stream::start_console(const std::string &server_id) {
    check_cancel();
    home_mode_ = true;
    base_ = trim_trailing_slashes(auth_.xhome_credential().base_uri);
    status("Connecting to your Xbox");
    json body = make_console_play_body(server_id, options_.os_name, options_.locale, options_.tz_offset_minutes);
    LOGI("stream", "Remote Play /play request (%s, %dx%d, max %d fps)", options_.os_name.c_str(), options_.width,
         options_.height, options_.max_fps);
    Response r = api("POST", endpoints::kConsolePlay, body);
    LOGI("stream", "Remote Play /play -> %ld", r.status);
    if (!r.ok()) {
        throw std::runtime_error("Remote Play session start failed (" + std::to_string(r.status) + "): " +
                                 (r.error.empty() ? r.body.substr(0, 300) : r.error));
    }
    json res = r.json_body();
    session_path_ = parse_session_path(res);
    if (session_path_.empty())
        throw std::runtime_error("Remote Play session start: missing session location (" + r.body.substr(0, 200) + ")");
    transfer_uri_.clear();
    running_ = true;
    keepalive_s_ = 30;
    LOGI("stream", "Remote Play session started: %s (console %s)", session_path_.c_str(), server_id.c_str());
    wait_provisioned();
    check_cancel();
    fetch_configuration();
    check_cancel();
    setup_peer();
    negotiate();
    check_cancel();
    background_ = std::thread([this] { background_loop(); });
    input_thread_ = std::thread([this] { input_loop(); });
}

void Stream::start(const std::string &title_id) {
    check_cancel();
    home_mode_ = false;
    base_ = trim_trailing_slashes(auth_.cloud_credential().base_uri);
    status("Starting cloud session");
    Response r = api("POST", endpoints::kCloudPlay,
                     make_play_body(title_id, options_.os_name, options_.locale, options_.tz_offset_minutes));
    if (!r.ok()) {
        throw std::runtime_error("Cloud session start failed (" + std::to_string(r.status) + "): " +
                                 (r.error.empty() ? r.body.substr(0, 300) : r.error));
    }
    json res = r.json_body();
    session_path_ = parse_session_path(res);
    if (session_path_.empty()) {
        throw std::runtime_error("Cloud session start: missing session location (" + r.body.substr(0, 200) + ")");
    }
    transfer_uri_.clear();
    running_ = true;
    LOGI("stream", "Cloud session started: %s (title %s, %s %dx%d, max %d fps)", session_path_.c_str(),
         title_id.c_str(), options_.os_name.c_str(), options_.width, options_.height, options_.max_fps);

    wait_provisioned();
    check_cancel();
    fetch_configuration();
    check_cancel();
    setup_peer();
    negotiate();
    check_cancel();
    background_ = std::thread([this] { background_loop(); });
    input_thread_ = std::thread([this] { input_loop(); });
}

void Stream::wait_provisioned() {
    bool connected = false;
    int connect_failures = 0;
    SessionPhase last_phase = SessionPhase::Unknown;
    for (int i = 0; i < 300; i++) {
        check_cancel();
        Response r = session_api("GET", endpoints::kState);
        if (r.status == 404) throw std::runtime_error("The session expired (404).");
        if (r.status >= 400 && r.status != 429) {
            throw std::runtime_error("Session state failed (" + std::to_string(r.status) + "): " +
                                     (r.error.empty() ? r.body.substr(0, 200) : r.error));
        }
        SessionStatus status = parse_session_status(r.json_body(), r.body);
        if (!status.transfer_uri.empty() && status.transfer_uri != transfer_uri_) {
            transfer_uri_ = status.transfer_uri;
            LOGI("stream", "Session supplied a new host; switching session host");
        }
        if (status.phase != last_phase) {
            LOGI("stream", "Session phase: %d", static_cast<int>(status.phase));
            last_phase = status.phase;
        }
        if (status.phase == SessionPhase::Connecting && !connected) {
            this->status("Connecting to session");
            std::string lpt = auth_.transfer_token();
            Response c = session_api("POST", endpoints::kConnect, make_connect_body(lpt));
            LOGI("stream", "Sent long play token /connect -> %ld", c.status);
            if (c.ok()) {
                connected = true;
            } else if (++connect_failures >= 3) {
                throw std::runtime_error("Session /connect failed (" + std::to_string(c.status) + "): " +
                                         (c.error.empty() ? c.body.substr(0, 200) : c.error));
            }
        } else if (status.phase == SessionPhase::Ready) {
            this->status("Session ready");
            return;
        } else if (status.phase == SessionPhase::Failed) {
            throw std::runtime_error(status.failure.empty() ? "The cloud session failed." : status.failure);
        } else if (status.phase == SessionPhase::Queued) {
            this->status(status.queue_detail.empty() ? "Waiting for a cloud server"
                                                     : "Waiting for a cloud server \xC2\xB7 " + status.queue_detail);
        } else if (status.phase == SessionPhase::Starting) {
            this->status("Provisioning your cloud session");
        }
        std::this_thread::sleep_for(i < 20 ? 250ms : 1s);
    }
    throw std::runtime_error("Session never became ready (timed out).");
}

void Stream::fetch_configuration() {
    Response r = session_api("GET", endpoints::kConfiguration);
    if (!r.ok()) {
        LOGW("stream", "Configuration unavailable (%ld); using 20 s keepalive", r.status);
        keepalive_s_ = 20;
        return;
    }
    keepalive_s_ = parse_keepalive_seconds(r.json_body(), 20);
    LOGI("stream", "Configuration: keepalive every %d s", keepalive_s_.load());
}

void Stream::setup_peer() {
    rtc::Configuration config;
    config.disableAutoNegotiation = true;  // we create the offer once, after adding everything
    // STUN is required to gather server-reflexive candidates for NAT traversal (Remote Play
    // from outside the console's LAN, e.g. 4G/5G or a different home network). Host-only
    // candidates work for cloud and same-LAN console streaming but fail across NATs.
    config.iceServers.emplace_back("stun.l.google.com", 19302);
    config.iceServers.emplace_back("stun1.l.google.com", 19302);
    config.iceServers.emplace_back("stun.cloudflare.com", 3478);
    LOGI("webrtc", "ICE servers: %zu public STUN server(s)", config.iceServers.size());
    pc_ = std::make_shared<rtc::PeerConnection>(config);

    pc_->onStateChange([this](rtc::PeerConnection::State s) {
        const char *name = s == rtc::PeerConnection::State::New         ? "New"
                           : s == rtc::PeerConnection::State::Connecting ? "Connecting"
                           : s == rtc::PeerConnection::State::Connected  ? "Connected"
                           : s == rtc::PeerConnection::State::Disconnected ? "Disconnected"
                           : s == rtc::PeerConnection::State::Failed     ? "Failed"
                           : s == rtc::PeerConnection::State::Closed     ? "Closed"
                                                                         : "Other";
        LOGI("webrtc", "Peer connection: %s", name);
        if (s == rtc::PeerConnection::State::Failed || s == rtc::PeerConnection::State::Closed)
            end(EndReason::ConnectionLost);
    });
    pc_->onGatheringStateChange([this](rtc::PeerConnection::GatheringState s) {
        if (s == rtc::PeerConnection::GatheringState::Complete) {
            LOGI("webrtc", "ICE gathering complete");
            std::lock_guard<std::mutex> lock(mutex_);
            gathering_done_ = true;
            cv_.notify_all();
        }
    });

    // Media first (mids 0 and 1, same order as the browser client), then data channels.
    rtc::Description::Audio audio("0", rtc::Description::Direction::SendRecv);
    audio.addOpusCodec(111, "minptime=10;useinbandfec=1;stereo=1");
    audio_ = pc_->addTrack(audio);
    auto opus = std::make_shared<rtc::OpusRtpDepacketizer>();
    audio_->setMediaHandler(opus);
    audio_->chainMediaHandler(std::make_shared<PausedMediaGate>(pause_control_));
    audio_->onFrame([this](rtc::binary data, rtc::FrameInfo info) {
        if (!application::media_pipeline_allowed(pause_control_.paused())) return;  // no audio decode/feed while paused
        {
            std::lock_guard<std::mutex> lock(stats_mutex_);
            stats_.audio_packets++;
        }
        sink_.audio_packet(data.data(), data.size(), info.timestamp);
    });

    std::string fps_hint = options_.max_fps > 0 ? ";max-fr=" + std::to_string(options_.max_fps) : "";
    rtc::Description::Video video("1", rtc::Description::Direction::RecvOnly);
    struct H264Offer {
        int pt, rtx;
        const char *fmtp;
    };
    const H264Offer kBaseline420{99, 100, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42001f"};
    const H264Offer kBaseline42e{101, 102, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f"};
    // Main profile L4.2 covers 1080p60 and 720p60 (the Baseline L3.1 offers cannot signal 60 fps); the
    // other offers stay available for the service to fall back on older decoders.
    const H264Offer kMain42{103, 104, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d002a"};
    const bool prefer_main = options_.h264_profile == 2 ||
                             (options_.h264_profile == 0 && options_.max_fps >= 60);
    std::vector<H264Offer> offers;
    offers.reserve(3);
    if (options_.h264_profile == 1) {
        offers.push_back(kBaseline420);
        offers.push_back(kBaseline42e);
    } else if (prefer_main) {
        offers.push_back(kMain42);
        offers.push_back(kBaseline42e);
        offers.push_back(kBaseline420);
    } else {
        offers.push_back(kBaseline42e);
        offers.push_back(kBaseline420);
        offers.push_back(kMain42);
    }
    for (const auto &o : offers) {
        video.addH264Codec(o.pt, std::string(o.fmtp) + fps_hint);
    }
    // Offer all RTX (RFC 4588) payloads after the H264 codecs so the m=video payload order matches
    // the historical offer (all H264, then all RTX); the service can resend packets we NACK.
    for (const auto &o : offers) {
        video.addRtxCodec(o.rtx, o.pt, 90000);
    }
    video_ = pc_->addTrack(video);
    // Incoming RTP/RTCP passes through the chain last-to-first: the paused gate drops packets
    // while backgrounded, then the RTCP session (receiver reports/REMB) sees raw RTP, then loss
    // recovery (NACK/RTX, in-order release), then the depacketizer reassembles Annex B access units.
    RtpRecovery::Config rc;
    rc.rtx_to_media = {{100, 99}, {102, 101}, {104, 103}};
    auto recovery = std::make_shared<RtpRecovery>(rc);
    recovery->set_metrics_enabled(true, steady_ms());
    if (pause_control_.paused()) recovery->set_paused(true, steady_ms());
    recovery->on_loss([this] {
        if (!application::keyframe_request_allowed(pause_control_.paused())) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            keyframe_wanted_ = true;
        }
        cv_.notify_all();
    });
    {
        std::lock_guard<std::mutex> lock(recovery_mutex_);
        recovery_ = recovery;
    }
    video_->setMediaHandler(std::make_shared<rtc::H264RtpDepacketizer>());
    video_->chainMediaHandler(recovery);
    video_->chainMediaHandler(std::make_shared<rtc::RtcpReceivingSession>());
    video_->chainMediaHandler(std::make_shared<PausedMediaGate>(pause_control_));
    video_->onFrame([this](rtc::binary data, rtc::FrameInfo info) {
        bool key = contains_idr(data.data(), data.size());
        bool first = false;
        {
            std::lock_guard<std::mutex> lock(stats_mutex_);
            first = stats_.video_frames++ == 0;
            stats_.video_bytes += data.size();
            if (key) {
                stats_.keyframes++;
                last_keyframe_ms_.store(steady_ms());
            }
        }
        if (first) LOGI("stream", "First video frame (%zu bytes, key=%d)", data.size(), key);
        queue_frame_metadata(info.timestamp);
        sink_.video_frame(data.data(), data.size(), key, info.timestamp);
    });

    auto make_channel = [this](const char *label, const char *protocol) {
        rtc::DataChannelInit init;
        init.protocol = protocol;
        auto dc = pc_->createDataChannel(label, init);
        std::string name = label;
        dc->onMessage([this, name](rtc::message_variant m) {
            if (name == "message") {
                if (auto s = std::get_if<std::string>(&m)) on_message_channel(*s);
                else if (auto b = std::get_if<rtc::binary>(&m))
                    on_message_channel(std::string(reinterpret_cast<const char *>(b->data()), b->size()));
            } else if (name == "input") {
                if (auto b = std::get_if<rtc::binary>(&m)) on_input_channel(*b);
                else if (auto s = std::get_if<std::string>(&m)) LOGD("input", "%s", s->substr(0, 120).c_str());
            } else if (auto s = std::get_if<std::string>(&m)) {
                LOGI(name.c_str(), "%s", s->substr(0, 200).c_str());
            } else if (auto b = std::get_if<rtc::binary>(&m)) {
                LOGD(name.c_str(), "%zu bytes", b->size());
            }
        });
        return dc;
    };
    chat_ = make_channel("chat", "chatV1");
    control_ = make_channel("control", "controlV1");
    input_ = make_channel("input", "1.0");
    message_ = make_channel("message", "messageV1");
    message_->onOpen([this] {
        LOGI("stream", "Message channel open, sending handshake");
        send_text(message_, make_handshake_message());
    });
}

void Stream::negotiate() {
    pc_->setLocalDescription(rtc::Description::Type::Offer);
    {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!cv_.wait_for(lock, 12s, [this] { return gathering_done_; }))
            LOGW("webrtc", "ICE gathering not complete after 12s, continuing");
    }
    auto local = pc_->localDescription();
    if (!local) throw std::runtime_error("No local description");
    std::string sdp = std::string(*local);
    LOGD("webrtc", "Local SDP:\n%s", sdp.c_str());
    // Only an explicit user cap goes into the offer's b=AS; Auto/adaptive caps stay REMB-only.
    std::string offer_sdp = patch_sdp_video_bitrate(sdp, options_.max_kbps);

    Response post = session_api("POST", endpoints::kSdp, make_sdp_offer_body(offer_sdp));
    json answer;
    if (post.ok()) answer = parse_exchange_payload(post.json_body());
    if (answer == nullptr) answer = poll_exchange(endpoints::kSdp, 30);
    SdpAnswer parsed_answer = parse_sdp_answer(answer);
    if (!parsed_answer.ok) throw std::runtime_error("SDP rejected: " + answer.dump().substr(0, 300));
    std::string answer_sdp = parsed_answer.sdp;
    if (answer_sdp.empty()) throw std::runtime_error("SDP answer did not contain an sdp");
    LOGI("webrtc", "SDP answer received (%zu bytes)", answer_sdp.size());
    LOGD("webrtc", "Remote SDP:\n%s", answer_sdp.c_str());
    {
        std::lock_guard<std::mutex> lock(codec_mutex_);
        video_codec_info_ = parse_h264_info(answer_sdp);
        LOGI("webrtc", "Negotiated video codec: %s", video_codec_info_.c_str());
    }
    pc_->setRemoteDescription(rtc::Description(answer_sdp, "answer"));

    // Our candidates, as the browser client sends them: {"candidates": ["{...}", ...]}.
    json cands = json::array();
    std::vector<std::string> local_eps, remote_eps;
    std::string ufrag = local->iceUfrag().value_or("");
    for (const auto &c : local->extractCandidates()) {
        std::string cs = c.candidate();
        std::string mid = c.mid();
        if (mid.empty()) mid = "0";
        int midx = 0;
        try {
            midx = std::stoi(mid);
        } catch (...) {
        }
        LOGI("webrtc", "Local ICE [mid %s]: %s", mid.c_str(), cs.c_str());
        local_eps.push_back(candidate_endpoint(cs));
        cands.push_back(make_local_candidate_json(cs, mid, midx, ufrag));
    }
    LOGI("webrtc", "Sending %zu local ICE candidates", cands.size());
    Response ice_post = session_api("POST", endpoints::kIce, make_ice_candidates_body(cands));
    LOGI("webrtc", "ICE exchange POST -> %ld", ice_post.status);
    json remote;
    if (ice_post.ok()) remote = parse_exchange_payload(ice_post.json_body());
    if (remote == nullptr) remote = poll_exchange(endpoints::kIce, 30);
    struct RemoteIce {
        std::string candidate, mid;
    };
    std::vector<RemoteIce> to_add;
    for (const auto &rc : parse_remote_candidates(remote)) {
        LOGI("webrtc", "Remote ICE: %s", rc.candidate.c_str());
        remote_eps.push_back(candidate_endpoint(rc.candidate));
        if (home_mode_) {
            for (const auto &t : teredo_candidates(rc.candidate)) {
                to_add.push_back({t, rc.mid});
                remote_eps.push_back(candidate_endpoint(t));
                LOGI("webrtc", "Expanded Teredo candidate -> %s", t.c_str());
            }
        }
        to_add.push_back({rc.candidate, rc.mid});
    }
    if (options_.prefer_ipv6 && to_add.size() > 1) {
        bool has_v6 = false, has_v4 = false;
        for (const auto &c : to_add) (candidate_is_ipv6(c.candidate) ? has_v6 : has_v4) = true;
        if (has_v6 && has_v4) {
            std::stable_sort(to_add.begin(), to_add.end(), [](const RemoteIce &a, const RemoteIce &b) {
                return candidate_is_ipv6(a.candidate) && !candidate_is_ipv6(b.candidate);
            });
            // Keep every candidate reachable, but rank IPv6 pairs above IPv4 pairs.
            uint32_t priority = 2130706431u;
            for (auto &c : to_add) {
                c.candidate = candidate_with_priority(c.candidate, priority);
                priority = priority > 1000000u ? priority - 1000000u : 1u;
            }
            LOGI("webrtc", "Prefer IPv6: reordered %zu remote candidates", to_add.size());
        }
    }
    size_t added = 0;
    for (const auto &c : to_add) {
        pc_->addRemoteCandidate(rtc::Candidate(c.candidate, c.mid));
        added++;
    }
    LOGI("webrtc", "Added %zu remote ICE candidates", added);
    LOGI("webrtc", "Local endpoints: %s", join_limited(local_eps, 8).c_str());
    LOGI("webrtc", "Remote endpoints: %s", join_limited(remote_eps, 8).c_str());
}

void Stream::send_text(const std::shared_ptr<rtc::DataChannel> &dc, const std::string &s) {
    if (dc && dc->isOpen()) dc->send(s);
    else LOGW("stream", "Channel %s not open, dropped send", dc ? dc->label().c_str() : "?");
}

int Stream::idle_kick_seconds() const {
    int64_t at = idle_kick_at_ms_;
    if (!at) return 0;
    if (steady_ms() - idle_warned_at_ms_ > 10000) return 0;
    int64_t left = (at - steady_ms() + 999) / 1000;
    return left > 0 ? static_cast<int>(left) : 0;
}

void Stream::on_message_channel(const std::string &msg) {
    ControlEvent event = parse_control_message(msg);
    switch (event.kind) {
        case ControlEvent::Kind::HandshakeAck:
            after_handshake();
            break;
        case ControlEvent::Kind::DisconnectWarning:
            LOGI("message", "Service warning: %s", event.content.c_str());
            idle_warned_at_ms_ = steady_ms();
            idle_kick_at_ms_ = steady_ms() + event.seconds_until_kick * 1000LL;
            send_text(message_, make_transaction_complete_message(event.id, "\"\""));
            break;
        case ControlEvent::Kind::Disconnect:
            LOGW("message", "Cloud session disconnect: %s", event.content.c_str());
            {
                std::lock_guard<std::mutex> lock(mutex_);
                end_detail_ = event.content;
            }
            send_text(message_, make_transaction_complete_message(event.id, "\"\""));
            end(EndReason::ConsoleDisconnected);
            break;
        case ControlEvent::Kind::ShowMessageDialog:
            send_text(message_, make_transaction_complete_message(event.id, "{\"Result\":0}"));
            break;
        case ControlEvent::Kind::Other:
        default:
            break;
    }
}

void Stream::on_input_channel(const rtc::binary &data) {
    if (data.size() < 2) return;
    uint16_t type = 0;
    memcpy(&type, data.data(), 2);
    if ((type & 16) && data.size() >= 10) {  // ServerMetadata: u16 type, u32 height, u32 width
        uint32_t h = 0, w = 0;
        memcpy(&h, data.data() + 2, 4);
        memcpy(&w, data.data() + 6, 4);
        LOGI("input", "ServerMetadata: %ux%u", w, h);
    }
    if ((type & 128) && data.size() >= 8) {  // Vibration: type(2), rumbleType(1), index(1), 4 motor % (4)
        const std::byte *b = data.data();
        LOGD("input", "Vibration: pad %d motors L=%d R=%d LT=%d RT=%d", static_cast<int>(b[3]),
             static_cast<int>(b[4]), static_cast<int>(b[5]), static_cast<int>(b[6]), static_cast<int>(b[7]));
    }
}

// Input report header: u16 report type, u32 sequence, f64 timestamp (ms); little-endian, as on
// both ARM and x86. Protocol: PROTOCOL.md §4.2.
rtc::binary Stream::input_header(uint16_t report_type, size_t total) {
    rtc::binary b(total);
    uint32_t seq = input_seq_++;
    double ts = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    memcpy(b.data(), &report_type, 2);
    memcpy(b.data() + 2, &seq, 4);
    memcpy(b.data() + 6, &ts, 8);
    return b;
}

void Stream::queue_frame_metadata(uint32_t rtp_ts) {
    std::lock_guard<std::mutex> lock(meta_mutex_);
    frame_meta_.push_back({rtp_ts, now_ms32()});
    if (frame_meta_.size() > 120) frame_meta_.erase(frame_meta_.begin(), frame_meta_.begin() + 60);
}

void Stream::send_gamepad(uint16_t buttons) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(pad_mutex_);
        changed = remote_buttons_ != buttons;
        remote_buttons_ = buttons;
        if (buttons) idle_kick_at_ms_ = 0;
    }
    if (!changed) return;
    {
        std::lock_guard<std::mutex> lock(input_wake_mutex_);
        input_dirty_ = true;
    }
    input_wake_cv_.notify_one();
}

void Stream::set_gamepads(const GamepadState pads[4], uint8_t mask) {
    uint8_t old = 0;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(pad_mutex_);
        old = pads_mask_;
        if (old != mask) changed = true;
        for (int i = 0; i < 4; i++) {
            if (mask & (1u << i)) {
                if (!(old & (1u << i)) || !gamepad_equal(pads_[i], pads[i])) changed = true;
                pads_[i] = pads[i];
                const GamepadState &p = pads[i];
                if (p.buttons || p.lx || p.ly || p.rx || p.ry || p.lt || p.rt) idle_kick_at_ms_ = 0;
            }
        }
        pads_mask_ = mask;
    }
    uint8_t added = mask & ~old, removed = old & ~mask;
    if (added) pending_add_.fetch_or(added);
    if (removed) pending_remove_.fetch_or(removed);
    if (!changed && !added && !removed) return;
    {
        std::lock_guard<std::mutex> lock(input_wake_mutex_);
        input_dirty_ = true;
    }
    input_wake_cv_.notify_one();
}

void Stream::set_gamepad(const GamepadState &pad) {
    GamepadState arr[4] = {pad, {}, {}, {}};
    set_gamepads(arr, 1);
}

void Stream::clear_gamepad() { set_gamepads(nullptr, 0); }

// 60 Hz input sender: combined Metadata + Gamepad report (reportType=3) or Gamepad only (type=2),
// sent even when neutral after the handshake (PROTOCOL.md §4.2).
void Stream::send_input_report() {
    std::vector<FrameMeta> meta;
    {
        std::lock_guard<std::mutex> lock(meta_mutex_);
        if (!frame_meta_.empty()) meta.swap(frame_meta_);
    }
    if (meta.size() > 8) meta.erase(meta.begin(), meta.end() - 8);  // keep the newest metadata entries
    GamepadState pads[4];
    uint8_t mask = 0;
    {
        std::lock_guard<std::mutex> lock(pad_mutex_);
        mask = pads_mask_;
        if (mask) {
            for (int i = 0; i < 4; i++)
                if (mask & (1u << i)) pads[i] = pads_[i];
        } else {
            mask = 1;
            pads[0] = gamepad_from_buttons(remote_buttons_);
        }
    }
    int count = 0;
    for (int i = 0; i < 4; i++)
        if (mask & (1u << i)) count++;
    uint16_t report_type = static_cast<uint16_t>(2 | (meta.empty() ? 0 : 1));
    size_t meta_bytes = meta.empty() ? 0 : 1 + 28 * meta.size();
    rtc::binary b = input_header(report_type, 14 + meta_bytes + 1 + static_cast<size_t>(count) * 23);
    size_t off = 14;
    if (!meta.empty()) {
        b[off++] = std::byte(meta.size());
        uint32_t now = now_ms32();
        for (const auto &f : meta) {
            // Cap the reported decode stage at 10 ms (as Better xCloud's resolution-drop guard does);
            // otherwise a queued send looks like a slow decoder and the service lowers resolution.
            uint32_t decoded = f.arrival_ms + std::min<uint32_t>(now - f.arrival_ms, 10u);
            uint32_t v[7] = {f.rtp_ts, f.arrival_ms, f.arrival_ms, decoded, decoded, now, now};
            memcpy(b.data() + off, v, sizeof v);
            off += sizeof v;
        }
    }
    b[off++] = std::byte{static_cast<unsigned char>(count)};
    uint32_t one = 1;
    for (int i = 0; i < 4; i++) {
        if (!(mask & (1u << i))) continue;
        const GamepadState &pad = pads[i];
        b[off++] = std::byte{static_cast<unsigned char>(i)};
        memcpy(b.data() + off, &pad.buttons, 2);
        off += 2;
        memcpy(b.data() + off, &pad.lx, 2);
        off += 2;
        memcpy(b.data() + off, &pad.ly, 2);
        off += 2;
        memcpy(b.data() + off, &pad.rx, 2);
        off += 2;
        memcpy(b.data() + off, &pad.ry, 2);
        off += 2;
        memcpy(b.data() + off, &pad.lt, 2);
        off += 2;
        memcpy(b.data() + off, &pad.rt, 2);
        off += 2;
        memcpy(b.data() + off, &one, 4);
        off += 4;
        memcpy(b.data() + off, &one, 4);
        off += 4;
    }
    input_->send(b);
}

void Stream::input_loop() {
    // 16 ms baseline, immediate wake on pad/remote change with an 8 ms minimum interval (max 125 Hz),
    // avoiding both 16 ms input latency and flooding the ordered SCTP input channel.
    auto last_send = std::chrono::steady_clock::now() - 16ms;
    while (running_ && !ended_) {
        auto now = std::chrono::steady_clock::now();
        if (input_dirty_.load()) {
            auto earliest = last_send + 8ms;
            if (now < earliest) {
                std::unique_lock<std::mutex> lock(input_wake_mutex_);
                input_wake_cv_.wait_until(lock, earliest, [this] { return !running_ || ended_.load(); });
                if (!running_ || ended_) break;
                continue;
            }
        } else {
            auto next = last_send + 16ms;
            if (now < next) {
                std::unique_lock<std::mutex> lock(input_wake_mutex_);
                input_wake_cv_.wait_until(lock, next, [this] {
                    return !running_ || ended_.load() || input_dirty_.load();
                });
                if (!running_ || ended_) break;
                continue;
            }
        }
        {
            std::lock_guard<std::mutex> lock(input_wake_mutex_);
            input_dirty_ = false;
        }
        last_send = std::chrono::steady_clock::now();
        if (handshake_done_) {
            uint8_t add = pending_add_.exchange(0), rem = pending_remove_.exchange(0);
            for (int i = 0; i < 4; i++) {
                if (rem & (1u << i))
                    send_text(control_, make_gamepad_changed_message(i, false));
                if (add & (1u << i))
                    send_text(control_, make_gamepad_changed_message(i, true));
            }
        }
        if (handshake_done_ && input_ && input_->isOpen()) send_input_report();
    }
}

// REMB to the service: the receiver's estimate of the bandwidth available, which the encoder keeps under.
// Wait for video RTP/RTX so libdatachannel's receiving session has learned the media SSRC.
void Stream::send_bitrate_cap_locked() {
    if (!pause_control_.media_allowed()) return;
    unsigned kbps = bitrate_cap_kbps_.load();
    if (!kbps || !video_ || !video_->isOpen()) return;
    auto recovery = recovery_shared();
    if (!recovery || (recovery->stats().packets.load() == 0 && recovery->stats().rtx.load() == 0)) return;
    video_->requestBitrate(kbps * 1000);
    pause_control_.note_cap_sent();
}

void Stream::send_bitrate_cap() {
    std::lock_guard<std::mutex> lock(pause_mutex_);
    send_bitrate_cap_locked();
}

void Stream::sample_rtt() {
    if (!pc_) return;
    int ms = -1;
    try {
        auto rtt = pc_->rtt();
        if (rtt && rtt->count() >= 0) ms = static_cast<int>(rtt->count());
    } catch (...) {
    }
    rtt_ms_.store(ms);
    if (auto recovery = recovery_shared()) recovery->set_rtt_ms(ms);
}

void Stream::after_handshake() {
    LOGI("stream", "Handshake acknowledged; authorising control channel (os %s, %dx%d, max %d fps, cap %u kbit/s)",
         options_.os_name.c_str(), options_.width, options_.height, options_.max_fps, bitrate_cap_kbps_.load());
    send_bitrate_cap();
    send_text(control_, make_authorization_request_message());
    {
        uint8_t mask = 0;
        {
            std::lock_guard<std::mutex> lock(pad_mutex_);
            mask = pads_mask_ ? pads_mask_ : 1;
        }
        for (int i = 0; i < 4; i++)
            if (mask & (1u << i))
                send_text(control_, make_gamepad_changed_message(i, true));
        pending_add_ = 0;
        pending_remove_ = 0;
    }

    // Input channel ClientMetadata (report type 8): header + u8 maxTouchpoints.
    rtc::binary meta = input_header(8, 15);
    meta[14] = std::byte{1};
    if (input_->isOpen()) input_->send(meta);

    for (const auto &msg : make_handshake_ack_messages(options_.width, options_.height, uuid4()))
        send_text(message_, msg);
    handshake_done_ = true;
    request_keyframe();
}

void Stream::request_keyframe() {
    std::lock_guard<std::mutex> lock(pause_mutex_);
    if (!application::keyframe_request_allowed(pause_control_.paused())) return;
    if (handshake_done_)
        send_text(control_, json{{"message", "videoKeyframeRequested"}, {"ifrRequested", true}}.dump());
    if (video_) video_->requestKeyframe();
}

void Stream::set_background(bool enabled) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(pause_mutex_);
        const auto transition = pause_control_.set_background(enabled);
        changed = transition != StreamPauseControl::Transition::None;
        if (transition == StreamPauseControl::Transition::Paused) keyframe_wanted_ = false;
        if (changed) {
            if (auto recovery = recovery_shared()) recovery->set_paused(enabled, steady_ms());
        }
    }
    if (changed) cv_.notify_all();
}

void Stream::set_picture_in_picture(bool enabled) { picture_in_picture_.store(enabled); }

// Keyframe request every 5 s, REMB/adaptive bitrate every 3 s, and keepalive every keepalive_s_.
// Paused/background: only keepalive runs; resume re-applies the cap once before adaptive windows resume.
void Stream::background_loop() {
    auto last_keepalive = std::chrono::steady_clock::now();
    auto last_keyframe = std::chrono::steady_clock::now();
    auto last_bitrate = std::chrono::steady_clock::now();
    uint64_t last_video_bytes = stats().video_bytes;
    while (running_ && !ended_) {
        try {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait_for(lock, 1s, [this] {
                    return !running_ || ended_.load() || keyframe_wanted_.load() ||
                           pause_control_.cap_reapply_pending();
                });
            }
            if (!running_ || ended_) break;
            sample_rtt();
            auto now = std::chrono::steady_clock::now();
            if (pause_control_.paused()) {
                keyframe_wanted_.store(false);
                last_keyframe = now;
                last_bitrate = now;
                last_video_bytes = stats().video_bytes;
            } else {
                if (keyframe_wanted_.exchange(false)) {
                    if (application::keyframe_request_allowed(pause_control_.paused())) request_keyframe();
                    last_keyframe = now;
                } else if (handshake_done_ && now - last_keyframe > 5s) {
                    send_text(control_, json{{"message", "videoKeyframeRequested"}, {"ifrRequested", true}}.dump());
                    last_keyframe = now;
                }
                const bool adaptive_due = now - last_bitrate > 3s;
                if (adaptive_due || pause_control_.cap_reapply_pending()) {
                    std::lock_guard<std::mutex> pause_lock(pause_mutex_);
                    if (pause_control_.media_allowed()) {
                        if (pause_control_.take_cap_reapply()) {
                            send_bitrate_cap_locked();
                            last_bitrate = now;
                            last_video_bytes = stats().video_bytes;
                            last_keyframe = now;
                        } else if (adaptive_due) {
                            double dt = std::chrono::duration<double>(now - last_bitrate).count();
                            if (auto recovery = recovery_shared()) {
                                const WindowMetrics window = recovery->take_window_metrics(steady_ms());
                                const uint64_t bytes = stats().video_bytes;
                                const uint64_t d_bytes = bytes - last_video_bytes;
                                last_video_bytes = bytes;
                                const unsigned measured =
                                    dt > 0 ? static_cast<unsigned>(d_bytes * 8.0 / dt / 1000.0) : 0;
                                const application::CapDecision decision = network_policy_.observe(window, measured);
                                const CapReason reason = cap_reason_.load();
                                if (decision.effective_kbps != bitrate_cap_kbps_.load() || decision.reason != reason ||
                                    decision.changed) {
                                    bitrate_cap_kbps_ = decision.effective_kbps;
                                    cap_reason_ = decision.reason;
                                }
                                if (decision.loss_reduction) {
                                    network_trouble_ = true;
                                    LOGI("stream",
                                         "Adaptive bitrate: %u missing / %u RTP packets (gap max %u ms) -> cap %u "
                                         "kbit/s (loss)",
                                         window.missing, window.packets, window.max_gap_ms, decision.effective_kbps);
                                } else if (decision.gap_reduction) {
                                    network_trouble_ = true;
                                    LOGI("stream",
                                         "Adaptive bitrate: delivery gap max %u / p95 %u ms -> cap %u kbit/s (gap, %u "
                                         "RTP packets)",
                                         window.max_gap_ms, window.p95_gap_ms, decision.effective_kbps, window.packets);
                                } else if (decision.ramped) {
                                    const char *cap_source = decision.reason == CapReason::User ? "user" : "auto";
                                    LOGI("stream", "Adaptive bitrate: clean link -> cap %u kbit/s (%s)",
                                         decision.effective_kbps, cap_source);
                                }
                            }
                            send_bitrate_cap_locked();
                            last_bitrate = now;
                        }
                    }
                }
            }
            if (now - last_keepalive > std::chrono::seconds(keepalive_s_.load())) {
                Response r = session_api("POST", endpoints::kKeepAlive, json::object());
                LOGI("stream", "Keepalive -> %ld", r.status);
                last_keepalive = now;
                if (!home_mode_ && keepalive_reports_session_ended(r.status, r.body)) {
                    LOGW("stream", "Keepalive reports session ended (%ld)", r.status);
                    end(EndReason::ConnectionLost);
                    break;
                }
            }
        } catch (const std::exception &e) {
            LOGW("stream", "Background loop failed: %s", e.what());
            end(EndReason::ConnectionLost);
            break;
        }
    }
}

void Stream::end(EndReason why) {
    EndReason none = EndReason::None;
    end_reason_.compare_exchange_strong(none, why);  // first reason wins
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ended_ = true;
    }
    cv_.notify_all();
    {
        std::lock_guard<std::mutex> lock(input_wake_mutex_);
    }
    input_wake_cv_.notify_all();
}

void Stream::stop() {
    if (running_.exchange(false)) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
        }
        cv_.notify_all();
        {
            std::lock_guard<std::mutex> lock(input_wake_mutex_);
        }
        input_wake_cv_.notify_all();
        if (background_.joinable()) background_.join();
        if (input_thread_.joinable()) input_thread_.join();
        if (pc_) {
            try {
                pc_->close();
            } catch (...) {
            }
        }
        if (!session_path_.empty()) {
            try {
                Response r = session_api("DELETE", "");
                LOGI("stream", "%s session deleted -> %ld", home_mode_ ? "Remote Play" : "Cloud", r.status);
            } catch (const std::exception &e) {
                LOGW("stream", "Session delete failed: %s", e.what());
            }
            session_path_.clear();
        }
    }
    if (auth_pinned_) {
        auth_pinned_ = false;
        auth_.end_session();
    }
}

}  // namespace xs
