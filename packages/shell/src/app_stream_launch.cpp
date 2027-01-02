#include "tv_app.hpp"
#include "app_clock_internal.hpp"

namespace xs::tv::app_detail {

namespace {

ui::VideoDisplayRect base_video_fullscreen_for_ui(const ui::Ui &ui) {
    int out_w = ui.output_width();
    int out_h = ui.output_height();
    if (ui.renderer()) {
        int rw = 0, rh = 0;
        SDL_GetRendererOutputSize(ui.renderer(), &rw, &rh);
        if (rw > 0 && rh > 0) {
            out_w = rw;
            out_h = rh;
        }
    }
    return ui::compute_video_fullscreen_rect(ui.form_factor(), out_w, out_h);
}

}  // namespace

void App::set_ndl_display_rect(const screens::PipRect &r) {
    const ui::VideoDisplayRect base = base_video_fullscreen_for_ui(ui_);
    const ui::VideoDisplayRect mapped = ui::map_ui_rect_to_video_canvas(
        r.x, r.y, r.w, r.h, ui_.width(), ui_.height(), base.w, base.h);
    sink_.set_display_area(mapped.x, mapped.y, mapped.w, mapped.h);
}

void App::set_ndl_fullscreen() {
    const ui::VideoDisplayRect base = base_video_fullscreen_for_ui(ui_);
    sink_.set_display_area(base.x, base.y, base.w, base.h);
}

void App::enter_pip_browse() {
    std::unique_lock<std::mutex> lock(m_);
    if (!stream_ || !stream_->running()) return;
    release_pad_locked();
    set_menu_open(false);
    stream_confirm_ = 0;
    session_overlay_ = true;
    pip_live_ = true;
    pip_paused_ = false;
    home_.focus = home_.titles.empty() ? (home_.consoles.empty() && home_.featured.empty() ? -2 : -4) : 1;
    shell_.overlay = screens::Overlay::None;
    shell_.confirm = screens::kConfirmNone;
    shell_.header_focused = true;
    shell_.header_cursor = screens::shell_focus::kHome;
    screen_ = Screen::Home;
    normalize_shell_focus_locked();
    streaming_screen_.store(false, std::memory_order_release);
    refresh_input_live_locked();
    session_use_case_.set_picture_in_picture(true);
    session_use_case_.set_background(false);
    screens::PipRect r = screens::pip_rect(ui_);
    lock.unlock();
    reset_guide_detectors();
    set_ndl_display_rect(r);
    wake_ui();
    LOGI("main", "Session moved to PiP %dx%d at %d,%d; browsing UI", r.w, r.h, r.x, r.y);
}

void App::resume_session() {
    bool ok = false;
    bool paused = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (stream_ && stream_->running()) {
            paused = pip_paused_;
            set_ndl_fullscreen();
            screen_ = Screen::Streaming;
            streaming_screen_.store(true, std::memory_order_release);
            prev_hero_tex_ = nullptr;
            home_.prev_hero_art = nullptr;
            home_.hero_blend = 1.0f;
            motion_.reset_for_streaming();
            set_menu_open(false);
            stream_confirm_ = 0;
            session_overlay_ = false;
            pip_live_ = false;
            pip_paused_ = false;
            stream_idle_kick_ = 0;
            stream_idle_kick_atomic_.store(0, std::memory_order_release);
            drew_transparent_ = false;
            drew_stream_hint_ = false;
            hud_sampler_.reset();
            last_hud_draw_ms_ = 0;
            drawn_hud_mode_ = 0;
            stream_started_ = {};
            drawn_toast_lines_.clear();
            stream_toast_lines_.clear();
            stream_toast_deadline_ms_ = -1;
            last_stats_ = std::chrono::steady_clock::now();
            // Arm the sink before resuming the stream so the resume keyframe request is ready.
            if (paused) sink_.set_background(false);
            session_use_case_.set_picture_in_picture(false);
            session_use_case_.set_background(false);
            refresh_input_live_locked();
            stream_dirty_.store(true, std::memory_order_release);
            ok = true;
        }
    }
    if (!ok) {
        if (stream_live_.load(std::memory_order_acquire) != nullptr) {
            service_stream_events();
            wake_ui();
            return;
        }
        stop_stream();
        show_error("The stream ended", "The session ended while you were in the menu.", "Back");
        on_error_ok_ = [this] { set_screen(Screen::Home); };
        on_error_back_ = [this] { set_screen(Screen::Home); };
    } else {
        reset_guide_detectors();
        ui_.release_cached_layer();
        LOGI("main", "Resumed background session");
    }
    wake_ui();
}

// Same-target requests resume the live session without a Busy screen, worker or new backend
// session. A dead handle is torn down so the caller can start a fresh session instead.
bool App::try_resume_target(const application::SessionTarget &requested) {
    const std::optional<application::SessionTarget> active =
        session_use_case_.active() ? session_use_case_.target() : std::nullopt;
    if (application::resolve_session_intent(active, requested) !=
        application::SessionAction::ResumeExisting)
        return false;
    bool running = false;
    bool preserve_remote = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        running = stream_ && stream_->running();
        if (!running && stream_) {
            const auto why = stream_->end_reason();
            const auto reason =
                why == Stream::EndReason::ConsoleDisconnected
                    ? classify_console_disconnect_reason(stream_->end_detail())
                    : (why == Stream::EndReason::ConnectionLost
                           ? application::DisconnectReason::ConnectionLost
                           : application::DisconnectReason::None);
            preserve_remote = !application::should_delete_remote_session(
                reason, false, platform_.capabilities().stop_stream_on_background);
        }
    }
    if (!running) {
        LOGI("main", "Active %s session handle ended; starting a fresh session",
             requested.source == PlaySource::Console ? "Remote Play" : "cloud");
        stop_stream(!preserve_remote);
        return false;
    }
    if (current() == Screen::Streaming) {
        LOGI("main", "Already streaming the requested %s session; ignoring duplicate start",
             requested.source == PlaySource::Console ? "Remote Play" : "cloud");
        return true;
    }
    LOGI("main", "Resuming existing %s session", requested.source == PlaySource::Console ? "Remote Play" : "cloud");
    resume_session();
    return true;
}

void App::connect_cloud(const Game &t, bool bypass_preflight) {
    if (t.id.empty()) return;
    cancel_tv_approval_prompt();
    if (try_resume_target({PlaySource::Cloud, t.id})) return;
    if (!t.cloud_playable) {
        const Screen back = current();
        show_error("Can't play on Cloud", "This title isn't available to stream on Xbox Cloud Gaming.", "Back");
        on_error_ok_ = [this, back] { set_screen(back); };
        on_error_back_ = [this, back] { set_screen(back); };
        return;
    }
    const bool bypass =
        bypass_preflight || ports::should_bypass_controller_preflight(platform_.capabilities());
    if (!bypass && physical_pads_mask_.load(std::memory_order_acquire) == 0) {
        std::lock_guard<std::mutex> lock(m_);
        preflight_game_ = t;
        preflight_state_.request_launch(false, ui::ControllerPreflightState::TargetKind::Cloud);
        preflight_open_.store(true, std::memory_order_release);
        mark_ui_dirty();
        wake_ui();
        return;
    }
    if (session_use_case_.active())
        LOGI("main", "Stopping active session before starting requested cloud session");
    ui::BusyLaunchMeta meta;
    meta.hero_product_id = t.product_id;
    meta.display_name = game_label(t);
    meta.is_remote_play = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        stream_adapter_.flush_deferred_session_delete_if_different({PlaySource::Cloud, t.id});
        cancel_auto_reconnect_locked(false);
        failure_title_ = "Couldn\xE2\x80\x99t start cloud session";
        on_error_ok_ = [this, t] { connect_cloud(t); };
        on_error_back_ = [this] {
            stream_adapter_.flush_deferred_session_delete();
            set_screen(Screen::Home);
        };
    }
    quiesce_shell_background_for_session();
    run([this, t] { job_connect_cloud(t); }, "Finding a cloud console", true, false, &meta, true);
}

void App::connect_console(const Console &c, bool bypass_preflight) {
    if (c.id.empty()) return;
    cancel_tv_approval_prompt();
    if (try_resume_target({PlaySource::Console, c.id})) return;
    const bool bypass =
        bypass_preflight || ports::should_bypass_controller_preflight(platform_.capabilities());
    if (!bypass && physical_pads_mask_.load(std::memory_order_acquire) == 0) {
        std::lock_guard<std::mutex> lock(m_);
        preflight_console_ = c;
        preflight_state_.request_launch(false, ui::ControllerPreflightState::TargetKind::Console);
        preflight_open_.store(true, std::memory_order_release);
        mark_ui_dirty();
        wake_ui();
        return;
    }
    if (session_use_case_.active())
        LOGI("main", "Stopping active session before starting requested Remote Play session");
    ui::BusyLaunchMeta meta;
    meta.display_name = console_label(c);
    meta.is_remote_play = true;
    meta.console_type = c.type;
    {
        std::lock_guard<std::mutex> lock(m_);
        stream_adapter_.flush_deferred_session_delete_if_different({PlaySource::Console, c.id});
        cancel_auto_reconnect_locked(false);
        failure_title_ = "Couldn\xE2\x80\x99t start Remote Play";
        on_error_ok_ = [this, c] { connect_console(c); };
        on_error_back_ = [this] {
            stream_adapter_.flush_deferred_session_delete();
            set_screen(Screen::Home);
        };
    }
    quiesce_shell_background_for_session();
    run([this, c] { job_connect_console(c); }, "Waking console", true, false, &meta, true);
}

void App::quiesce_shell_background_for_session() {
    stop_boot_chime();
    suspend_background_work();
    {
        std::lock_guard<std::mutex> lock(m_);
        defer_startup_refresh_locked();
    }
    mark_ui_dirty();
}

void App::restart_stream() {
    bool is_cloud = true;
    Game game;
    Console console;
    {
        std::lock_guard<std::mutex> lock(m_);
        is_cloud = stream_kind_cloud_;
        game = stream_game_;
        console = stream_console_;
        if (is_cloud && game.id.empty() && !stream_game_id_.empty()) {
            if (const Game *found = find_game_by_id_locked(stream_game_id_)) game = *found;
        }
        if (!is_cloud && console.id.empty() && !stream_console_id_.empty()) {
            for (const auto &c : consoles_) {
                if (c.id == stream_console_id_) {
                    console = c;
                    break;
                }
            }
        }
        set_menu_open(false);
        stream_confirm_ = 0;
        stream_dialog_focus_ = 1;
    }
    if (is_cloud ? game.id.empty() : console.id.empty()) {
        LOGW("main", "Restart stream ignored: no active stream target");
        return;
    }
    LOGI("main", "Restarting %s stream with current settings (%s)",
         is_cloud ? "cloud" : "Remote Play",
         is_cloud ? game_label(game).c_str() : console_label(console).c_str());
    stop_stream();
    if (is_cloud) {
        connect_cloud(game, true);
    } else {
        connect_console(console, true);
    }
}

void App::restart_console(ConsoleId console_id) {
    set_menu_open(false);
    stream_confirm_ = 0;
    stream_dialog_focus_ = 1;
    stop_stream();
    set_failure_title("Couldn\xE2\x80\x99t restart Xbox");
    on_error_ok_ = [this] {
        set_screen(Screen::Home);
        request_refresh();
    };
    on_error_back_ = [this] {
        set_screen(Screen::Home);
        request_refresh();
    };
    run([this, console_id = std::move(console_id)] { job_restart_console(console_id); }, "Restarting Xbox",
        false);
    last_stats_ = std::chrono::steady_clock::now();
}


std::string App::effective_locale() const {
    int index = std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1);
    std::string l = Settings::kLocales[index];
    if (index == 0 || l == "System") return platform_.system_locale();
    return l;
}

StreamOptions App::make_stream_options(bool console) {
    const bool wants_1440 = settings_.resolution == 4 && platform_.capabilities().modern_decoder;
    const bool supports_1440 = supports_1440p_;
    if (wants_1440 && !supports_1440) {
        LOGW("main", "Video decoder capabilities do not support 2560x1440; falling back to 1080p profile");
    } else if (settings_.resolution == 4 && !platform_.capabilities().modern_decoder) {
        LOGW("main", "Legacy webOS cannot request 1440p; falling back to existing %s profile",
             console ? "720p" : "1080p");
    }
    const application::StreamProfile profile = application::stream_profile_for(
        platform_.capabilities().modern_decoder, console, settings_.resolution, supports_1440);
    StreamOptions opts;
    // Existing Auto/720p/1080p/1080p HQ profiles stay unchanged. 1440p uses the modern web
    // identity (CloudNow xbox-web-www-29.19.17-sdk-10.6.57) with 2560x1440 reported size.
    opts.os_name = profile.os_name;
    opts.width = profile.width;
    opts.height = profile.height;
    opts.modern_web_profile = profile.modern_web;
    opts.resolution_alias = profile.resolution_alias;
    opts.on_resolution_changed = [this](int width, int height) {
        stream_width_.store(width);
        stream_height_.store(height);
        sink_.set_video_info(width, height, settings_.effective_fps(platform_.capabilities().modern_decoder));
    };
    opts.max_fps = settings_.effective_fps(platform_.capabilities().modern_decoder);
    opts.max_kbps = Settings::kBitrates[settings_.bitrate];
    opts.audio_target_ms = settings_.effective_audio_target_ms();
    opts.adaptive_bitrate_mode = adaptive_bitrate_mode_from_int(settings_.adaptive_bitrate);
    opts.locale = effective_locale();
    opts.tz_offset_minutes = platform_.tz_offset_minutes();
    opts.h264_profile = std::clamp(settings_.codec_profile, 0, 2);
    opts.prefer_ipv6 = settings_.prefer_ipv6 != 0;
    opts.allow_modern_input = application::modern_input_allowed(settings_.local_coop != 0);
    opts.link_hint = platform_.link_hint();
    opts.region = console ? auth_.selected_console_region() : auth_.selected_cloud_region();
    opts.backend = sink_.video_backend();
    opts.receive_buffer_kib = static_cast<uint32_t>(std::max(0, platform_.receive_buffer_kib()));
    opts.on_status = [this](const std::string &text) {
        {
            std::lock_guard<std::mutex> lock(m_);
            const bool reconnecting = reconnect_.phase == application::ReconnectPhase::Connecting;
            if (!reconnecting) busy_detail_.clear();
            const std::string separator = " \xC2\xB7 ";
            const std::string queue_prefix = "Waiting for a cloud server";
            const std::string prov_prefix = "Provisioning your cloud session";
            if (text.rfind(queue_prefix, 0) == 0) {
                if (!reconnecting) busy_title_ = "Waiting in queue\xE2\x80\xA6";
                const size_t pos = text.find(separator);
                if (pos != std::string::npos && pos + separator.size() < text.size())
                    busy_meta_.queue_detail = text.substr(pos + separator.size());
            } else if (text.rfind(prov_prefix, 0) == 0) {
                if (!reconnecting) busy_title_ = prov_prefix;
                const size_t pos = text.find(separator);
                if (pos != std::string::npos && pos + separator.size() < text.size())
                    busy_meta_.queue_detail = text.substr(pos + separator.size());
                else
                    busy_meta_.queue_detail.clear();
            } else {
                busy_meta_.queue_detail.clear();
                if (!reconnecting) busy_title_ = text.empty() ? "Connecting stream" : text;
            }
            mark_ui_dirty();
        }
        wake_ui();
    };
    opts.on_wake = [this] { on_session_wake(); };
    return opts;
}

// Worker: publish cached Home when a session and usable snapshot exist, otherwise sign in/load.

void App::abort_started_session() {
    session_use_case_.stop();
    sink_.close();
}

// Worker: publish a freshly started session to the app state, or tear it down on cancel.
void App::finish_stream_start(bool cloud, const ConsoleId &console_id, const std::string &desc) {
    if (!stream_adapter_.stream()) {
        abort_started_session();
        throw std::runtime_error("The stream ended before it started.");
    }
    last_stats_ = std::chrono::steady_clock::now();
    stream_started_ = std::chrono::steady_clock::now();
    stream_shell_ticks_ = 0;
    stream_shell_draws_ = 0;
    stream_session_checks_ = 0;
    stream_idle_kick_ = 0;
    stream_idle_kick_atomic_.store(0, std::memory_order_release);
    stream_toast_lines_.clear();
    stream_toast_deadline_ms_ = -1;
    drew_stream_hint_ = false;
    drawn_toast_lines_.clear();
    hud_sampler_.reset();
    hud_history_.reset();
    last_hud_draw_ms_ = 0;
    drawn_hud_mode_ = 0;
    // Starting a stream suspends non-game shell background refresh.
    suspend_background_work();
    cancel_tv_approval_prompt();
    bool cancelled = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        const bool bg_now = app_backgrounded_.load(std::memory_order_acquire);
        cancelled = cancel_.load(std::memory_order_acquire) ||
                    (bg_now && platform_.capabilities().stop_stream_on_background);
        if (!cancelled) {
            stream_adapter_.set_preserve_remote_on_start_failure(false);
            stream_kind_cloud_ = cloud;
            stream_console_id_ = cloud ? ConsoleId{} : console_id;
            stream_desc_ = desc;
            reconnect_target_cloud_ = cloud;
            reconnect_target_game_ = stream_game_;
            reconnect_target_console_ = stream_console_;
            reconnect_.on_stream_established(clock_.monotonic_ms());
            if (bg_now) {
                // Pause sink and session BEFORE publishing streaming_screen_ = true and releasing
                // m_, so the worker performs no post-publish sink_/session_use_case_ mutations
                // once exclusive ownership transfers to the UI thread.
                app_paused_stream_ = true;
                reconnect_.on_backgrounded(clock_.monotonic_ms(), 0, 0);
                sink_.set_background(true);
                session_use_case_.set_background(true);
            }
            last_diag_stage_ = "stream";
            stream_remaining_playtime_s_ = cloud ? stream_adapter_.remaining_playtime_seconds() : 0;
            session_overlay_ = false;
            pip_live_ = false;
            pip_paused_ = false;
            stream_modern_input_ = stream_ != nullptr && stream_->modern_input();
            stream_local_coop_ = settings_.local_coop != 0;
            game_input_.set_stream_aggregate_pads(stream_modern_input_);
            stream_pad_watch_.reset(physical_pads_mask_.load(std::memory_order_acquire) != 0);
            stream_pad_lost_overlay_.store(false, std::memory_order_release);
            drawn_pad_lost_ = false;
            drawn_pad_lost_pointer_revision_ = 0;
            busy_meta_.clear();
            screen_ = Screen::Streaming;
            streaming_screen_.store(true, std::memory_order_release);
            prev_hero_tex_ = nullptr;
            home_.prev_hero_art = nullptr;
            home_.hero_blend = 1.0f;
            motion_.reset_for_streaming();
            refresh_input_live_locked();
            const uint8_t pad_mask = physical_pads_mask_.load(std::memory_order_acquire);
            const bool effective_coop = application::effective_local_coop(stream_modern_input_);
            const char *fallback_reason =
                application::input_coop_fallback_reason(stream_local_coop_, stream_modern_input_);
            LOGI("input",
                 "Stream input route: %s; aggregation=%s; physical_pads=%d (0x%02x); local_coop_setting=%s; "
                 "requested_local_coop=%s; effective_local_coop=%s; fallback_reason=%s",
                 stream_modern_input_ ? "V2" : "legacy",
                 stream_modern_input_ ? "all controllers -> wire slot 0 (shared Player 1)" : "per-controller wire slots",
                 application::present_pad_count(pad_mask), static_cast<unsigned>(pad_mask),
                 settings_.local_coop ? "on" : "off", stream_local_coop_ ? "on" : "off",
                 effective_coop ? "on" : "off", fallback_reason);
            if (application::local_coop_forced_v2_shared(stream_local_coop_, stream_modern_input_)) {
                LOGW("input",
                     "Local co-op requested but service offered no legacy input; forced to V2 shared wire slot 0 "
                     "(effective_local_coop=off, fallback_reason=%s)",
                     fallback_reason);
            }
        }
    }
    if (cancelled) {
        stream_adapter_.set_preserve_remote_on_start_failure(false);
        abort_started_session();
        throw Stream::Cancelled();
    }
    reset_guide_detectors();
    // Shell notices (coop reset, fresh stream) cross the runtime boundary as an event.
    request_shell_event(shell_event::kStreamStarted | shell_event::kCoop | shell_event::kSession);
}

// Worker: start a cloud session for title `t` -> Streaming.
void App::job_connect_cloud(const Game &t) {
    int aspect_ratio = 0;
    int video_upscaling = 0;
    int video_sharpness_pct = 50;
    {
        std::lock_guard<std::mutex> lock(m_);
        stream_game_id_ = t.id;
        stream_game_ = t;
        stream_console_ = {};
        last_diag_stage_ = "session";
        stream_remaining_playtime_s_ = 0;
        aspect_ratio = settings_.aspect_ratio;
        video_upscaling = settings_.effective_video_upscaling();
        video_sharpness_pct = settings_.effective_video_sharpness_pct();
    }
    StreamOptions opts = make_stream_options(false);
    LOGI("main", "Cloud session locale %s, UTC offset %d min, %dx%d (%s), max %d fps, res %s", opts.locale.c_str(),
         opts.tz_offset_minutes, opts.width, opts.height, opts.os_name.c_str(), opts.max_fps,
         settings_.resolution_label(platform_.capabilities().modern_decoder, supports_1440p_)
             .c_str());
    stream_width_.store(opts.width);
    stream_height_.store(opts.height);
    sink_.set_audio_target_ms(settings_.effective_audio_target_ms());
    sink_.set_video_info(opts.width, opts.height, opts.max_fps);
    sink_.set_aspect_ratio(aspect_ratio);
    sink_.set_video_upscaling(video_upscaling, video_sharpness_pct);
    {
        std::lock_guard<std::mutex> lock(m_);
        if (reconnect_.phase != application::ReconnectPhase::Connecting) {
            busy_title_ = "Starting cloud session";
            busy_detail_.clear();
        }
        busy_meta_.queue_detail.clear();
        if (cancel_) throw Stream::Cancelled();
    }
    // Query /v1/waittime asynchronously so a slow or failing wait-time endpoint never stalls launch.
    std::atomic<bool> wait_done{false};
    std::thread wait_thread;
    JoinGuard wait_join(wait_thread);
    struct WaitCancelGuard {
        std::atomic<bool> &done;
        ~WaitCancelGuard() { done.store(true, std::memory_order_release); }
    } wait_cancel{wait_done};
    wait_thread = std::thread([this, game_id = t.id, &wait_done] {
        http::CancelScope wait_cancel_scope([this, &wait_done] {
            return wait_done.load(std::memory_order_acquire) ||
                   cancel_.load(std::memory_order_acquire);
        });
        auto wait = catalog_.wait_text(game_id);
        if (!wait || wait->empty() || wait_done.load(std::memory_order_acquire) ||
            cancel_.load(std::memory_order_acquire))
            return;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (screen_ == Screen::Busy && busy_meta_.queue_detail.empty()) {
                busy_meta_.queue_detail = *wait;
                mark_ui_dirty();
            }
        }
        wake_ui();
    });
    stream_adapter_.set_options(opts);
    stream_adapter_.set_rumble_callback([this](int index, const RumbleState &rumble) {
        const int level = rumble_atomic_.load(std::memory_order_acquire);
        const int pct = Settings::kRumblePct[std::clamp(level, 0, Settings::kRumbleCount - 1)];
        if (pct <= 0) return;
        if (!platform_.capabilities().supports_rumble) return;
        gamepads_.set_rumble(index, scale_rumble(rumble, pct));
    });
    ports::TransportConfig config;
    config.prefer_ipv6 = opts.prefer_ipv6;
    config.max_kbps = opts.max_kbps;
    auto started = session_use_case_.start_cloud(t.id, config);
    wait_done.store(true, std::memory_order_release);
    if (!started) {
        abort_started_session();
        if (started.error().code == "cancelled") throw Stream::Cancelled();
        throw std::runtime_error(started.error().message_key);
    }
    finish_stream_start(true, ConsoleId{}, game_label(t));
}

// Worker: ask Xbox SmartGlass to restart the linked console after the stream stopped.
void App::job_restart_console(const ConsoleId &console_id) {
    auto result = console_control_.restart_console(console_id);
    if (result) {
        show_error("Restarting Xbox",
                   "Your console is restarting. It will be back online in about a minute.", "OK");
        return;
    }
    show_error("Couldn\xE2\x80\x99t restart Xbox", result.error().message_key, "OK");
}

// Worker: start a Remote Play session on console `c` -> Streaming.
void App::job_connect_console(const Console &c) {
    int aspect_ratio = 0;
    int video_upscaling = 0;
    int video_sharpness_pct = 50;
    {
        std::lock_guard<std::mutex> lock(m_);
        stream_console_ = c;
        stream_game_ = {};
        stream_game_id_.clear();
        last_diag_stage_ = "session";
        aspect_ratio = settings_.aspect_ratio;
        video_upscaling = settings_.effective_video_upscaling();
        video_sharpness_pct = settings_.effective_video_sharpness_pct();
    }
    StreamOptions opts = make_stream_options(true);
    LOGI("main", "Remote Play locale %s, UTC offset %d min, %dx%d (%s), max %d fps, res %s", opts.locale.c_str(),
         opts.tz_offset_minutes, opts.width, opts.height, opts.os_name.c_str(), opts.max_fps,
         settings_.resolution_label(platform_.capabilities().modern_decoder, supports_1440p_)
             .c_str());
    stream_width_.store(opts.width);
    stream_height_.store(opts.height);
    sink_.set_audio_target_ms(settings_.effective_audio_target_ms());
    sink_.set_video_info(opts.width, opts.height, opts.max_fps);
    sink_.set_aspect_ratio(aspect_ratio);
    sink_.set_video_upscaling(video_upscaling, video_sharpness_pct);
    {
        std::lock_guard<std::mutex> lock(m_);
        if (reconnect_.phase != application::ReconnectPhase::Connecting) {
            busy_title_ = "Waking console";
            busy_detail_.clear();
        }
        busy_meta_.queue_detail.clear();
        if (cancel_) throw Stream::Cancelled();
    }
    stream_adapter_.set_options(opts);
    stream_adapter_.set_rumble_callback([this](int index, const RumbleState &rumble) {
        const int level = rumble_atomic_.load(std::memory_order_acquire);
        const int pct = Settings::kRumblePct[std::clamp(level, 0, Settings::kRumbleCount - 1)];
        if (pct <= 0) return;
        if (!platform_.capabilities().supports_rumble) return;
        gamepads_.set_rumble(index, scale_rumble(rumble, pct));
    });
    ports::TransportConfig config;
    config.prefer_ipv6 = opts.prefer_ipv6;
    config.max_kbps = opts.max_kbps;
    auto started = session_use_case_.start_console(c.id, config);
    if (!started) {
        abort_started_session();
        if (started.error().code == "cancelled") throw Stream::Cancelled();
        throw std::runtime_error(started.error().message_key);
    }
    finish_stream_start(false, c.id, console_label(c));
}

// Shell-side reaction to a session/game event. Called only when the session mailbox woke the
// shell or while a visible stream overlay needs its idle countdown refreshed; never per tick
// while pure gameplay is dormant.

}  // namespace xs::tv::app_detail
