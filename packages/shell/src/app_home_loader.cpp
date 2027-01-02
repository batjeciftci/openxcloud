#include "tv_app.hpp"
#include "startup_cache_store.hpp"

namespace xs::tv::app_detail {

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
                last_diag_stage_ = "home";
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
            const bool recoverable_switch = !recoverable_switch_account_id_locked().empty();
            signin_.can_cancel = recoverable_switch;
            if (recoverable_switch) {
                toasts_.push("account_switch_expired",
                             i18n::tr("Session expired. Sign in again or press Back to return."),
                             clock_.monotonic_ms(), 8000);
            }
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
                    signin_.can_cancel = !recoverable_switch_account_id_locked().empty();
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
        account_switch_.clear();
        publish_home_locked(p, titles, consoles, true, nullptr);
        last_diag_stage_ = "home";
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

}  // namespace xs::tv::app_detail
