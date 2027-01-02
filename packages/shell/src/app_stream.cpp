#include "tv_app.hpp"
#include "app_clock_internal.hpp"

namespace xs::tv::app_detail {

void App::cancel_auto_reconnect_locked(bool flush_deferred_delete) {
    reconnect_.cancel();
    reconnect_target_cloud_ = true;
    reconnect_target_game_ = {};
    reconnect_target_console_ = {};
    stream_adapter_.set_preserve_remote_on_start_failure(false);
    if (flush_deferred_delete) stream_adapter_.flush_deferred_session_delete();
}

void App::dismiss_shell_modals_for_reconnect_locked() {
    preflight_state_.close();
    preflight_open_.store(false, std::memory_order_release);
    shell_.overlay = screens::Overlay::None;
    shell_.confirm = screens::kConfirmNone;
    shell_.dialog_focus = 1;
    settings_confirm_action_ = 0;
    pair_state_.confirm_unpair = false;
    close_cast_modal_locked();
    close_google_cast_modal_locked();
    (void)close_tv_companion_pair_modal_locked();
    (void)close_tv_approval_modal_locked();
    close_update_dialog_locked();
    close_rollback_dialog_locked();
    close_diagnostics_dialog_locked();
}

void App::enter_reconnect_busy_locked(bool cloud, const Game &game, const Console &console,
                                      const std::string &target_name, const std::string &detail) {
    dismiss_shell_modals_for_reconnect_locked();
    ui::BusyLaunchMeta meta;
    if (cloud) {
        meta.hero_product_id = game.product_id;
        meta.display_name = target_name;
        meta.is_remote_play = false;
    } else {
        meta.display_name = target_name;
        meta.is_remote_play = true;
        meta.console_type = console.type;
    }
    busy_meta_.apply_for_run(&meta);
    launch_progress_.reset();
    busy_title_ = "Reconnecting to your session...";
    busy_detail_ = detail;
    busy_show_log_ = false;
    run_error_show_log_ = true;
    cancel_ = false;
    after_cancel_ = false;
    screen_ = Screen::Busy;
    streaming_screen_.store(false, std::memory_order_release);
    refresh_input_live_locked();
}

std::string App::format_reconnect_detail(int attempt, int max_attempts,
                                         const std::string &target_name) const {
    if (attempt >= 2 && max_attempts >= 2) {
        std::string attempt_str = i18n::tr_replace(
            "Attempt {attempt} of {max}", "{attempt}", std::to_string(attempt));
        const std::string max_val = std::to_string(max_attempts);
        size_t pos = 0;
        while ((pos = attempt_str.find("{max}", pos)) != std::string::npos) {
            attempt_str.replace(pos, 5, max_val);
            pos += max_val.size();
        }
        if (!target_name.empty()) return target_name + " \xC2\xB7 " + attempt_str;
        return attempt_str;
    }
    return target_name;
}

void App::show_stream_ended_error(bool cloud, bool console_disconnected, const std::string &detail,
                                  const Game &game, const Console &console) {
    std::string text = console_disconnected
                           ? (cloud ? "Your cloud session ended." : "Your Xbox ended the stream.")
                           : (cloud ? "The connection to your cloud session was lost."
                                    : "The connection to your Xbox was lost.");
    if (!detail.empty()) text += "\n\n" + std::string(i18n::tr("Reason given")) + ": " + detail;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (cloud && !game.id.empty()) {
            on_error_ok_ = [this, game] { connect_cloud(game, true); };
        } else if (!cloud && !console.id.empty()) {
            on_error_ok_ = [this, console] { connect_console(console, true); };
        } else {
            on_error_ok_ = [this] { set_screen(Screen::Home); };
        }
        on_error_back_ = [this] {
            stream_adapter_.flush_deferred_session_delete();
            set_screen(Screen::Home);
        };
    }
    show_error("The stream ended", text, "Reconnect");
}

void App::sync_stream_keep_alive() {
    if (std::this_thread::get_id() != ui_thread_id_) return;
    bool want = false;
    if (!platform_.capabilities().stop_stream_on_background) {
        std::lock_guard<std::mutex> lock(m_);
        const bool published = streaming_screen_.load(std::memory_order_acquire) || session_overlay_;
        want = published && stream_ != nullptr && stream_->running();
    }
    if (want == stream_keep_alive_active_) return;
    stream_keep_alive_active_ = want;
    platform_.set_stream_keep_alive(want);
}

void App::service_auto_reconnect() {
    if (app_backgrounded_.load(std::memory_order_acquire) || quit_.load(std::memory_order_acquire))
        return;
    if (!worker_.finished() || worker_.has_pending()) return;
    bool ready = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (screen_ != Screen::Busy) return;
        ready = reconnect_.poll_backoff_ready(clock_.monotonic_ms());
    }
    if (ready) launch_auto_reconnect_attempt();
}

void App::launch_auto_reconnect_attempt() {
    bool is_cloud = true;
    Game game;
    Console console;
    int attempt = 1;
    int max_attempts = application::kDefaultMaxAutoReconnectAttempts;
    {
        std::lock_guard<std::mutex> lock(m_);
        is_cloud = reconnect_target_cloud_;
        game = reconnect_target_game_;
        console = reconnect_target_console_;
        attempt = std::max(1, reconnect_.attempts_used);
        max_attempts = reconnect_.max_attempts;
    }
    if (is_cloud ? game.id.empty() : console.id.empty()) {
        {
            std::lock_guard<std::mutex> lock(m_);
            cancel_auto_reconnect_locked(true);
        }
        set_screen(Screen::Home);
        return;
    }
    ui::BusyLaunchMeta meta;
    if (is_cloud) {
        meta.hero_product_id = game.product_id;
        meta.display_name = game_label(game);
        meta.is_remote_play = false;
    } else {
        meta.display_name = console_label(console);
        meta.is_remote_play = true;
        meta.console_type = console.type;
    }
    const std::string detail = format_reconnect_detail(attempt, max_attempts, meta.display_name);
    LOGI("main", "Auto-reconnecting %s session (attempt %d/%d: %s)",
         is_cloud ? "cloud" : "Remote Play", attempt, max_attempts, meta.display_name.c_str());
    {
        std::lock_guard<std::mutex> lock(m_);
        failure_title_ = "The stream ended";
        if (is_cloud) {
            on_error_ok_ = [this, game] { connect_cloud(game, true); };
        } else {
            on_error_ok_ = [this, console] { connect_console(console, true); };
        }
        on_error_back_ = [this] {
            stream_adapter_.flush_deferred_session_delete();
            set_screen(Screen::Home);
        };
    }
    const bool preserve_on_failure =
        !platform_.capabilities().stop_stream_on_background && attempt < max_attempts;
    stream_adapter_.set_preserve_remote_on_start_failure(preserve_on_failure);
    quiesce_shell_background_for_session();
    run(
        [this, is_cloud, game, console, detail, target_name = meta.display_name] {
            {
                std::lock_guard<std::mutex> lock(m_);
                if (cancel_.load(std::memory_order_acquire)) throw Stream::Cancelled();
                busy_title_ = "Reconnecting to your session...";
                busy_detail_ = detail;
                mark_ui_dirty();
            }
            wake_ui();
            try {
                if (is_cloud) job_connect_cloud(game);
                else job_connect_console(console);
            } catch (const Stream::Cancelled &) {
                stream_adapter_.set_preserve_remote_on_start_failure(false);
                throw;
            } catch (const std::exception &e) {
                stream_adapter_.set_preserve_remote_on_start_failure(false);
                if (cancel_.load(std::memory_order_acquire)) throw Stream::Cancelled();
                LOGW("main", "Auto-reconnect attempt failed: %s", e.what());
                application::DisconnectDecision next;
                {
                    std::lock_guard<std::mutex> lock(m_);
                    if (cancel_.load(std::memory_order_acquire)) throw Stream::Cancelled();
                    next = reconnect_.on_reconnect_launch_failed(
                        platform_.capabilities().stop_stream_on_background,
                        app_backgrounded_.load(std::memory_order_acquire), clock_.monotonic_ms());
                    if (next.disposition == application::DisconnectDisposition::DeferUntilForeground) {
                        busy_title_ = "Reconnecting to your session...";
                        busy_detail_ = target_name;
                        set_boot_target_screen_locked(Screen::Busy);
                        streaming_screen_.store(false, std::memory_order_release);
                        mark_ui_dirty();
                    } else if (next.disposition ==
                               application::DisconnectDisposition::ScheduleForegroundRetry) {
                        busy_title_ = "Reconnecting to your session...";
                        busy_detail_ =
                            format_reconnect_detail(next.attempt_number, next.max_attempts, target_name);
                        set_boot_target_screen_locked(Screen::Busy);
                        streaming_screen_.store(false, std::memory_order_release);
                        mark_ui_dirty();
                    } else {
                        cancel_auto_reconnect_locked(true);
                    }
                }
                if (next.disposition == application::DisconnectDisposition::DeferUntilForeground ||
                    next.disposition == application::DisconnectDisposition::ScheduleForegroundRetry) {
                    wake_ui();
                    return;
                }
                show_stream_ended_error(is_cloud, false, e.what(), game, console);
            }
        },
        "Reconnecting to your session...", false, false, &meta, true, detail);
}

void App::service_stream_events() {
    // During Busy/startup the worker owns the start result; only a published session (full
    // stream or PiP browsing) hands session events to the shell.
    if (!streaming_screen_.load(std::memory_order_acquire) && !session_overlay_) return;
    Stream *stream = stream_live_.load(std::memory_order_acquire);
    if (!stream) return;
    stream_session_checks_++;
    if (!stream->running()) {
        const auto why = stream->end_reason();
        const std::string raw_detail = stream->end_detail();
        const std::string detail = describe_console_disconnect(raw_detail);  // before stop_stream() frees it
        const StreamStats snap = stream->stats();
        const auto reason =
            why == Stream::EndReason::ConsoleDisconnected
                ? classify_console_disconnect_reason(raw_detail)
                : (why == Stream::EndReason::ConnectionLost
                       ? application::DisconnectReason::ConnectionLost
                       : application::DisconnectReason::None);
        const bool backgrounded = app_backgrounded_.load(std::memory_order_acquire);
        LOGI("main", "Stream ended (end_reason=%d, classified=%d, bg=%d)",
             static_cast<int>(why), static_cast<int>(reason), backgrounded ? 1 : 0);

        bool cloud = true;
        Game game;
        Console console;
        std::string target_name;
        application::DisconnectDecision decision;
        {
            std::lock_guard<std::mutex> lock(m_);
            cloud = stream_kind_cloud_;
            game = stream_game_;
            console = stream_console_;
            if (cloud && game.id.empty() && !stream_game_id_.empty()) {
                if (const Game *found = find_game_by_id_locked(stream_game_id_)) game = *found;
            }
            if (!cloud && console.id.empty() && !stream_console_id_.empty()) {
                for (const auto &c : consoles_) {
                    if (c.id == stream_console_id_) {
                        console = c;
                        break;
                    }
                }
            }
            if (cloud && game.id.empty() && !reconnect_target_game_.id.empty()) {
                game = reconnect_target_game_;
            }
            if (!cloud && console.id.empty() && !reconnect_target_console_.id.empty()) {
                console = reconnect_target_console_;
            }
            target_name = cloud ? game_label(game) : console_label(console);
            if (!reconnect_.has_target && (cloud ? !game.id.empty() : !console.id.empty())) {
                reconnect_.has_target = true;
                reconnect_target_cloud_ = cloud;
                reconnect_target_game_ = game;
                reconnect_target_console_ = console;
            }
            decision = reconnect_.on_disconnect(
                reason, platform_.capabilities().stop_stream_on_background, backgrounded,
                clock_.monotonic_ms(), snap.video_frames,
                static_cast<int64_t>(snap.video_flowing_ms));
        }

        if (decision.disposition == application::DisconnectDisposition::DeferUntilForeground ||
            decision.disposition == application::DisconnectDisposition::ScheduleForegroundRetry) {
            const bool deferred =
                decision.disposition == application::DisconnectDisposition::DeferUntilForeground;
            if (deferred) {
                LOGI("main", "Transient drop while backgrounded; preserving remote session and deferring reconnect");
            } else {
                LOGI("main",
                     "Transient drop in foreground; preserving remote session and retrying (%d/%d in %lld ms)",
                     decision.attempt_number, decision.max_attempts,
                     static_cast<long long>(decision.delay_ms));
            }
            stop_stream(false, true);
            {
                std::lock_guard<std::mutex> lock(m_);
                const std::string busy_detail =
                    deferred ? target_name
                             : format_reconnect_detail(decision.attempt_number, decision.max_attempts,
                                                       target_name);
                enter_reconnect_busy_locked(cloud, game, console, target_name, busy_detail);
            }
            refresh_background_gate();
            mark_ui_dirty();
            wake_ui();
            return;
        }

        stop_stream(decision.delete_remote_session, false);
        show_stream_ended_error(cloud, why == Stream::EndReason::ConsoleDisconnected, detail, game,
                                console);
        return;
    }
    if (!app_backgrounded_.load(std::memory_order_acquire)) {
        const StreamStats snap = stream->stats();
        if (snap.video_frames > 0) {
            std::lock_guard<std::mutex> lock(m_);
            (void)reconnect_.note_healthy_playback(clock_.monotonic_ms(), snap.video_frames,
                                                   static_cast<int64_t>(snap.video_flowing_ms));
        }
    }
    if (sink_.failed()) {
        stop_stream(true, false);
        show_error("Couldn\xE2\x80\x99t start the video", "The TV\xE2\x80\x99s video decoder failed to open.");
        return;
    }
    if (session_overlay_ && stream_ && !pip_paused_ && sink_.take_pip_failure()) {
        pip_paused_ = true;
        pip_live_ = false;
        sink_.set_background(true);
        session_use_case_.set_background(true);
        mark_ui_dirty();
        LOGW("main", "NDL video plane cannot resize; pausing stream while browsing");
    }
    const int idle = stream->idle_kick_seconds();
    if (idle != stream_idle_kick_) {
        stream_idle_kick_ = idle;
        stream_idle_kick_atomic_.store(idle, std::memory_order_release);
        if (streaming_screen_.load(std::memory_order_acquire))
            mark_stream_dirty();
        else
            mark_ui_dirty();
    }
    if (ports::log_debug_enabled() && std::chrono::steady_clock::now() - last_stats_ > std::chrono::seconds(5)) {
        log_stats(stream_adapter_, sink_);
        last_stats_ = std::chrono::steady_clock::now();
    }
}

// V2 sessions aggregate every active physical controller into wire slot 0. Normal 2+ pad play
// with Local co-op off shows the shared-Player-1 notice; a Local co-op request forced onto a
// V2-only service shows a distinct legacy-unavailable notice once per session episode.
void App::service_coop_notice(bool reset) {
    std::lock_guard<std::mutex> lock(m_);
    bool changed = reset;
    if (reset) {
        active_coop_notice_ = application::InputCoopNotice::None;
        toasts_.dismiss("coop_share");
        toasts_.dismiss("coop_forced_v2");
        toasts_.dismiss("coop_restart");
    }
    const uint8_t pads_mask = physical_pads_mask_.load(std::memory_order_acquire);
    const application::InputCoopNotice notice = application::input_coop_notice(
        stream_ != nullptr, stream_local_coop_, stream_modern_input_, pads_mask);
    if (notice == active_coop_notice_) {
        if (changed) {
            mark_ui_dirty();
            if (streaming_screen_.load(std::memory_order_acquire)) mark_stream_dirty();
        }
        return;
    }
    if (active_coop_notice_ == application::InputCoopNotice::SharedPlayerOne) toasts_.dismiss("coop_share");
    if (active_coop_notice_ == application::InputCoopNotice::LocalCoopUnavailableV2)
        toasts_.dismiss("coop_forced_v2");
    active_coop_notice_ = notice;
    if (notice == application::InputCoopNotice::SharedPlayerOne) {
        LOGW("input",
             "V2 single-player aggregation: %d physical controllers share wire slot 0 (requested_local_coop=off, "
             "effective_local_coop=off, fallback_reason=%s); enable Local co-op and restart for separate players",
             application::present_pad_count(pads_mask),
             application::input_coop_fallback_reason(false, true));
        toasts_.push("coop_share",
                     i18n::tr("Controllers share Player 1 because Local co-op is off. Turn on Local co-op in "
                              "Settings and restart the session for separate players."),
                     clock_.monotonic_ms(), 10000);
    } else if (notice == application::InputCoopNotice::LocalCoopUnavailableV2) {
        LOGW("input",
             "Local co-op requested but service offered no legacy input; controllers share wire slot 0 "
             "(requested_local_coop=on, effective_local_coop=off, fallback_reason=%s, physical_pads=%d)",
             application::input_coop_fallback_reason(true, true), application::present_pad_count(pads_mask));
        toasts_.push("coop_forced_v2",
                     i18n::tr("Local co-op is unavailable because this service only offers V2 input. Controllers "
                              "share Player 1 for this session; restart when legacy input is available."),
                     clock_.monotonic_ms(), 10000);
    }
    mark_ui_dirty();
    if (streaming_screen_.load(std::memory_order_acquire)) mark_stream_dirty();
}

// Caches the shell-visible toast overlay for the streaming path. Only runs on events or the
// toast deadline; the transparent stream path reads the cache without locking or copying per tick.
void App::sync_stream_toasts(bool advance) {
    std::vector<std::string> lines;
    int64_t remaining = -1;
    {
        std::lock_guard<std::mutex> lock(m_);
        const bool visible = toast_visible_locked();
        if (advance) toasts_.advance(clock_.monotonic_ms(), visible);
        if (visible && !toasts_.empty()) {
            remaining = toast_remaining_ms_locked();
            for (const auto &entry : toasts_.entries()) lines.push_back(entry.text);
        }
    }
    if (lines != stream_toast_lines_) {
        stream_toast_lines_ = std::move(lines);
        mark_stream_dirty();
    }
    stream_toast_deadline_ms_ = remaining >= 0 ? steady_now_ms() + remaining : -1;
}

// Main thread only, with the worker finished or not touching the stream.
void App::service_stream_pad_watch() {
    bool changed = false;
    bool open = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (stream_ == nullptr) return;
        changed = stream_pad_watch_.update(physical_pads_mask_.load(std::memory_order_acquire) != 0);
        open = stream_pad_watch_.overlay_open;
    }
    stream_pad_lost_overlay_.store(open, std::memory_order_release);
    if (changed) {
        if (!open && !menu_open_) clear_pointer_hover();
        if (streaming_screen_.load(std::memory_order_acquire)) mark_stream_dirty();
    }
}

void App::stop_stream(bool delete_session, bool preserve_reconnect) {
    {
        std::lock_guard<std::mutex> lock(m_);
        stream_ = nullptr;
        stream_live_.store(nullptr, std::memory_order_release);
        streaming_screen_.store(false, std::memory_order_release);
        stream_modern_input_ = false;
        stream_local_coop_ = false;
        stream_idle_kick_ = 0;
        stream_idle_kick_atomic_.store(0, std::memory_order_release);
        stream_pad_watch_.reset(false);
        stream_pad_lost_overlay_.store(false, std::memory_order_release);
        drawn_pad_lost_ = false;
        drawn_pad_lost_pointer_revision_ = 0;
        if (!preserve_reconnect) {
            busy_meta_.clear();
            cancel_auto_reconnect_locked(delete_session);
        }
        active_coop_notice_ = application::InputCoopNotice::None;
        toasts_.dismiss("coop_share");
        toasts_.dismiss("coop_forced_v2");
        toasts_.dismiss("coop_restart");
        game_input_.set_stream_sink({});
        game_input_.set_stream_aggregate_pads(false);
        refresh_input_live_locked();
    }
    remote_pad_.clear();
    pad_buttons_ = 0;
    game_input_.set_remote_buttons(0);
    set_menu_open(false);
    stream_confirm_ = 0;
    stream_dialog_focus_ = 1;
    stream_kind_cloud_ = true;
    stream_console_id_.clear();
    stream_game_id_.clear();
    stream_game_ = {};
    stream_console_ = {};
    stream_remaining_playtime_s_ = 0;
    reset_guide_detectors();
    stream_menu_tab_ = screens::guide_tab::kPrimary;
    stream_social_view_.scroll = 0;
    stream_social_view_.tab_bar_focused = false;
    stream_desc_.clear();
    stream_started_ = {};
    stream_toast_lines_.clear();
    stream_toast_deadline_ms_ = -1;
    drawn_toast_lines_.clear();
    drew_transparent_ = false;
    drew_stream_hint_ = false;
    drew_idle_ = 0;
    hud_sampler_.reset();
    hud_history_.reset();
    last_hud_draw_ms_ = 0;
    drawn_hud_mode_ = 0;
    session_overlay_ = false;
    pip_live_ = false;
    pip_paused_ = false;
    app_paused_stream_ = false;
    session_use_case_.stop(delete_session);
    sink_.close();
    sync_stream_keep_alive();
    if (stream_shell_ticks_ > 0) {
        LOGI("perf", "Stream runtime: main-loop ticks=%llu shell draws=%llu session checks=%llu",
             static_cast<unsigned long long>(stream_shell_ticks_),
             static_cast<unsigned long long>(stream_shell_draws_),
             static_cast<unsigned long long>(stream_session_checks_));
        stream_shell_ticks_ = 0;
        stream_shell_draws_ = 0;
        stream_session_checks_ = 0;
    }
    wake_ui();
}

void App::sync_accessibility_locked() {
    ui_.set_accessibility(settings_.high_contrast != 0, settings_.text_scale);
}

void App::start_social_worker_locked() {
    if (!social_ || social_thread_.joinable()) return;
    social_stop_ = false;
    social_thread_done_.store(false, std::memory_order_release);
    social_thread_ = std::thread([this] {
        ThreadDoneGuard done{social_thread_done_};
        for (;;) {
            SocialJob job;
            {
                std::unique_lock<std::mutex> slock(social_mutex_);
                social_cv_.wait(slock, [this] { return social_stop_ || !social_jobs_.empty(); });
                if (social_stop_) return;
                job = std::move(social_jobs_.front());
                social_jobs_.pop_front();
                if (job.epoch != social_epoch_.load(std::memory_order_acquire)) continue;
                social_job_active_ = true;
                social_job_running_.store(true, std::memory_order_release);
            }
            struct SocialJobActiveGuard {
                App *app;
                ~SocialJobActiveGuard() {
                    {
                        std::lock_guard<std::mutex> slock(app->social_mutex_);
                        app->social_job_active_ = false;
                        app->social_job_running_.store(false, std::memory_order_release);
                    }
                    app->social_idle_cv_.notify_all();
                    app->wake_ui();
                }
            } active_guard{this};
            http::CancelScope cancel_scope([this, epoch = job.epoch] {
                return social_cancel_.load(std::memory_order_acquire) ||
                       epoch != social_epoch_.load(std::memory_order_acquire);
            });
            if (job.kind == SocialJobKind::Achievements) {
                auto res = social_->fetch_recent_achievements(25);
                std::lock_guard<std::mutex> lock(m_);
                if (job.epoch != social_epoch_.load(std::memory_order_acquire)) continue;
                shell_.social.achievements_loading = false;
                if (res) {
                    shell_.social.achievements = *res;
                    shell_.social.achievements_loaded = true;
                    shell_.social.achievements_unavailable = false;
                    achievements_fetched_ms_ = clock_.monotonic_ms();
                    refresh_social_recency_locked();
                    if (screen_ == Screen::GameDetail && !detail_game_.id.empty())
                        maybe_fetch_playtime_locked(detail_game_);
                } else {
                    shell_.social.achievements_unavailable = true;
                }
                stream_social_view_.achievements = shell_.social.achievements;
                stream_social_view_.achievements_loading = shell_.social.achievements_loading;
                stream_social_view_.achievements_loaded = shell_.social.achievements_loaded;
                stream_social_view_.achievements_unavailable = shell_.social.achievements_unavailable;
                if (streaming_screen_.load(std::memory_order_acquire)) mark_stream_dirty();
                wake_ui();
            } else if (job.kind == SocialJobKind::Friends) {
                auto res = social_->fetch_friends(40);
                std::lock_guard<std::mutex> lock(m_);
                if (job.epoch != social_epoch_.load(std::memory_order_acquire)) continue;
                shell_.social.friends_loading = false;
                if (res) {
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
                    application::apply_preview_identity(*res);
#endif
                    shell_.social.friends = *res;
                    shell_.social.friends_loaded = true;
                    shell_.social.friends_unavailable = false;
                    friends_fetched_ms_ = clock_.monotonic_ms();
                } else {
                    shell_.social.friends_unavailable = true;
                }
                stream_social_view_.friends = shell_.social.friends;
                stream_social_view_.friends_loading = shell_.social.friends_loading;
                stream_social_view_.friends_loaded = shell_.social.friends_loaded;
                stream_social_view_.friends_unavailable = shell_.social.friends_unavailable;
                if (streaming_screen_.load(std::memory_order_acquire)) mark_stream_dirty();
                wake_ui();
            } else if (job.kind == SocialJobKind::Playtime && !job.title_id.empty()) {
                auto res = social_->fetch_playtimes({job.title_id});
                std::lock_guard<std::mutex> lock(m_);
                if (job.epoch != social_epoch_.load(std::memory_order_acquire)) continue;
                if (res) {
                    for (const auto &pt : *res) {
                        if (pt.title_id.empty()) continue;
                        playtime_minutes_cache_[pt.title_id] = pt.minutes_played;
                        if (!job.game_id.empty())
                            playtime_minutes_cache_[job.game_id] = pt.minutes_played;
                        if (screen_ == Screen::GameDetail &&
                            (detail_game_.id == pt.title_id || detail_game_.id == job.game_id)) {
                            detail_.total_playtime_minutes = pt.minutes_played;
                            mark_ui_dirty();
                        }
                    }
                }
                wake_ui();
            } else if (job.kind == SocialJobKind::OwnPresence) {
                auto res = social_->fetch_own_presence();
                std::lock_guard<std::mutex> lock(m_);
                if (job.epoch != social_epoch_.load(std::memory_order_acquire)) continue;
                own_presence_loading_ = false;
                if (res) {
                    shell_.own_presence = *res;
                    own_presence_fetched_ms_ = clock_.monotonic_ms();
                } else {
                    shell_.own_presence = OwnPresenceStatus::Unknown;
                    own_presence_fetched_ms_ = 0;
                }
                mark_ui_dirty();
                wake_ui();
            }
        }
    });
}

void App::refresh_social_recency_locked() {
    if (shell_.social.achievements.empty()) return;
    bool changed = application::apply_social_recency(all_titles_, shell_.social.achievements);
    if (application::apply_social_recency(recent_titles_, shell_.social.achievements)) changed = true;
    if (application::apply_social_recency(library_titles_, shell_.social.achievements)) changed = true;
    if (!detail_game_.id.empty() &&
        application::apply_social_recency(detail_game_, shell_.social.achievements)) {
        detail_.tile.last_played_epoch = detail_game_.last_played_epoch;
        changed = true;
    }
    if (!changed) return;
    auto refresh_tiles = [this](std::vector<screens::TitleTile> &tiles) {
        for (auto &tile : tiles)
            for (const auto &game : all_titles_)
                if (game.id == tile.game_id) {
                    if (game.last_played_epoch > tile.last_played_epoch)
                        tile.last_played_epoch = game.last_played_epoch;
                    break;
                }
    };
    refresh_tiles(home_.titles);
    refresh_tiles(home_.featured);
    refresh_tiles(library_.titles);
    if (shell_.has_last_played) {
        for (const auto &game : all_titles_)
            if (game.id == shell_.last_played.game_id) {
                if (game.last_played_epoch > shell_.last_played.last_played_epoch)
                    shell_.last_played.last_played_epoch = game.last_played_epoch;
                break;
            }
    }
    mark_ui_dirty();
}

void App::cancel_social_jobs() {
    social_cancel_.store(true, std::memory_order_release);
    social_epoch_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> slock(social_mutex_);
        social_jobs_.clear();
    }
    social_cv_.notify_all();
}

void App::quiesce_social_worker() {
    cancel_social_jobs();
    // On Tizen/Emscripten nonblocking mode, defer_ui_worker_transition(..., true) already waits
    // for social_job_running_ == false without blocking the browser event loop.
    if (nonblocking_wait_) return;
    std::unique_lock<std::mutex> slock(social_mutex_);
    social_idle_cv_.wait(slock, [this] { return !social_job_active_ || social_stop_; });
}

bool App::stop_social_worker() {
    social_cancel_.store(true, std::memory_order_release);
    social_epoch_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> slock(social_mutex_);
        social_stop_ = true;
        social_jobs_.clear();
    }
    social_cv_.notify_all();
    social_idle_cv_.notify_all();
    return join_or_detach_thread(social_thread_, nonblocking_wait_,
                                 social_thread_done_.load(std::memory_order_acquire));
}

void App::maybe_fetch_achievements_locked() {
    if (!social_) {
        shell_.social.achievements_unavailable = true;
        stream_social_view_.achievements_unavailable = true;
        return;
    }
    if (shell_.social.achievements_loading) return;
    const int64_t now_ms = clock_.monotonic_ms();
    if (shell_.social.achievements_loaded && achievements_fetched_ms_ > 0 &&
        now_ms - achievements_fetched_ms_ < 60000)
        return;
    shell_.social.achievements_loading = true;
    shell_.social.achievements_unavailable = false;
    stream_social_view_.achievements_loading = true;
    stream_social_view_.achievements_unavailable = false;
    const uint32_t epoch = social_epoch_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> slock(social_mutex_);
        if (social_stop_) return;
        social_cancel_.store(false, std::memory_order_release);
        social_jobs_.push_back({SocialJobKind::Achievements, epoch, {}, {}});
    }
    start_social_worker_locked();
    social_cv_.notify_one();
}

void App::maybe_fetch_friends_locked() {
    if (!social_) {
        shell_.social.friends_unavailable = true;
        stream_social_view_.friends_unavailable = true;
        return;
    }
    if (shell_.social.friends_loading) return;
    const int64_t now_ms = clock_.monotonic_ms();
    if (shell_.social.friends_loaded && friends_fetched_ms_ > 0 &&
        now_ms - friends_fetched_ms_ < 60000)
        return;
    shell_.social.friends_loading = true;
    shell_.social.friends_unavailable = false;
    stream_social_view_.friends_loading = true;
    stream_social_view_.friends_unavailable = false;
    const uint32_t epoch = social_epoch_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> slock(social_mutex_);
        if (social_stop_) return;
        social_cancel_.store(false, std::memory_order_release);
        social_jobs_.push_back({SocialJobKind::Friends, epoch, {}, {}});
    }
    start_social_worker_locked();
    social_cv_.notify_one();
}

void App::maybe_fetch_playtime_locked(const Game &game) {
    if (!social_ || game.id.empty()) return;
    const std::string title_id =
        application::resolve_social_title_id(game, shell_.social.achievements);
    if (title_id.empty()) {
        if (!shell_.social.achievements_loaded && !shell_.social.achievements_loading)
            maybe_fetch_achievements_locked();
        return;
    }
    if (playtime_minutes_cache_.find(game.id) != playtime_minutes_cache_.end()) return;
    if (playtime_minutes_cache_.find(title_id) != playtime_minutes_cache_.end()) return;
    if (playtime_attempted_.count(title_id) > 0 || playtime_attempted_.count(game.id) > 0) return;
    playtime_attempted_.insert(title_id);
    playtime_attempted_.insert(game.id);
    const uint32_t epoch = social_epoch_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> slock(social_mutex_);
        if (social_stop_) return;
        social_cancel_.store(false, std::memory_order_release);
        social_jobs_.push_back({SocialJobKind::Playtime, epoch, title_id, game.id});
    }
    start_social_worker_locked();
    social_cv_.notify_one();
}

void App::maybe_fetch_own_presence_locked() {
    if (!social_ || own_presence_loading_) return;
    const int64_t now_ms = clock_.monotonic_ms();
    if (shell_.own_presence != OwnPresenceStatus::Unknown && own_presence_fetched_ms_ > 0 &&
        now_ms - own_presence_fetched_ms_ < 30000)
        return;
    own_presence_loading_ = true;
    const uint32_t epoch = social_epoch_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> slock(social_mutex_);
        if (social_stop_) {
            own_presence_loading_ = false;
            return;
        }
        social_cancel_.store(false, std::memory_order_release);
        social_jobs_.push_back({SocialJobKind::OwnPresence, epoch, {}, {}});
    }
    start_social_worker_locked();
    social_cv_.notify_one();
}

void App::switch_guide_tab_locked(int tab) {
    shell_.guide_tab = std::clamp(tab, 0, screens::guide_tab::kCount - 1);
    shell_.social.scroll = 0;
    if (shell_.guide_tab == screens::guide_tab::kAchievements) maybe_fetch_achievements_locked();
    else if (shell_.guide_tab == screens::guide_tab::kFriends) maybe_fetch_friends_locked();
}

void App::switch_stream_menu_tab_locked(int tab) {
    stream_menu_tab_ = std::clamp(tab, 0, screens::guide_tab::kCount - 1);
    stream_social_view_.scroll = 0;
    if (stream_menu_tab_ == screens::guide_tab::kAchievements) maybe_fetch_achievements_locked();
    else if (stream_menu_tab_ == screens::guide_tab::kFriends) maybe_fetch_friends_locked();
}

const AchievementSummary *App::find_running_game_achievement_locked() const {
    if (stream_social_view_.achievements.empty()) return nullptr;
    if (!stream_game_id_.empty()) {
        for (const auto &a : stream_social_view_.achievements) {
            if (a.title_id == stream_game_id_) return &a;
        }
    }
    if (!stream_desc_.empty()) {
        for (const auto &a : stream_social_view_.achievements) {
            if (a.title_name == stream_desc_) return &a;
        }
    }
    return nullptr;
}


}  // namespace xs::tv::app_detail
