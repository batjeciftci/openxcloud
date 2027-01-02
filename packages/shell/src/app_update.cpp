#include "tv_app.hpp"

namespace xs::tv::app_detail {

const char *App::update_dialog_name(int kind) {
    switch (kind) {
        case screens::update_dialog::kChecking: return "checking";
        case screens::update_dialog::kUpToDate: return "up_to_date";
        case screens::update_dialog::kAvailable: return "available";
        case screens::update_dialog::kNetworkError: return "network_error";
        case screens::update_dialog::kServerError: return "server_error";
        case screens::update_dialog::kBrowserError: return "browser_error";
        default: return "none";
    }
}

const char *App::update_dialog_modal_name(int kind) {
    switch (kind) {
        case screens::update_dialog::kChecking: return "update_checking";
        case screens::update_dialog::kUpToDate: return "update_up_to_date";
        case screens::update_dialog::kAvailable: return "update_available";
        case screens::update_dialog::kNetworkError:
        case screens::update_dialog::kServerError: return "update_error";
        case screens::update_dialog::kBrowserError: return "update_browser_error";
        default: return "none";
    }
}

// Caller holds m_: true when the toast overlay may show on the active screen (no modal,
// overlay, dialog, keyboard or full-screen busy/streaming surface).
bool App::toast_visible_locked() const {
    if (shell_.overlay != screens::Overlay::None || shell_.confirm != screens::kConfirmNone) return false;
    switch (screen_) {
        case Screen::Home:
        case Screen::Consoles:
            return true;
        case Screen::SignIn:
            return !diagnostics_dialog_;
        case Screen::GameDetail:
            return !preflight_state_.open;
        case Screen::Library:
            return !library_.keyboard_open;
        case Screen::Settings:
            return settings_confirm_action_ == 0 && update_dialog_ == screens::update_dialog::kNone &&
                   !diagnostics_dialog_ && !rollback_dialog_;
        case Screen::Streaming:
            return !menu_open_ && stream_confirm_ == 0;
        default:
            return false;
    }
}

void App::update_toast_clock() {
    std::lock_guard<std::mutex> lock(m_);
    const size_t before = toasts_.entries().size();
    toasts_.advance(clock_.monotonic_ms(), toast_visible_locked());
    if (toasts_.entries().size() != before) mark_ui_dirty();
}

void App::close_update_dialog_locked() {
    if (update_dialog_ == screens::update_dialog::kChecking) manual_check_pending_ = false;
    update_dialog_ = screens::update_dialog::kNone;
    update_dialog_focus_ = 0;
    update_latest_version_.clear();
    update_dialog_url_.clear();
    update_release_notes_.clear();
}

void App::apply_update_result_dialog_locked(const application::UpdateCheckResult &result) {
    if (result.status == application::UpdateCheckStatus::Available) {
        update_dialog_ = screens::update_dialog::kAvailable;
        update_latest_version_ = result.info.latest_version;
        update_dialog_url_ = result.info.release_url;
        update_release_notes_ = result.info.release_notes;
    } else if (result.status == application::UpdateCheckStatus::UpToDate) {
        update_dialog_ = screens::update_dialog::kUpToDate;
        update_latest_version_ = result.info.current_version;
        update_dialog_url_.clear();
        update_release_notes_.clear();
    } else {
        update_dialog_ = (result.error_code == "update.network" || result.error_code == "update.http")
                             ? screens::update_dialog::kNetworkError
                             : screens::update_dialog::kServerError;
        update_latest_version_.clear();
        update_dialog_url_.clear();
        update_release_notes_.clear();
    }
    // Two-button dialogs default to the safe secondary action (Close).
    update_dialog_focus_ = screens::update_dialog::two_buttons(update_dialog_) ? 1 : 0;
}

void App::start_update_check(bool automatic) {
    bool expected = false;
    if (!update_check_running_.compare_exchange_strong(expected, true)) return;
    if (update_thread_.joinable()) update_thread_.join();
    {
        std::lock_guard<std::mutex> lock(update_mutex_);
        update_result_ready_ = false;
    }
    update_result_pending_.store(false, std::memory_order_release);
    LOGI("main", "Update check started (%s)", automatic ? "automatic" : "manual");
    update_thread_done_.store(false, std::memory_order_release);
    update_thread_ = std::thread([this, automatic] {
        ThreadDoneGuard done{update_thread_done_};
        application::UpdateCheckResult result;
        try {
            result = application::check_for_update(update_port_, current_version_, update_channel());
        } catch (const std::exception &e) {
            result.status = application::UpdateCheckStatus::Error;
            result.error_code = "update.exception";
            result.info.current_version = current_version_;
            LOGW("main", "Update check failed: %s", e.what());
        } catch (...) {
            result.status = application::UpdateCheckStatus::Error;
            result.error_code = "update.exception";
            result.info.current_version = current_version_;
        }
        {
            std::lock_guard<std::mutex> lock(update_mutex_);
            update_result_ = result;
            update_result_auto_ = automatic;
            update_result_ready_ = true;
        }
        update_result_pending_.store(true, std::memory_order_release);
        wake_ui();
    });
}

void App::start_manual_update_check() {
    bool refused = false;
    bool start_new = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        application::UpdateCheckGate gate;
        gate.check_in_flight = update_check_running_.load();
        gate.active_session = application::session_is_active(session_activity_locked());
        gate.streaming_or_busy = screen_ == Screen::Streaming ||
                                 screen_ == Screen::CompanionController ||
                                 screen_ == Screen::GoogleCastController ||
                                 screen_ == Screen::Busy;
        gate.app_backgrounded = app_backgrounded_;
        if (application::update_check_blocked_during_session(gate)) {
            refused = true;
            toasts_.push("update_busy", i18n::tr("Update checks are unavailable during a game session."),
                         clock_.monotonic_ms(), 5000);
        } else {
            manual_check_pending_ = true;
            update_dialog_ = screens::update_dialog::kChecking;
            update_dialog_focus_ = 0;
            update_latest_version_.clear();
            update_dialog_url_.clear();
            update_release_notes_.clear();
            start_new = application::should_start_manual_update_check(gate);
        }
    }
    mark_ui_dirty();
    if (refused) {
        LOGI("main", "Manual update check refused during active session");
        return;
    }
    if (start_new) start_update_check(false);
}

void App::poll_browser_launch() {
    if (!browser_result_pending_.exchange(false, std::memory_order_acq_rel)) return;
    if (browser_thread_.joinable()) browser_thread_.join();
    browser_running_.store(false, std::memory_order_release);
    const int kind = browser_launch_kind_.load(std::memory_order_acquire);
    std::lock_guard<std::mutex> lock(m_);
    if (kind == 1) {
        if (!rollback_dialog_) return;
        if (browser_result_) {
            rollback_browser_error_ = false;
            close_rollback_dialog_locked();
            toasts_.push("releases_opened", i18n::tr("Opened Releases in browser"),
                         clock_.monotonic_ms(), 4000);
        } else {
            rollback_browser_error_ = true;
        }
        mark_ui_dirty();
        return;
    }
    if (update_dialog_ != screens::update_dialog::kAvailable) return;
    if (browser_result_) {
        close_update_dialog_locked();
    } else {
        update_dialog_ = screens::update_dialog::kBrowserError;
        update_dialog_focus_ = 0;
        // Retain update_dialog_url_ and update_latest_version_ so the QR code remains actionable.
    }
    mark_ui_dirty();
}

void App::poll_update_check() {
    if (!update_result_pending_.load(std::memory_order_acquire)) return;
    application::UpdateCheckResult result;
    bool auto_origin = false;
    {
        std::lock_guard<std::mutex> lock(update_mutex_);
        if (!update_result_ready_) return;
        update_result_ready_ = false;
        update_result_pending_.store(false, std::memory_order_release);
        result = update_result_;
        auto_origin = update_result_auto_;
    }
    if (update_thread_.joinable()) update_thread_.join();
    update_check_running_ = false;
    if (result.ok()) {
        if (result.available())
            LOGI("main", "Update available: %s (installed %s)", result.info.latest_version.c_str(),
                 result.info.current_version.c_str());
        else
            LOGI("main", "Update check: up to date (%s)", result.info.current_version.c_str());
    } else {
        LOGW("main", "Update check failed: %s", result.error_code.c_str());
    }
    std::lock_guard<std::mutex> lock(m_);
    if (manual_check_pending_) {
        manual_check_pending_ = false;
        if (screen_ == Screen::Settings) {
            apply_update_result_dialog_locked(result);
            mark_ui_dirty();
        }
        return;
    }
    if (auto_origin && result.available() && auto_notified_version_ != result.info.latest_version) {
        auto_notified_version_ = result.info.latest_version;
        const std::string text = i18n::tr_format("Update {version} available", result.info.latest_version);
        toasts_.push("update:" + result.info.latest_version, text, clock_.monotonic_ms());
        mark_ui_dirty();
    }
}

void App::maybe_auto_update_check() {
    application::UpdateAutoCheckGate gate;
    {
        std::lock_guard<std::mutex> lock(m_);
        gate.already_attempted = auto_update_attempted_;
        gate.check_in_flight = update_check_running_.load();
        gate.home_screen = screen_ == Screen::Home;
        gate.home_idle = worker_.finished() && !after_cancel_;
        gate.signin_screen = screen_ == Screen::SignIn && !after_cancel_;
        gate.modal_or_overlay =
            shell_.overlay != screens::Overlay::None || shell_.confirm != screens::kConfirmNone;
        gate.streaming_or_busy = screen_ == Screen::Streaming ||
                                 screen_ == Screen::CompanionController ||
                                 screen_ == Screen::GoogleCastController ||
                                 screen_ == Screen::Busy ||
                                 screen_ == Screen::Pair || screen_ == Screen::Error ||
                                 screen_ == Screen::BootIntro;
        gate.active_session = application::session_is_active(session_activity_locked());
        if (!application::should_start_auto_update_check(gate)) return;
        auto_update_attempted_ = true;
    }
    start_update_check(true);
}

void App::activate_update_dialog_locked(std::unique_lock<std::mutex> &lock) {
    const int kind = update_dialog_;
    if (!screens::update_dialog::two_buttons(kind) || update_dialog_focus_ == 1) {
        close_update_dialog_locked();
        return;
    }
    if (kind == screens::update_dialog::kAvailable) {
        if (browser_running_.load(std::memory_order_acquire)) return;
        const std::string url = update_dialog_url_;
        if (!application::is_release_page_url(url)) {
            update_dialog_ = screens::update_dialog::kBrowserError;
            update_dialog_focus_ = 0;
            return;
        }
        const bool try_store = platform_.capabilities().supports_store_update;
        if (browser_thread_.joinable()) browser_thread_.join();
        browser_launch_kind_.store(0, std::memory_order_release);
        browser_running_.store(true, std::memory_order_release);
        browser_result_pending_.store(false, std::memory_order_release);
        browser_thread_done_.store(false, std::memory_order_release);
        browser_thread_ = std::thread([this, url, try_store] {
            ThreadDoneGuard done{browser_thread_done_};
            bool ok = false;
            if (try_store) ok = platform_.open_update_store();
            if (!ok) ok = platform_.open_url(url);
            browser_result_ = ok;
            browser_result_pending_.store(true, std::memory_order_release);
            wake_ui();
        });
        return;
    }
    if (kind == screens::update_dialog::kNetworkError || kind == screens::update_dialog::kServerError) {
        lock.unlock();
        start_manual_update_check();
        lock.lock();
    }
}

}  // namespace xs::tv::app_detail
