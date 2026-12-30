// Session startup and Xbox split-signaling orchestration for GoogleCastService.
#include "google_cast_service.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "cast_service_internal.hpp"
#include "ports/log_port.hpp"
#include "xbox_protocol.hpp"

namespace xs::cast {
namespace {

using json = nlohmann::json;

}  // namespace

// ---- Session Start & Split Signaling ---------------------------------------------------------

Result<void> GoogleCastService::start_session(const CastSessionRequest &request,
                                              const CastConfig &config, CancelCheck cancelled) {
    if (config.app_id.empty()) {
        return Result<void>::failure(detail::to_result_error(
            detail::make_cast_error(CastErrorCode::NotConfigured, "Google Cast App ID is not configured")));
    }
    if (!config.has_valid_app_id()) {
        return Result<void>::failure(detail::to_result_error(
            detail::make_cast_error(CastErrorCode::InvalidAppId, "Invalid Google Cast App ID")));
    }
    if (!request.device.valid() ||
        !is_allowed_cast_target_ip(request.device.ip, config.allow_loopback_for_tests)) {
        return Result<void>::failure(detail::to_result_error(detail::make_cast_error(
            CastErrorCode::InvalidTarget, "Cast target must be a valid local-network IPv4 receiver")));
    }
    if (request.target_id.empty()) {
        return Result<void>::failure(detail::to_result_error(
            detail::make_cast_error(CastErrorCode::SessionFailed, "Missing game or console target")));
    }

    stop_session_internal(false);

    uint32_t my_epoch = 0;
    {
        std::unique_lock<std::mutex> life_lock(lifecycle_mutex_);
        while (start_in_progress_ || stop_in_progress_) {
            if (cancelled && cancelled()) {
                return Result<void>::failure(detail::to_result_error(
                    detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled")));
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
    ctx.session_nonce = detail::make_session_nonce();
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
        receiver_screen_w_ = 0;
        receiver_screen_h_ = 0;
        receiver_can_display_1080p_ = true;
        receiver_is_touch_display_ = false;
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
        const std::string safe_detail = detail::sanitize_cast_log_text(err.detail);
        LOGW("cast", "Cast session failed (%s): %s", cast_error_code_name(err.code),
             safe_detail.c_str());
        close_local_input_peer();
        if (!ctx.session_path.empty()) enqueue_session_delete(ctx);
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
        return Result<void>::failure(detail::to_result_error(err));
    };

    if (is_cancelled()) {
        return fail_and_cleanup(detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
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
    if (!conn_err.ok()) return fail_and_cleanup(conn_err);

    set_status_and_notify(CastSessionState::Launching, CastInputRoute::LocalUdp, device_name,
                          request.title, 0, {});
    const CastLaunchResult launch = cast_client_.launch_app(config.app_id, is_cancelled);
    if (!launch.ok) return fail_and_cleanup(launch.error);

    bool receiver_ready_seen = false;
    int screen_w = 0;
    int screen_h = 0;
    bool can_display_1080p = true;
    bool is_touch_display = false;
    {
        const int wait_budget = std::clamp(options_.receiver_ready_wait_ms, 50, 5000);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_budget);
        std::unique_lock<std::mutex> lock(mutex_);
        while (!receiver_ready_ && !remote_disconnected_ && !is_cancelled()) {
            if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) break;
        }
        receiver_ready_seen = receiver_ready_;
        screen_w = receiver_screen_w_;
        screen_h = receiver_screen_h_;
        can_display_1080p = receiver_can_display_1080p_;
        is_touch_display = receiver_is_touch_display_;
    }
    if (is_cancelled()) {
        return fail_and_cleanup(detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
    }
    if (receiver_ready_seen) {
        LOGI("cast", "Cast receiver_ready received");
        if (apply_receiver_display_cap(screen_w, screen_h, ctx.request, ctx.modern_web,
                                       can_display_1080p, is_touch_display)) {
            LOGI("cast", "Capping Cast stream to 720p for %dx%d receiver (1080p=%d touch=%d)",
                 screen_w, screen_h, can_display_1080p ? 1 : 0, is_touch_display ? 1 : 0);
        }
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
                detail::make_cast_error(CastErrorCode::SessionFailed, "Remote Play credentials unavailable"));
        }
        json body = make_console_play_body(request.target_id, ctx.os_name, ctx.locale,
                                           ctx.tz_offset_minutes, ctx.modern_web);
        Response r = xbox_api(ctx, "POST", endpoints::kConsolePlay, body, is_cancelled);
        if (is_cancelled()) {
            return fail_and_cleanup(detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        if (!r.ok()) {
            return fail_and_cleanup(detail::make_cast_error(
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
                detail::make_cast_error(CastErrorCode::SessionFailed, "Cloud Gaming credentials unavailable"));
        }
        json body = make_play_body(request.target_id, ctx.os_name, ctx.locale,
                                   ctx.tz_offset_minutes, ctx.modern_web, cred.prefer_system_tls);
        Response r = xbox_api(ctx, "POST", endpoints::kCloudPlay, body, is_cancelled);
        if (is_cancelled()) {
            return fail_and_cleanup(detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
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
                        detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
                }
            }
        }
        if (!r.ok()) {
            const std::string raw = r.error.empty() ? r.body : r.error;
            return fail_and_cleanup(detail::make_cast_error(
                CastErrorCode::SessionFailed, describe_cloud_failure(r.status, r.json_body(), raw)));
        }
        ctx.session_path = parse_session_path(r.json_body());
    }

    if (ctx.session_path.empty()) {
        return fail_and_cleanup(
            detail::make_cast_error(CastErrorCode::SessionFailed, "Missing Xbox session path"));
    }
    LOGI("cast", "Xbox %s /play started", ctx.home_mode ? "Remote Play" : "Cloud Gaming");

    bool connected_lpt = false;
    int connect_failures = 0;
    bool provisioned = false;
    for (int i = 0; i < detail::kMaxXboxStatePolls; ++i) {
        if (is_cancelled()) {
            return fail_and_cleanup(detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        const Response r = xbox_session_api(ctx, "GET", endpoints::kState, nullptr, is_cancelled);
        if (is_cancelled()) {
            return fail_and_cleanup(detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        if (r.status == 404) {
            return fail_and_cleanup(
                detail::make_cast_error(CastErrorCode::SessionFailed, "The session expired (404)"));
        }
        if (r.status >= 400 && r.status != 429) {
            return fail_and_cleanup(detail::make_cast_error(
                CastErrorCode::SessionFailed, "Session state failed (" + std::to_string(r.status) + ")"));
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
                return fail_and_cleanup(detail::make_cast_error(
                    CastErrorCode::SessionFailed,
                    "Session /connect failed (" + std::to_string(c.status) + ")"));
            }
        } else if (st.phase == SessionPhase::Ready) {
            provisioned = true;
            LOGI("cast", "Xbox session /state Ready");
            break;
        } else if (st.phase == SessionPhase::Failed) {
            return fail_and_cleanup(detail::make_cast_error(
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
            detail::make_cast_error(CastErrorCode::Timeout, "Xbox session provisioning timed out"));
    }

    InputOfferConfig input_offer{};
    std::vector<std::string> console_candidates;
    {
        const Response cfg_r =
            xbox_session_api(ctx, "GET", endpoints::kConfiguration, nullptr, is_cancelled);
        if (is_cancelled()) {
            return fail_and_cleanup(detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        if (cfg_r.ok()) {
            const json cfg_json = cfg_r.json_body();
            ctx.keepalive_s = parse_keepalive_seconds(cfg_json, 20);
            input_offer = resolve_input_offer(parse_input_offer_config(cfg_json), true);
            if (ctx.home_mode) console_candidates = console_server_candidates(cfg_json);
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
        return fail_and_cleanup(detail::make_cast_error(
            CastErrorCode::Disconnected, "Failed to send session init to Cast receiver"));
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
            stage4_err = detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled");
        } else if (!remote_error_detail_.empty()) {
            stage4_err = detail::make_cast_error(CastErrorCode::SessionFailed, remote_error_detail_);
        } else if (remote_disconnected_) {
            stage4_err = detail::make_cast_error(CastErrorCode::Disconnected, remote_disconnect_reason_);
        } else if (!sdp_offer_received_ || receiver_sdp_offer_.empty()) {
            stage4_err = detail::make_cast_error(CastErrorCode::Timeout,
                                                 "Timed out waiting for Cast receiver SDP offer");
        } else {
            offer_sdp = receiver_sdp_offer_;
            ice_ufrag = receiver_ice_ufrag_;
            offer_cands = receiver_ice_candidates_;
        }
    }
    if (!stage4_err.ok()) return fail_and_cleanup(std::move(stage4_err));
    LOGI("cast", "Received xbox_sdp_offer (%zu candidate(s))", offer_cands.size());

    // 5. Post Xbox /sdp offer and poll /sdp answer on Phone.
    if (ctx.request.max_kbps > 0) {
        offer_sdp = patch_sdp_video_bitrate(offer_sdp, static_cast<unsigned>(ctx.request.max_kbps));
    }
    {
        const Response sdp_post = xbox_session_api(
            ctx, "POST", endpoints::kSdp, make_sdp_offer_body(offer_sdp, input_offer), is_cancelled);
        if (is_cancelled()) {
            return fail_and_cleanup(detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        if (!sdp_post.ok()) {
            return fail_and_cleanup(detail::make_cast_error(
                CastErrorCode::SessionFailed,
                "Xbox /sdp offer rejected (" + std::to_string(sdp_post.status) + ")"));
        }
    }
    const json sdp_payload =
        poll_xbox_exchange(ctx, endpoints::kSdp, options_.signaling_timeout_ms, is_cancelled);
    if (is_cancelled()) {
        return fail_and_cleanup(detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
    }
    const SdpAnswer sdp_answer = parse_sdp_answer(sdp_payload);
    if (!sdp_answer.ok || sdp_answer.sdp.empty()) {
        return fail_and_cleanup(
            detail::make_cast_error(CastErrorCode::SessionFailed, "Xbox /sdp answer unavailable"));
    }
    const InputModeSelection input_mode = select_input_mode(
        sdp_answer.input_version, sdp_answer.unreliable_input_version,
        sdp_answer.reliable_input_version, input_offer.use_unreliable);

    // 6. Exchange Xbox /ice candidates on Phone (including xHome LAN console ordering).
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
            return fail_and_cleanup(detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
        }
        if (!ice_post.ok()) {
            LOGW("cast", "Xbox /ice candidate post returned HTTP %ld", ice_post.status);
        }
    }

    const json ice_payload =
        poll_xbox_exchange(ctx, endpoints::kIce, detail::kXboxExchangeTimeoutMs, is_cancelled);
    if (is_cancelled()) {
        return fail_and_cleanup(detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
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
        return fail_and_cleanup(detail::make_cast_error(
            CastErrorCode::Disconnected, "Failed to send SDP answer to Cast receiver"));
    }

    // 8. Start Route B local LAN UDP input peer and launch background worker thread.
    start_local_input_peer(ctx.session_nonce);

    CastSessionStatus active_snap;
    {
        std::unique_lock<std::mutex> life_lock(lifecycle_mutex_);
        if (is_cancelled()) {
            life_lock.unlock();
            return fail_and_cleanup(
                detail::make_cast_error(CastErrorCode::Cancelled, "Cast session cancelled"));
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
        {
            std::lock_guard<std::mutex> lock(mutex_);
            status_.state = CastSessionState::Streaming;
            status_.input_route = initial_route;
            status_.device_name = device_name;
            status_.title = request.title;
            status_.idle_warning_seconds = 0;
            status_.error = {};
            active_snap = status_;
        }

        session_thread_ = std::thread(
            [this, ctx]() mutable { session_worker_loop(std::move(ctx)); });
        start_in_progress_ = false;
    }
    LOGI("cast", "Cast stream active");
    lifecycle_cv_.notify_all();
    notify_status_snapshot(active_snap);
    return Result<void>();
}

}  // namespace xs::cast
