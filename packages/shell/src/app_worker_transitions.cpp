#include "tv_app.hpp"
#include "app_clock_internal.hpp"

namespace xs::tv::app_detail {

App::Screen App::current() {
    std::lock_guard<std::mutex> lock(m_);
    return screen_;
}

void App::set_screen(App::Screen s) {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (s != Screen::Busy) busy_meta_.clear();
        if (s != screen_) {
            close_diagnostics_dialog_locked();
            if (shell_.confirm == screens::kConfirmQuit) {
                shell_.confirm = screens::kConfirmNone;
                shell_.dialog_focus = 1;
            }
        }
        screen_ = s;
        streaming_screen_.store(s == Screen::Streaming, std::memory_order_release);
        normalize_shell_focus_locked();
    }
    if (std::this_thread::get_id() == ui_thread_id_) refresh_background_gate();
    wake_ui();
}

// Starts `job` on the worker thread (after the previous one), showing a busy screen titled
// `busy_title` unless it is empty.
void App::run(std::function<void()> job, const std::string &busy_title, bool stop_session,
              bool show_log, const ui::BusyLaunchMeta *launch_meta, bool error_show_log,
              std::string busy_detail) {
    if (stop_session) {
        std::lock_guard<std::mutex> lock(m_);
        if (stream_) stream_->cancel();
    }
    begin_background_join();
    std::optional<ui::BusyLaunchMeta> meta;
    if (launch_meta) meta = *launch_meta;
    auto start = [this, job = std::move(job), busy_title = std::string(busy_title), stop_session, show_log,
                  meta = std::move(meta), error_show_log,
                  busy_detail = std::move(busy_detail)]() mutable {
        start_worker_run(std::move(job), std::move(busy_title), stop_session, show_log, std::move(meta),
                         error_show_log, std::move(busy_detail));
    };
    std::function<void()> continuation = [this, start = std::move(start)]() mutable {
        end_background_join();
        start();
    };
    if (queue_ui_worker_transition(continuation)) return;
    finish_worker();
    end_background_join();
    continuation();
}

bool App::queue_ui_worker_transition(std::function<void()> &continuation, bool wait_social) {
    if (!nonblocking_wait_) return false;
    if (wait_social) cancel_social_jobs();
    bool startup_busy = false;
    {
        std::unique_lock<std::mutex> lock(startup_bg_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) {
            startup_busy = true;
        } else if (startup_bg_thread_.joinable()) {
            if (startup_bg_done_.load(std::memory_order_acquire)) {
                startup_bg_thread_.join();
            } else {
                startup_busy = true;
            }
        }
    }
    const bool social_busy = social_job_running_.load(std::memory_order_acquire);
    if (!worker_.defer_for_transition(nonblocking_wait_, startup_busy, wait_social, social_busy,
                                      continuation)) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = true;
        if (stream_) stream_->cancel();
    }
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        background_epoch_.fetch_add(1, std::memory_order_acq_rel);
        background_join_blocked_.store(true, std::memory_order_release);
    }
    wake_ui();
    return true;
}

bool App::defer_ui_worker_transition(std::function<void()> continuation, bool wait_social) {
    return queue_ui_worker_transition(continuation, wait_social);
}

void App::start_worker_run(std::function<void()> job, std::string busy_title, bool stop_session, bool show_log,
                           std::optional<ui::BusyLaunchMeta> launch_meta, bool error_show_log,
                           std::string busy_detail) {
    if (stop_session && (stream_live_.load(std::memory_order_acquire) != nullptr || session_use_case_.active())) {
        stop_stream();  // a failed attempt or active session may have left a stream open
    }
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = false;
        busy_show_log_ = show_log;
        run_error_show_log_ = error_show_log;
        busy_meta_.apply_for_run(launch_meta ? &*launch_meta : nullptr);
        launch_progress_.reset();
        if (launch_meta && !launch_meta->hero_product_id.empty()) art_hash_valid_ = false;
        if (!busy_title.empty()) {
            busy_title_ = std::move(busy_title);
            busy_detail_ = std::move(busy_detail);
            set_boot_target_screen_locked(Screen::Busy);
            streaming_screen_.store(false, std::memory_order_release);
        }
    }
    if (std::this_thread::get_id() == ui_thread_id_) refresh_background_gate();
    wake_ui();
    worker_.start(
        [this, job = std::move(job)] {
            http::CancelScope cancel_scope([this] { return cancel_.load(std::memory_order_acquire); });
            bool failed = false;
            try {
                job();
            } catch (const Stream::Cancelled &) {
                LOGI("main", "Connection cancelled");
            } catch (const std::exception &e) {
                failed = true;
                LOGE("main", "%s", e.what());
                std::string title, alt_label;
                {
                    std::lock_guard<std::mutex> lock(m_);
                    title = failure_title_;
                    alt_label = err_alt_label_;
                }
                show_error(title, e.what(), "Try again", alt_label.empty() ? nullptr : alt_label.c_str());
            }
            if (!failed) {
                std::lock_guard<std::mutex> lock(m_);
                err_focus_ = 0;
                err_alt_label_.clear();
                on_error_alt_ = nullptr;
            }
        },
        [this] { wake_ui(); });
}

void App::launch_signin_browser() {
    std::string uri;
    std::string code;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (screen_ != Screen::SignIn) return;
        if (!ports::can_open_signin_in_browser(platform_.capabilities(), signin_.code)) return;
        uri = signin_.uri.empty() ? "https://www.microsoft.com/link" : signin_.uri;
        code = signin_.code;
    }
    if (browser_running_.load(std::memory_order_acquire)) return;
    const std::string url = screens::signin_qr_url(uri, code);
    if (browser_thread_.joinable()) browser_thread_.join();
    // Copy on the UI/main thread: SDL_SetClipboardText is main-thread only and local/non-blocking,
    // and Android copyToClipboard fast-paths on the main looper.
    const bool copied = platform_.copy_to_clipboard(code);
    browser_running_.store(true, std::memory_order_release);
    signin_browser_result_pending_.store(false, std::memory_order_release);
    signin_browser_code_ = code;
    browser_thread_done_.store(false, std::memory_order_release);
    browser_thread_ = std::thread([this, url, copied] {
        ThreadDoneGuard done{browser_thread_done_};
        const bool opened = platform_.open_url(url);
        signin_browser_copied_ = copied;
        signin_browser_ok_ = opened;
        signin_browser_result_pending_.store(true, std::memory_order_release);
        wake_ui();
    });
}

void App::poll_signin_browser_launch() {
    if (!signin_browser_result_pending_.exchange(false, std::memory_order_acq_rel)) return;
    if (browser_thread_.joinable()) browser_thread_.join();
    browser_running_.store(false, std::memory_order_release);
    const std::string launched_code = std::move(signin_browser_code_);
    signin_browser_code_.clear();
    std::lock_guard<std::mutex> lock(m_);
    if (screen_ != Screen::SignIn || signin_.code != launched_code) return;
    signin_.browser_opened = signin_browser_ok_;
    signin_.code_copied = signin_browser_copied_;
    if (signin_browser_ok_) {
        signin_.error.clear();
    } else {
        signin_.error = signin_browser_copied_
                            ? i18n::tr("Couldn't open browser. Code copied to clipboard.")
                            : i18n::tr("Couldn't open browser. Enter the code manually.");
    }
    mark_ui_dirty();
}


void App::maybe_refresh() {
    uint32_t epoch = 0;
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        if (!background_allowed_.load(std::memory_order_acquire) ||
            background_suspended_.load(std::memory_order_acquire) ||
            background_join_blocked_.load(std::memory_order_acquire))
            return;
        epoch = background_epoch_.load(std::memory_order_acquire);
    }
    int64_t now = clock_.monotonic_ms();
    if (!worker_.finished() || worker_.has_pending() || now - last_refresh_ms_ < 60000) return;
    last_refresh_ms_ = now;
    const bool region_refresh = region_refresh_pending_;
    region_refresh_pending_ = false;
    finish_worker();
    worker_.start([this, epoch, region_refresh] {
        http::CancelScope cancel_scope([this, epoch] {
            return startup_background_cancelled(epoch);
        });
        if (sign_in_.has_session() &&
            (region_refresh || (!sign_in_.cloud_available() && !sign_in_.cloud_region_unavailable()))) {
            (void)sign_in_.restore_session();
        }
        std::vector<Console> consoles;
        bool consoles_ok = false;
        auto fetch_consoles = [this, &consoles, &consoles_ok, epoch] {
            http::CancelScope thread_cancel([this, epoch] {
                return startup_background_cancelled(epoch);
            });
            if (startup_background_cancelled(epoch)) return;
            try {
                auto result = catalog_.consoles();
                if (result) {
                    consoles = *result;
                    consoles_ok = true;
                } else {
                    LOGW("main", "Console list refresh failed: %s", result.error().message_key.c_str());
                }
            } catch (const std::exception &e) {
                LOGW("main", "Console list refresh failed: %s", e.what());
            }
        };
#if !defined(__EMSCRIPTEN__)
        std::thread con(fetch_consoles);
        JoinGuard con_join(con);
#endif
        std::vector<Game> titles;
        std::string catalog_error;
        const bool cloud_available = sign_in_.cloud_available();
        const bool cloud_region_unavailable = sign_in_.cloud_region_unavailable();
        if (cloud_available) {
            try {
                auto loaded = catalog_.load_home(25);
                if (loaded) titles = *loaded;
                else catalog_error = loaded.error().message_key;
            } catch (const std::exception &e) {
                catalog_error = e.what();
            }
        } else {
            LOGI("main", "Cloud catalog refresh skipped; Cloud Gaming unavailable for this session");
        }
#if defined(__EMSCRIPTEN__)
        fetch_consoles();
#else
        con.join();
#endif
        const bool cancelled = startup_background_cancelled(epoch);
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
        application::apply_preview_identity(consoles);
#endif
        if (!cancelled && (catalog_error.empty() || consoles_ok || region_refresh)) {
            if (!catalog_error.empty())
                LOGW("main", "Cloud catalog refresh failed; keeping Remote Play consoles: %s", catalog_error.c_str());
            std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
            std::lock_guard<std::mutex> lock(m_);
            if (!startup_background_cancelled(epoch) &&
                !application::session_is_active(session_activity_locked())) {
                if (screen_ == Screen::Home || screen_ == Screen::Consoles || screen_ == Screen::Settings) {
                    if (cloud_available && catalog_error.empty()) {
                        set_titles(titles);
                        toasts_.dismiss("cloud_unavailable");
                        cloud_unavailable_notice_shown_ = false;
                    } else if (screen_ == Screen::Home && !cloud_available) {
                        const bool had_cloud_titles = !all_titles_.empty();
                        set_titles(titles);  // titles is empty: drop stale cloud rows
                        if (application::should_show_cloud_unavailable_notice(
                                cloud_available, had_cloud_titles,
                                region_refresh ? false : cloud_unavailable_notice_shown_)) {
                            const char *msg = application::cloud_unavailable_notice_for_home(
                                cloud_available, cloud_region_unavailable, !titles.empty(), had_cloud_titles);
                            if (msg) {
                                toasts_.push("cloud_unavailable", i18n::tr(msg),
                                             clock_.monotonic_ms(), 10000);
                                cloud_unavailable_notice_shown_ = true;
                            }
                        }
                    } else if (region_refresh && sign_in_.cloud_region_unavailable()) {
                        set_titles({});
                        cloud_unavailable_notice_shown_ = false;
                    }
                    if (consoles_ok) set_consoles(consoles);
                    refresh_settings_rows();
                }
            }
        } else if (!cancelled) {
            LOGW("main", "Cloud catalog refresh failed: %s", catalog_error.c_str());
        }
        {
            std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
            std::lock_guard<std::mutex> lock(m_);
            if (!startup_background_cancelled(epoch) &&
                !application::session_is_active(session_activity_locked()))
                wake_ui();
        }
    }, [this] { wake_ui(); });
}

void App::show_error(const std::string &title, const std::string &msg, const char *ok_label,
                     const char *alt_label) {
    {
        std::lock_guard<std::mutex> lock(m_);
        busy_meta_.clear();
        err_title_ = title;
        err_msg_ = msg;
        err_ok_label_ = ok_label ? ok_label : "Try again";
        err_alt_label_ = alt_label ? alt_label : "";
        err_focus_ = 0;
        if (err_alt_label_.empty()) on_error_alt_ = nullptr;
        err_show_log_ = busy_show_log_ || run_error_show_log_;
        close_diagnostics_dialog_locked();
        if (shell_.confirm == screens::kConfirmQuit) {
            shell_.confirm = screens::kConfirmNone;
            shell_.dialog_focus = 1;
        }
        record_diagnostic_error_locked(last_diag_stage_ == "idle" ? "error" : last_diag_stage_,
                                       msg.empty() ? title : (title + ": " + msg));
        set_boot_target_screen_locked(Screen::Error);
        streaming_screen_.store(false, std::memory_order_release);
        refresh_input_live_locked();
    }
    wake_ui();
    if (diagnostics_) diagnostics_->record_event({"error", title, msg});
}

void App::set_failure_title(const std::string &title) {
    std::lock_guard<std::mutex> lock(m_);
    failure_title_ = title;
}

void App::set_busy(const std::string &title, const std::string &detail) {
    {
        std::lock_guard<std::mutex> lock(m_);
        busy_title_ = title;
        busy_detail_ = detail;
        set_boot_target_screen_locked(Screen::Busy);
        streaming_screen_.store(false, std::memory_order_release);
    }
    wake_ui();
}

void App::finish_worker() { worker_.finish(); }

bool App::drain_before_exit() {
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_ = true;
        if (stream_) stream_->cancel();
    }
    worker_.clear_pending();
    {
        std::lock_guard<std::mutex> gate_lock(background_gate_mutex_);
        background_epoch_.fetch_add(1, std::memory_order_acq_rel);
        background_join_blocked_.store(true, std::memory_order_release);
    }
    // Returning false keeps tick() running between frames so the browser event loop can still
    // deliver "loaded" for any pthread Worker a draining job spawned before it finishes.
    bool startup_drained = true;
    {
        std::unique_lock<std::mutex> lock(startup_bg_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) {
            startup_drained = false;
        } else if (startup_bg_thread_.joinable()) {
            if (startup_bg_done_.load(std::memory_order_acquire)) {
                startup_bg_thread_.join();
                startup_bg_done_.store(true, std::memory_order_release);
            } else {
                startup_drained = false;
            }
        }
    }
    bool worker_drained = true;
    if (worker_.joinable()) {
        if (worker_.finished()) worker_.join_finished();
        else worker_drained = false;
    }
    return startup_drained && worker_drained;
}

void App::reap_finished_threads() {
    worker_.join_finished();
    bool startup_reaped = true;
    {
        std::unique_lock<std::mutex> lock(startup_bg_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) {
            startup_reaped = false;
        } else if (startup_bg_thread_.joinable()) {
            if (startup_bg_done_.load(std::memory_order_acquire)) {
                startup_bg_thread_.join();
            } else {
                startup_reaped = false;
            }
        }
    }
    worker_.reap_transition_if_idle(startup_reaped,
                                    social_job_running_.load(std::memory_order_acquire));
}


}  // namespace xs::tv::app_detail
