// GoogleCastService core lifecycle, AtomicCastPad, and Cast message dispatch.
#include "google_cast_service.hpp"

#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <utility>

#include "cast_service_internal.hpp"
#include "ports/log_port.hpp"

namespace xs::cast {
namespace {

using json = nlohmann::json;

}  // namespace

// ---- Display Resolution Cap Policy -----------------------------------------------------------

bool apply_receiver_display_cap(int screen_w, int screen_h, CastSessionRequest &req,
                                bool &modern_web, bool can_display_1080p,
                                bool is_touch_display) {
    const bool valid_dims = (screen_w > 0 && screen_h > 0);
    const bool sub_720p = valid_dims && (screen_w < 1280 || screen_h < 720);
    const bool touch_smart_display = is_touch_display && valid_dims &&
                                     screen_w <= detail::kLowPowerMaxScreenW &&
                                     screen_h <= detail::kLowPowerMaxScreenH;
    if (can_display_1080p && !touch_smart_display && !sub_720p) {
        return false;
    }
    req.width = detail::kLowPowerCapWidth;
    req.height = detail::kLowPowerCapHeight;
    req.resolution_alias = "720";
    modern_web = false;
    if (req.max_kbps <= 0 || req.max_kbps > detail::kLowPowerCapMaxKbps) {
        req.max_kbps = detail::kLowPowerCapMaxKbps;
    }
    return true;
}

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

// ---- GoogleCastService Lifecycle & Status ----------------------------------------------------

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
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cv_.notify_all();
    }
    {
        std::unique_lock<std::mutex> life_lock(lifecycle_mutex_);
        lifecycle_cv_.wait(life_lock, [this]() { return !start_in_progress_ && !stop_in_progress_; });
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

// ---- Cast App Message & Disconnect Handlers --------------------------------------------------

void GoogleCastService::handle_cast_app_message(const CastMessage &msg) {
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

    const std::string type = detail::read_string_field(obj, "type");
    if (type.empty()) return;

    if (type == "receiver_ready") {
        const int screen_w = detail::read_int_field(obj, "screenW", 0);
        const int screen_h = detail::read_int_field(obj, "screenH", 0);
        const bool can_display_1080p = detail::read_bool_field(obj, "canDisplay1080p", true);
        const bool is_touch_display = detail::read_bool_field(obj, "isTouchDisplay", false);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            receiver_ready_ = true;
            if (screen_w > 0 && screen_h > 0) {
                receiver_screen_w_ = screen_w;
                receiver_screen_h_ = screen_h;
            }
            receiver_can_display_1080p_ = can_display_1080p;
            receiver_is_touch_display_ = is_touch_display;
        }
        cv_.notify_all();
        return;
    }

    const std::string msg_nonce = detail::read_string_field(obj, "sessionNonce");

    auto parse_candidates = [](const json &root) {
        std::vector<LocalIceCandidate> out;
        const auto cit = root.find("candidates");
        if (cit == root.end() || !cit->is_array()) return out;
        for (const auto &entry : *cit) {
            if (!entry.is_object()) continue;
            LocalIceCandidate c;
            c.candidate = detail::read_string_field(entry, "candidate");
            c.sdp_mid = detail::read_string_field(entry, "sdpMid");
            c.sdp_mline_index = detail::read_int_field(entry, "sdpMLineIndex", 0);
            if (!c.candidate.empty()) out.push_back(std::move(c));
        }
        return out;
    };

    if (type == "xbox_sdp_offer") {
        const std::string sdp = detail::read_string_field(obj, "sdp");
        const std::string ufrag = detail::read_string_field(obj, "iceUfrag");
        std::vector<LocalIceCandidate> cands = parse_candidates(obj);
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
        std::vector<LocalIceCandidate> cands = parse_candidates(obj);
        if (cands.empty()) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
        }
        {
            std::lock_guard<std::mutex> hlock(http_mutex_);
            for (auto &c : cands) {
                if (http_late_ice_.size() < 64) http_late_ice_.push_back(std::move(c));
            }
        }
        http_cv_.notify_one();
        return;
    }

    if (type == "local_input_answer") {
        const std::string sdp = detail::read_string_field(obj, "sdp");
        std::vector<LocalIceCandidate> cands = parse_candidates(obj);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
            if (!sdp.empty()) {
                local_input_answer_sdp_ = sdp;
                local_input_answer_received_ = true;
            }
            for (auto &c : cands) {
                if (local_input_remote_ice_.size() < 64) local_input_remote_ice_.push_back(std::move(c));
            }
        }
        cv_.notify_all();
        return;
    }

    if (type == "local_input_ice") {
        std::vector<LocalIceCandidate> cands = parse_candidates(obj);
        if (cands.empty()) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
            for (auto &c : cands) {
                if (local_input_remote_ice_.size() < 64) local_input_remote_ice_.push_back(std::move(c));
            }
        }
        cv_.notify_all();
        return;
    }

    if (type == "receiver_stats") {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
        }
        const std::string decoder =
            detail::sanitize_decoder_name(detail::read_string_field(obj, "decoder"));
        const int width = std::max(0, detail::read_int_field(obj, "width", 0));
        const int height = std::max(0, detail::read_int_field(obj, "height", 0));
        const double fps = std::clamp(detail::read_double_field(obj, "fps", 0.0), 0.0, 240.0);
        const double decode_ms = std::clamp(detail::read_double_field(obj, "decodeMs", -1.0), -1.0, 10000.0);
        const double video_jb_ms = std::clamp(detail::read_double_field(obj, "videoJbMs", -1.0), -1.0, 10000.0);
        const double audio_jb_ms = std::clamp(detail::read_double_field(obj, "audioJbMs", -1.0), -1.0, 10000.0);
        const double xbox_rtt_ms = std::clamp(detail::read_double_field(obj, "xboxRttMs", -1.0), -1.0, 10000.0);
        const double lan_rtt_ms = std::clamp(detail::read_double_field(obj, "lanRttMs", -1.0), -1.0, 10000.0);
        LOGI("cast",
             "Cast receiver stats: %dx%d @ %.1f fps decoder=%s decode=%.1fms videoJb=%.1fms "
             "audioJb=%.1fms xboxRtt=%.1fms lanRtt=%.1fms",
             width, height, fps, decoder.c_str(), decode_ms, video_jb_ms, audio_jb_ms,
             xbox_rtt_ms, lan_rtt_ms);
        return;
    }

    if (type == "xbox_rumble") {
        RumbleState rumble{};
        rumble.left_motor = static_cast<uint8_t>(detail::clamp_percent_u8(detail::read_int_field(obj, "leftMotor", 0)));
        rumble.right_motor = static_cast<uint8_t>(detail::clamp_percent_u8(detail::read_int_field(obj, "rightMotor", 0)));
        rumble.left_trigger = static_cast<uint8_t>(detail::clamp_percent_u8(detail::read_int_field(obj, "leftTrigger", 0)));
        rumble.right_trigger = static_cast<uint8_t>(detail::clamp_percent_u8(detail::read_int_field(obj, "rightTrigger", 0)));
        rumble.duration_ms = detail::clamp_u16(detail::read_int_field(obj, "durationMs", 0));
        rumble.delay_ms = detail::clamp_u16(detail::read_int_field(obj, "delayMs", 0));
        rumble.repeat = detail::clamp_u8(detail::read_int_field(obj, "repeat", 0));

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
        const int secs = std::max(0, detail::read_int_field(obj, "seconds", 0));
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
        const std::string detail_str = detail::read_string_field(obj, "error");
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!current_nonce_.empty() && !msg_nonce.empty() && msg_nonce != current_nonce_) return;
            remote_error_detail_ = detail_str.empty() ? std::string("Cast receiver stream error") : detail_str;
        }
        cv_.notify_all();
        return;
    }

    if (type == "xbox_disconnected") {
        const std::string reason = detail::read_string_field(obj, "reason");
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

// ---- Session Teardown & Stop -----------------------------------------------------------------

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

void GoogleCastService::stop_session_internal(bool preserve_error_status) {
    stop_requested_.store(true, std::memory_order_release);
    session_epoch_.fetch_add(1u, std::memory_order_acq_rel);
    deactivate_http_worker();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cv_.notify_all();
    }

    std::thread thread_to_join;
    bool notify_idle = false;
    CastSessionStatus idle_snap;
    {
        std::unique_lock<std::mutex> life_lock(lifecycle_mutex_);
        if (start_in_progress_) {
            // An in-flight start_session() owns cast_client_ and observes session_epoch_ without blocking.
            active_.store(false, std::memory_order_release);
            if (!preserve_error_status) {
                std::lock_guard<std::mutex> lock(mutex_);
                status_.state = CastSessionState::Idle;
                status_.input_route = CastInputRoute::LocalUdp;
                status_.device_name.clear();
                status_.title.clear();
                status_.idle_warning_seconds = 0;
                status_.error = {};
                idle_snap = status_;
                notify_idle = true;
            }
            life_lock.unlock();
            pad_snapshot_.reset();
            if (notify_idle) notify_status_snapshot(idle_snap);
            return;
        }
        lifecycle_cv_.wait(life_lock, [this]() { return !stop_in_progress_; });
        stop_in_progress_ = true;
        thread_to_join = std::move(session_thread_);
    }

    if (thread_to_join.joinable()) {
        thread_to_join.join();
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

    {
        std::lock_guard<std::mutex> life_lock(lifecycle_mutex_);
        stop_in_progress_ = false;
    }
    lifecycle_cv_.notify_all();

    if (!preserve_error_status) {
        set_status_and_notify(CastSessionState::Idle, CastInputRoute::LocalUdp, {}, {}, 0, {});
    }
}

void GoogleCastService::stop_session() { stop_session_internal(false); }

}  // namespace xs::cast
