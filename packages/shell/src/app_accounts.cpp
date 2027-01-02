#include "tv_app.hpp"
#include "startup_cache_store.hpp"

namespace xs::tv::app_detail {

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
    storage::AccountRosterStore::ActiveProfileCommitResult res;
    std::string pref_region;
    std::string region_bypass;
    {
        std::lock_guard<std::mutex> lock(m_);
        const std::string cur_id = account_storage_.account_id();
        res = storage::AccountRosterStore::commit_active_account_profile(
            storage_, roster_, cur_id, p.gamertag, p.display_name, now_s);
        if (!res.committed) return;
        if (res.slot_changed) {
            pref_region = settings_.region;
            region_bypass = settings_.region_bypass;
        } else {
            sync_shell_accounts_locked();
        }
    }
    if (res.slot_changed) {
        sign_in_.switch_storage_scope(
            [this, final_id = res.final_id] { account_storage_.set_account_id(final_id); });
        auth_.set_preferred_region(pref_region);
        auth_.set_region_bypass(region_bypass);
        {
            std::lock_guard<std::mutex> lock(m_);
            load_favorites_locked();
            sync_shell_accounts_locked();
        }
    }
#if !defined(XC_PREVIEW_BUILD) || !XC_PREVIEW_BUILD
    if (diagnostics_) diagnostics_->add_private_terms({p.gamertag, p.display_name, p.real_name});
#endif
}

std::string App::recoverable_switch_account_id_locked() const {
    return account_switch_.recoverable_account_id(roster_);
}

void App::switch_account(std::string target_id, bool record_recovery) {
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
        cancel_auto_reconnect_locked(true);
    }
    LOGI("main", "Switching active household account to %s", target_id.c_str());
    if (defer_ui_worker_transition(
            [this, target_id, record_recovery]() mutable {
                switch_account(std::move(target_id), record_recovery);
            },
            true))
        return;
    if (!application::is_valid_account_id(target_id)) return;
    application::cancel_background_and_join(
        [this] { begin_background_join(); },
        [this] {
            finish_worker();
            stop_startup_background();
            quiesce_social_worker();
        },
        [this] { end_background_join(); });
    rejected_.store(false, std::memory_order_release);
    after_cancel_.store(false, std::memory_order_release);
    wipe_companion_state(false);
    stop_google_cast_session(false);

    const bool prev_had_session = sign_in_.has_session();
    std::string preserved_diag_stage;
    std::string preserved_diag_error;
    {
        std::lock_guard<std::mutex> lock(m_);
        // Returning from a cancelled/failed switch must keep the sign-in diagnostic error so
        // Settings -> Diagnostics on the restored account shows what actually failed.
        if (!record_recovery && !last_diag_error_.empty()) {
            preserved_diag_stage = last_diag_stage_;
            preserved_diag_error = last_diag_error_;
        }
        const std::string prev_id = roster_.active_id;
        account_switch_.begin_switch(roster_, prev_id, target_id, prev_had_session, record_recovery);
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
    sign_in_.switch_storage_scope([this, &target_id] { account_storage_.set_account_id(target_id); });
    auth_.set_preferred_region(settings_.region);
    auth_.set_region_bypass(settings_.region_bypass);
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!preserved_diag_error.empty()) {
            last_diag_stage_ = std::move(preserved_diag_stage);
            last_diag_error_ = std::move(preserved_diag_error);
        }
        load_favorites_locked();
        sync_shell_accounts_locked();
    }
    load_home();
}

void App::cancel_signin_return() {
    SignInCancelAction action = SignInCancelAction::None;
    {
        std::lock_guard<std::mutex> lock(m_);
        action = account_switch_.request_signin_cancel(
            add_account_active_.load(std::memory_order_acquire), roster_);
        if (action == SignInCancelAction::CancelAccountSwitch) {
            cancel_ = true;
            after_cancel_ = true;
        }
    }
    if (action == SignInCancelAction::CancelAddAccount) {
        cancel_add_account();
    } else if (action == SignInCancelAction::CancelAccountSwitch) {
        wake_ui();
    }
}

void App::finish_account_switch_cancel() {
    AccountSwitchCancelResult restore;
    {
        std::lock_guard<std::mutex> lock(m_);
        restore = account_switch_.take_restore_target(roster_);
    }
    if (!restore.restore_account) {
        quit_ = true;
        return;
    }
    LOGI("main", "Cancelled account switch; restoring previous account %s",
         restore.target_account_id.c_str());
    switch_account(std::move(restore.target_account_id), false);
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
        cancel_auto_reconnect_locked(true);
    }
    LOGI("main", "Starting Add account flow");
    if (defer_ui_worker_transition([this] { start_add_account(); }, true)) return;
    application::cancel_background_and_join(
        [this] { begin_background_join(); },
        [this] {
            finish_worker();
            stop_startup_background();
            quiesce_social_worker();
        },
        [this] { end_background_join(); });
    rejected_.store(false, std::memory_order_release);
    after_cancel_.store(false, std::memory_order_release);
    cancel_tv_approval_prompt();

    std::string prior_staging_id;
    std::string staging_id;
    {
        std::lock_guard<std::mutex> lock(m_);
        account_switch_.clear();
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
    sign_in_.switch_storage_scope([this, &staging_id] { account_storage_.set_account_id(staging_id); });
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
    if (defer_ui_worker_transition([this] { finish_add_account_cancel(); }, true)) return;
    application::cancel_background_and_join(
        [this] { begin_background_join(); },
        [this] {
            finish_worker();
            stop_startup_background();
            quiesce_social_worker();
        },
        [this] { end_background_join(); });
    rejected_.store(false, std::memory_order_release);
    after_cancel_.store(false, std::memory_order_release);

    std::string staging_id;
    std::string prev_id;
    {
        std::lock_guard<std::mutex> lock(m_);
        add_account_active_.store(false, std::memory_order_release);
        account_switch_.clear();
        staging_id = std::move(add_account_staging_id_);
        prev_id = std::move(add_account_prev_id_);
        signin_ = {};
        err_alt_label_.clear();
        on_error_alt_ = nullptr;
    }
    if (!staging_id.empty()) storage::AccountRosterStore::purge_account_files(storage_, staging_id);
    if (!application::is_valid_account_id(prev_id)) prev_id = storage::kLegacyDefaultAccountId;
    sign_in_.switch_storage_scope([this, &prev_id] { account_storage_.set_account_id(prev_id); });
    auth_.set_preferred_region(settings_.region);
    auth_.set_region_bypass(settings_.region_bypass);
    {
        std::lock_guard<std::mutex> lock(m_);
        screen_ = Screen::Home;
        last_diag_stage_ = "home";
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

    std::string pref_region;
    std::string region_bypass;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (job_cancelled() || after_cancel_.load(std::memory_order_acquire)) {
            if (!existed_in_roster && final_id != staging_id) {
                storage::AccountRosterStore::purge_account_files(storage_, final_id);
            }
            throw Stream::Cancelled();
        }
        pref_region = settings_.region;
        region_bypass = settings_.region_bypass;
    }
    sign_in_.switch_storage_scope([this, &final_id] { account_storage_.set_account_id(final_id); });
    auth_.set_preferred_region(pref_region);
    auth_.set_region_bypass(region_bypass);

    {
        std::lock_guard<std::mutex> lock(m_);
        if (job_cancelled() || after_cancel_.load(std::memory_order_acquire)) {
            if (!existed_in_roster && final_id != staging_id) {
                storage::AccountRosterStore::purge_account_files(storage_, final_id);
            }
            throw Stream::Cancelled();
        }
        const int64_t now_s = static_cast<int64_t>(clock_.unix_seconds());
        application::upsert_account(roster_, SavedAccount{final_id, p.gamertag, p.display_name, now_s});
        storage::AccountRosterStore(storage_).save(roster_);
        add_account_active_.store(false, std::memory_order_release);
        add_account_prev_id_.clear();
        add_account_staging_id_.clear();
        account_switch_.clear();
        clear_account_state_locked();
        clear_art_textures_pending_.store(true, std::memory_order_release);
        load_favorites_locked();
        sync_shell_accounts_locked();
        err_alt_label_ = "Sign out";
        on_error_alt_ = [this] { sign_out(); };
        on_error_ok_ = [this] { load_home(); };
        on_error_back_ = [this] { request_quit_confirm(); };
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
    if (existed_in_roster && !job_cancelled() && !rejected_.load(std::memory_order_acquire)) {
        {
            std::lock_guard<std::mutex> lock(m_);
            if (screen_ == Screen::Home) {
                toasts_.push(
                    "account_add_existing",
                    i18n::tr("This account is already signed in. Use a private browser tab to add another account."),
                    clock_.monotonic_ms(), 9000);
            }
        }
        wake_ui();
    }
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
        cancel_auto_reconnect_locked(true);
    }
    LOGI("main", "Signing out");
    if (defer_ui_worker_transition([this] { sign_out(); }, true)) return;
    application::cancel_background_and_join(
        [this] { begin_background_join(); },
        [this] {
            finish_worker();
            stop_startup_background();
            quiesce_social_worker();
        },
        [this] { end_background_join(); });
    rejected_.store(false, std::memory_order_release);
    after_cancel_.store(false, std::memory_order_release);
    stop_stream();
    wipe_companion_state(false);
    stop_google_cast_session(false);
    const std::string removed_id = account_storage_.account_id();
    sign_in_.sign_out();
    storage::AccountRosterStore::purge_account_files(storage_, removed_id);
    std::string next_id;
    {
        std::lock_guard<std::mutex> lock(m_);
        account_switch_.clear();
        application::remove_account(roster_, removed_id);
        storage::AccountRosterStore(storage_).save(roster_);
        next_id = roster_.active_id;
    }
    reset_account_views_and_art();
    const std::string next_scope =
        application::is_valid_account_id(next_id) ? next_id : storage::kLegacyDefaultAccountId;
    sign_in_.switch_storage_scope([this, &next_scope] { account_storage_.set_account_id(next_scope); });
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
    cancel_auto_reconnect_locked(true);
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


}  // namespace xs::tv::app_detail
