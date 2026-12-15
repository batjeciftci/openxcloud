#include "stream.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <stdexcept>

#include "cloud_model.hpp"
#include "log.hpp"
#include "rtp_recovery.hpp"

namespace xs {
namespace {

using namespace std::chrono_literals;

const json kSdpConfiguration = {
    {"chatConfiguration", {{"bytesPerSample", 2}, {"expectedClipDurationMs", 20},
                           {"format", {{"codec", "opus"}, {"container", "webm"}}},
                           {"numChannels", 1}, {"sampleFrequencyHz", 24000}}},
    {"chat", {{"minVersion", 1}, {"maxVersion", 1}}},
    {"control", {{"minVersion", 1}, {"maxVersion", 3}}},
    {"input", {{"minVersion", 1}, {"maxVersion", 9}}},
    {"message", {{"minVersion", 1}, {"maxVersion", 1}}},
    {"reliableinput", {{"minVersion", 9}, {"maxVersion", 9}}},
    {"unreliableinput", {{"minVersion", 9}, {"maxVersion", 9}}}};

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

std::string join_limited(const std::vector<std::string> &items, size_t max_items = 6) {
    std::string out;
    for (size_t i = 0; i < items.size() && i < max_items; i++) {
        if (!out.empty()) out += ", ";
        out += items[i];
    }
    if (items.size() > max_items) out += ", +" + std::to_string(items.size() - max_items) + " more";
    return out;
}

std::vector<std::string> teredo_candidates(const std::string &cand) {
    std::vector<std::string> parts;
    size_t pos = 0, next;
    while ((next = cand.find(' ', pos)) != std::string::npos) {
        parts.push_back(cand.substr(pos, next - pos));
        pos = next + 1;
    }
    parts.push_back(cand.substr(pos));
    if (parts.size() <= 4 || parts[4].rfind("2001:", 0) != 0) return {};
    in6_addr a6{};
    if (inet_pton(AF_INET6, parts[4].c_str(), &a6) != 1) return {};
    const uint8_t *b = a6.s6_addr;
    in_addr a4{};
    uint8_t client[4] = {static_cast<uint8_t>(~b[12]), static_cast<uint8_t>(~b[13]),
                         static_cast<uint8_t>(~b[14]), static_cast<uint8_t>(~b[15])};
    memcpy(&a4, client, 4);
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a4, ip, sizeof(ip));
    unsigned port = (static_cast<unsigned>(b[10]) << 8 | b[11]) ^ 0xffff;
    return {std::string("candidate:10 1 UDP 1 ") + ip + " 9002 typ host",
            std::string("candidate:11 1 UDP 1 ") + ip + " " + std::to_string(port) + " typ host"};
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

}  // namespace

Stream::Stream(Auth &auth, MediaSink &sink, StreamOptions options)
    : auth_(auth), sink_(sink), options_(std::move(options)), bitrate_cap_kbps_(options_.max_kbps) {}

Stream::~Stream() { stop(); }

void Stream::status(const std::string &text) {
    if (options_.on_status) {
        try {
            options_.on_status(text);
        } catch (...) {
        }
    }
}

Headers Stream::gssv_headers() {
    Headers h;
    h["Authorization"] = "Bearer " + (home_mode_ ? auth_.xhome().gs_token : auth_.cloud().gs_token);
    h["Accept"] = "application/json";
    h["X-Gssv-Client"] = "XboxComBrowser";
    h["X-MS-Device-Info"] = make_device_info(options_.os_name, options_.width, options_.height).dump();
    return h;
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
    base_ = trim_trailing_slashes(auth_.xhome().base_uri);
    Response r = api("GET", "v6/servers/home");
    if (!r.ok())
        throw std::runtime_error("Console list failed (" + std::to_string(r.status) + "): " +
                                 (r.error.empty() ? r.body.substr(0, 200) : r.error));
    std::vector<Console> out;
    json body = r.json_body();
    if (!body.is_object() || !body.contains("results") || !body["results"].is_array()) return out;
    for (const auto &c : body["results"]) {
        if (!c.is_object()) continue;
        out.push_back({c.value("deviceName", ""), c.value("serverId", ""), c.value("consoleType", ""),
                       c.value("powerState", "")});
    }
    return out;
}

void Stream::start_console(const std::string &server_id) {
    check_cancel();
    home_mode_ = true;
    base_ = trim_trailing_slashes(auth_.xhome().base_uri);
    status("Connecting to your Xbox");
    json body = {{"titleId", ""},
                 {"systemUpdateGroup", ""},
                 {"clientSessionId", ""},
                 {"settings", {{"nanoVersion", "V3;WebrtcTransport.dll"}, {"enableTextToSpeech", false},
                               {"highContrast", 0}, {"locale", options_.locale}, {"useIceConnection", false},
                               {"timezoneOffsetMinutes", options_.tz_offset_minutes}, {"sdkType", "web"},
                               {"osName", options_.os_name}}},
                 {"serverId", server_id},
                 {"fallbackRegionNames", json::array()}};
    Headers extra;
    extra["X-MS-Device-Info"] = make_device_info(options_.os_name, options_.width, options_.height).dump();
    LOGI("stream", "Remote Play /play request (%s, %dx%d, max %d fps)", options_.os_name.c_str(), options_.width,
         options_.height, options_.max_fps);
    Response r = api("POST", "v5/sessions/home/play", body, extra);
    LOGI("stream", "Remote Play /play -> %ld", r.status);
    if (!r.ok()) {
        throw std::runtime_error("Remote Play session start failed (" + std::to_string(r.status) + "): " +
                                 (r.error.empty() ? r.body.substr(0, 300) : r.error));
    }
    json res = r.json_body();
    session_path_ = res.is_object() ? res.value("sessionPath", "") : "";
    if (session_path_.empty())
        throw std::runtime_error("Remote Play session start: missing sessionPath (" + r.body.substr(0, 200) + ")");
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
    base_ = trim_trailing_slashes(auth_.cloud().base_uri);
    status("Starting cloud session");
    Response r = api("POST", "v5/sessions/cloud/play",
                     make_play_body(title_id, options_.os_name, options_.locale, options_.tz_offset_minutes));
    if (!r.ok()) {
        throw std::runtime_error("Cloud session start failed (" + std::to_string(r.status) + "): " +
                                 (r.error.empty() ? r.body.substr(0, 300) : r.error));
    }
    json res = r.json_body();
    session_path_ = res.is_object() ? res.value("sessionPath", "") : "";
    if (session_path_.empty()) {
        throw std::runtime_error("Cloud session start: missing sessionPath (" + r.body.substr(0, 200) + ")");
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
    std::string last_state;
    for (int i = 0; i < 300; i++) {
        check_cancel();
        Response r = session_api("GET", "/state");
        if (r.status == 404) throw std::runtime_error("The session expired (404).");
        if (r.status >= 400 && r.status != 429) {
            throw std::runtime_error("Session state failed (" + std::to_string(r.status) + "): " +
                                     (r.error.empty() ? r.body.substr(0, 200) : r.error));
        }
        json j = r.json_body();
        std::string state = j.is_object() ? j.value("state", "") : "";
        if (j.is_object() && j.contains("transferUri") && j["transferUri"].is_string()) {
            std::string tu = j["transferUri"].get<std::string>();
            if (!tu.empty() && tu != transfer_uri_) {
                transfer_uri_ = tu;
                LOGI("stream", "Session supplied transferUri; switching session host");
            }
        }
        if (state != last_state) {
            LOGI("stream", "Session state: %s", state.c_str());
            last_state = state;
        }
        if (state == "ReadyToConnect" && !connected) {
            status("Connecting to session");
            std::string lpt = auth_.transfer_token();
            Response c = session_api("POST", "/connect", json{{"userToken", lpt}});
            LOGI("stream", "Sent long play token /connect -> %ld", c.status);
            if (c.ok()) {
                connected = true;
            } else if (++connect_failures >= 3) {
                throw std::runtime_error("Session /connect failed (" + std::to_string(c.status) + "): " +
                                         (c.error.empty() ? c.body.substr(0, 200) : c.error));
            }
        } else if (state == "Provisioned") {
            status("Session ready");
            return;
        } else if (state == "Failed") {
            throw std::runtime_error(describe_session_failure(j, r.body));
        } else if (state == "WaitingForResources") {
            std::string detail = queue_detail(j);
            status(detail.empty() ? "Waiting for a cloud server" : "Waiting for a cloud server \xC2\xB7 " + detail);
        } else if (state == "Provisioning") {
            status("Provisioning your cloud session");
        }
        std::this_thread::sleep_for(i < 20 ? 250ms : 1s);
    }
    throw std::runtime_error("Session never reached Provisioned (timed out).");
}

void Stream::fetch_configuration() {
    Response r = session_api("GET", "/configuration");
    if (!r.ok()) {
        LOGW("stream", "Configuration unavailable (%ld); using 20 s keepalive", r.status);
        keepalive_s_ = 20;
        return;
    }
    json j = r.json_body();
    int ka = 20;
    if (j.is_object() && j.contains("keepAlivePulseInSeconds")) {
        const auto &v = j["keepAlivePulseInSeconds"];
        if (v.is_number()) ka = v.get<int>();
        else if (v.is_string()) {
            try {
                ka = std::stoi(v.get<std::string>());
            } catch (...) {
            }
        }
    }
    if (ka < 5) ka = 5;
    if (ka > 120) ka = 120;
    keepalive_s_ = ka;
    LOGI("stream", "Configuration: keepalive every %d s", ka);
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
    audio_->onFrame([this](rtc::binary data, rtc::FrameInfo info) {
        stats_.audio_packets++;
        sink_.audio_packet(data.data(), data.size(), info.timestamp);
    });

    std::string fps_hint = options_.max_fps > 0 ? ";max-fr=" + std::to_string(options_.max_fps) : "";
    rtc::Description::Video video("1", rtc::Description::Direction::RecvOnly);
    video.addH264Codec(99, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42001f" + fps_hint);
    video.addH264Codec(101, "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f" + fps_hint);
    // Offer RTX (RFC 4588) so the service can resend packets we NACK; it supports nack/pli/fir.
    video.addRtxCodec(100, 99, 90000);
    video.addRtxCodec(102, 101, 90000);
    video_ = pc_->addTrack(video);
    // Incoming RTP passes through the chain last-to-first: the RTCP session (receiver reports)
    // sees raw RTP, then loss recovery (NACK/RTX, in-order release), then the depacketizer
    // reassembles Annex B access units.
    RtpRecovery::Config rc;
    rc.rtx_to_media = {{100, 99}, {102, 101}};
    recovery_ = std::make_shared<RtpRecovery>(rc);
    recovery_->on_loss([this] {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            keyframe_wanted_ = true;
        }
        cv_.notify_all();
    });
    video_->setMediaHandler(std::make_shared<rtc::H264RtpDepacketizer>());
    video_->chainMediaHandler(recovery_);
    video_->chainMediaHandler(std::make_shared<rtc::RtcpReceivingSession>());
    video_->onFrame([this](rtc::binary data, rtc::FrameInfo info) {
        bool key = contains_idr(data.data(), data.size());
        if (stats_.video_frames++ == 0) LOGI("stream", "First video frame (%zu bytes, key=%d)", data.size(), key);
        stats_.video_bytes += data.size();
        if (key) stats_.keyframes++;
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
        send_text(message_, json{{"type", "Handshake"}, {"version", "messageV1"}, {"id", uuid4()},
                                 {"cv", "0"}}.dump());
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

    json sdp_body = {{"messageType", "offer"}, {"sdp", sdp}, {"requestId", "1"}, {"configuration", kSdpConfiguration}};
    Response post = session_api("POST", "/sdp", sdp_body);
    json answer;
    if (post.ok()) answer = parse_exchange_payload(post.json_body());
    if (answer == nullptr) answer = poll_exchange("/sdp", 30);
    if (answer.contains("status") && answer["status"] != "success")
        throw std::runtime_error("SDP rejected: " + answer.dump().substr(0, 300));
    std::string answer_sdp = answer.is_object() ? answer.value("sdp", "") : "";
    if (answer_sdp.empty()) throw std::runtime_error("SDP answer did not contain an sdp");
    LOGI("webrtc", "SDP answer received (%zu bytes)", answer_sdp.size());
    LOGD("webrtc", "Remote SDP:\n%s", answer_sdp.c_str());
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
        cands.push_back(json{{"candidate", cs}, {"sdpMid", mid}, {"sdpMLineIndex", midx},
                             {"usernameFragment", ufrag}}.dump());
    }
    LOGI("webrtc", "Sending %zu local ICE candidates", cands.size());
    Response ice_post = session_api("POST", "/ice", {{"candidates", cands}});
    LOGI("webrtc", "ICE exchange POST -> %ld", ice_post.status);
    json remote;
    if (ice_post.ok()) remote = parse_exchange_payload(ice_post.json_body());
    if (remote == nullptr) remote = poll_exchange("/ice", 30);
    if (remote != nullptr && remote.is_object() && remote.contains("candidates") && remote["candidates"].is_array())
        remote = remote["candidates"];
    size_t added = 0;
    if (remote != nullptr && remote.is_array()) {
        for (const auto &c : remote) {
            std::string cand, mid = "0";
            if (c.is_string()) {
                std::string s = c.get<std::string>();
                json parsed = json::parse(s, nullptr, false);
                if (parsed.is_object()) {
                    cand = parsed.value("candidate", "");
                    if (parsed.contains("sdpMid")) mid = parsed["sdpMid"].is_string() ? parsed["sdpMid"].get<std::string>()
                                                                                    : parsed["sdpMid"].dump();
                } else {
                    cand = s;
                }
            } else if (c.is_object()) {
                cand = c.value("candidate", "");
                if (c.contains("sdpMid"))
                    mid = c["sdpMid"].is_string() ? c["sdpMid"].get<std::string>() : c["sdpMid"].dump();
            }
            if (cand.empty() || cand.find("end-of-candidates") != std::string::npos) continue;
            if (cand.rfind("a=", 0) == 0) cand = cand.substr(2);
            LOGI("webrtc", "Remote ICE: %s", cand.c_str());
            remote_eps.push_back(candidate_endpoint(cand));
            if (home_mode_) {
                for (const auto &t : teredo_candidates(cand)) {
                    pc_->addRemoteCandidate(rtc::Candidate(t, mid));
                    added++;
                    remote_eps.push_back(candidate_endpoint(t));
                    LOGI("webrtc", "Expanded Teredo candidate -> %s", t.c_str());
                }
            }
            pc_->addRemoteCandidate(rtc::Candidate(cand, mid));
            added++;
        }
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
    json data = json::parse(msg, nullptr, false);
    if (!data.is_object()) return;
    std::string type = data.value("type", ""), target = data.value("target", "");
    LOGI("message", "%s %s", type.c_str(), target.c_str());
    if (type == "HandshakeAck") {
        after_handshake();
    } else if (type == "TransactionStart" && target.find("serverInitiatedDisconnect") != std::string::npos) {
        std::string content = data.contains("content") ? (data["content"].is_string() ? data["content"].get<std::string>()
                                                                                       : data["content"].dump())
                                                       : "";
        json reason = json::parse(content, nullptr, false);
        if (reason.is_object() && reason.value("reason", "").rfind("WarningFor", 0) == 0) {
            // Not a disconnect: a heads-up that it will kick us after secondsUntilKick without input.
            int secs = reason.value("secondsUntilKick", 120);
            LOGI("message", "Service warning: %s", content.c_str());
            idle_warned_at_ms_ = steady_ms();
            idle_kick_at_ms_ = steady_ms() + secs * 1000LL;
            send_text(message_, json{{"type", "TransactionComplete"}, {"content", "\"\""},
                                     {"id", data.value("id", "")}, {"cv", ""}}.dump());
            return;
        }
        LOGW("message", "Cloud session disconnect: %s", content.c_str());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            end_detail_ = content;
        }
        send_text(message_, json{{"type", "TransactionComplete"}, {"content", "\"\""},
                                 {"id", data.value("id", "")}, {"cv", ""}}.dump());
        end(EndReason::ConsoleDisconnected);
    } else if (type == "TransactionStart" && target.find("ShowMessageDialog") != std::string::npos) {
        send_text(message_, json{{"type", "TransactionComplete"}, {"content", "{\"Result\":0}"},
                                 {"id", data.value("id", "")}, {"cv", ""}}.dump());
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

void Stream::set_gamepads(const PadState pads[4], uint8_t mask) {
    uint8_t old = 0;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(pad_mutex_);
        old = pads_mask_;
        if (old != mask) changed = true;
        for (int i = 0; i < 4; i++) {
            if (mask & (1u << i)) {
                if (!(old & (1u << i)) || !pad_equal(pads_[i], pads[i])) changed = true;
                pads_[i] = pads[i];
                const PadState &p = pads[i];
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

void Stream::set_gamepad(const PadState &pad) {
    PadState arr[4] = {pad, {}, {}, {}};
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
    PadState pads[4];
    uint8_t mask = 0;
    {
        std::lock_guard<std::mutex> lock(pad_mutex_);
        mask = pads_mask_;
        if (mask) {
            for (int i = 0; i < 4; i++)
                if (mask & (1u << i)) pads[i] = pads_[i];
        } else {
            mask = 1;
            pads[0] = pad_from_buttons(remote_buttons_);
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
            uint32_t v[7] = {f.rtp_ts, f.arrival_ms, f.arrival_ms, now, now, now, now};
            memcpy(b.data() + off, v, sizeof v);
            off += sizeof v;
        }
    }
    b[off++] = std::byte{static_cast<unsigned char>(count)};
    uint32_t one = 1;
    for (int i = 0; i < 4; i++) {
        if (!(mask & (1u << i))) continue;
        const PadState &pad = pads[i];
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
                    send_text(control_, json{{"message", "gamepadChanged"}, {"gamepadIndex", i}, {"wasAdded", false}}.dump());
                if (add & (1u << i))
                    send_text(control_, json{{"message", "gamepadChanged"}, {"gamepadIndex", i}, {"wasAdded", true}}.dump());
            }
        }
        if (handshake_done_ && input_ && input_->isOpen()) send_input_report();
    }
}

// REMB to the service: the receiver's estimate of the bandwidth available, which the encoder keeps under.
void Stream::send_bitrate_cap() {
    unsigned kbps = bitrate_cap_kbps_.load();
    if (kbps && video_ && video_->isOpen()) video_->requestBitrate(kbps * 1000);
}

void Stream::after_handshake() {
    LOGI("stream", "Handshake acknowledged; authorising control channel (os %s, %dx%d, max %d fps, cap %u kbit/s)",
         options_.os_name.c_str(), options_.width, options_.height, options_.max_fps, options_.max_kbps);
    send_bitrate_cap();
    send_text(control_, json{{"message", "authorizationRequest"},
                             {"accessKey", "4BDB3609-C1F1-4195-9B37-FEFF45DA8B8E"}}.dump());
    {
        uint8_t mask = 0;
        {
            std::lock_guard<std::mutex> lock(pad_mutex_);
            mask = pads_mask_ ? pads_mask_ : 1;
        }
        for (int i = 0; i < 4; i++)
            if (mask & (1u << i))
                send_text(control_, json{{"message", "gamepadChanged"}, {"gamepadIndex", i}, {"wasAdded", true}}.dump());
        pending_add_ = 0;
        pending_remove_ = 0;
    }

    // Input channel ClientMetadata (report type 8): header + u8 maxTouchpoints.
    rtc::binary meta = input_header(8, 15);
    meta[14] = std::byte{1};
    if (input_->isOpen()) input_->send(meta);

    send_text(message_, message_envelope("/streaming/systemUi/configuration",
                                         {{"version", {0, 2, 0}}, {"systemUis", json::array()}}));
    send_text(message_, message_envelope("/streaming/properties/clientappinstallidchanged",
                                         {{"clientAppInstallId", uuid4()}}));
    send_text(message_, message_envelope("/streaming/characteristics/orientationchanged", {{"orientation", 0}}));
    send_text(message_, message_envelope("/streaming/characteristics/touchinputenabledchanged",
                                         {{"touchInputEnabled", false}}));
    send_text(message_, message_envelope("/streaming/characteristics/clientdevicecapabilities", json::object()));
    send_text(message_, message_envelope("/streaming/characteristics/dimensionschanged",
                                         {{"horizontal", options_.width}, {"vertical", options_.height},
                                          {"preferredWidth", options_.width}, {"preferredHeight", options_.height},
                                          {"safeAreaLeft", 0}, {"safeAreaTop", 0}, {"safeAreaRight", options_.width},
                                          {"safeAreaBottom", options_.height},
                                          {"supportsCustomResolution", true}}));
    handshake_done_ = true;
    request_keyframe();
}

void Stream::request_keyframe() {
    if (handshake_done_)
        send_text(control_, json{{"message", "videoKeyframeRequested"}, {"ifrRequested", true}}.dump());
    if (video_) video_->requestKeyframe();
}

// Keyframe request every 5 s, REMB every 5 s, and session keepalive every keepalive_s_ (default 20 s).
void Stream::background_loop() {
    auto last_keepalive = std::chrono::steady_clock::now();
    auto last_keyframe = std::chrono::steady_clock::now();
    auto last_bitrate = std::chrono::steady_clock::now();
    uint64_t last_video_bytes = stats_.video_bytes.load();
    uint64_t last_rtp_packets = recovery_ ? recovery_->stats().packets.load() : 0;
    uint64_t last_rtp_missing = recovery_ ? recovery_->stats().missing.load() : 0;
    int clean_intervals = 0;
    while (running_ && !ended_) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait_for(lock, 1s, [this] { return !running_ || ended_.load() || keyframe_wanted_.load(); });
        }
        if (!running_ || ended_) break;
        auto now = std::chrono::steady_clock::now();
        if (keyframe_wanted_.exchange(false)) {
            request_keyframe();
            last_keyframe = now;
            continue;
        }
        if (handshake_done_ && now - last_keyframe > 5s) {
            send_text(control_, json{{"message", "videoKeyframeRequested"}, {"ifrRequested", true}}.dump());
            last_keyframe = now;
        }
        if (now - last_bitrate > 5s) {
            double dt = std::chrono::duration<double>(now - last_bitrate).count();
            if (recovery_) {
                const auto &rs = recovery_->stats();
                uint64_t packets = rs.packets.load(), missing = rs.missing.load();
                uint64_t bytes = stats_.video_bytes.load();
                uint64_t d_packets = packets - last_rtp_packets, d_missing = missing - last_rtp_missing;
                uint64_t d_bytes = bytes - last_video_bytes;
                last_rtp_packets = packets;
                last_rtp_missing = missing;
                last_video_bytes = bytes;
                unsigned cap = bitrate_cap_kbps_.load();
                unsigned user_cap = options_.max_kbps;
                unsigned ceiling = user_cap ? user_cap : 15000;
                bool lossy = d_missing >= 4 && (d_packets == 0 || d_missing * 100 >= d_packets * 2);
                if (lossy) {
                    unsigned measured = dt > 0 ? static_cast<unsigned>(d_bytes * 8.0 / dt / 1000.0) : 0;
                    unsigned target = cap ? cap * 3 / 4 : (measured ? measured * 3 / 4 : 6000);
                    if (target < 2500) target = 2500;
                    if (user_cap && target > user_cap) target = user_cap;
                    if (!cap || target < cap) {
                        if (target != cap) {
                            bitrate_cap_kbps_ = target;
                            LOGI("stream", "Adaptive bitrate: %llu missing / %llu RTP packets -> cap %u kbit/s",
                                 (unsigned long long) d_missing, (unsigned long long) d_packets, target);
                        }
                    }
                    clean_intervals = 0;
                } else if (cap > 0 && cap < ceiling) {
                    if (++clean_intervals >= 3) {
                        unsigned target = std::min(ceiling, cap + std::max(500u, cap / 10));
                        if (target != cap) {
                            bitrate_cap_kbps_ = target;
                            LOGI("stream", "Adaptive bitrate: clean link -> cap %u kbit/s", target);
                        }
                        clean_intervals = 0;
                    }
                } else {
                    clean_intervals = 0;
                }
            }
            send_bitrate_cap();
            last_bitrate = now;
        }
        if (now - last_keepalive > std::chrono::seconds(keepalive_s_.load())) {
            Response r = session_api("POST", "/keepalive", json::object());
            LOGI("stream", "Keepalive -> %ld", r.status);
            last_keepalive = now;
            if (!home_mode_ && (r.status == 404 || r.body.find("SessionNotActive") != std::string::npos ||
                                r.body.find("SessionNotFound") != std::string::npos)) {
                LOGW("stream", "Keepalive reports session ended (%ld)", r.status);
                end(EndReason::ConnectionLost);
                break;
            }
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
    if (!running_.exchange(false)) return;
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
        Response r = session_api("DELETE", "");
        LOGI("stream", "%s session deleted -> %ld", home_mode_ ? "Remote Play" : "Cloud", r.status);
        session_path_.clear();
    }
}

}  // namespace xs
