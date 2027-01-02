#include "stream.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "xbox_protocol.hpp"
#include "audio_rtp_handoff.hpp"
#include "rtcp_feedback_handler.hpp"
#include "rtp_recovery.hpp"
#include "sdp_video_offer.hpp"
#include "stream_clock.hpp"
#include "application/controller_input.hpp"
#include "ports/log_port.hpp"

namespace xs {

using stream_detail::steady_ms;
using namespace std::chrono_literals;

namespace {

std::string ice_candidate_key(const std::string &candidate, const std::string &mid) {
    return mid + "|" + candidate;
}

bool candidate_is_ipv6(const std::string &candidate) {
    std::istringstream iss(candidate);
    std::string fields[5];
    for (auto &f : fields)
        if (!(iss >> f)) return false;
    return fields[4].find(':') != std::string::npos;
}

}  // namespace

void Stream::record_delivered_resolution(uint32_t width, uint32_t height, const char *source) {
    if (width == 0 || height == 0 || width > 16384 || height > 16384) return;
    const uint64_t packed = (static_cast<uint64_t>(width) << 32) | height;
    const uint64_t previous = delivered_resolution_.exchange(packed, std::memory_order_relaxed);
    if (previous == packed) return;
    LOGI("video", "Delivered video resolution %ux%u (requested %dx%d, source=%s)", width, height, options_.width,
         options_.height, source ? source : "unknown");
    if (options_.modern_web_profile &&
        (width != static_cast<uint32_t>(options_.width) || height != static_cast<uint32_t>(options_.height))) {
        LOGW("video", "Requested 1440p was not delivered (%ux%u); continuing with service-selected resolution", width,
             height);
    }
}

void Stream::fallback_to_1080p() {
    options_.modern_web_profile = false;
    const auto *sink_port = dynamic_cast<const ports::MediaSinkPort *>(&sink_);
    const bool sink_supports_1440p = !sink_port || sink_port->supports_video_resolution(2560, 1440);
    if (!home_mode_ && !sink_supports_1440p) {
        options_.resolution_alias = "1080";
    } else {
        options_.resolution_alias.clear();
    }
    options_.os_name = "windows";
    options_.width = 1920;
    options_.height = 1080;
    const unsigned fallback_ceiling = application::resolve_bitrate_ceiling_kbps(
        options_.adaptive_bitrate_mode, options_.max_kbps, options_.width, options_.height, false);
    {
        std::lock_guard<std::mutex> pause_lock(pause_mutex_);
        bitrate_controller_.set_ceiling_kbps(fallback_ceiling);
        bitrate_cap_kbps_.store(bitrate_controller_.target_kbps());
        cap_reason_.store(options_.max_kbps ? CapReason::User : CapReason::Auto);
    }
    if (options_.on_resolution_changed) {
        try {
            options_.on_resolution_changed(options_.width, options_.height);
        } catch (...) {
        }
    }
    LOGW("stream", "Falling back to the 1080p profile (%dx%d)", options_.width, options_.height);
}

void Stream::post_late_ice_candidates(int64_t now_ms) {
    std::vector<std::string> candidates_json;
    std::vector<std::string> new_keys;
    std::string ufrag;
    {
        std::lock_guard<std::mutex> lock(ice_mutex_);
        if (!ice_trickle_enabled_ || !ice_late_pending_.load(std::memory_order_relaxed)) return;
        if (ice_retry_after_ms_ != 0 && now_ms < ice_retry_after_ms_) return;
        ufrag = ice_ufrag_;
        for (const LocalIce &local : local_ice_) {
            const std::string key = ice_candidate_key(local.candidate, local.mid);
            if (std::find(posted_ice_keys_.begin(), posted_ice_keys_.end(), key) != posted_ice_keys_.end()) continue;
            int midx = 0;
            try {
                midx = std::stoi(local.mid);
            } catch (...) {
            }
            candidates_json.push_back(make_local_candidate_json(local.candidate, local.mid, midx, ufrag));
            new_keys.push_back(key);
        }
        if (candidates_json.empty()) {
            ice_late_pending_.store(false, std::memory_order_relaxed);
            ice_late_attempts_ = 0;
            return;
        }
    }
    Response r = session_api("POST", endpoints::kIce, make_ice_candidates_body(candidates_json));
    std::lock_guard<std::mutex> lock(ice_mutex_);
    if (r.ok()) {
        for (const std::string &key : new_keys) {
            if (std::find(posted_ice_keys_.begin(), posted_ice_keys_.end(), key) == posted_ice_keys_.end())
                posted_ice_keys_.push_back(key);
        }
        bool still_pending = false;
        for (const LocalIce &local : local_ice_) {
            const std::string key = ice_candidate_key(local.candidate, local.mid);
            if (std::find(posted_ice_keys_.begin(), posted_ice_keys_.end(), key) == posted_ice_keys_.end()) {
                still_pending = true;
                break;
            }
        }
        ice_late_pending_.store(still_pending, std::memory_order_release);
        ice_late_attempts_ = 0;
        ice_retry_after_ms_ = 0;
        LOGI("webrtc", "Posted %zu late local ICE candidate(s)%s", candidates_json.size(),
             still_pending ? "; more pending" : "");
    } else {
        ++ice_late_attempts_;
        if (ice_late_attempts_ >= 3) {
            ice_late_pending_.store(false, std::memory_order_relaxed);
            LOGW("webrtc", "Late ICE candidate update failed (HTTP %ld); giving up after %d attempts", r.status,
                 ice_late_attempts_);
        } else {
            ice_retry_after_ms_ = now_ms + 1000;
            LOGW("webrtc", "Late ICE candidate update failed (HTTP %ld); retrying", r.status);
        }
    }
}

GssvCloudHeaders Stream::gssv_headers(bool play_request) {
    if (!home_mode_) {
        const ports::CloudCredential credential = auth_.cloud_credential();
        return make_gssv_cloud_api_headers(credential.token, options_.os_name, options_.width,
                                           options_.height, options_.modern_web_profile, play_request,
                                           credential.prefer_system_tls);
    }
    const std::string token = auth_.xhome_credential().token;
    GssvCloudHeaders out;
    out.headers = make_api_headers(token, options_.os_name, options_.width, options_.height,
                                   options_.modern_web_profile);
    out.native_headers = out.headers;
    return out;
}

http::RequestOptions Stream::http_options(bool abort_on_stop) const {
    http::RequestOptions options;
    options.timeout_ms = 30000;
    options.connect_timeout_ms = 5000;
    options.cancelled = [this, abort_on_stop] {
        if (cancelled_.load(std::memory_order_relaxed)) return true;
        return abort_on_stop && (!running_.load(std::memory_order_relaxed) || ended_.load(std::memory_order_relaxed));
    };
    return options;
}

Response Stream::api(const std::string &method, const std::string &path, const json &body,
                     const Headers &extra) {
    const bool play = !home_mode_ && path == endpoints::kCloudPlay;
    GssvCloudHeaders gh = gssv_headers(play);
    Headers h = std::move(gh.headers);
    for (const auto &kv : extra) h[kv.first] = kv.second;
    std::string rel = path;
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
    std::string url = base_ + "/" + rel;
    Response r;
    auto options = http_options(false);
    gh.apply(options);
    if (method == "POST") r = http::post_json(url, body.is_null() ? json::object() : body, h, options);
    else r = http::request(method, url, h, {}, options);
    LOGD("api", "%s %s -> %ld %s", method.c_str(), path.c_str(), r.status, r.body.substr(0, 200).c_str());
    return r;
}

Response Stream::session_api(const std::string &method, const std::string &suffix, const json &body,
                             const Headers &extra) {
    GssvCloudHeaders gh = gssv_headers(false);
    Headers h = std::move(gh.headers);
    for (const auto &kv : extra) h[kv.first] = kv.second;
    std::string url = resolve_session_url(base_, session_path_, transfer_uri_, suffix);
    Response r;
    auto options = http_options(running_.load(std::memory_order_relaxed));
    gh.apply(options);
    if (method == "POST") r = http::post_json(url, body.is_null() ? json::object() : body, h, options);
    else r = http::request(method, url, h, {}, options);
    LOGD("api", "%s <session>%s -> %ld %s", method.c_str(), suffix.c_str(), r.status, r.body.substr(0, 200).c_str());
    return r;
}

void Stream::wait_cancelable(std::chrono::milliseconds d) {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait_for(lock, d, [this] { return cancelled_.load(); });
    check_cancel();
}

json Stream::poll_exchange(const std::string &suffix, int timeout_s) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_s);
    while (std::chrono::steady_clock::now() < deadline) {
        check_cancel();
        Response r = session_api("GET", suffix);
        check_cancel();
        if (r.status == 200 && !r.body.empty()) {
            json payload = parse_exchange_payload(r.json_body());
            if (payload != nullptr) return payload;
        }
        wait_cancelable(150ms);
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
    json body = make_console_play_body(server_id, options_.os_name, options_.locale, options_.tz_offset_minutes,
                                       options_.modern_web_profile);
    LOGI("stream", "Remote Play /play request (%s, %dx%d, max %d fps)", options_.os_name.c_str(), options_.width,
         options_.height, options_.max_fps);
    Response r = api("POST", endpoints::kConsolePlay, body);
    LOGI("stream", "Remote Play /play -> %ld", r.status);
    check_cancel();
    if (!r.ok() && options_.modern_web_profile && r.status >= 400 && r.status < 500) {
        LOGW("stream", "Remote Play rejected 1440p profile (HTTP %ld); retrying with 1080p", r.status);
        fallback_to_1080p();
        body = make_console_play_body(server_id, options_.os_name, options_.locale, options_.tz_offset_minutes,
                                      options_.modern_web_profile);
        r = api("POST", endpoints::kConsolePlay, body);
        LOGI("stream", "Remote Play /play fallback -> %ld", r.status);
        check_cancel();
    }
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
    input_transport_ = std::make_unique<InputTransport>(
        input_config_, [this](InputChannel channel, const uint8_t *data, size_t size) {
            return send_input_bytes(channel, data, size);
        });
    input_thread_ = std::thread([this] { input_loop(); });
    keepalive_thread_ = std::thread([this] { keepalive_loop(); });
}

void Stream::start(const std::string &title_id) {
    check_cancel();
    home_mode_ = false;
    const ports::CloudCredential credential = auth_.cloud_credential();
    base_ = trim_trailing_slashes(credential.base_uri);
    status("Starting cloud session");
    json body = make_play_body(title_id, options_.os_name, options_.locale, options_.tz_offset_minutes,
                               options_.modern_web_profile, credential.prefer_system_tls);
    Response r = api("POST", endpoints::kCloudPlay, body);
    check_cancel();
    if (!r.ok()) {
        const json err_body = r.json_body();
        const std::string raw = r.error.empty() ? r.body : r.error;
        if (should_retry_cloud_play_1080p(options_.modern_web_profile, r.status, err_body, raw)) {
            LOGW("stream", "Cloud /play rejected 1440p profile (HTTP %ld); retrying with 1080p", r.status);
            fallback_to_1080p();
            body = make_play_body(title_id, options_.os_name, options_.locale, options_.tz_offset_minutes,
                                  options_.modern_web_profile, credential.prefer_system_tls);
            r = api("POST", endpoints::kCloudPlay, body);
            check_cancel();
        }
    }
    if (!r.ok()) {
        const std::string raw = r.error.empty() ? r.body : r.error;
        throw std::runtime_error(describe_cloud_failure(r.status, r.json_body(), raw));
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
    input_transport_ = std::make_unique<InputTransport>(
        input_config_, [this](InputChannel channel, const uint8_t *data, size_t size) {
            return send_input_bytes(channel, data, size);
        });
    input_thread_ = std::thread([this] { input_loop(); });
    keepalive_thread_ = std::thread([this] { keepalive_loop(); });
}

void Stream::wait_provisioned() {
    bool connected = false;
    int connect_failures = 0;
    SessionPhase last_phase = SessionPhase::Unknown;
    for (int i = 0; i < 300; i++) {
        check_cancel();
        Response r = session_api("GET", endpoints::kState);
        check_cancel();
        if (r.status == 404) throw std::runtime_error("The session expired (404).");
        if (r.status >= 400 && r.status != 429) {
            throw std::runtime_error("Session state failed (" + std::to_string(r.status) + "): " +
                                     (r.error.empty() ? r.body.substr(0, 200) : r.error));
        }
        SessionStatus status = parse_session_status(r.json_body(), r.body);
        if (status.remaining_playtime_seconds > 0)
            remaining_playtime_seconds_.store(status.remaining_playtime_seconds, std::memory_order_release);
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
            check_cancel();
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
            this->status(status.queue_detail.empty() ? "Provisioning your cloud session"
                                                     : "Provisioning your cloud session \xC2\xB7 " + status.queue_detail);
        }
        wait_cancelable(i < 20 ? 250ms : 1s);
    }
    throw std::runtime_error("Session never became ready (timed out).");
}

void Stream::fetch_configuration() {
    Response r = session_api("GET", endpoints::kConfiguration);
    check_cancel();
    if (!r.ok()) {
        LOGW("stream", "Configuration unavailable (%ld); using 20 s keepalive", r.status);
        keepalive_s_ = 20;
        return;
    }
    const json body = r.json_body();
    keepalive_s_ = parse_keepalive_seconds(body, 20);
    input_offer_ = parse_input_offer_config(body);
    const bool server_v2 = input_offer_.use_unreliable;
    input_offer_ = resolve_input_offer(input_offer_, options_.allow_modern_input);
    if (home_mode_) {
        console_candidates_ = console_server_candidates(body);
        if (!console_candidates_.empty())
            LOGI("webrtc", "Remote Play configuration listed %zu console server candidate(s)",
                 console_candidates_.size());
    }
    LOGI("stream", "Configuration: keepalive every %d s, server input %s v%d; offering %s%s",
         keepalive_s_.load(), server_v2 ? "V2" : "legacy", input_offer_.max_version,
         input_offer_.use_unreliable ? "V2 unreliable input" : "ordered input",
         server_v2 && !options_.allow_modern_input ? " (legacy: Local co-op enabled)" : "");
}

void Stream::update_selected_candidate_pair(const std::shared_ptr<rtc::PeerConnection> &pc) {
    if (!pc) return;
    rtc::Candidate local, remote;
    try {
        if (!pc->getSelectedCandidatePair(&local, &remote)) return;
    } catch (...) {
        return;
    }
    const SelectedCandidatePairInfo pair =
        classify_selected_candidate_pair(local.candidate(), remote.candidate());
    if (!pair.valid) return;
    is_direct_lan_.store(pair.direct_lan, std::memory_order_release);
    path_type_.store(pair.path_type, std::memory_order_release);
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(ice_mutex_);
        if (selected_pair_summary_ != pair.summary) {
            selected_pair_summary_ = pair.summary;
            changed = true;
        }
    }
    if (changed) LOGI("webrtc", "ICE selected pair: %s", pair.summary.c_str());
}

void Stream::setup_peer() {
    audio_depacketizer_ = std::make_shared<rtc::OpusRtpDepacketizer>();
    start_media_worker();
    is_direct_lan_.store(false, std::memory_order_release);
    path_type_.store(StreamPathType::Unknown, std::memory_order_release);
    rtt_ms_.store(-1, std::memory_order_release);
    rtt_from_ice_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(ice_mutex_);
        selected_pair_summary_.clear();
    }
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
    pc_->onLocalCandidate([this](rtc::Candidate candidate) {
        std::string cs = candidate.candidate();
        if (cs.empty()) return;
        std::string mid = candidate.mid();
        if (mid.empty()) mid = "0";
        bool notify = false;
        bool first_candidate = false;
        {
            std::lock_guard<std::mutex> lock(ice_mutex_);
            if (local_ice_.size() >= 64) return;
            bool duplicate = false;
            for (const LocalIce &c : local_ice_) {
                if (c.candidate == cs && c.mid == mid) {
                    duplicate = true;
                    break;
                }
            }
            if (!duplicate) local_ice_.push_back({std::move(cs), std::move(mid)});
            if (!duplicate)
                first_candidate = !ice_candidate_seen_.exchange(true, std::memory_order_acq_rel);
            if (ice_trickle_enabled_) {
                ice_late_pending_.store(true, std::memory_order_release);
                notify = true;
            }
        }
        if (first_candidate) {
            // Pair with negotiate()'s mutex_ predicate so the first-candidate wakeup is not lost.
            { std::lock_guard<std::mutex> lock(mutex_); }
            cv_.notify_all();
        }
        if (notify) cv_.notify_all();
    });

    std::weak_ptr<rtc::PeerConnection> weak_pc = pc_;
    pc_->onIceStateChange([this, weak_pc](rtc::PeerConnection::IceState s) {
        if (s == rtc::PeerConnection::IceState::Connected ||
            s == rtc::PeerConnection::IceState::Completed) {
            update_selected_candidate_pair(weak_pc.lock());
        }
    });

    pc_->onStateChange([this, weak_pc](rtc::PeerConnection::State s) {
        const char *name = s == rtc::PeerConnection::State::New         ? "New"
                           : s == rtc::PeerConnection::State::Connecting ? "Connecting"
                           : s == rtc::PeerConnection::State::Connected  ? "Connected"
                           : s == rtc::PeerConnection::State::Disconnected ? "Disconnected"
                           : s == rtc::PeerConnection::State::Failed     ? "Failed"
                           : s == rtc::PeerConnection::State::Closed     ? "Closed"
                                                                         : "Other";
        LOGI("webrtc", "Peer connection: %s", name);
        if (s == rtc::PeerConnection::State::Connected) update_selected_candidate_pair(weak_pc.lock());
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
    RtcpFeedbackHandler::Config audio_rtcp_config;
    audio_rtcp_config.clock_rate_hz = 48000;
    audio_rtcp_config.enable_video_feedback = false;
    auto audio_rtcp = std::make_shared<RtcpFeedbackHandler>(std::move(audio_rtcp_config));
    audio_handoff_ = std::make_shared<AudioRtpHandoff>(
        pause_control_, std::move(audio_rtcp),
        [this](AudioIncomingPacket packet) { enqueue_audio_rtp(std::move(packet)); });
    audio_->setMediaHandler(audio_handoff_);

    rtc::Description::Video video("1", rtc::Description::Direction::RecvOnly);
    const auto *sink_port = dynamic_cast<const ports::MediaSinkPort *>(&sink_);
    const bool sink_supports_1440p = !sink_port || sink_port->supports_video_resolution(2560, 1440);
    const std::vector<SdpVideoOffer> offers = build_sdp_video_h264_offers(
        capable_1080p60_, options_.h264_profile, options_.max_fps, options_.width, options_.height,
        sink_supports_1440p, !home_mode_);
    for (const auto &o : offers) {
        video.addH264Codec(o.pt, o.fmtp);
    }
    // Offer all RTX (RFC 4588) payloads after the H264 codecs so the m=video payload order matches
    // the historical offer (all H264, then all RTX); the service can resend packets we NACK.
    for (const auto &o : offers) {
        video.addRtxCodec(o.rtx, o.pt, 90000);
    }
    video_ = pc_->addTrack(video);
    // Incoming RTP/RTCP passes through the chain last-to-first: the paused gate drops packets
    // while backgrounded, loss recovery owns RTX unwrapping, NACK/PLI and in-order release,
    // the RTCP session sees ordered primary packets for RR/REMB, then the depacketizer
    // reassembles Annex B access units. Recovery sends the single rate-limited PLI on loss;
    // the Stream keyframe path is reserved for app/resume/startup requests.
    RtpRecovery::Config rc;
    for (const auto &o : offers) {
        rc.rtx_to_media[static_cast<uint8_t>(o.rtx)] = static_cast<uint8_t>(o.pt);
    }
    rc.max_queue_packets = capable_1080p60_ ? 1024 : 512;
    const AdaptiveBitrateMode abr_mode = options_.adaptive_bitrate_mode;
    const int max_nacks = rc.max_nacks;
    rc.timing_policy = [abr_mode, max_nacks](int rtt_ms, int observed_gap_ms) {
        return application::recovery_timing_for_mode(abr_mode, rtt_ms, observed_gap_ms, max_nacks);
    };
    auto recovery = std::make_shared<RtpRecovery>(rc);
    recovery->set_metrics_enabled(true, steady_ms());
    if (pause_control_.paused()) recovery->set_paused(true, steady_ms());
    recovery->on_watchdog_needed([this] {
        {
            std::lock_guard<std::mutex> wake_lock(mutex_);
            recovery_wake_pending_.store(true, std::memory_order_release);
        }
        cv_.notify_all();
    });
    RtpReceivePipeline::Config pipeline_config;
    pipeline_config.recovery = recovery;
    RtcpFeedbackHandler::Config video_rtcp_config;
    video_rtcp_config.clock_rate_hz = 90000;
    video_rtcp_config.enable_video_feedback = true;
    pipeline_config.rtcp = std::make_shared<RtcpFeedbackHandler>(std::move(video_rtcp_config));
    pipeline_config.depacketizer = std::make_shared<rtc::H264RtpDepacketizer>();
    pipeline_config.make_depacketizer = [] { return std::make_shared<rtc::H264RtpDepacketizer>(); };
    pipeline_config.max_queued_packets = capable_1080p60_ ? 1024 : 512;
    pipeline_config.max_queued_bytes = 2u * 1024u * 1024u;
    pipeline_config.max_batch_packets = 64;
    pipeline_config.start_paused = pause_control_.paused();
    pipeline_config.on_frame = [this](rtc::binary data, rtc::FrameInfo info) {
        (void)enqueue_video_frame(std::move(data), info.timestamp);
    };
    // Incoming RTP/RTCP is only bounded-enqueued on the libdatachannel receive thread; recovery,
    // RTCP RR/REMB and H.264 reassembly run on the pipeline worker in the original chain order.
    auto video_pipeline = std::make_shared<RtpReceivePipeline>(std::move(pipeline_config));
    {
        std::lock_guard<std::mutex> lock(recovery_mutex_);
        recovery_ = recovery;
        video_pipeline_ = video_pipeline;
    }
    video_->setMediaHandler(video_pipeline);

    auto make_channel = [this](const char *label, const char *protocol, bool unreliable = false) {
        rtc::DataChannelInit init;
        init.protocol = protocol;
        if (unreliable) {
            init.reliability.unordered = true;
            init.reliability.maxRetransmits = 0;
        }
        auto dc = pc_->createDataChannel(label, init);
        std::string name = label;
        dc->onMessage([this, name](rtc::message_variant m) {
            if (name == "message") {
                if (auto s = std::get_if<std::string>(&m)) on_message_channel(*s);
                else if (auto b = std::get_if<rtc::binary>(&m))
                    on_message_channel(std::string(reinterpret_cast<const char *>(b->data()), b->size()));
            } else if (name == "input" || name == "unreliableinput" || name == "reliableinput") {
                if (auto b = std::get_if<rtc::binary>(&m))
                    on_input_channel(reinterpret_cast<const uint8_t *>(b->data()), b->size(), name.c_str());
                else if (auto s = std::get_if<std::string>(&m))
                    on_input_channel(reinterpret_cast<const uint8_t *>(s->data()), s->size(), name.c_str());
            } else if (auto s = std::get_if<std::string>(&m)) {
                LOGI(name.c_str(), "%s", s->substr(0, 200).c_str());
            } else if (auto b = std::get_if<rtc::binary>(&m)) {
                LOGD(name.c_str(), "%zu bytes", b->size());
            }
        });
        return dc;
    };
    // Match the xbox.com channel creation order so SCTP stream IDs line up with the web
    // input model (unreliable 0, reliable 2, legacy input 4, chat 6, control 8, message 10).
    unreliable_input_ = make_channel("unreliableinput", "2.0", true);
    reliable_input_ = make_channel("reliableinput", "2.0");
    input_ = make_channel("input", "1.0");
    chat_ = make_channel("chat", "chatV1");
    control_ = make_channel("control", "controlV1");
    message_ = make_channel("message", "messageV1");

    auto bind_input_channel = [this](const std::shared_ptr<rtc::DataChannel> &dc, std::atomic<bool> &open,
                                     const char *label) {
        if (!dc) return;
        dc->setBufferedAmountLowThreshold(0);
        dc->onBufferedAmountLow([this] { wake_input(); });
        std::atomic<bool> *flag = &open;
        dc->onOpen([this, flag, label] {
            flag->store(true, std::memory_order_release);
            LOGD("input", "%s channel open", label);
            wake_input();
        });
        dc->onClosed([this, flag, label] {
            flag->store(false, std::memory_order_release);
            LOGD("input", "%s channel closed", label);
            wake_input();
        });
        dc->onError([this, flag, label](std::string error) {
            flag->store(false, std::memory_order_release);
            LOGW("input", "%s channel error: %s", label, error.c_str());
            wake_input();
        });
    };
    bind_input_channel(control_, control_channel_open_, "control");
    bind_input_channel(input_, input_channel_open_, "input");
    bind_input_channel(unreliable_input_, unreliable_channel_open_, "unreliableinput");
    bind_input_channel(reliable_input_, reliable_channel_open_, "reliableinput");
    message_->onOpen([this] {
        LOGI("stream", "Message channel open, sending handshake");
        send_text(message_, make_handshake_message());
    });
}

void Stream::negotiate() {
    pc_->setLocalDescription(rtc::Description::Type::Offer);
    bool gathering_complete = false;
    {
        std::unique_lock<std::mutex> lock(mutex_);
        const bool candidate_seen = cv_.wait_for(lock, 6s, [this] {
            return gathering_done_ || cancelled_.load() || ice_candidate_seen_.load(std::memory_order_acquire);
        });
        if (candidate_seen && !gathering_done_ && !cancelled_.load())
            cv_.wait_for(lock, 2s, [this] { return gathering_done_ || cancelled_.load(); });
        gathering_complete = gathering_done_;
        if (!gathering_complete && !cancelled_.load())
            LOGW("webrtc", "ICE gathering incomplete; continuing with partial candidates and trickle");
    }
    check_cancel();
    auto local = pc_->localDescription();
    if (!local) throw std::runtime_error("No local description");
    std::string sdp = std::string(*local);
    LOGD("webrtc", "Local SDP:\n%s", sdp.c_str());
    // Only an explicit user cap goes into the offer's b=AS; Auto adaptive caps stay REMB-only.
    std::string offer_sdp = patch_sdp_video_bitrate(sdp, options_.max_kbps);
    if (!home_mode_) {
        const auto *sink_port = dynamic_cast<const ports::MediaSinkPort *>(&sink_);
        const bool sink_supports_1440p = !sink_port || sink_port->supports_video_resolution(2560, 1440);
        if (!sink_supports_1440p) {
            offer_sdp = patch_sdp_video_imageattr(offer_sdp, std::min(options_.width, 1920),
                                                  std::min(options_.height, 1080));
        }
    }

    Response post = session_api("POST", endpoints::kSdp, make_sdp_offer_body(offer_sdp, input_offer_));
    check_cancel();
    json answer;
    if (post.ok()) answer = parse_exchange_payload(post.json_body());
    if (answer == nullptr) answer = poll_exchange(endpoints::kSdp, 30);
    SdpAnswer parsed_answer = parse_sdp_answer(answer);
    if (!parsed_answer.ok) throw std::runtime_error("SDP rejected: " + answer.dump().substr(0, 300));
    std::string answer_sdp = parsed_answer.sdp;
    if (answer_sdp.empty()) throw std::runtime_error("SDP answer did not contain an sdp");
    const auto selected_input = select_input_mode(parsed_answer.input_version,
                                                  parsed_answer.unreliable_input_version,
                                                  parsed_answer.reliable_input_version,
                                                  input_offer_.use_unreliable);
    input_config_.modern = selected_input.modern;
    input_config_.version = selected_input.version;
    input_config_.reliable_version = selected_input.reliable_version;
    input_config_.aggregate_pads = selected_input.modern;
    modern_input_selected_.store(selected_input.modern, std::memory_order_release);
    const char *input_mode = input_config_.modern ? "modern V2" : "legacy";
    const char *aggregation =
        input_config_.modern && input_config_.aggregate_pads ? "shared_slot0 (all controllers folded to wire slot 0)"
                                                              : "per_controller_slots";
    const bool requested_local_coop = !options_.allow_modern_input;
    const bool effective_local_coop = application::effective_local_coop(input_config_.modern);
    const char *fallback_reason =
        application::input_coop_fallback_reason(requested_local_coop, input_config_.modern);
    LOGI("webrtc",
         "Input negotiation: input=%d unreliable=%d reliable=%d -> %s v%d%s; aggregation=%s; "
         "requested_local_coop=%s; effective_local_coop=%s; fallback_reason=%s",
         parsed_answer.input_version, parsed_answer.unreliable_input_version,
         parsed_answer.reliable_input_version, input_mode, input_config_.version,
         input_config_.modern ? " (unreliable/reliable channels)" : " (ordered input channel)", aggregation,
         requested_local_coop ? "on" : "off", effective_local_coop ? "on" : "off", fallback_reason);
    if (application::local_coop_forced_v2_shared(requested_local_coop, input_config_.modern)) {
        LOGW("webrtc",
             "Local co-op requested but SDP answer offered no legacy input; forced to V2 shared wire slot 0 "
             "(effective_local_coop=off, fallback_reason=%s)",
             fallback_reason);
    }
    LOGI("webrtc", "SDP answer received (%zu bytes)", answer_sdp.size());
    LOGD("webrtc", "Remote SDP:\n%s", answer_sdp.c_str());
    {
        std::lock_guard<std::mutex> lock(codec_mutex_);
        video_codec_info_ = parse_h264_info(answer_sdp);
        LOGI("webrtc", "Negotiated video codec: %s", video_codec_info_.c_str());
    }
    pc_->setRemoteDescription(rtc::Description(ensure_rtx_ssrc_lines(answer_sdp), "answer"));

    // Our candidates, as the browser client sends them: {"candidates": ["{...}", ...]}.
    json cands = json::array();
    std::vector<std::string> local_eps, remote_eps;
    std::vector<std::string> initial_ice_keys;
    std::string ufrag = local->iceUfrag().value_or("");
    {
        std::lock_guard<std::mutex> lock(ice_mutex_);
        ice_ufrag_ = ufrag;
    }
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
        initial_ice_keys.push_back(ice_candidate_key(cs, mid));
        std::lock_guard<std::mutex> lock(ice_mutex_);
        bool duplicate = false;
        for (const LocalIce &local_ice : local_ice_)
            if (local_ice.candidate == cs && local_ice.mid == mid) duplicate = true;
        if (!duplicate && local_ice_.size() < 64) local_ice_.push_back({cs, mid});
    }
    LOGI("webrtc", "Sending %zu local ICE candidates%s", cands.size(),
         gathering_complete ? "" : " (gathering still incomplete)");
    Response ice_post = session_api("POST", endpoints::kIce, make_ice_candidates_body(cands));
    check_cancel();
    LOGI("webrtc", "ICE exchange POST -> %ld", ice_post.status);
    {
        std::lock_guard<std::mutex> lock(ice_mutex_);
        if (ice_post.ok()) {
            for (const std::string &key : initial_ice_keys) {
                if (std::find(posted_ice_keys_.begin(), posted_ice_keys_.end(), key) == posted_ice_keys_.end())
                    posted_ice_keys_.push_back(key);
            }
        }
        ice_trickle_enabled_ = true;
        bool pending = false;
        for (const LocalIce &local_ice : local_ice_) {
            const std::string key = ice_candidate_key(local_ice.candidate, local_ice.mid);
            if (std::find(posted_ice_keys_.begin(), posted_ice_keys_.end(), key) == posted_ice_keys_.end()) {
                pending = true;
                break;
            }
        }
        if (pending) ice_late_pending_.store(true, std::memory_order_release);
    }
    json remote;
    if (ice_post.ok()) remote = parse_exchange_payload(ice_post.json_body());
    if (remote == nullptr) remote = poll_exchange(endpoints::kIce, 30);
    const std::vector<RemoteCandidate> parsed_remote = parse_remote_candidates(remote);
    std::vector<RemoteCandidate> to_add;
    if (home_mode_) {
        for (const auto &rc : parsed_remote) LOGI("webrtc", "Remote ICE: %s", rc.candidate.c_str());
        for (const auto &candidate : console_candidates_)
            LOGI("webrtc", "Remote Play serverDetails candidate -> %s", candidate.c_str());
        to_add = order_xhome_remote_candidates(parsed_remote, console_candidates_, options_.prefer_ipv6);
        for (const auto &c : to_add) remote_eps.push_back(candidate_endpoint(c.candidate));
    } else {
        for (const auto &rc : parsed_remote) {
            LOGI("webrtc", "Remote ICE: %s", rc.candidate.c_str());
            remote_eps.push_back(candidate_endpoint(rc.candidate));
            to_add.push_back(rc);
        }
        if (options_.prefer_ipv6 && to_add.size() > 1) {
            bool has_v6 = false, has_v4 = false;
            for (const auto &c : to_add) (candidate_is_ipv6(c.candidate) ? has_v6 : has_v4) = true;
            if (has_v6 && has_v4) {
                std::stable_sort(to_add.begin(), to_add.end(),
                                 [](const RemoteCandidate &a, const RemoteCandidate &b) {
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
    }
    size_t added = 0;
    for (const auto &c : to_add) {
        try {
            pc_->addRemoteCandidate(rtc::Candidate(c.candidate, c.mid));
            added++;
        } catch (const std::exception &e) {
            LOGW("webrtc", "Skipping malformed remote candidate: %s", e.what());
        }
    }
    LOGI("webrtc", "Added %zu remote ICE candidates", added);
    LOGI("webrtc", "Local endpoints: %s", join_limited(local_eps, 8).c_str());
    LOGI("webrtc", "Remote endpoints: %s", join_limited(remote_eps, 8).c_str());
}

bool Stream::send_text(const std::shared_ptr<rtc::DataChannel> &dc, const std::string &s) {
    if (!dc || !dc->isOpen()) {
        LOGW("stream", "Channel %s not open, dropped send", dc ? dc->label().c_str() : "?");
        return false;
    }
    try {
        return dc->send(s);
    } catch (const std::exception &e) {
        LOGW("stream", "Channel %s send failed: %s", dc->label().c_str(), e.what());
        return false;
    }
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
            notify_wake();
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

}  // namespace xs
