#include "tv_app.hpp"

#include "startup_cache_store.hpp"

namespace xs::tv::app_detail {

namespace {
int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

void App::set_ndl_display_rect(const screens::PipRect &r) {
    const int lw = ui_.width(), lh = ui_.height();
    if (lw > 0 && lh > 0 && (lw != 1920 || lh != 1080)) {
        sink_.set_display_area(r.x, r.y, r.w, r.h);
        return;
    }
    int sx = lw > 0 ? r.x * 1920 / lw : r.x;
    int sy = lh > 0 ? r.y * 1080 / lh : r.y;
    int sw = lw > 0 ? r.w * 1920 / lw : r.w;
    int sh = lh > 0 ? r.h * 1080 / lh : r.h;
    sink_.set_display_area(sx, sy, sw, sh);
}

void App::set_ndl_fullscreen() {
    const int lw = ui_.width(), lh = ui_.height();
    if (lw > 0 && lh > 0 && (lw != 1920 || lh != 1080)) {
        sink_.set_display_area(0, 0, lw, lh);
        return;
    }
    sink_.set_display_area(0, 0, 1920, 1080);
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
    {
        std::lock_guard<std::mutex> lock(m_);
        running = stream_ && stream_->running();
    }
    if (!running) {
        LOGI("main", "Active %s session handle ended; starting a fresh session",
             requested.source == PlaySource::Console ? "Remote Play" : "cloud");
        stop_stream();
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
    set_failure_title("Couldn\xE2\x80\x99t start cloud session");
    quiesce_shell_background_for_session();
    run([this, t] { job_connect_cloud(t); }, "Finding a cloud console", true, false, &meta, true);
    on_error_ok_ = [this, t] { connect_cloud(t); };
    on_error_back_ = [this] { set_screen(Screen::Home); };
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
    set_failure_title("Couldn\xE2\x80\x99t start Remote Play");
    quiesce_shell_background_for_session();
    run([this, c] { job_connect_console(c); }, "Waking console", true, false, &meta, true);
    on_error_ok_ = [this, c] { connect_console(c); };
    on_error_back_ = [this] { set_screen(Screen::Home); };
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

void App::reset_account_views_and_art() {
    {
        std::lock_guard<std::mutex> lock(m_);
        clear_account_state_locked();
        prev_hero_tex_ = nullptr;
        cur_hero_tex_ = nullptr;
        home_.prev_hero_art = nullptr;
        home_.hero_blend = 1.0f;
        motion_.reset_for_streaming();
        for (auto &[k, t] : art_tex_) {
            if (t) SDL_DestroyTexture(t);
        }
        art_tex_.clear();
        art_order_.clear();
        if (avatar_) {
            SDL_DestroyTexture(avatar_);
            avatar_ = nullptr;
        }
        shell_.avatar = nullptr;
        avatar_dirty_ = false;
    }
    art_.clear_images();
    {
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        art_decode_in_.clear();
        art_decode_out_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_);
        startup_refresh_deferred_.store(false, std::memory_order_release);
        startup_refresh_started_ = {};
        startup_refresh_cached_picture_url_.clear();
    }
}

void App::record_active_account_profile(const PlayerProfile &p) {
    const int64_t now_s = static_cast<int64_t>(clock_.unix_seconds());
    std::lock_guard<std::mutex> lock(m_);
    std::string cur_id = account_storage_.account_id();
    if (!application::is_valid_account_id(cur_id)) cur_id = storage::kLegacyDefaultAccountId;

    if (roster_.accounts.empty()) {
        const std::string target_id = application::make_account_id_for_gamertag(p.gamertag, roster_);
        if (target_id != cur_id &&
            storage::AccountRosterStore::commit_account_tokens(storage_, cur_id, target_id, false)) {
            account_storage_.set_account_id(target_id);
            cur_id = target_id;
        }
        application::upsert_account(roster_, SavedAccount{cur_id, p.gamertag, p.display_name, now_s});
    } else {
        // Copy tokens BEFORE committing any gamertag-dedup merge to roster_ so a failed write
        // never leaves accounts.json pointing at a slot whose tokens were not updated.
        if (const auto *existing = application::find_account_by_gamertag(roster_, p.gamertag);
            existing != nullptr && existing->id != cur_id) {
            const std::string canonical = existing->id;
            if (!storage::AccountRosterStore::commit_account_tokens(storage_, cur_id, canonical, false)) {
                LOGW("main", "Failed to migrate tokens from %s to %s; keeping current slot",
                     cur_id.c_str(), canonical.c_str());
                return;
            }
            account_storage_.set_account_id(canonical);
            cur_id = canonical;
        }
        application::upsert_account(roster_, SavedAccount{cur_id, p.gamertag, p.display_name, now_s});
    }
    storage::AccountRosterStore roster_store(storage_);
    roster_store.save(roster_);
    sync_shell_accounts_locked();
#if !defined(XC_PREVIEW_BUILD) || !XC_PREVIEW_BUILD
    if (diagnostics_) diagnostics_->add_private_terms({p.gamertag, p.display_name, p.real_name});
#endif
}

void App::switch_account(std::string target_id) {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (application::session_is_active(session_activity_locked())) {
            toasts_.push("account_switch", i18n::tr("Quit the current game before switching accounts"),
                         clock_.monotonic_ms(), 5000);
            mark_ui_dirty();
            return;
        }
        if (!application::is_valid_account_id(target_id) || target_id == roster_.active_id ||
            application::find_account_by_id(roster_, target_id) == nullptr) {
            return;
        }
    }
    LOGI("main", "Switching active household account to %s", target_id.c_str());
    if (defer_ui_worker_transition([this, target_id = std::move(target_id)]() mutable {
            switch_account(std::move(target_id));
        }))
        return;
    application::cancel_background_and_join(
        [this] { begin_background_join(); },
        [this] {
            finish_worker();
            stop_startup_background();
        },
        [this] { end_background_join(); });
    wipe_companion_state(false);
    stop_google_cast_session(false);

    {
        std::lock_guard<std::mutex> lock(m_);
        const int64_t now_s = static_cast<int64_t>(clock_.unix_seconds());
        for (auto &acct : roster_.accounts) {
            if (acct.id == target_id) {
                acct.last_used_s = now_s;
                break;
            }
        }
        roster_.active_id = target_id;
        storage::AccountRosterStore roster_store(storage_);
        roster_store.save(roster_);
    }

    reset_account_views_and_art();
    account_storage_.set_account_id(target_id);
    sign_in_.reload_session();
    auth_.set_preferred_region(settings_.region);
    auth_.set_region_bypass(settings_.region_bypass);
    {
        std::lock_guard<std::mutex> lock(m_);
        load_favorites_locked();
        sync_shell_accounts_locked();
    }
    load_home();
}

void App::start_add_account() {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (application::session_is_active(session_activity_locked())) {
            toasts_.push("account_switch", i18n::tr("Quit the current game before switching accounts"),
                         clock_.monotonic_ms(), 5000);
            mark_ui_dirty();
            return;
        }
        if (roster_.accounts.size() >= kMaxSavedAccounts) {
            toasts_.push("account_cap", i18n::tr("Maximum number of accounts reached"),
                         clock_.monotonic_ms(), 5000);
            mark_ui_dirty();
            return;
        }
    }
    LOGI("main", "Starting Add account flow");
    if (defer_ui_worker_transition([this] { start_add_account(); })) return;
    application::cancel_background_and_join(
        [this] { begin_background_join(); },
        [this] {
            finish_worker();
            stop_startup_background();
        },
        [this] { end_background_join(); });
    cancel_tv_approval_prompt();

    std::string prior_staging_id;
    std::string staging_id;
    {
        std::lock_guard<std::mutex> lock(m_);
        prior_staging_id = add_account_staging_id_;
        // Preserve add_account_prev_id_ across retries so it never points at a staging slot.
        if (!add_account_active_.load(std::memory_order_acquire) ||
            !application::is_valid_account_id(add_account_prev_id_)) {
            add_account_prev_id_ = roster_.active_id;
            if (!application::is_valid_account_id(add_account_prev_id_)) {
                add_account_prev_id_ = account_storage_.account_id();
            }
        }
        staging_id = application::make_account_id_for_gamertag("pending", roster_);
        add_account_staging_id_ = staging_id;
        add_account_active_.store(true, std::memory_order_release);
        signin_ = {};
        signin_.can_cancel = true;
        err_focus_ = 0;
        err_alt_label_ = "Back";
        on_error_ok_ = [this] { start_add_account(); };
        on_error_back_ = [this] { finish_add_account_cancel(); };
        on_error_alt_ = [this] { finish_add_account_cancel(); };
        screen_ = Screen::SignIn;
    }
    if (!prior_staging_id.empty()) {
        storage::AccountRosterStore::purge_account_files(storage_, prior_staging_id);
    }
    if (staging_id != prior_staging_id) {
        storage::AccountRosterStore::purge_account_files(storage_, staging_id);
    }
    account_storage_.set_account_id(staging_id);
    sign_in_.reload_session();
    auth_.set_region_bypass(settings_.region_bypass);
    run([this] { job_add_account(); }, "", false);
}

void App::cancel_add_account() {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!add_account_active_.load(std::memory_order_acquire)) return;
        cancel_ = true;
        after_cancel_ = true;
    }
    wake_ui();
}

void App::finish_add_account_cancel() {
    if (defer_ui_worker_transition([this] { finish_add_account_cancel(); })) return;
    application::cancel_background_and_join(
        [this] { begin_background_join(); },
        [this] { finish_worker(); },
        [this] { end_background_join(); });

    std::string staging_id;
    std::string prev_id;
    {
        std::lock_guard<std::mutex> lock(m_);
        add_account_active_.store(false, std::memory_order_release);
        staging_id = std::move(add_account_staging_id_);
        prev_id = std::move(add_account_prev_id_);
        signin_ = {};
        err_alt_label_.clear();
        on_error_alt_ = nullptr;
    }
    if (!staging_id.empty()) storage::AccountRosterStore::purge_account_files(storage_, staging_id);
    if (!application::is_valid_account_id(prev_id)) prev_id = storage::kLegacyDefaultAccountId;
    account_storage_.set_account_id(prev_id);
    sign_in_.reload_session();
    auth_.set_preferred_region(settings_.region);
    auth_.set_region_bypass(settings_.region_bypass);
    {
        std::lock_guard<std::mutex> lock(m_);
        screen_ = Screen::Home;
        shell_.overlay = screens::Overlay::None;
        shell_.confirm = screens::kConfirmNone;
        sync_shell_accounts_locked();
        normalize_shell_focus_locked();
    }
    refresh_background_gate();
    wake_ui();
    LOGI("main", "Cancelled Add account; restored active account %s", prev_id.c_str());
}

void App::job_add_account() {
    const auto startup_started = std::chrono::steady_clock::now();
    stop_startup_background();
    uint32_t job_epoch = 0;
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        job_epoch = background_epoch_.load(std::memory_order_acquire);
    }
    auto job_cancelled = [this] {
        return cancel_.load(std::memory_order_acquire) ||
               background_join_blocked_.load(std::memory_order_acquire);
    };
    http::CancelScope job_cancel(job_cancelled);
    {
        std::lock_guard<std::mutex> lock(m_);
        last_diag_stage_ = "auth";
    }
    set_failure_title("Couldn\xE2\x80\x99t sign in");

    PlayerProfile p;
    while (!sign_in_.has_session()) {
        auto signed_in = sign_in_.sign_in(
            [this](const SignInRequest &request) {
                LOGI("auth", "Add-account sign-in code shown (expires in %d s)",
                     request.expires_in_seconds);
                if (diagnostics_ && !request.code.empty())
                    diagnostics_->add_private_terms({request.code});
                std::lock_guard<std::mutex> lock(m_);
                signin_.uri = request.uri;
                signin_.code = request.code;
                signin_.can_cancel = true;
                signin_.browser_opened = false;
                signin_.code_copied = false;
                signin_.error.clear();
                signin_.focus = 0;
                code_deadline_ =
                    std::chrono::steady_clock::now() + std::chrono::seconds(request.expires_in_seconds);
                wake_ui();
            },
            job_cancelled);
        if (job_cancelled()) throw Stream::Cancelled();
        if (signed_in) {
            p = *signed_in;
            break;
        }
        if (signed_in.error().code == "expired") {
            LOGI("auth", "Add-account code expired; getting a new one");
            std::lock_guard<std::mutex> lock(m_);
            signin_.code.clear();
            continue;
        }
        if (signed_in.error().code == "cancelled") throw Stream::Cancelled();
        throw std::runtime_error(application::user_facing_error_message(
            signed_in.error(), "Sign-in failed. Check the code and your connection, then try again."));
    }
    if (job_cancelled()) throw Stream::Cancelled();

    // Finalize new or deduplicated account slot atomically before loading Home.
    std::string staging_id;
    std::string final_id;
    bool existed_in_roster = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (job_cancelled() || after_cancel_.load(std::memory_order_acquire)) throw Stream::Cancelled();
        staging_id = add_account_staging_id_;
        if (const auto *existing = application::find_account_by_gamertag(roster_, p.gamertag)) {
            final_id = existing->id;
            existed_in_roster = true;
            LOGI("main", "Add account deduplicated into existing account slot %s", final_id.c_str());
        } else {
            final_id = application::make_account_id_for_gamertag(p.gamertag, roster_);
        }
    }
    if (!storage::AccountRosterStore::commit_account_tokens(storage_, staging_id, final_id, true)) {
        sign_in_.reload_session();
        throw std::runtime_error("Couldn\xE2\x80\x99t save the new account.");
    }

    {
        std::lock_guard<std::mutex> lock(m_);
        if (job_cancelled() || after_cancel_.load(std::memory_order_acquire)) {
            if (!existed_in_roster && final_id != staging_id) {
                storage::AccountRosterStore::purge_account_files(storage_, final_id);
            }
            throw Stream::Cancelled();
        }
        account_storage_.set_account_id(final_id);
        auth_.set_preferred_region(settings_.region);
        auth_.set_region_bypass(settings_.region_bypass);
        const int64_t now_s = static_cast<int64_t>(clock_.unix_seconds());
        application::upsert_account(roster_, SavedAccount{final_id, p.gamertag, p.display_name, now_s});
        storage::AccountRosterStore(storage_).save(roster_);
        add_account_active_.store(false, std::memory_order_release);
        add_account_prev_id_.clear();
        add_account_staging_id_.clear();
        clear_account_state_locked();
        clear_art_textures_pending_.store(true, std::memory_order_release);
        load_favorites_locked();
        sync_shell_accounts_locked();
        err_alt_label_ = "Sign out";
        on_error_alt_ = [this] { sign_out(); };
        on_error_ok_ = [this] { load_home(); };
        on_error_back_ = [this] { quit_ = true; };
    }
    // Account isolation: immediately revoke prior-account pairings off-lock and schedule
    // UI-thread receiver wipe/rotation before publish_home_locked re-enables the receiver.
    if (companion_) {
        companion_->close_pairing();
        companion_->cancel_pending_approval();
        companion_->wipe_all();
    }
    companion_wipe_pending_.store(true, std::memory_order_release);
    request_shell_event(shell_event::kCompanion);
    if (google_cast_) {
        google_cast_->stop_session();
    }
    google_cast_stop_pending_.store(true, std::memory_order_release);
    request_shell_event(shell_event::kGoogleCast);
    set_busy("Loading your profile", "Fetching consoles and cloud games");
    art_.clear_images();
    {
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        art_decode_in_.clear();
        art_decode_out_.clear();
    }
    load_fresh_home_for_profile(std::move(p), false, startup_started, 0, job_epoch);
}

void App::sign_out() {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (application::session_is_active(session_activity_locked())) {
            toasts_.push("account_switch", i18n::tr("Quit the current game before switching accounts"),
                         clock_.monotonic_ms(), 5000);
            mark_ui_dirty();
            return;
        }
    }
    LOGI("main", "Signing out");
    if (defer_ui_worker_transition([this] { sign_out(); })) return;
    application::cancel_background_and_join(
        [this] { begin_background_join(); },
        [this] {
            finish_worker();
            stop_startup_background();
        },
        [this] { end_background_join(); });
    stop_stream();
    wipe_companion_state(false);
    stop_google_cast_session(false);
    const std::string removed_id = account_storage_.account_id();
    sign_in_.sign_out();
    storage::AccountRosterStore::purge_account_files(storage_, removed_id);
    std::string next_id;
    {
        std::lock_guard<std::mutex> lock(m_);
        application::remove_account(roster_, removed_id);
        storage::AccountRosterStore(storage_).save(roster_);
        next_id = roster_.active_id;
    }
    reset_account_views_and_art();
    account_storage_.set_account_id(
        application::is_valid_account_id(next_id) ? next_id : storage::kLegacyDefaultAccountId);
    sign_in_.reload_session();
    auth_.set_preferred_region(settings_.region);
    auth_.set_region_bypass(settings_.region_bypass);
    {
        std::lock_guard<std::mutex> lock(m_);
        load_favorites_locked();
        sync_shell_accounts_locked();
    }
    load_home();
}

void App::clear_account_state_locked() {
    social_cancel_.store(true, std::memory_order_release);
    social_epoch_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> slock(social_mutex_);
        social_jobs_.clear();
    }
    home_ = {};
    library_ = {};
    consoles_view_ = {};
    detail_ = {};
    detail_game_ = {};
    settings_scroll_px_ = 0;
    settings_touch_scroll_active_ = false;
    shell_ = {};
    sync_shell_accounts_locked();
    signin_ = {};
    stream_social_view_ = {};
    stream_menu_tab_ = screens::guide_tab::kPrimary;
    stream_remaining_playtime_s_ = 0;
    stream_game_id_.clear();
    stream_game_ = {};
    stream_console_ = {};
    achievements_fetched_ms_ = 0;
    friends_fetched_ms_ = 0;
    own_presence_loading_ = false;
    own_presence_fetched_ms_ = 0;
    playtime_minutes_cache_.clear();
    playtime_attempted_.clear();
    recent_titles_.clear();
    library_titles_.clear();
    all_titles_.clear();
    favorite_order_.clear();
    favorites_.clear();
    favorites_version_++;
    consoles_.clear();
    settings_focus_ = 0;
    settings_category_ = 0;
    settings_category_focus_ = false;
    settings_editing_ = false;
    guide_dock_focus_ = 0;
    settings_confirm_action_ = 0;
    close_update_dialog_locked();
    close_rollback_dialog_locked();
    close_diagnostics_dialog_locked();
    last_diag_stage_ = "idle";
    last_diag_error_.clear();
    pair_return_screen_ = Screen::Home;
    avatar_bytes_.clear();
    avatar_dirty_ = true;
    art_visible_hash_ = 0;
    art_hash_valid_ = false;
    art_req_dirty_.store(true);
    startup_refreshing_ = false;
    startup_refresh_deferred_.store(false, std::memory_order_release);
    startup_refresh_started_ = {};
    startup_refresh_cached_picture_url_.clear();
    err_alt_label_.clear();
    err_focus_ = 0;
    on_error_alt_ = nullptr;
    toasts_.clear();
    cloud_unavailable_notice_shown_ = false;
    {
        std::lock_guard<std::mutex> pending_lock(startup_pending_mutex_);
        startup_pending_ = {};
    }
    set_boot_target_screen_locked(Screen::SignIn);
}

void App::apply_pending_home_refresh() {
    if (!background_allowed_.load(std::memory_order_acquire)) return;
    PlayerProfile p;
    std::vector<Game> titles;
    std::vector<Console> consoles;
    {
        std::lock_guard<std::mutex> lock(startup_pending_mutex_);
        if (!startup_pending_.valid) return;
        p = std::move(startup_pending_.profile);
        titles = std::move(startup_pending_.titles);
        consoles = std::move(startup_pending_.consoles);
        startup_pending_ = {};
    }
    const char *notice = application::cloud_unavailable_notice_for_home(
        sign_in_.cloud_available(), sign_in_.cloud_region_unavailable(), !titles.empty(), false);
    {
        std::lock_guard<std::mutex> lock(m_);
        publish_home_locked(p, titles, consoles, false, nullptr);
        startup_refreshing_ = false;
        toasts_.dismiss("home_refresh");
        if (notice) {
            toasts_.push("cloud_unavailable", i18n::tr(notice), clock_.monotonic_ms(), 10000);
            cloud_unavailable_notice_shown_ = true;
        } else {
            toasts_.dismiss("cloud_unavailable");
            cloud_unavailable_notice_shown_ = false;
        }
    }
    wake_ui();
    LOGI("main", "Startup: warm refresh published (%zu titles, %zu consoles)", titles.size(), consoles.size());
}

void App::publish_home_locked(const PlayerProfile &p, const std::vector<Game> &titles,
                              const std::vector<Console> &consoles, bool initial,
                              const std::string *avatar) {
    shell_.gamertag = p.gamertag;
    shell_.display_name = p.display_name;
    shell_.real_name = p.real_name;
    if (initial && companion_receiver_active_setting()) {
        companion_resync_pending_.store(true, std::memory_order_release);
        request_shell_event(shell_event::kCompanion);
    }
    if (initial) {
        shell_.header_cursor = screens::shell_focus::kHome;
        home_ = {};
        library_ = {};
        consoles_view_ = {};
        home_.saved_jump_focus = 1;
        home_.lower_focus = 0;
        library_.filters = catalog_filter::kAll;
        library_.filter_cursor = 0;
        library_.query.clear();
        library_.keyboard_open = false;
        library_.key_focus = 0;
        library_.saved_focus = 1;
        library_.scroll_row = 0;
    }
    set_titles(titles);
    set_consoles(consoles);
    const int64_t now_epoch = static_cast<int64_t>(clock_.unix_seconds());
    home_.now_epoch = now_epoch;
    library_.now_epoch = now_epoch;
    if (!initial) {
        refresh_settings_rows();
        sync_settings_selection_locked();
    }
    if (initial) {
        if (home_.titles.empty())
            home_.focus = (!home_.consoles.empty() || !home_.featured.empty()) ? -4 : -2;
        else
            home_.focus = 1;
        library_.focus = library_titles_.empty() ? screens::kLibraryFocusFilters : 1;
        consoles_view_.focus = 0;
        consoles_view_.saved_focus = 0;
        shell_.overlay = screens::Overlay::None;
        shell_.confirm = screens::kConfirmNone;
        shell_.dialog_focus = 1;
        settings_focus_ = 0;
        settings_category_ = 0;
        settings_category_focus_ = false;
        settings_editing_ = false;
        guide_dock_focus_ = 0;
        refresh_settings_rows();
        sync_settings_selection_locked();
        last_refresh_ms_ = clock_.monotonic_ms();
        startup_refreshing_ = false;
        toasts_.dismiss("home_refresh");
        if (avatar) {
            avatar_bytes_ = *avatar;
            avatar_dirty_ = true;
        }
        set_boot_target_screen_locked(Screen::Home);
    }
    normalize_shell_focus_locked();
    if (shell_.social.achievements_loaded) refresh_social_recency_locked();
    if (social_) {
        maybe_fetch_own_presence_locked();
        bool missing_recency = false;
        for (const auto &tile : home_.titles)
            if (tile.last_played_epoch <= 0) {
                missing_recency = true;
                break;
            }
        if (missing_recency) maybe_fetch_achievements_locked();
    }
}

BackgroundWriteLease App::admit_cache_write(uint32_t background_epoch, bool require_active_gate) {
    return try_admit_background_write(background_writes_, [this, background_epoch, require_active_gate] {
        if (require_active_gate) {
            if (startup_background_cancelled(background_epoch)) return false;
        } else if (background_epoch_.load(std::memory_order_acquire) != background_epoch ||
                   background_join_blocked_.load(std::memory_order_acquire)) {
            return false;
        }
        if (streaming_screen_.load(std::memory_order_acquire) ||
            stream_live_.load(std::memory_order_acquire) != nullptr)
            return false;
        std::lock_guard<std::mutex> lock(m_);
        return !application::session_is_active(session_activity_locked());
    });
}

bool App::save_startup_cache(const PlayerProfile &p, const std::vector<Game> &titles,
                             const std::vector<Console> &consoles, uint32_t background_epoch,
                             bool require_active_gate) {
    application::StartupSnapshot snapshot;
    snapshot.profile = p;
    snapshot.titles = titles;
    snapshot.consoles = consoles;
    auto write = admit_cache_write(background_epoch, require_active_gate);
    if (!write) return false;
    storage::StartupCacheStore store(account_storage_);
    if (!store.save_snapshot(snapshot))
        LOGW("main", "Startup snapshot not saved");
    else
        LOGI("main", "Startup snapshot saved (%zu titles, %zu consoles)", titles.size(), consoles.size());
    return true;
}

bool App::save_startup_avatar(const std::string &pic, uint32_t background_epoch, bool require_active_gate) {
    auto write = admit_cache_write(background_epoch, require_active_gate);
    if (!write) return false;
    storage::StartupCacheStore store(account_storage_);
    if (!store.save_avatar(pic)) LOGW("main", "Startup avatar cache not saved");
    return true;
}

bool App::clear_startup_cache(uint32_t background_epoch, bool require_active_gate) {
    auto write = admit_cache_write(background_epoch, require_active_gate);
    if (!write) return false;
    storage::StartupCacheStore store(account_storage_);
    store.clear();
    return true;
}

std::string App::fetch_gamerpic(const std::string &picture_url, uint32_t background_epoch) {
    if (picture_url.empty()) return "";
    ports::HttpRequest request;
    request.method = "GET";
    request.url = picture_url + (picture_url.find('?') == std::string::npos ? "?" : "&") +
                  "w=208&h=208&format=png";
    request.headers["Accept"] = "image/*";
    request.cancelled = [this, background_epoch] {
        return startup_background_cancelled(background_epoch);
    };
    auto r = http_.send(request);
    if (r && r->ok()) return r->body;
    LOGW("main", "Gamerpic download failed (%ld)", r ? r->status : 0);
    return "";
}

bool App::startup_background_cancelled(uint32_t background_epoch) const {
    return background_epoch_.load(std::memory_order_acquire) != background_epoch ||
           !background_allowed_.load(std::memory_order_acquire) ||
           background_suspended_.load(std::memory_order_acquire) ||
           background_join_blocked_.load(std::memory_order_acquire);
}

void App::stop_startup_background() {
    const bool ui_nonblocking = nonblocking_wait_ && std::this_thread::get_id() == ui_thread_id_;
    std::unique_lock<std::mutex> lock(startup_bg_mutex_, std::defer_lock);
    if (ui_nonblocking) {
        if (!lock.try_lock()) return;
    } else {
        lock.lock();
    }
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        background_epoch_.fetch_add(1, std::memory_order_acq_rel);
    }
    if (startup_bg_thread_.joinable()) {
        if (ui_nonblocking && !startup_bg_done_.load(std::memory_order_acquire)) return;
        startup_bg_thread_.join();
    }
    startup_bg_done_.store(true, std::memory_order_release);
}

bool App::spawn_startup_background_locked(std::function<void(uint32_t)> task) {
    // Caller holds startup_bg_mutex_ and background_gate_mutex_.
    if (!background_allowed_.load(std::memory_order_acquire) ||
        background_suspended_.load(std::memory_order_acquire) ||
        background_join_blocked_.load(std::memory_order_acquire))
        return false;
    if (startup_bg_thread_.joinable()) {
        // Never block the UI on a finishing cancelled task; callers retry after startup_bg_done_.
        if (!startup_bg_done_.load(std::memory_order_acquire)) return false;
        startup_bg_thread_.join();
    }
    const uint32_t epoch = background_epoch_.load(std::memory_order_acquire);
    startup_bg_done_.store(false, std::memory_order_release);
    startup_bg_thread_ = std::thread([this, task = std::move(task), epoch] {
        {
            http::CancelScope cancel_scope([this, epoch] { return startup_background_cancelled(epoch); });
            try {
                task(epoch);
            } catch (const std::exception &e) {
                LOGW("main", "Startup background task failed: %s", e.what());
                std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
                std::lock_guard<std::mutex> lock(m_);
                if (!startup_background_cancelled(epoch) &&
                    !application::session_is_active(session_activity_locked())) {
                    startup_refreshing_ = false;
                    wake_ui();
                }
            }
        }
        startup_bg_done_.store(true, std::memory_order_release);
    });
    return true;
}

bool App::start_startup_background(std::function<void(uint32_t)> task) {
    std::lock_guard<std::mutex> thread_lock(startup_bg_mutex_);
    std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
    return spawn_startup_background_locked(std::move(task));
}

void App::job_fetch_avatar(std::string picture_url, uint32_t background_epoch) {
    std::string pic = fetch_gamerpic(picture_url, background_epoch);
    if (pic.empty()) return;
    if (!sign_in_.has_session()) return;
    if (!save_startup_avatar(pic, background_epoch, true)) return;
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        if (startup_background_cancelled(background_epoch)) return;
        std::lock_guard<std::mutex> lock(m_);
        if (startup_background_cancelled(background_epoch) ||
            application::session_is_active(session_activity_locked()))
            return;
        avatar_bytes_ = pic;
        avatar_dirty_ = true;
        wake_ui();
    }
}

void App::handle_startup_refresh_failure(application::StartupRefreshOutcome outcome, bool cached_home_visible,
                                         uint32_t background_epoch, const std::string &detail) {
    if (application::startup_refresh_action(outcome, cached_home_visible) ==
        application::StartupRefreshAction::ClearCacheAndSignIn) {
        auto write = admit_cache_write(background_epoch, true);
        if (!write) return;
        LOGW("main", "Startup: saved session rejected; clearing cached Home");
        sign_in_.sign_out();
        {
            std::lock_guard<std::mutex> lock(m_);
            clear_account_state_locked();
        }
        if (companion_) {
            companion_->close_pairing();
            companion_->cancel_pending_approval();
            companion_->wipe_all();
        }
        companion_wipe_pending_.store(true, std::memory_order_release);
        if (google_cast_) {
            google_cast_->stop_session();
        }
        google_cast_stop_pending_.store(true, std::memory_order_release);
        request_shell_event(shell_event::kGoogleCast);
        {
            storage::StartupCacheStore store(account_storage_);
            store.clear();
        }
        art_.clear_images();
        rejected_.store(true, std::memory_order_release);
        wake_ui();
        return;
    }
    std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
    if (startup_background_cancelled(background_epoch) ||
        streaming_screen_.load(std::memory_order_acquire) || stream_live_.load(std::memory_order_acquire) != nullptr) {
        // Cancelled by a session start: drop shell/cache writes; the gate owns deferred resume.
        return;
    }
    const auto action = application::startup_refresh_action(outcome, cached_home_visible);
    if (action == application::StartupRefreshAction::KeepCachedWithRetry) {
        LOGW("main", "Startup: refresh failed transiently; keeping cached Home");
        {
            std::lock_guard<std::mutex> lock(m_);
            if (startup_background_cancelled(background_epoch) ||
                application::session_is_active(session_activity_locked()))
                return;
            startup_refreshing_ = false;
            const std::string message =
                detail.empty() ? i18n::tr("Couldn't refresh Home. Showing saved data; retrying automatically.")
                               : std::string(i18n::tr(detail.c_str()));
            toasts_.push("home_refresh", message, clock_.monotonic_ms(), 8000);
            wake_ui();
        }
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_);
        if (startup_background_cancelled(background_epoch)) return;
        startup_refreshing_ = false;
    }
    show_error("Couldn't refresh Home", detail.empty() ? "Check your connection and try again." : detail,
               "Try again");
}

void App::job_startup_refresh(std::chrono::steady_clock::time_point started, std::string cached_picture_url,
                              uint32_t background_epoch) {
    auto elapsed_ms = [](std::chrono::steady_clock::time_point since) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - since)
            .count();
    };
    http::CancelScope cancel_scope([this, background_epoch] {
        return startup_background_cancelled(background_epoch);
    });
    const auto cancelled = [this, background_epoch] {
        return startup_background_cancelled(background_epoch);
    };
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        if (startup_background_cancelled(background_epoch)) return;
        set_failure_title("Couldn\xE2\x80\x99t load your profile");
    }
    auto session = sign_in_.restore_session();
    if (cancelled()) return;
    if (!session) {
        const bool rejected = session.error().code == "rejected";
        const std::string detail =
            rejected || application::is_internal_error_key(session.error().message_key)
                ? std::string()
                : session.error().message_key;
        handle_startup_refresh_failure(
            rejected ? application::StartupRefreshOutcome::AuthRejected
                     : application::StartupRefreshOutcome::TransientError,
            true, background_epoch, detail);
        return;
    }
    PlayerProfile p;
    bool profile_ok = false;
    std::optional<DomainError> profile_error;
    std::vector<Console> consoles;
    std::vector<Game> titles;
    std::string catalog_error;
    std::string pic;
    const std::string avatar_url = cached_picture_url;
    const auto parallel_started = std::chrono::steady_clock::now();
    auto fetch_profile = [this, &p, &profile_ok, &profile_error, background_epoch] {
        http::CancelScope thread_cancel([this, background_epoch] {
            return startup_background_cancelled(background_epoch);
        });
        if (startup_background_cancelled(background_epoch)) return;
        auto restored = sign_in_.refresh_profile();
        if (restored) {
            p = *restored;
            profile_ok = true;
        } else {
            profile_error = restored.error();
        }
    };
    auto fetch_consoles = [this, &consoles, background_epoch] {
        http::CancelScope thread_cancel([this, background_epoch] {
            return startup_background_cancelled(background_epoch);
        });
        if (startup_background_cancelled(background_epoch)) return;
        try {
            auto result = catalog_.consoles();
            if (result) consoles = *result;
            else LOGW("main", "Remote Play consoles unavailable: %s", result.error().message_key.c_str());
        } catch (const std::exception &e) {
            LOGW("main", "Remote Play consoles unavailable: %s", e.what());
        }
    };
    auto fetch_catalog = [this, &titles, &catalog_error, background_epoch] {
        http::CancelScope thread_cancel([this, background_epoch] {
            return startup_background_cancelled(background_epoch);
        });
        if (startup_background_cancelled(background_epoch)) return;
        if (!sign_in_.cloud_available()) {
            LOGI("main", "Cloud catalog refresh skipped; Cloud Gaming unavailable for this session");
            return;
        }
        try {
            auto loaded = catalog_.load_home(25);
            if (loaded) titles = std::move(*loaded);
            else catalog_error = loaded.error().message_key;
        } catch (const std::exception &e) {
            catalog_error = e.what();
        }
    };
    auto fetch_pic = [this, &pic, avatar_url, background_epoch] {
        http::CancelScope thread_cancel([this, background_epoch] {
            return startup_background_cancelled(background_epoch);
        });
        if (!avatar_url.empty() && !startup_background_cancelled(background_epoch))
            pic = fetch_gamerpic(avatar_url, background_epoch);
    };
#if defined(__EMSCRIPTEN__)
    // Cap nested fan-out to 1 child thread on Tizen WASM to stay well inside PTHREAD_POOL_SIZE.
    std::thread profile_and_pic_thread([&] {
        fetch_profile();
        if (profile_ok && !startup_background_cancelled(background_epoch)) fetch_pic();
    });
    JoinGuard profile_and_pic_join(profile_and_pic_thread);
    fetch_catalog();
    fetch_consoles();
    profile_and_pic_thread.join();
    auto join_pic = [] {};
#else
    std::thread profile_thread(fetch_profile);
    JoinGuard profile_join(profile_thread);
    std::thread con_thread(fetch_consoles);
    JoinGuard con_join(con_thread);
    std::thread cat_thread(fetch_catalog);
    JoinGuard cat_join(cat_thread);
    std::thread pic_thread(fetch_pic);
    JoinGuard pic_join(pic_thread);
    profile_thread.join();
    cat_thread.join();
    con_thread.join();
    auto join_pic = [&] {
        if (pic_thread.joinable()) pic_thread.join();
    };
#endif
    const auto parallel_ms = elapsed_ms(parallel_started);
    if (cancelled()) return;
    if (!profile_ok) {
        join_pic();
        const bool rejected = !sign_in_.has_session() ||
                              (profile_error && profile_error->code == "rejected");
        const std::string detail = !rejected && profile_error &&
                                           !application::is_internal_error_key(profile_error->message_key)
                                       ? profile_error->message_key
                                       : std::string();
        handle_startup_refresh_failure(
            rejected ? application::StartupRefreshOutcome::AuthRejected
                     : application::StartupRefreshOutcome::TransientError,
            true, background_epoch, detail);
        return;
    }
    if (!catalog_error.empty()) {
        const bool rejected = !sign_in_.has_session();
        join_pic();
        handle_startup_refresh_failure(
            rejected ? application::StartupRefreshOutcome::AuthRejected
                     : application::StartupRefreshOutcome::TransientError,
            true, background_epoch);
        return;
    }
    if (cancelled()) return;
    record_active_account_profile(p);
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
    application::apply_preview_identity(p);
    application::apply_preview_identity(consoles);
#endif
    if (cancelled()) return;
    const size_t title_count = titles.size();
    const size_t console_count = consoles.size();
    if (!save_startup_cache(p, titles, consoles, background_epoch, true)) return;
    bool stopped = false;
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        if (startup_background_cancelled(background_epoch)) {
            stopped = true;
        } else {
            std::lock_guard<std::mutex> lock(m_);
            if (startup_background_cancelled(background_epoch) ||
                application::session_is_active(session_activity_locked())) {
                stopped = true;
            } else {
                std::lock_guard<std::mutex> pending_lock(startup_pending_mutex_);
                startup_pending_.profile = p;
                startup_pending_.titles = std::move(titles);
                startup_pending_.consoles = std::move(consoles);
                startup_pending_.valid = true;
            }
        }
    }
    join_pic();
    if (stopped || cancelled()) return;
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        std::lock_guard<std::mutex> lock(m_);
        if (startup_background_cancelled(background_epoch) ||
            application::session_is_active(session_activity_locked()))
            return;
        wake_ui();
    }
    LOGI("main",
         "Startup: warm refresh ready in %lld ms (parallel load %lld ms, %zu titles, %zu consoles)",
         elapsed_ms(started), parallel_ms, title_count, console_count);
    if (!cancelled()) {
        if (!p.picture_url.empty() && p.picture_url != avatar_url) {
            std::string fresh_pic = fetch_gamerpic(p.picture_url, background_epoch);
            if (!fresh_pic.empty()) pic = std::move(fresh_pic);
        }
        if (!cancelled() && !pic.empty() && save_startup_avatar(pic, background_epoch, true)) {
            std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
            if (!startup_background_cancelled(background_epoch)) {
                std::lock_guard<std::mutex> lock(m_);
                if (!startup_background_cancelled(background_epoch) &&
                    !application::session_is_active(session_activity_locked())) {
                    avatar_bytes_ = pic;
                    avatar_dirty_ = true;
                    wake_ui();
                }
            }
        }
    }
    if (!cancelled())
        LOGI("main", "Startup: refresh complete in %lld ms (avatar %zu bytes)", elapsed_ms(started), pic.size());
}

std::string App::effective_locale() const {
    int index = std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1);
    std::string l = Settings::kLocales[index];
    if (index == 0 || l == "System") return platform_.system_locale();
    return l;
}

StreamOptions App::make_stream_options(bool console) {
    const bool wants_1440 = settings_.resolution == 4 && platform_.capabilities().modern_decoder;
    bool supports_1440 = true;
    if (wants_1440) {
        supports_1440 = sink_.supports_video_resolution(2560, 1440);
        if (!supports_1440)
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
            busy_detail_.clear();
            const std::string separator = " \xC2\xB7 ";
            const std::string queue_prefix = "Waiting for a cloud server";
            const std::string prov_prefix = "Provisioning your cloud session";
            if (text.rfind(queue_prefix, 0) == 0) {
                busy_title_ = "Waiting in queue\xE2\x80\xA6";
                const size_t pos = text.find(separator);
                if (pos != std::string::npos && pos + separator.size() < text.size())
                    busy_meta_.queue_detail = text.substr(pos + separator.size());
            } else if (text.rfind(prov_prefix, 0) == 0) {
                busy_title_ = prov_prefix;
                const size_t pos = text.find(separator);
                if (pos != std::string::npos && pos + separator.size() < text.size())
                    busy_meta_.queue_detail = text.substr(pos + separator.size());
                else
                    busy_meta_.queue_detail.clear();
            } else {
                busy_meta_.queue_detail.clear();
                busy_title_ = text.empty() ? "Connecting stream" : text;
            }
            mark_ui_dirty();
        }
        wake_ui();
    };
    opts.on_wake = [this] { on_session_wake(); };
    return opts;
}

// Worker: publish cached Home when a session and usable snapshot exist, otherwise sign in/load.
void App::job_home() {
    const auto startup_started = std::chrono::steady_clock::now();
    auto elapsed_ms = [](std::chrono::steady_clock::time_point since) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - since)
            .count();
    };
    stop_startup_background();
    uint32_t job_epoch = 0;
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        job_epoch = background_epoch_.load(std::memory_order_acquire);
    }
    auto job_cancelled = [this] {
        return cancel_.load(std::memory_order_acquire) ||
               background_join_blocked_.load(std::memory_order_acquire);
    };
    http::CancelScope job_cancel(job_cancelled);
    {
        std::lock_guard<std::mutex> lock(m_);
        last_diag_stage_ = "auth";
    }
    set_failure_title("Couldn\xE2\x80\x99t sign in");
    PlayerProfile p;
    bool have_profile = false;
    long long cache_read_ms = 0;

    if (sign_in_.has_session()) {
        const auto cache_started = std::chrono::steady_clock::now();
        storage::StartupCacheStore store(account_storage_);
        auto snapshot = store.load_snapshot();
        auto cached_avatar = store.load_avatar();
        cache_read_ms = elapsed_ms(cache_started);
        const bool usable = snapshot && application::startup_snapshot_usable(*snapshot);
        const auto mode = application::startup_mode(true, usable);
        LOGI("main", "Startup: cache read %lld ms, usable=%s, mode=%s", cache_read_ms, usable ? "yes" : "no",
             application::startup_mode_name(mode));
        if (mode == application::StartupMode::Warm && snapshot) {
            PlayerProfile cached_profile = snapshot->profile;
            std::vector<Game> cached_titles = snapshot->titles;
            std::vector<Console> cached_consoles = snapshot->consoles;
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
            application::apply_preview_identity(cached_profile);
            application::apply_preview_identity(cached_consoles);
#endif
            const char *notice = application::cloud_unavailable_notice_for_home(
                sign_in_.cloud_available(), sign_in_.cloud_region_unavailable(), !cached_titles.empty(), false);
            {
                std::lock_guard<std::mutex> lock(m_);
                if (job_cancelled()) throw Stream::Cancelled();
                const std::string *avatar =
                    cached_avatar && !cached_avatar->empty() ? &*cached_avatar : nullptr;
                publish_home_locked(cached_profile, cached_titles, cached_consoles, true, avatar);
                startup_refreshing_ = true;
                startup_refresh_deferred_.store(false, std::memory_order_release);
                startup_refresh_started_ = startup_started;
                startup_refresh_cached_picture_url_ = cached_profile.picture_url;
                if (notice) {
                    toasts_.push("cloud_unavailable", i18n::tr(notice), clock_.monotonic_ms(), 10000);
                    cloud_unavailable_notice_shown_ = true;
                }
                toasts_.push("home_refresh", i18n::tr("Refreshing Home..."), clock_.monotonic_ms(), 15000);
            }
            wake_ui();
            LOGI("main",
                 "Startup: warm Home published in %lld ms (cache read %lld ms, %zu titles, %zu consoles)",
                 elapsed_ms(startup_started), cache_read_ms, cached_titles.size(), cached_consoles.size());
            std::string cached_picture_url = cached_profile.picture_url;
            if (!start_startup_background(
                    [this, startup_started, cached_picture_url = std::move(cached_picture_url)](uint32_t epoch) {
                        job_startup_refresh(startup_started, cached_picture_url, epoch);
                    })) {
                std::lock_guard<std::mutex> lock(m_);
                defer_startup_refresh_locked();
            }
            return;
        }
        if (snapshot || cached_avatar) {
            if (clear_startup_cache(job_epoch, false))
                LOGI("main", "Startup: discarded unusable startup cache");
            else if (job_cancelled())
                throw Stream::Cancelled();
        }
    } else {
        if (clear_startup_cache(job_epoch, false))
            LOGI("main", "Startup: no saved session; cleared startup cache and showing sign-in");
        else if (job_cancelled())
            throw Stream::Cancelled();
    }
    if (job_cancelled()) throw Stream::Cancelled();

    if (!sign_in_.has_session()) {
        {
            std::lock_guard<std::mutex> lock(m_);
            signin_ = {};
            set_boot_target_screen_locked(Screen::SignIn);
        }
        wake_ui();
        while (!sign_in_.has_session()) {
            auto signed_in = sign_in_.sign_in(
                [this](const SignInRequest &request) {
                    LOGI("auth", "Sign-in code shown (expires in %d s)", request.expires_in_seconds);
                    if (diagnostics_ && !request.code.empty())
                        diagnostics_->add_private_terms({request.code});
                    std::lock_guard<std::mutex> lock(m_);
                    signin_.uri = request.uri;
                    signin_.code = request.code;
                    signin_.browser_opened = false;
                    signin_.code_copied = false;
                    signin_.error.clear();
                    signin_.focus = 0;
                    code_deadline_ =
                        std::chrono::steady_clock::now() + std::chrono::seconds(request.expires_in_seconds);
                    wake_ui();
                },
                job_cancelled);
            if (job_cancelled()) throw Stream::Cancelled();
            if (signed_in) {
                p = *signed_in;
                have_profile = true;
                break;
            }
            if (signed_in.error().code == "expired") {
                LOGI("auth", "Code expired; getting a new one");
                std::lock_guard<std::mutex> lock(m_);
                signin_.code.clear();
                continue;
            }
            if (signed_in.error().code == "cancelled") throw Stream::Cancelled();
            if (signed_in.error().code == "rejected") {
                rejected_ = true;
                return;
            }
            throw std::runtime_error(application::user_facing_error_message(
                signed_in.error(), "Sign-in failed. Check the code and your connection, then try again."));
        }
        set_busy("Loading your profile", "");
    }
    load_fresh_home_for_profile(std::move(p), !have_profile, startup_started, cache_read_ms, job_epoch);
}

void App::load_fresh_home_for_profile(PlayerProfile p, bool needs_profile,
                                      std::chrono::steady_clock::time_point startup_started,
                                      long long cache_read_ms, uint32_t job_epoch) {
    auto elapsed_ms = [](std::chrono::steady_clock::time_point since) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - since)
            .count();
    };
    auto job_cancelled = [this] {
        return cancel_.load(std::memory_order_acquire) ||
               background_join_blocked_.load(std::memory_order_acquire);
    };
    set_failure_title("Couldn\xE2\x80\x99t load your profile");
    if (needs_profile) {
        auto session = sign_in_.restore_session();
        if (job_cancelled()) throw Stream::Cancelled();
        if (!session) {
            if (session.error().code == "rejected") {
                rejected_ = true;
                return;
            }
            const std::string fallback =
                "Couldn\xE2\x80\x99t load your profile. Check your connection and try again.";
            throw std::runtime_error(application::user_facing_error_message(session.error(), fallback));
        }
    }
    set_busy("Loading your profile", "Fetching consoles and cloud games");
    std::vector<Console> consoles;
    std::vector<Game> titles;
    std::string catalog_error;
    const auto parallel_started = std::chrono::steady_clock::now();
    auto fetch_consoles = [this, &consoles, job_cancelled] {
        http::CancelScope thread_cancel(job_cancelled);
        if (job_cancelled()) return;
        try {
            auto result = catalog_.consoles();
            if (result) consoles = *result;
            else LOGW("main", "Remote Play consoles unavailable: %s", result.error().message_key.c_str());
        } catch (const std::exception &e) {
            LOGW("main", "Remote Play consoles unavailable: %s", e.what());
        }
    };
    auto fetch_catalog = [this, &titles, &catalog_error, job_cancelled] {
        http::CancelScope thread_cancel(job_cancelled);
        if (job_cancelled()) return;
        if (!sign_in_.cloud_available()) {
            LOGI("main", "Cloud catalog skipped; Cloud Gaming unavailable for this session");
            return;
        }
        try {
            auto loaded = catalog_.load_home(25);
            if (loaded) titles = std::move(*loaded);
            else catalog_error = loaded.error().message_key;
        } catch (const std::exception &e) {
            catalog_error = e.what();
        }
    };
    std::optional<DomainError> profile_error;
#if defined(__EMSCRIPTEN__)
    std::thread cat_and_con_thread([&] {
        fetch_catalog();
        fetch_consoles();
    });
    JoinGuard cat_and_con_join(cat_and_con_thread);
    if (needs_profile) {
        auto restored = sign_in_.refresh_profile();
        if (restored) p = *restored;
        else profile_error = restored.error();
        if (profile_error) {
            cat_and_con_thread.join();
            if (job_cancelled()) throw Stream::Cancelled();
            if (profile_error->code == "rejected") {
                rejected_ = true;
                return;
            }
            const std::string fallback =
                "Couldn\xE2\x80\x99t load your profile. Check your connection and try again.";
            throw std::runtime_error(application::user_facing_error_message(*profile_error, fallback));
        }
    }
    set_failure_title("Couldn\xE2\x80\x99t load cloud games");
    if (!job_cancelled()) record_active_account_profile(p);
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
    application::apply_preview_identity(p);
#endif
    if (!p.picture_url.empty()) {
        std::string url = p.picture_url;
        (void)start_startup_background(
            [this, url = std::move(url)](uint32_t epoch) { job_fetch_avatar(url, epoch); });
    }
    cat_and_con_thread.join();
#else
    std::thread con_thread(fetch_consoles);
    JoinGuard con_join(con_thread);
    std::thread cat_thread(fetch_catalog);
    JoinGuard cat_join(cat_thread);
    std::thread profile_thread;
    JoinGuard profile_join(profile_thread);
    if (needs_profile) {
        profile_thread = std::thread([this, &p, &profile_error, job_cancelled] {
            http::CancelScope thread_cancel(job_cancelled);
            if (job_cancelled()) return;
            auto restored = sign_in_.refresh_profile();
            if (restored) p = *restored;
            else profile_error = restored.error();
        });
        profile_thread.join();
        if (profile_error) {
            con_thread.join();
            cat_thread.join();
            if (job_cancelled()) throw Stream::Cancelled();
            if (profile_error->code == "rejected") {
                rejected_ = true;
                return;
            }
            const std::string fallback =
                "Couldn\xE2\x80\x99t load your profile. Check your connection and try again.";
            throw std::runtime_error(application::user_facing_error_message(*profile_error, fallback));
        }
    }
    set_failure_title("Couldn\xE2\x80\x99t load cloud games");
    if (!job_cancelled()) record_active_account_profile(p);
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
    application::apply_preview_identity(p);
#endif
    if (!p.picture_url.empty()) {
        std::string url = p.picture_url;
        (void)start_startup_background(
            [this, url = std::move(url)](uint32_t epoch) { job_fetch_avatar(url, epoch); });
    }
    con_thread.join();
    cat_thread.join();
#endif
    if (job_cancelled()) throw Stream::Cancelled();
    const auto parallel_ms = elapsed_ms(parallel_started);
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
    application::apply_preview_identity(consoles);
#endif
    size_t recent_count = 0;
    for (const auto &t : titles) if (t.recent) recent_count++;
    for (const auto &c : consoles)
        LOGD("main", "Console: %s (%s) status %d", c.name.c_str(), c.type.c_str(), static_cast<int>(c.status));
    if (!catalog_error.empty()) {
        if (!sign_in_.has_session()) {
            rejected_ = true;
            return;
        }
        if (application::startup_catalog_failure_degradable(!consoles.empty())) {
            LOGW("main", "Cloud catalog unavailable; continuing with Remote Play consoles: %s",
                 catalog_error.c_str());
            titles.clear();
        } else {
            throw std::runtime_error(catalog_error);
        }
    }
    for (size_t i = 0; i < titles.size() && i < 8; i++)
        LOGD("main", "Title: %s (%s)", titles[i].name.c_str(), titles[i].id.c_str());
    LOGI("main", "Cloud catalog: %zu titles, %zu recent, %zu consoles", titles.size(), recent_count,
         consoles.size());
    const char *notice = application::cloud_unavailable_notice_for_home(
        sign_in_.cloud_available(), sign_in_.cloud_region_unavailable(), !titles.empty(), false);
    {
        std::lock_guard<std::mutex> lock(m_);
        if (job_cancelled()) throw Stream::Cancelled();
        publish_home_locked(p, titles, consoles, true, nullptr);
        if (notice) {
            toasts_.push("cloud_unavailable", i18n::tr(notice), clock_.monotonic_ms(), 10000);
            cloud_unavailable_notice_shown_ = true;
        }
    }
    wake_ui();
    if (!save_startup_cache(p, titles, consoles, job_epoch, false) && job_cancelled())
        throw Stream::Cancelled();
    LOGI("main",
         "Startup: fresh Home published in %lld ms (cache read %lld ms, parallel load %lld ms, %zu titles, "
         "%zu consoles)",
         elapsed_ms(startup_started), cache_read_ms, parallel_ms, titles.size(), consoles.size());
}

// Worker-side cleanup after a start that succeeded but cannot be published (cancel/error).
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
    last_hud_draw_ms_ = 0;
    drawn_hud_mode_ = 0;
    // Starting a stream suspends non-game shell background refresh.
    suspend_background_work();
    cancel_tv_approval_prompt();
    bool cancelled = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        cancelled = cancel_.load();
        if (!cancelled) {
            stream_kind_cloud_ = cloud;
            stream_console_id_ = cloud ? ConsoleId{} : console_id;
            stream_desc_ = desc;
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
    {
        std::lock_guard<std::mutex> lock(m_);
        stream_game_id_ = t.id;
        stream_game_ = t;
        stream_console_ = {};
        last_diag_stage_ = "session";
        stream_remaining_playtime_s_ = 0;
        aspect_ratio = settings_.aspect_ratio;
    }
    StreamOptions opts = make_stream_options(false);
    LOGI("main", "Cloud session locale %s, UTC offset %d min, %dx%d (%s), max %d fps, res %s", opts.locale.c_str(),
         opts.tz_offset_minutes, opts.width, opts.height, opts.os_name.c_str(), opts.max_fps,
         settings_.resolution_label(platform_.capabilities().modern_decoder).c_str());
    stream_width_.store(opts.width);
    stream_height_.store(opts.height);
    sink_.set_audio_target_ms(Settings::kAudio[settings_.audio]);
    sink_.set_video_info(opts.width, opts.height, opts.max_fps);
    sink_.set_aspect_ratio(aspect_ratio);
    {
        std::lock_guard<std::mutex> lock(m_);
        busy_title_ = "Starting cloud session";
        busy_detail_.clear();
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
        if (rumble_atomic_.load(std::memory_order_acquire) == 0) return;
        if (!platform_.capabilities().supports_rumble) return;
        gamepads_.set_rumble(index, rumble);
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
    {
        std::lock_guard<std::mutex> lock(m_);
        stream_console_ = c;
        stream_game_ = {};
        stream_game_id_.clear();
        last_diag_stage_ = "session";
        aspect_ratio = settings_.aspect_ratio;
    }
    StreamOptions opts = make_stream_options(true);
    LOGI("main", "Remote Play locale %s, UTC offset %d min, %dx%d (%s), max %d fps, res %s", opts.locale.c_str(),
         opts.tz_offset_minutes, opts.width, opts.height, opts.os_name.c_str(), opts.max_fps,
         settings_.resolution_label(platform_.capabilities().modern_decoder).c_str());
    stream_width_.store(opts.width);
    stream_height_.store(opts.height);
    sink_.set_audio_target_ms(Settings::kAudio[settings_.audio]);
    sink_.set_video_info(opts.width, opts.height, opts.max_fps);
    sink_.set_aspect_ratio(aspect_ratio);
    {
        std::lock_guard<std::mutex> lock(m_);
        busy_title_ = "Waking console";
        busy_detail_.clear();
        busy_meta_.queue_detail.clear();
        if (cancel_) throw Stream::Cancelled();
    }
    stream_adapter_.set_options(opts);
    stream_adapter_.set_rumble_callback([this](int index, const RumbleState &rumble) {
        if (rumble_atomic_.load(std::memory_order_acquire) == 0) return;
        if (!platform_.capabilities().supports_rumble) return;
        gamepads_.set_rumble(index, rumble);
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
        social_jobs_.push_back({SocialJobKind::Achievements, epoch, {}});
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
        social_jobs_.push_back({SocialJobKind::Friends, epoch, {}});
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
