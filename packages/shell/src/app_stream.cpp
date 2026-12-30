#include "tv_app.hpp"
#include "app_clock_internal.hpp"

namespace xs::tv::app_detail {

void App::service_stream_events() {
    // During Busy/startup the worker owns the start result; only a published session (full
    // stream or PiP browsing) hands session events to the shell.
    if (!streaming_screen_.load(std::memory_order_acquire) && !session_overlay_) return;
    Stream *stream = stream_live_.load(std::memory_order_acquire);
    if (!stream) return;
    stream_session_checks_++;
    if (!stream->running()) {
        auto why = stream->end_reason();
        std::string detail = describe_console_disconnect(stream->end_detail());  // before stop_stream() frees it
        LOGI("main", "Stream ended (%d)", static_cast<int>(why));
        bool cloud = stream_kind_cloud_;
        stop_stream();
        std::string text = why == Stream::EndReason::ConsoleDisconnected
                               ? (cloud ? "Your cloud session ended." : "Your Xbox ended the stream.")
                               : (cloud ? "The connection to your cloud session was lost."
                                        : "The connection to your Xbox was lost.");
        if (!detail.empty()) text += "\n\n" + std::string(i18n::tr("Reason given")) + ": " + detail;
        show_error("The stream ended", text, "Reconnect");
        return;
    }
    if (sink_.failed()) {
        stop_stream();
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

void App::stop_stream() {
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
        busy_meta_.clear();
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
    last_hud_draw_ms_ = 0;
    drawn_hud_mode_ = 0;
    session_overlay_ = false;
    pip_live_ = false;
    pip_paused_ = false;
    app_paused_stream_ = false;
    session_use_case_.stop();
    sink_.close();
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
            }
            if (job.epoch != social_epoch_.load(std::memory_order_acquire)) continue;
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

bool App::stop_social_worker() {
    social_cancel_.store(true, std::memory_order_release);
    social_epoch_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> slock(social_mutex_);
        social_stop_ = true;
        social_jobs_.clear();
    }
    social_cv_.notify_all();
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
