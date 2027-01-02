#include "tv_app.hpp"
#include "app_clock_internal.hpp"

namespace xs::tv::app_detail {

void App::on_key(UiAction k) {
    mark_ui_dirty();
    if (streaming_screen_.load(std::memory_order_acquire)) mark_stream_dirty();
    {
        std::unique_lock<std::mutex> lock(m_);
        if (tv_approval_modal_.open) {
            tv_approval_modal_key_locked(k, lock);
            return;
        }
        if (tv_pair_modal_.open) {
            tv_pair_modal_key_locked(k, lock);
            return;
        }
        if (cast_modal_.open) {
            cast_modal_key_locked(k, lock);
            return;
        }
        if (google_cast_modal_.open) {
            google_cast_modal_key_locked(k, lock);
            return;
        }
    }
    switch (current()) {
        case Screen::BootIntro: {
            bool skipped = false;
            {
                std::lock_guard<std::mutex> lock(m_);
                const double cur_s = static_cast<double>(steady_now_us()) / 1000000.0;
                if (boot_intro_.can_skip(cur_s)) skipped = finish_boot_intro_locked();
            }
            if (skipped) stop_boot_chime();
            break;
        }
        case Screen::SignIn: {
            bool do_open = false;
            bool do_cancel = false;
            {
                std::lock_guard<std::mutex> lock(m_);
                if (diagnostics_dialog_) {
                    if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Confirm) {
                        close_diagnostics_dialog_locked();
                    }
                    break;
                }
                if (handle_quit_confirm_key_locked(k)) break;
                const bool can_open =
                    ports::can_open_signin_in_browser(platform_.capabilities(), signin_.code);
                const bool can_cancel = account_switch_.can_cancel_signin(
                    add_account_active_.load(std::memory_order_acquire), roster_);
                if (k == UiAction::Menu) {
                    open_diagnostics_dialog_locked();
                } else if (k == UiAction::Back || k == UiAction::Exit) {
                    if (can_cancel) do_cancel = true;
                    else request_quit_confirm_locked();
                } else if (k == UiAction::Up || k == UiAction::Down || k == UiAction::Left ||
                           k == UiAction::Right) {
                    signin_.focus = application::step_signin_focus(signin_.focus, can_open, can_cancel, k);
                    mark_ui_dirty();
                } else if (k == UiAction::Confirm) {
                    const int focus = application::normalize_signin_focus(signin_.focus, can_open, can_cancel);
                    signin_.focus = focus;
                    if (focus == application::signin_focus::kOpenBrowser && can_open) {
                        do_open = true;
                    } else if (focus == application::signin_focus::kCancel && can_cancel) {
                        do_cancel = true;
                    } else if (focus == application::signin_focus::kDiagnostics) {
                        open_diagnostics_dialog_locked();
                    }
                }
            }
            if (do_open) launch_signin_browser();
            else if (do_cancel) cancel_signin_return();
            break;
        }
        case Screen::Busy:
            if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Confirm) {
                bool cancelled_waiting_backoff = false;
                bool do_cancel = false;
                {
                    std::lock_guard<std::mutex> lock(m_);
                    if (k == UiAction::Confirm && busy_meta_.empty()) break;
                    do_cancel = true;
                    const bool waiting_backoff =
                        reconnect_.phase == application::ReconnectPhase::WaitingBackoff ||
                        reconnect_.phase == application::ReconnectPhase::DeferredUntilForeground;
                    cancel_auto_reconnect_locked(true);
                    if (waiting_backoff && worker_.finished()) {
                        busy_meta_.clear();
                        cancel_ = false;
                        after_cancel_ = false;
                        screen_ = Screen::Home;
                        streaming_screen_.store(false, std::memory_order_release);
                        normalize_shell_focus_locked();
                        refresh_input_live_locked();
                        cancelled_waiting_backoff = true;
                    } else {
                        cancel_ = true;
                        if (stream_) stream_->cancel();
                        busy_title_ = "Cancelling\xE2\x80\xA6";
                        busy_detail_.clear();
                        after_cancel_ = true;
                    }
                }
                if (do_cancel) worker_.clear_pending();
                if (cancelled_waiting_backoff) {
                    LOGI("main", "Auto-reconnect cancelled by user; returning to Home");
                    refresh_background_gate();
                    wake_ui();
                }
            }
            break;
        case Screen::Home:
            home_key(k);
            break;
        case Screen::Library:
            library_key(k);
            break;
        case Screen::Consoles:
            consoles_key(k);
            break;
        case Screen::GameDetail:
            detail_key(k);
            break;
        case Screen::Settings:
            settings_key(k);
            break;
        case Screen::Pair:
            pair_key(k == UiAction::Menu ? UiAction::Back : k);
            break;
        case Screen::CompanionController:
            companion_controller_key(k);
            break;
        case Screen::GoogleCastController:
            google_cast_controller_key(k);
            break;
        case Screen::Streaming: {  // in-stream menu open (guard against accidental exit if closed)
            if (!menu_open_) {
                if (application::resolve_closed_stream_menu_key(k) ==
                    application::ClosedStreamMenuKeyAction::OpenMenu) {
                    open_stream_menu();
                }
                break;
            }
            if (stream_confirm_ != 0) {
                if (k == UiAction::Back || k == UiAction::Exit) {
                    stream_confirm_ = 0;
                    stream_dialog_focus_ = 1;
                } else if (k == UiAction::Confirm) {
                    int action = stream_confirm_;
                    bool do_it = stream_dialog_focus_ == 0;
                    stream_confirm_ = 0;
                    stream_dialog_focus_ = 1;
                    if (do_it && action == 1) {
                        set_menu_open(false);
                        stop_stream();
                        set_screen(Screen::Home);
                        request_refresh();
                        last_stats_ = std::chrono::steady_clock::now();
                    } else if (do_it && action == 2) {
                        set_menu_open(false);
                        quit_ = true;
                    } else if (do_it && action == 3) {
                        restart_console(stream_console_id_);
                    }
                } else {
                    stream_dialog_focus_ =
                        application::step_two_button_dialog_focus(stream_dialog_focus_, k, true);
                }
                break;
            }
            const int menu_count = application::stream_menu_row_count(stream_kind_cloud_);
            const auto *menu_rows = application::stream_menu_rows(stream_kind_cloud_);
            const int dock_base = menu_count;
            const int dock_last = dock_base + application::kStreamMenuDockCount - 1;
            if (k == UiAction::PageUp || k == UiAction::PageDown) {
                std::lock_guard<std::mutex> lock(m_);
                const int dir = k == UiAction::PageDown ? 1 : -1;
                switch_stream_menu_tab_locked(
                    (stream_menu_tab_ + dir + screens::guide_tab::kCount) % screens::guide_tab::kCount);
                mark_stream_dirty();
                break;
            }
            if (k == UiAction::Back || k == UiAction::Exit) {
                std::lock_guard<std::mutex> lock(m_);
                set_menu_open(false);
                refresh_input_live_locked();
                break;
            }
            if (stream_social_view_.tab_bar_focused) {
                std::lock_guard<std::mutex> lock(m_);
                if (k == UiAction::Left || k == UiAction::Right) {
                    const int next_tab = std::clamp(
                        stream_menu_tab_ + (k == UiAction::Right ? 1 : -1), 0,
                        screens::guide_tab::kCount - 1);
                    if (next_tab != stream_menu_tab_) switch_stream_menu_tab_locked(next_tab);
                } else if (k == UiAction::Down || k == UiAction::Confirm) {
                    stream_social_view_.tab_bar_focused = false;
                    if (stream_menu_tab_ == screens::guide_tab::kPrimary) menu_focus_ = 0;
                }
                mark_stream_dirty();
                break;
            }
            if (stream_menu_tab_ != screens::guide_tab::kPrimary) {
                std::lock_guard<std::mutex> lock(m_);
                const int total = static_cast<int>(
                    stream_menu_tab_ == screens::guide_tab::kAchievements
                        ? stream_social_view_.achievements.size()
                        : stream_social_view_.friends.size());
                const int visible = screens::guide_social_visible_rows(stream_menu_tab_, ui_.height(), true);
                if (k == UiAction::Up) {
                    if (stream_social_view_.scroll > 0)
                        stream_social_view_.scroll =
                            application::clamp_social_scroll(stream_social_view_.scroll - 1, total, visible);
                    else
                        stream_social_view_.tab_bar_focused = true;
                } else if (k == UiAction::Down) {
                    stream_social_view_.scroll =
                        application::clamp_social_scroll(stream_social_view_.scroll + 1, total, visible);
                } else if (k == UiAction::Right) {
                    set_menu_open(false);
                    refresh_input_live_locked();
                }
                mark_stream_dirty();
                break;
            }
            if (k == UiAction::Up) {
                if (menu_focus_ >= dock_base) {
                    menu_focus_ = menu_count - 1;
                } else if (menu_focus_ == 0) {
                    std::lock_guard<std::mutex> lock(m_);
                    stream_social_view_.tab_bar_focused = true;
                    mark_stream_dirty();
                } else {
                    menu_focus_ = std::max(0, menu_focus_ - 1);
                }
            } else if (k == UiAction::Down) {
                if (menu_focus_ < menu_count - 1) {
                    menu_focus_++;
                } else if (menu_focus_ == menu_count - 1) {
                    menu_focus_ = dock_base;
                }
            } else if (k == UiAction::Left && menu_focus_ >= dock_base) {
                if (menu_focus_ > dock_base) menu_focus_--;
            } else if (k == UiAction::Right) {
                if (menu_focus_ >= dock_base) {
                    if (menu_focus_ < dock_last) menu_focus_++;
                } else {
                    std::lock_guard<std::mutex> lock(m_);
                    set_menu_open(false);
                    refresh_input_live_locked();
                }
            } else if (k == UiAction::Confirm) {
                if (menu_focus_ >= dock_base && menu_focus_ <= dock_last) {
                    const int dock_idx = menu_focus_ - dock_base;
                    if (dock_idx == 0) {
                        {
                            std::lock_guard<std::mutex> lock(m_);
                            if (toasts_.empty()) {
                                toasts_.push("notifications", i18n::tr("No new notifications"),
                                             clock_.monotonic_ms(), 3000);
                            } else {
                                toasts_.clear();
                            }
                            set_menu_open(false);
                            refresh_input_live_locked();
                        }
                        sync_stream_toasts(false);
                        mark_stream_dirty();
                    } else if (dock_idx == 1) {
                        enter_pip_browse();
                        open_controllers();
                    } else if (dock_idx == 2) {
                        enter_pip_browse();
                        open_settings();
                    } else if (dock_idx == 3) {
                        stream_confirm_ = 1;
                        stream_dialog_focus_ = 1;
                    }
                } else if (menu_focus_ >= 0 && menu_focus_ < menu_count) {
                    using application::StreamMenuAction;
                    switch (menu_rows[menu_focus_].action) {
                        case StreamMenuAction::ResumeOrXboxHome: {
                            const bool send_xbox_home = !stream_kind_cloud_;
                            {
                                std::lock_guard<std::mutex> lock(m_);
                                set_menu_open(false);
                                refresh_input_live_locked();
                            }
                            if (send_xbox_home) {
                                set_pad(remote_pad_.tap(GamepadButton::kGuide, steady_now_us()));
                            }
                            break;
                        }
                        case StreamMenuAction::RestartStream:
                            restart_stream();
                            break;
                        case StreamMenuAction::EndSession:
                            stream_confirm_ = 1;
                            stream_dialog_focus_ = 1;
                            break;
                        case StreamMenuAction::BrowsePip:
                            enter_pip_browse();
                            break;
                        case StreamMenuAction::PerformanceOverlay:
                            settings_.hud = (settings_.hud + 1) % Settings::kHudModeCount;
                            settings_.save(storage_);
                            LOGI("main", "Performance overlay set to %s from stream menu",
                                 Settings::kHudModes[std::clamp(settings_.hud, 0, Settings::kHudModeCount - 1)]);
                            mark_stream_dirty();
                            break;
                        case StreamMenuAction::LocalCoop: {
                            settings_.local_coop = (settings_.local_coop + 1) % 2;
                            settings_.save(storage_);
                            LOGI("input",
                                 "Local co-op preference changed to %s during active stream; restart required to "
                                 "apply input mode",
                                 settings_.local_coop ? "on" : "off");
                            std::lock_guard<std::mutex> lock(m_);
                            toasts_.push("coop_restart",
                                         i18n::tr("Local co-op changed. Restart the session to apply the new "
                                                  "input mode."),
                                         clock_.monotonic_ms(), 10000);
                            shell_events_.fetch_or(shell_event::kCoop, std::memory_order_acq_rel);
                            break;
                        }
                        case StreamMenuAction::RestartConsole:
                            stream_confirm_ = 3;
                            stream_dialog_focus_ = 1;
                            break;
                        case StreamMenuAction::QuitApp:
                            stream_confirm_ = 2;
                            stream_dialog_focus_ = 1;
                            break;
                    }
                }
            }
            break;
        }
        case Screen::Error: {
            std::unique_lock<std::mutex> lock(m_);
            if (diagnostics_dialog_) {
                if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Confirm) {
                    close_diagnostics_dialog_locked();
                }
                break;
            }
            if (handle_quit_confirm_key_locked(k)) break;
            const bool has_alt = !err_alt_label_.empty();
            if (k == UiAction::Menu) {
                open_diagnostics_dialog_locked();
            } else if (k == UiAction::Confirm) {
                const int focus = application::normalize_error_focus(err_focus_, has_alt);
                err_focus_ = focus;
                if (focus == application::error_diagnostics_focus(has_alt)) {
                    open_diagnostics_dialog_locked();
                } else {
                    auto action = (has_alt && focus == 1) ? on_error_alt_ : on_error_ok_;
                    lock.unlock();
                    if (action) action();
                }
            } else if (k == UiAction::Back || k == UiAction::Exit) {
                auto action = on_error_back_;
                lock.unlock();
                if (action) action();
            } else if (k == UiAction::Up || k == UiAction::Down || k == UiAction::Left ||
                       k == UiAction::Right) {
                err_focus_ = application::step_error_focus(err_focus_, has_alt, k);
            }
            break;
        }
    }
}

// While streaming: Exit opens the menu, other remote buttons drive the virtual gamepad.
void App::stream_key(const SDL_KeyboardEvent &k, bool down) {
    const int scancode = static_cast<int>(k.keysym.scancode);
    const int keycode = static_cast<int>(k.keysym.sym);
    if (down && platform_.is_stream_menu_key(scancode, keycode)) {
        LOGI("input", "Exit: stream menu");
        open_stream_menu();
        return;
    }
    uint16_t bit = platform_.map_stream_pad_key(scancode, keycode);
    if (!bit) {
        if (down && !k.repeat) LOGI("input", "Unmapped key scancode %d", k.keysym.scancode);
        return;
    }
    if (down && k.repeat) return;  // still held
    if (down) {
        set_pad(remote_pad_.key_down(bit));
    } else {
        set_pad(remote_pad_.key_up(bit));
    }
}

// Releases synthetic virtual taps whose short hold elapsed (called every tick while streaming).
void App::flush_releases() {
    if (!remote_pad_.pending()) return;
    const int64_t now_us = std::chrono::duration_cast<std::chrono::microseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
    uint16_t buttons = 0;
    if (remote_pad_.flush(now_us, buttons)) set_pad(buttons);
}

void App::set_pad(uint16_t buttons) {
    std::lock_guard<std::mutex> lock(m_);
    set_pad_locked(buttons);
}

// Caller holds m_: stream_ access is protected by the App mutex everywhere.
void App::set_pad_locked(uint16_t buttons) {
    if (buttons == pad_buttons_) return;
    pad_buttons_ = buttons;
    game_input_.set_remote_buttons(buttons);
}

void App::release_pad() {
    remote_pad_.clear();
    set_pad(0);
}

void App::release_pad_locked() {
    remote_pad_.clear();
    set_pad_locked(0);
}

// Home: reload the cloud title list and consoles quietly every 60 s.

}  // namespace xs::tv::app_detail
