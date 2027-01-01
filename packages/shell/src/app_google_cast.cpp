// Native Google Cast UI controller: device picker modal, off-UI-thread discovery/launch RPCs,
// Screen::GoogleCastController lifecycle, and physical/touch gamepad + rumble routing.
#include "tv_app.hpp"

#if defined(XC_ENABLE_GOOGLE_CAST) && XC_ENABLE_GOOGLE_CAST

#include "cast_config.hpp"

namespace xs::tv::app_detail {

std::string App::resolved_google_cast_app_id_locked() const {
    return cast::resolve_cast_app_id(settings_.cast_app_id);
}

void App::init_google_cast() {
    if (!google_cast_supported()) return;
    google_cast_->set_status_callback([this](const cast::CastSessionStatus &st) {
        {
            std::lock_guard<std::mutex> rlock(google_cast_rpc_mutex_);
            google_cast_status_update_ = st;
        }
        request_shell_event(shell_event::kGoogleCast);
    });
    google_cast_->set_rumble_callback([this](const RumbleState &rumble) {
        const int level = rumble_atomic_.load(std::memory_order_acquire);
        const int pct = Settings::kRumblePct[std::clamp(level, 0, Settings::kRumbleCount - 1)];
        if (pct <= 0) return;
        if (!google_cast_controller_active_.load(std::memory_order_acquire)) return;
        gamepads_.set_rumble(0, scale_rumble(rumble, pct));
    });
}

void App::shutdown_google_cast(bool &detached) {
    google_cast_rpc_shutdown_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> rlock(google_cast_rpc_mutex_);
        google_cast_rpc_cancel_.store(true, std::memory_order_release);
        google_cast_rpc_gen_.fetch_add(1, std::memory_order_acq_rel);
        google_cast_rpc_result_.reset();
        google_cast_status_update_.reset();
        pending_google_cast_launch_.reset();
    }
    if (google_cast_) {
        google_cast_->stop_session();
    }
    {
        std::lock_guard<std::mutex> slock(google_cast_stop_mutex_);
        google_cast_stop_worker_exit_ = true;
    }
    google_cast_stop_cv_.notify_all();
    if (join_or_detach_thread(google_cast_stop_thread_, nonblocking_wait_,
                              google_cast_stop_done_.load(std::memory_order_acquire))) {
        detached = true;
    }
    if (join_or_detach_thread(google_cast_rpc_thread_, nonblocking_wait_,
                              google_cast_rpc_done_.load(std::memory_order_acquire))) {
        detached = true;
    }
    platform_.set_cast_discovery_multicast_lock(false);
    bool was_active = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        was_active = google_cast_ctrl_.exit();
        google_cast_controller_active_.store(false, std::memory_order_release);
        google_cast_controller_confirm_open_.store(false, std::memory_order_release);
        if (google_cast_modal_.open) {
            google_cast_modal_ = {};
            google_cast_modal_open_atomic_.store(false, std::memory_order_release);
            google_cast_modal_animating_atomic_.store(false, std::memory_order_release);
        }
    }
    if (was_active && google_cast_controller_change_cb_) {
        google_cast_controller_change_cb_(false);
    }
    if (google_cast_) {
        google_cast_->set_status_callback({});
        google_cast_->set_rumble_callback({});
    }
}

void App::set_google_cast_background(bool background) {
    if (!google_cast_supported()) return;
    if (background) {
        // Immediately neutralize gamepad input so characters never keep running while paused.
        if (google_cast_controller_active_.load(std::memory_order_acquire)) {
            google_cast_->send_input(GamepadState{});
        }
        platform_.set_cast_discovery_multicast_lock(false);

        bool rpc_running = google_cast_rpc_running_.load(std::memory_order_acquire);
        const auto active_op = static_cast<application::GoogleCastRpcOp>(
            google_cast_rpc_active_kind_.load(std::memory_order_acquire));
        {
            std::lock_guard<std::mutex> rlock(google_cast_rpc_mutex_);
            const auto plan = application::plan_background_google_cast_cancel(
                rpc_running, active_op, google_cast_rpc_result_.has_value());
            if (plan.bump_generation) {
                google_cast_rpc_gen_.fetch_add(1, std::memory_order_acq_rel);
            }
            if (plan.set_cancel_flag) {
                google_cast_rpc_cancel_.store(true, std::memory_order_release);
            }
            if (plan.clear_queued_result) {
                google_cast_rpc_result_.reset();
            }
            if (plan.clear_pending_launch) {
                pending_google_cast_launch_.reset();
            }
        }
        {
            std::lock_guard<std::mutex> lock(m_);
            if (google_cast_modal_.open &&
                (google_cast_modal_.scanning || google_cast_modal_.connecting)) {
                google_cast_modal_.scanning = false;
                google_cast_modal_.connecting = false;
                google_cast_modal_.busy_message.clear();
                sync_google_cast_modal_anim_atomic_locked();
            }
        }
    }
}

void App::on_experimental_google_cast_disabled_locked() {
    if (google_cast_modal_.open) {
        close_google_cast_modal_locked();
    }
    consoles_view_.cast_subfocus = false;
    detail_.focus =
        screens::detail_layout::normalize_focus(detail_.focus, detail_game_.cloud_playable, false);
    if (google_cast_controller_active_.load(std::memory_order_acquire) ||
        (google_cast_ && google_cast_->active())) {
        google_cast_stop_pending_.store(true, std::memory_order_release);
        request_shell_event(shell_event::kGoogleCast);
    }
    mark_ui_dirty();
}

void App::sync_google_cast_modal_anim_atomic_locked() {
    google_cast_modal_animating_atomic_.store(
        google_cast_modal_.open && (google_cast_modal_.scanning || google_cast_modal_.connecting),
        std::memory_order_release);
}

void App::open_google_cast_modal_for_game(const Game &game) {
    if (!google_cast_enabled() || !game.cloud_playable || game.id.empty()) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        google_cast_modal_ = {};
        google_cast_modal_.open = true;
        google_cast_modal_.target_title = game_label(game);
        google_cast_modal_.target_home_mode = false;
        google_cast_modal_.app_id_configured = !resolved_google_cast_app_id_locked().empty();
        google_cast_modal_.supports_external_display_settings =
            platform_.capabilities().supports_external_display_settings;
        google_cast_modal_.devices = last_google_cast_devices_;
        google_cast_modal_.focus = 0;
        google_cast_target_id_ = game.id;
        google_cast_target_title_ = google_cast_modal_.target_title;
        google_cast_target_home_mode_ = false;
        google_cast_modal_open_atomic_.store(true, std::memory_order_release);
        sync_google_cast_modal_anim_atomic_locked();
    }
    mark_ui_dirty();
    wake_ui();
    start_google_cast_discover();
}

void App::open_google_cast_modal_for_console(const Console &console) {
    if (!google_cast_enabled() || console.id.empty()) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        google_cast_modal_ = {};
        google_cast_modal_.open = true;
        google_cast_modal_.target_title = console_label(console);
        google_cast_modal_.target_home_mode = true;
        google_cast_modal_.app_id_configured = !resolved_google_cast_app_id_locked().empty();
        google_cast_modal_.supports_external_display_settings =
            platform_.capabilities().supports_external_display_settings;
        google_cast_modal_.devices = last_google_cast_devices_;
        google_cast_modal_.focus = 0;
        google_cast_target_id_ = console.id;
        google_cast_target_title_ = google_cast_modal_.target_title;
        google_cast_target_home_mode_ = true;
        google_cast_modal_open_atomic_.store(true, std::memory_order_release);
        sync_google_cast_modal_anim_atomic_locked();
    }
    mark_ui_dirty();
    wake_ui();
    start_google_cast_discover();
}

void App::close_google_cast_modal_locked() {
    if (!google_cast_modal_.open) return;
    google_cast_modal_ = {};
    google_cast_modal_open_atomic_.store(false, std::memory_order_release);
    google_cast_modal_animating_atomic_.store(false, std::memory_order_release);

    const bool rpc_running = google_cast_rpc_running_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> rlock(google_cast_rpc_mutex_);
        const auto plan = application::plan_close_google_cast_modal(
            rpc_running, google_cast_rpc_result_.has_value());
        if (plan.bump_generation) {
            google_cast_rpc_gen_.fetch_add(1, std::memory_order_acq_rel);
        }
        if (plan.set_cancel_flag) {
            google_cast_rpc_cancel_.store(true, std::memory_order_release);
        }
        if (plan.clear_queued_result) {
            google_cast_rpc_result_.reset();
        }
        if (plan.clear_pending_launch) {
            pending_google_cast_launch_.reset();
        }
    }
    platform_.set_cast_discovery_multicast_lock(false);
    refresh_input_live_locked();
    mark_ui_dirty();
}

void App::start_google_cast_discover() {
    if (!google_cast_enabled() || google_cast_rpc_shutdown_.load(std::memory_order_acquire)) return;
    if (google_cast_rpc_running_.load(std::memory_order_acquire)) {
        const auto active_op = static_cast<application::GoogleCastRpcOp>(
            google_cast_rpc_active_kind_.load(std::memory_order_acquire));
        if (active_op == application::GoogleCastRpcOp::Discover) return;
        return;
    }
    if (google_cast_rpc_thread_.joinable() &&
        google_cast_rpc_done_.load(std::memory_order_acquire)) {
        google_cast_rpc_thread_.join();
    }
    if (google_cast_rpc_thread_.joinable()) return;

    const uint32_t gen = google_cast_rpc_gen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    google_cast_rpc_cancel_.store(false, std::memory_order_release);
    google_cast_rpc_running_.store(true, std::memory_order_release);
    google_cast_rpc_done_.store(false, std::memory_order_release);
    google_cast_rpc_active_kind_.store(
        static_cast<uint8_t>(application::GoogleCastRpcOp::Discover), std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_);
        google_cast_modal_.scanning = true;
        google_cast_modal_.error.clear();
        sync_google_cast_modal_anim_atomic_locked();
    }
    mark_ui_dirty();

    google_cast_rpc_thread_ = std::thread([this, gen]() {
        ThreadDoneGuard done{google_cast_rpc_done_};
        auto cancelled = [this, gen]() -> bool {
            return google_cast_rpc_shutdown_.load(std::memory_order_acquire) ||
                   google_cast_rpc_cancel_.load(std::memory_order_acquire) ||
                   google_cast_rpc_gen_.load(std::memory_order_acquire) != gen;
        };
        std::vector<cast::CastDevice> found = google_cast_->discover_devices(2500, cancelled);
        GoogleCastRpcResult res;
        res.kind = application::GoogleCastRpcOp::Discover;
        res.gen = gen;
        res.ok = true;
        res.devices = std::move(found);
        {
            std::lock_guard<std::mutex> rlock(google_cast_rpc_mutex_);
            if (google_cast_rpc_gen_.load(std::memory_order_acquire) == gen) {
                google_cast_rpc_result_ = std::move(res);
            }
        }
        google_cast_rpc_running_.store(false, std::memory_order_release);
        google_cast_rpc_active_kind_.store(
            static_cast<uint8_t>(application::GoogleCastRpcOp::None), std::memory_order_release);
        request_shell_event(shell_event::kGoogleCast);
    });
}

void App::start_google_cast_launch(const cast::CastDevice &device) {
    if (!google_cast_enabled() || google_cast_rpc_shutdown_.load(std::memory_order_acquire)) return;

    std::string app_id;
    cast::CastSessionRequest req;
    req.device = device;
    std::string dev_label =
        device.friendly_name.empty() ? device.model_name : device.friendly_name;
    if (dev_label.empty()) dev_label = device.ip;
    {
        std::lock_guard<std::mutex> lock(m_);
        app_id = resolved_google_cast_app_id_locked();
        if (app_id.empty()) {
            google_cast_modal_.app_id_configured = false;
            google_cast_modal_.show_unconfigured_banner = true;
            mark_ui_dirty();
            return;
        }
        req.title = google_cast_target_title_;
        req.target_id = google_cast_target_id_;
        req.home_mode = google_cast_target_home_mode_;
        const StreamOptions opt = make_stream_options(req.home_mode);
        req.width = opt.width;
        req.height = opt.height;
        req.max_fps = opt.max_fps;
        req.max_kbps = static_cast<int>(opt.max_kbps);
        req.resolution_alias = opt.resolution_alias;
        cancel_auto_reconnect_locked(true);
    }

    // If a discovery scan is running (or finishing before its thread has been reaped), cancel it
    // cleanly and queue this launch so we never block the UI thread or silently drop the tap.
    const bool rpc_busy = google_cast_rpc_running_.load(std::memory_order_acquire) ||
                          (google_cast_rpc_thread_.joinable() &&
                           !google_cast_rpc_done_.load(std::memory_order_acquire));
    if (rpc_busy) {
        const auto active_op = static_cast<application::GoogleCastRpcOp>(
            google_cast_rpc_active_kind_.load(std::memory_order_acquire));
        if (active_op == application::GoogleCastRpcOp::StartSession) return;
        google_cast_rpc_cancel_.store(true, std::memory_order_release);
        google_cast_rpc_gen_.fetch_add(1, std::memory_order_acq_rel);
        {
            std::lock_guard<std::mutex> rlock(google_cast_rpc_mutex_);
            pending_google_cast_launch_ = device;
        }
        {
            std::lock_guard<std::mutex> lock(m_);
            google_cast_modal_.scanning = false;
            google_cast_modal_.connecting = true;
            google_cast_modal_.error.clear();
            google_cast_modal_.busy_message =
                i18n::tr_replace("Connecting to {device}...", "{device}", dev_label);
            sync_google_cast_modal_anim_atomic_locked();
        }
        mark_ui_dirty();
        request_shell_event(shell_event::kGoogleCast);
        return;
    }
    if (google_cast_rpc_thread_.joinable() &&
        google_cast_rpc_done_.load(std::memory_order_acquire)) {
        google_cast_rpc_thread_.join();
    }
    if (google_cast_rpc_thread_.joinable()) return;

    // Stop any local stream/PiP before starting a Cast stream so Xbox doesn't reject dual sessions.
    if (stream_ != nullptr) {
        stop_stream();
    }

    cast::CastConfig cfg;
    cfg.app_id = app_id;

    const uint32_t gen = google_cast_rpc_gen_.fetch_add(1, std::memory_order_acq_rel) + 1;
    google_cast_rpc_cancel_.store(false, std::memory_order_release);
    google_cast_rpc_running_.store(true, std::memory_order_release);
    google_cast_rpc_done_.store(false, std::memory_order_release);
    google_cast_rpc_active_kind_.store(
        static_cast<uint8_t>(application::GoogleCastRpcOp::StartSession),
        std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_);
        google_cast_modal_.scanning = false;
        google_cast_modal_.connecting = true;
        google_cast_modal_.error.clear();
        google_cast_modal_.busy_message =
            i18n::tr_replace("Connecting to {device}...", "{device}", dev_label);
        sync_google_cast_modal_anim_atomic_locked();
    }
    mark_ui_dirty();

    google_cast_rpc_thread_ = std::thread([this, gen, req = std::move(req), cfg = std::move(cfg),
                                           dev_label = std::move(dev_label)]() mutable {
        ThreadDoneGuard done{google_cast_rpc_done_};
        auto cancelled = [this, gen]() -> bool {
            return google_cast_rpc_shutdown_.load(std::memory_order_acquire) ||
                   google_cast_rpc_cancel_.load(std::memory_order_acquire) ||
                   google_cast_rpc_gen_.load(std::memory_order_acquire) != gen;
        };
        const Result<void> started = google_cast_->start_session(req, cfg, cancelled);
        const bool still_valid = !cancelled();
        if (started && !still_valid) {
            // Modal was closed or app backgrounded right as launch completed; never leave an orphan session.
            google_cast_->stop_session();
        }
        GoogleCastRpcResult res;
        res.kind = application::GoogleCastRpcOp::StartSession;
        res.gen = gen;
        res.device_name = dev_label;
        res.title = req.title;
        if (started && still_valid) {
            const cast::CastSessionStatus live_st = google_cast_->status();
            const bool live_ok = google_cast_->active() &&
                                 live_st.state != cast::CastSessionState::Error &&
                                 live_st.state != cast::CastSessionState::Idle;
            res.ok = live_ok;
            res.input_route = live_st.input_route;
            if (!live_ok) {
                res.error = !live_st.error.detail.empty() ? live_st.error.detail
                                                          : std::string("Cast session ended");
            }
        } else {
            res.ok = false;
            if (!started) res.error = started.error().message_key;
        }
        {
            std::lock_guard<std::mutex> rlock(google_cast_rpc_mutex_);
            if (google_cast_rpc_gen_.load(std::memory_order_acquire) == gen) {
                google_cast_rpc_result_ = std::move(res);
            }
        }
        google_cast_rpc_running_.store(false, std::memory_order_release);
        google_cast_rpc_active_kind_.store(
            static_cast<uint8_t>(application::GoogleCastRpcOp::None), std::memory_order_release);
        request_shell_event(shell_event::kGoogleCast);
    });
}

void App::enqueue_google_cast_stop_async() {
    if (!google_cast_ || google_cast_rpc_shutdown_.load(std::memory_order_acquire)) return;
    {
        std::lock_guard<std::mutex> slock(google_cast_stop_mutex_);
        if (google_cast_stop_worker_exit_) return;
        google_cast_stop_work_pending_ = true;
        if (!google_cast_stop_thread_.joinable()) {
            google_cast_stop_done_.store(false, std::memory_order_release);
            google_cast_stop_thread_ = std::thread([this]() {
                ThreadDoneGuard done{google_cast_stop_done_};
                for (;;) {
                    {
                        std::unique_lock<std::mutex> lock(google_cast_stop_mutex_);
                        google_cast_stop_cv_.wait(lock, [this]() {
                            return google_cast_stop_worker_exit_ || google_cast_stop_work_pending_;
                        });
                        if (google_cast_stop_worker_exit_ && !google_cast_stop_work_pending_) {
                            return;
                        }
                        google_cast_stop_work_pending_ = false;
                    }
                    if (google_cast_) {
                        google_cast_->stop_session();
                    }
                    {
                        std::lock_guard<std::mutex> lock(google_cast_stop_mutex_);
                        if (google_cast_stop_worker_exit_ && !google_cast_stop_work_pending_) {
                            return;
                        }
                    }
                }
            });
        }
    }
    google_cast_stop_cv_.notify_one();
}

void App::stop_google_cast_session(bool return_to_home) {
    if (!google_cast_supported()) return;

    // Invalidate any in-flight picker RPC.
    {
        std::lock_guard<std::mutex> rlock(google_cast_rpc_mutex_);
        google_cast_rpc_gen_.fetch_add(1, std::memory_order_acq_rel);
        google_cast_rpc_cancel_.store(true, std::memory_order_release);
        google_cast_rpc_result_.reset();
        google_cast_status_update_.reset();
        pending_google_cast_launch_.reset();
    }
    platform_.set_cast_discovery_multicast_lock(false);

    bool was_active = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        was_active = google_cast_ctrl_.exit();
        google_cast_controller_active_.store(false, std::memory_order_release);
        google_cast_controller_confirm_open_.store(false, std::memory_order_release);
        if (google_cast_modal_.open) {
            google_cast_modal_ = {};
            google_cast_modal_open_atomic_.store(false, std::memory_order_release);
            google_cast_modal_animating_atomic_.store(false, std::memory_order_release);
        }
        if (return_to_home && screen_ == Screen::GoogleCastController) {
            open_home_locked();
        }
        refresh_input_live_locked();
    }

    if (was_active && google_cast_controller_change_cb_) {
        google_cast_controller_change_cb_(false);
    }
    if (google_cast_) {
        google_cast_->send_input(GamepadState{});
        enqueue_google_cast_stop_async();
    }
    mark_ui_dirty();
    wake_ui();
}

void App::service_google_cast_events() {
    if (!google_cast_supported()) return;

    if (google_cast_stop_pending_.exchange(false, std::memory_order_acq_rel)) {
        stop_google_cast_session(false);
        return;
    }

    // Reap completed RPC thread and launch any queued device selection once scan finished.
    std::optional<cast::CastDevice> queued_launch;
    if (!google_cast_rpc_running_.load(std::memory_order_acquire) &&
        google_cast_rpc_done_.load(std::memory_order_acquire)) {
        if (google_cast_rpc_thread_.joinable()) {
            google_cast_rpc_thread_.join();
        }
        std::lock_guard<std::mutex> rlock(google_cast_rpc_mutex_);
        if (pending_google_cast_launch_.has_value()) {
            queued_launch = std::move(pending_google_cast_launch_);
            pending_google_cast_launch_.reset();
        }
    }
    if (queued_launch.has_value()) {
        bool modal_still_open = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            modal_still_open = google_cast_modal_.open && !app_backgrounded_;
        }
        if (modal_still_open) {
            start_google_cast_launch(*queued_launch);
        }
    }

    // Process RPC result on UI thread.
    std::optional<GoogleCastRpcResult> res;
    std::optional<cast::CastSessionStatus> live_status;
    {
        std::lock_guard<std::mutex> rlock(google_cast_rpc_mutex_);
        if (google_cast_rpc_result_.has_value()) {
            res = std::move(google_cast_rpc_result_);
            google_cast_rpc_result_.reset();
        }
        if (google_cast_status_update_.has_value()) {
            live_status = std::move(google_cast_status_update_);
            google_cast_status_update_.reset();
        }
    }

    if (res.has_value()) {
        const uint32_t cur_gen = google_cast_rpc_gen_.load(std::memory_order_acquire);
        bool enter_controller = false;
        bool stop_stale = false;
        {
            std::lock_guard<std::mutex> lock(m_);
            const bool apply = application::should_apply_google_cast_result(
                res->gen, cur_gen, app_backgrounded_, google_cast_modal_.open);
            if (res->kind == application::GoogleCastRpcOp::Discover) {
                if (apply) {
                    google_cast_modal_.scanning = false;
                    last_google_cast_devices_ = res->devices;
                    google_cast_modal_.devices = res->devices;
                    const int max_f = static_cast<int>(std::min<size_t>(res->devices.size(), 16)) +
                                      (google_cast_modal_.supports_external_display_settings ? 2 : 1);
                    google_cast_modal_.focus = std::clamp(google_cast_modal_.focus, 0, max_f);
                    sync_google_cast_modal_anim_atomic_locked();
                    mark_ui_dirty();
                }
            } else if (res->kind == application::GoogleCastRpcOp::StartSession) {
                if (!apply) {
                    if (res->ok) stop_stale = true;
                } else if (res->ok) {
                    // Re-verify live Cast session state so an immediate remote error/disconnect
                    // between worker start and UI drain never enters a dead controller screen.
                    const cast::CastSessionStatus live_now =
                        google_cast_ ? google_cast_->status() : cast::CastSessionStatus{};
                    const bool still_live =
                        google_cast_ != nullptr && google_cast_->active() &&
                        live_now.state != cast::CastSessionState::Error &&
                        live_now.state != cast::CastSessionState::Idle;
                    if (!still_live) {
                        google_cast_modal_.connecting = false;
                        google_cast_modal_.busy_message.clear();
                        google_cast_modal_.error =
                            !live_now.error.detail.empty()
                                ? live_now.error.detail
                                : std::string(i18n::tr("Cast session ended"));
                        sync_google_cast_modal_anim_atomic_locked();
                        mark_ui_dirty();
                    } else {
                        google_cast_modal_ = {};
                        google_cast_modal_open_atomic_.store(false, std::memory_order_release);
                        google_cast_modal_animating_atomic_.store(false, std::memory_order_release);
                        google_cast_ctrl_.enter(res->device_name, res->title, live_now.input_route);
                        google_cast_controller_active_.store(true, std::memory_order_release);
                        google_cast_controller_confirm_open_.store(false, std::memory_order_release);
                        screen_ = Screen::GoogleCastController;
                        refresh_input_live_locked();
                        enter_controller = true;
                        mark_ui_dirty();
                    }
                } else {
                    google_cast_modal_.connecting = false;
                    google_cast_modal_.busy_message.clear();
                    google_cast_modal_.error =
                        res->error.empty() ? std::string(i18n::tr("Cast failed")) : res->error;
                    sync_google_cast_modal_anim_atomic_locked();
                    mark_ui_dirty();
                }
            }
        }
        if (stop_stale && google_cast_) {
            enqueue_google_cast_stop_async();
        }
        if (enter_controller && google_cast_controller_change_cb_) {
            google_cast_controller_change_cb_(true);
        }
    }

    // Apply live status updates while Screen::GoogleCastController is active.
    if (live_status.has_value()) {
        bool ended_remotely = false;
        std::string end_msg;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (google_cast_ctrl_.active) {
                ended_remotely = google_cast_ctrl_.apply_status(*live_status);
                if (ended_remotely) {
                    end_msg = !live_status->error.detail.empty()
                                  ? live_status->error.detail
                                  : std::string(i18n::tr("Cast session ended"));
                }
                mark_ui_dirty();
            }
        }
        if (ended_remotely) {
            stop_google_cast_session(true);
            std::lock_guard<std::mutex> lock(m_);
            toasts_.push("google_cast_end", end_msg, clock_.monotonic_ms(), 5000);
            mark_ui_dirty();
        }
    }
}

bool App::google_cast_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
    if (!google_cast_modal_.open) return false;
    if (k == UiAction::Back || k == UiAction::Exit) {
        close_google_cast_modal_locked();
        return true;
    }
    const int dev_n = static_cast<int>(std::min<size_t>(google_cast_modal_.devices.size(), 16));
    const bool has_ext = google_cast_modal_.supports_external_display_settings;
    const int scan_slot = dev_n;
    const int ext_slot = has_ext ? (dev_n + 1) : -1;
    const int close_slot = dev_n + (has_ext ? 2 : 1);

    if (k == UiAction::Up || k == UiAction::Down || k == UiAction::Left || k == UiAction::Right) {
        const int dx = (k == UiAction::Right) ? 1 : (k == UiAction::Left ? -1 : 0);
        const int dy = (k == UiAction::Down) ? 1 : (k == UiAction::Up ? -1 : 0);
        google_cast_modal_.focus = ui::google_cast_picker_step_focus(
            ui_.layout_mode(), dev_n, has_ext, google_cast_modal_.focus, dx, dy);
        mark_ui_dirty();
        return true;
    }

    if (k == UiAction::Confirm) {
        const int f = std::clamp(google_cast_modal_.focus, 0, close_slot);
        if (f < dev_n) {
            if (!google_cast_modal_.app_id_configured) {
                google_cast_modal_.show_unconfigured_banner = true;
                mark_ui_dirty();
                return true;
            }
            const cast::CastDevice dev = google_cast_modal_.devices[static_cast<size_t>(f)];
            lock.unlock();
            start_google_cast_launch(dev);
            return true;
        }
        if (f == scan_slot) {
            lock.unlock();
            start_google_cast_discover();
            return true;
        }
        if (has_ext && f == ext_slot) {
            lock.unlock();
            if (!platform_.open_system_cast_settings()) {
                std::lock_guard<std::mutex> relock(m_);
                toasts_.push("ext_display_err", i18n::tr("Couldn't open display settings"),
                             clock_.monotonic_ms(), 4000);
                mark_ui_dirty();
            }
            return true;
        }
        if (f == close_slot) {
            close_google_cast_modal_locked();
            return true;
        }
    }
    return true;
}

bool App::google_cast_modal_pointer_locked(int hit_id, std::unique_lock<std::mutex> &lock) {
    if (!google_cast_modal_.open) return false;
    using namespace screens::hit;
    if (hit_id == kGoogleCastModalDismiss || hit_id == kGoogleCastModalClose) {
        close_google_cast_modal_locked();
        return true;
    }
    if (hit_id == kGoogleCastModalPanel) return true;
    if (hit_id == kGoogleCastModalScan) {
        lock.unlock();
        start_google_cast_discover();
        return true;
    }
    if (hit_id == kGoogleCastModalExternalDisplay &&
        google_cast_modal_.supports_external_display_settings) {
        lock.unlock();
        if (!platform_.open_system_cast_settings()) {
            std::lock_guard<std::mutex> relock(m_);
            toasts_.push("ext_display_err", i18n::tr("Couldn't open display settings"),
                         clock_.monotonic_ms(), 4000);
            mark_ui_dirty();
        }
        return true;
    }
    if (hit_id >= kGoogleCastModalDeviceBase && hit_id < kGoogleCastModalDeviceBase + 16) {
        const int idx = hit_id - kGoogleCastModalDeviceBase;
        if (idx >= 0 && idx < static_cast<int>(google_cast_modal_.devices.size())) {
            google_cast_modal_.focus = idx;
            if (!google_cast_modal_.app_id_configured) {
                google_cast_modal_.show_unconfigured_banner = true;
                mark_ui_dirty();
                return true;
            }
            const cast::CastDevice dev = google_cast_modal_.devices[static_cast<size_t>(idx)];
            lock.unlock();
            start_google_cast_launch(dev);
        }
        return true;
    }
    return true;
}

void App::google_cast_controller_key(UiAction k) {
    application::GoogleCastControllerAction act = application::GoogleCastControllerAction::None;
    {
        std::lock_guard<std::mutex> lock(m_);
        const bool was_confirm = google_cast_ctrl_.confirm_open;
        act = google_cast_ctrl_.handle_action(k);
        if (was_confirm && !google_cast_ctrl_.confirm_open) {
            google_cast_confirm_closed_at_seq_.store(
                google_cast_non_confirm_present_seq_.load(std::memory_order_acquire),
                std::memory_order_release);
        }
        google_cast_controller_confirm_open_.store(google_cast_ctrl_.confirm_open,
                                                   std::memory_order_release);
        refresh_input_live_locked();
        mark_ui_dirty();
    }
    if (act == application::GoogleCastControllerAction::OpenConfirm && google_cast_) {
        google_cast_->send_input(GamepadState{});
    } else if (act == application::GoogleCastControllerAction::StopConfirmed) {
        stop_google_cast_session(true);
    }
}

bool App::google_cast_controller_pointer(int hit_id) {
    using namespace screens::hit;
    application::GoogleCastControllerAction act = application::GoogleCastControllerAction::None;
    {
        std::lock_guard<std::mutex> lock(m_);
        const bool was_confirm = google_cast_ctrl_.confirm_open;
        if (google_cast_ctrl_.confirm_open) {
            if (hit_id == kDialogConfirm) {
                google_cast_ctrl_.confirm_focus = 0;
                act = google_cast_ctrl_.handle_action(UiAction::Confirm);
            } else if (hit_id == kDialogCancel) {
                act = google_cast_ctrl_.handle_action(UiAction::Back);
            }
        } else if (hit_id == kGoogleCastControllerStop) {
            act = google_cast_ctrl_.open_confirm();
        }
        if (was_confirm && !google_cast_ctrl_.confirm_open) {
            google_cast_confirm_closed_at_seq_.store(
                google_cast_non_confirm_present_seq_.load(std::memory_order_acquire),
                std::memory_order_release);
        }
        google_cast_controller_confirm_open_.store(google_cast_ctrl_.confirm_open,
                                                   std::memory_order_release);
        refresh_input_live_locked();
        mark_ui_dirty();
    }
    if (act == application::GoogleCastControllerAction::OpenConfirm && google_cast_) {
        google_cast_->send_input(GamepadState{});
    } else if (act == application::GoogleCastControllerAction::StopConfirmed) {
        stop_google_cast_session(true);
    }
    return true;
}

}  // namespace xs::tv::app_detail

#endif  // defined(XC_ENABLE_GOOGLE_CAST) && XC_ENABLE_GOOGLE_CAST
