#include "tv_app.hpp"
#include "startup_cache_store.hpp"

namespace xs::tv::app_detail {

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
        switch_prev_account_id_.clear();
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


}  // namespace xs::tv::app_detail
