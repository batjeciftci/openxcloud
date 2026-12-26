#include "app/tv/tv_app.hpp"

namespace xs::tv::app_detail {

void App::set_pointer_logical(int lx, int ly) {
    const int lw = ui_.width(), lh = ui_.height();
    const int nx = std::clamp(lx, 0, lw - 1);
    const int ny = std::clamp(ly, 0, lh - 1);
    const bool was_active = pointer_active_;
    const int old_hit = was_active ? ui_.hit_at(pointer_x_, pointer_y_) : 0;
    pointer_x_ = nx;
    pointer_y_ = ny;
    pointer_active_ = true;
    last_pointer_move_ = std::chrono::steady_clock::now();
    ui_.set_pointer(pointer_x_, pointer_y_, true);
    bool visibility_changed = false;
    if (!cursor_shown_) {
        SDL_ShowCursor(SDL_ENABLE);
        cursor_shown_ = true;
        visibility_changed = true;
    }
    const int new_hit = ui_.hit_at(pointer_x_, pointer_y_);
    if (!was_active || old_hit != new_hit || visibility_changed) {
        pointer_revision_++;
        if (streaming_screen_.load(std::memory_order_acquire)) {
            if (menu_open_ || stream_pad_lost_overlay_.load(std::memory_order_acquire)) mark_stream_dirty();
        } else {
            mark_ui_dirty();
        }
    }
}

void App::set_pointer_from_window(int wx, int wy, Uint32 window_id) {
    int ww = 0, wh = 0;
    if (SDL_Window *win = SDL_GetWindowFromID(window_id)) SDL_GetWindowSize(win, &ww, &wh);
    int lw = ui_.width(), lh = ui_.height();
    int lx = ww > 0 ? std::clamp(wx * lw / ww, 0, lw - 1) : wx;
    int ly = wh > 0 ? std::clamp(wy * lh / wh, 0, lh - 1) : wy;
    set_pointer_logical(lx, ly);
}

// Magic Remote / mouse click path shared by real pointer events and virtual pointer automation.
void App::click_pointer_logical(int lx, int ly) {
    set_pointer_logical(lx, ly);
    int hit = ui_.hit_at(pointer_x_, pointer_y_);
    if (hit) dispatch_pointer(hit);
}

void App::click_hit_target(int hit_id) {
    int cx = 0, cy = 0;
    if (!ui_.hit_center(hit_id, cx, cy)) return;
    set_pointer_logical(cx, cy);
    int hit = ui_.hit_at(pointer_x_, pointer_y_);
    if (hit == hit_id) dispatch_pointer(hit);
}

// Streaming remote buttons go through the same production gamepad path as stream_key().
void App::virtual_stream_action(UiAction action) {
    if (action == UiAction::Exit || action == UiAction::Menu) {
        LOGI("input", "Virtual stream menu");
        open_stream_menu();
        return;
    }
    uint16_t bit = 0;
    switch (action) {
        case UiAction::Up: bit = GamepadButton::kUp; break;
        case UiAction::Down: bit = GamepadButton::kDown; break;
        case UiAction::Left: bit = GamepadButton::kLeft; break;
        case UiAction::Right: bit = GamepadButton::kRight; break;
        case UiAction::Confirm: bit = GamepadButton::kA; break;
        case UiAction::Back: bit = GamepadButton::kB; break;
        case UiAction::PageUp: bit = GamepadButton::kMenu; break;
        case UiAction::PageDown: bit = GamepadButton::kView; break;
        default: return;
    }
    const int64_t now_us = std::chrono::duration_cast<std::chrono::microseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
    set_pad(remote_pad_.tap(bit, now_us));
}

void App::dispatch_virtual_input(const ports::InputEvent &ev) {
    using Kind = ports::InputEvent::Kind;
    if (ev.kind == Kind::PointerMove || ev.kind == Kind::PointerClick) {
        if (streaming_screen_.load(std::memory_order_acquire) && !menu_open_ &&
            !stream_pad_lost_overlay_.load(std::memory_order_acquire))
            return;
    }
    if (ev.kind == Kind::PointerMove) {
        set_pointer_logical(ev.x, ev.y);
        return;
    }
    if (ev.kind == Kind::PointerClick) {
        click_pointer_logical(ev.x, ev.y);
        return;
    }
    if (ev.kind == Kind::SemanticClick) {
        // Legacy semantic tab/filter actions target logical destinations, not a visible widget.
        if ((ev.hit_id >= screens::hit::kTabBase && ev.hit_id <= screens::hit::kTabBase + 3) ||
            (ev.hit_id >= screens::hit::kFilterBase && ev.hit_id < screens::hit::kFilterBase + 6)) {
            dispatch_pointer(ev.hit_id);
            return;
        }
        click_hit_target(ev.hit_id);
        return;
    }
    if (ev.kind != Kind::RemoteAction) return;
    UiAction action = ev.action;
    if (action == UiAction::None) return;
    if (current() == Screen::Streaming && !menu_open_) {
        virtual_stream_action(action);
        return;
    }
    clear_pointer_hover();
    last_input_pad_ = false;
    last_input_ps_ = false;
    on_key(action);
}

// D-pad/gamepad navigation must own the highlight: drop any hovering pointer visual.
void App::clear_pointer_hover() {
    if (!pointer_active_) return;
    pointer_active_ = false;
    pointer_revision_++;
    ui_.set_pointer(pointer_x_, pointer_y_, false);
    if (streaming_screen_.load(std::memory_order_acquire)) {
        if (menu_open_ || stream_pad_lost_overlay_.load(std::memory_order_acquire)) mark_stream_dirty();
    } else {
        mark_ui_dirty();
    }
}

// Pointer (Magic Remote / mouse) clicks map the hit region under the cursor to the same
// actions as D-pad focus + OK; hover itself never changes keyboard focus.
void App::dispatch_pointer(int hit_id) {
    mark_ui_dirty();
    if (streaming_screen_.load(std::memory_order_acquire)) mark_stream_dirty();
    using namespace screens::hit;
    if (hit_id == kPip && session_overlay_ && stream_) {
        resume_session();
        return;
    }
    // Legacy semantic tab targets stay wired to the matching destinations.
    if (hit_id >= kTabBase && hit_id <= kTabBase + 3) {
        std::unique_lock<std::mutex> lock(m_);
        if (modal_owns_input_locked()) return;
        const int t = hit_id - kTabBase;
        if (t == 0) {
            open_home_locked();
        } else if (t == 1) {
            open_consoles_locked();
        } else if (t == 2) {
            open_settings_locked();
        } else {
            open_library_locked();
        }
        return;
    }
    if (hit_id >= kFilterBase && hit_id < kFilterBase + 6) {
        std::unique_lock<std::mutex> lock(m_);
        if (modal_owns_input_locked()) return;
        open_library_locked();
        library_.focus = screens::kLibraryFocusFilters;
        library_.keyboard_open = false;
        toggle_library_facet_locked(hit_id - kFilterBase);
        return;
    }
    if (hit_id >= kHeaderGuide && hit_id <= kHeaderSearch) {
        if (hit_id == kHeaderSearch) {
            std::unique_lock<std::mutex> lock(m_);
            open_library_search_locked();
            return;
        }
        if (hit_id == kHeaderGuide) {
            std::unique_lock<std::mutex> lock(m_);
            const Screen cur = screen_;
            if (cur == Screen::Home || cur == Screen::Library || cur == Screen::Consoles ||
                cur == Screen::GameDetail) {
                if (shell_.overlay == screens::Overlay::Guide) {
                    shell_.overlay = screens::Overlay::None;
                    normalize_shell_focus_locked();
                } else {
                    open_guide_overlay_locked();
                }
            }
            return;
        }
        if (hit_id == kHeaderHome) {
            std::unique_lock<std::mutex> lock(m_);
            open_home_locked();
            return;
        }
        if (hit_id == kHeaderConsoles) {
            std::unique_lock<std::mutex> lock(m_);
            open_consoles_locked();
            return;
        }
        if (hit_id == kHeaderLibrary) {
            std::unique_lock<std::mutex> lock(m_);
            open_library_locked();
            return;
        }
        if (hit_id == kHeaderControllers) {
            open_controllers();
            return;
        }
        if (hit_id == kHeaderProfile) {
            std::unique_lock<std::mutex> lock(m_);
            const Screen cur = screen_;
            if (cur == Screen::Home || cur == Screen::Library || cur == Screen::Consoles ||
                cur == Screen::GameDetail) {
                if (shell_.overlay == screens::Overlay::Profile) {
                    shell_.overlay = screens::Overlay::None;
                    normalize_shell_focus_locked();
                } else {
                    open_profile_overlay_locked();
                }
            }
            return;
        }
    }

    const Screen cur = current();
    if (cur == Screen::Home || cur == Screen::Library || cur == Screen::Consoles ||
        cur == Screen::GameDetail) {
        std::unique_lock<std::mutex> lock(m_);
        if (preflight_state_.open) {
            if (hit_id == kPreflightConnect) {
                preflight_state_.focus = 0;
                shell_modal_key_locked(UiAction::Confirm, lock);
            } else if (hit_id == kPreflightContinue) {
                preflight_state_.focus = 1;
                shell_modal_key_locked(UiAction::Confirm, lock);
            } else if (hit_id == kPreflightClose) {
                shell_modal_key_locked(UiAction::Back, lock);
            }
            return;
        }
        if (shell_.confirm != screens::kConfirmNone) {
            if (hit_id == kDialogConfirm) {
                const int c = shell_.confirm;
                shell_.confirm = screens::kConfirmNone;
                shell_.dialog_focus = 1;
                if (c == screens::kConfirmQuit) quit_ = true;
                else if (c == screens::kConfirmSignOut) {
                    lock.unlock();
                    sign_out();
                }
            } else if (hit_id == kDialogCancel) {
                shell_.confirm = screens::kConfirmNone;
                shell_.dialog_focus = 1;
                normalize_shell_focus_locked();
            }
            return;
        }
        if (shell_.overlay == screens::Overlay::Guide) {
            if (hit_id >= kGuideTabBase && hit_id < kGuideTabBase + screens::guide_tab::kCount) {
                switch_guide_tab_locked(hit_id - kGuideTabBase);
                shell_.social.tab_bar_focused = false;
            } else if (hit_id == kGuideClose) {
                shell_.overlay = screens::Overlay::None;
                shell_.social.tab_bar_focused = false;
                normalize_shell_focus_locked();
            } else if (hit_id == kGuideProfile || hit_id == kGuideTabProfile) {
                shell_.overlay = screens::Overlay::Profile;
                shell_.overlay_focus = screens::profile_focus::kConsoles;
            } else if (shell_.guide_tab == screens::guide_tab::kPrimary && hit_id == kGuidePlay) {
                activate_guide_locked(screens::guide_focus::kLastPlayed, lock);
            } else if (shell_.guide_tab == screens::guide_tab::kPrimary &&
                       hit_id >= kGuideRowBase && hit_id < kGuideRowBase + 5) {
                static const int map[5] = {screens::guide_focus::kHome, screens::guide_focus::kLibrary,
                                           screens::guide_focus::kConsoles, screens::guide_focus::kRecent,
                                           screens::guide_focus::kSearch};
                activate_guide_locked(map[hit_id - kGuideRowBase], lock);
            } else if (shell_.guide_tab == screens::guide_tab::kPrimary && hit_id == kGuideControllers) {
                activate_guide_locked(screens::guide_focus::kControllers, lock);
            } else if (shell_.guide_tab == screens::guide_tab::kPrimary && hit_id == kGuideSettings) {
                activate_guide_locked(screens::guide_focus::kSettings, lock);
            } else if (shell_.guide_tab == screens::guide_tab::kPrimary && hit_id == kGuideSignOut) {
                activate_guide_locked(screens::guide_focus::kSignOut, lock);
            } else if (shell_.guide_tab == screens::guide_tab::kPrimary && hit_id == kGuideQuit) {
                activate_guide_locked(screens::guide_focus::kQuit, lock);
            }
            return;
        }
        if (shell_.overlay == screens::Overlay::Profile) {
            if (hit_id >= kProfileRowBase && hit_id < kProfileRowBase + screens::profile_focus::kCount) {
                activate_profile_locked(hit_id - kProfileRowBase, lock);
            } else if (hit_id == kProfileDismiss || hit_id == kProfileClose) {
                shell_.overlay = screens::Overlay::None;
                normalize_shell_focus_locked();
            }
            return;
        }
        if (cur == Screen::GameDetail) {
            if (hit_id == kDetailPlay) {
                shell_.header_focused = false;
                detail_.focus = screens::detail_focus::kPlay;
                if (detail_game_.cloud_playable) {
                    Game t = detail_game_;
                    lock.unlock();
                    connect_cloud(t);
                }
            } else if (hit_id == kDetailBack) {
                shell_.header_focused = false;
                detail_.focus = screens::detail_focus::kBack;
                close_game_detail_locked();
            }
            return;
        }
        if (cur == Screen::Home) {
            if (hit_id == kHomeRecentlyPlayed) {
                library_.search_mode = false;
                library_.filters = catalog_filter::kRecent;
                library_.saved_focus = 1;
                apply_filter_locked();
                open_library_locked();
                if (!library_titles_.empty()) {
                    library_.focus = 1;
                    library_.saved_focus = 1;
                }
            } else if (hit_id >= kTitleBase && hit_id < kTitleBase + screens::hit::kTitleCapacity) {
                const int i = hit_id - kTitleBase;
                if (i >= 0 && i < static_cast<int>(recent_titles_.size())) {
                    home_.focus = i + 1;
                    home_.saved_jump_focus = i + 1;
                    Game t = recent_titles_[static_cast<size_t>(i)];
                    lock.unlock();
                    open_game_detail(t);
                }
            } else if (hit_id >= kConsoleCardBase &&
                       hit_id < kConsoleCardBase + screens::hit::kConsoleCardCapacity) {
                const int i = hit_id - kConsoleCardBase;
                const int cn = static_cast<int>(consoles_.size());
                if (i >= 0 && i < cn) {
                    home_.focus = -4;
                    home_.lower_focus = i;
                    Console c = consoles_[static_cast<size_t>(i)];
                    lock.unlock();
                    connect_console(c);
                } else if (i >= cn && i - cn < static_cast<int>(home_.featured.size())) {
                    home_.focus = -4;
                    home_.lower_focus = i;
                    const Game *g = find_game_by_id_locked(
                        home_.featured[static_cast<size_t>(i - cn)].game_id);
                    if (g) {
                        Game t = *g;
                        lock.unlock();
                        open_game_detail(t);
                    }
                }
            }
            return;
        }
        if (cur == Screen::Library) {
            if (hit_id == kSearchField) {
                shell_.header_focused = false;
                library_.focus = screens::kLibraryFocusSearch;
                library_.keyboard_open = true;
                library_.key_focus = std::clamp(library_.key_focus, 0, 30);
                return;
            }
            if (hit_id == kSearchClear) {
                clear_library_query_locked();
                return;
            }
            if (hit_id >= kKeyboardBase && hit_id < kKeyboardBase + 40) {
                shell_.header_focused = false;
                library_.focus = screens::kLibraryFocusSearch;
                library_.keyboard_open = true;
                library_.key_focus = hit_id - kKeyboardBase;
                lock.unlock();
                on_key(UiAction::Confirm);
                return;
            }
            if (hit_id >= kTitleBase && hit_id < kTitleBase + screens::hit::kTitleCapacity) {
                const int i = hit_id - kTitleBase;
                if (i >= 0 && i < static_cast<int>(library_titles_.size())) {
                    library_.focus = i + 1;
                    library_.saved_focus = i + 1;
                    library_.keyboard_open = false;
                    const int visible_rows = screens::library_visible_rows(ui_.height(), false);
                    library_.scroll_row = application::grid_scroll_row_for_focus(
                        library_.scroll_row, i, static_cast<int>(library_titles_.size()),
                        screens::kLibraryColumns, visible_rows);
                    Game t = library_titles_[static_cast<size_t>(i)];
                    lock.unlock();
                    open_game_detail(t);
                }
            }
            return;
        }
        if (cur == Screen::Consoles) {
            if (hit_id == kConsolesRefresh) {
                consoles_view_.focus = application::kConsolesFocusRefresh;
                shell_.header_focused = false;
                lock.unlock();
                request_refresh();
                return;
            }
            if (hit_id >= kConsoleCardBase &&
                hit_id < kConsoleCardBase + screens::hit::kConsoleCardCapacity) {
                const int i = hit_id - kConsoleCardBase;
                if (i >= 0 && i < static_cast<int>(consoles_.size())) {
                    consoles_view_.focus = i;
                    consoles_view_.saved_focus = i;
                    Console c = consoles_[static_cast<size_t>(i)];
                    lock.unlock();
                    connect_console(c);
                }
            }
            return;
        }
    }

    switch (cur) {
        case Screen::Settings: {
            std::unique_lock<std::mutex> lock(m_);
            if (update_dialog_ != screens::update_dialog::kNone) {
                if (hit_id == kDialogConfirm) {
                    update_dialog_focus_ = 0;
                    settings_key_locked(UiAction::Confirm, lock);
                } else if (hit_id == kDialogCancel &&
                           screens::update_dialog::two_buttons(update_dialog_)) {
                    update_dialog_focus_ = 1;
                    settings_key_locked(UiAction::Confirm, lock);
                }
                return;
            }
            if (settings_confirm_action_ != 0) {
                if (hit_id == kDialogConfirm) {
                    settings_dialog_focus_ = 0;
                    lock.unlock();
                    on_key(UiAction::Confirm);
                } else if (hit_id == kDialogCancel) {
                    settings_confirm_action_ = 0;
                    settings_dialog_focus_ = 1;
                }
                return;
            }
            if (hit_id == kSettingClose) {
                settings_.save(storage_);
                close_settings_locked();
                return;
            }
            if (hit_id >= kSettingCategoryBase && hit_id < kSettingCategoryBase + screens::kSettingCategories) {
                settings_category_ = hit_id - kSettingCategoryBase;
                settings_category_focus_ = false;
                const int first = first_row_in_group_locked(settings_category_);
                if (first >= 0) settings_focus_ = first;
                return;
            }
            if (hit_id >= kSettingRowBase && hit_id < kSettingRowBase + 32) {
                const int i = hit_id - kSettingRowBase;
                if (i >= 0 && i < static_cast<int>(settings_rows_.size())) {
                    settings_category_ = std::clamp(settings_rows_[static_cast<size_t>(i)].group, 0,
                                                    screens::kSettingCategories - 1);
                    settings_focus_ = i;
                    settings_category_focus_ = false;
                    settings_key_locked(UiAction::Confirm, lock);
                }
            }
            return;
        }
        case Screen::Pair: {
            std::unique_lock<std::mutex> lock(m_);
            if (!platform_.capabilities().in_app_bluetooth_pairing || !pair_state_.can_pair) return;
            if (pair_state_.confirm_unpair) {
                if (hit_id == kDialogConfirm) {
                    pair_state_.confirm_focus = 0;
                    lock.unlock();
                    on_key(UiAction::Confirm);
                } else if (hit_id == kDialogCancel) {
                    pair_state_.confirm_unpair = false;
                    pair_state_.confirm_focus = 1;
                }
                return;
            }
            if (hit_id >= kPairRowBase && hit_id < kPairScan) {
                int i = hit_id - kPairRowBase;
                if (i > 0) {
                    pair_state_.focus = i;
                    lock.unlock();
                    on_key(UiAction::Confirm);
                }
            } else if (hit_id == kPairScan) {
                pair_state_.focus = 0;
                lock.unlock();
                on_key(UiAction::Confirm);
            }
            return;
        }
        case Screen::Error: {
            std::unique_lock<std::mutex> lock(m_);
            if (hit_id == kErrorOk) {
                err_focus_ = 0;
                lock.unlock();
                on_key(UiAction::Confirm);
            } else if (hit_id == kErrorAlt && !err_alt_label_.empty()) {
                err_focus_ = 1;
                lock.unlock();
                on_key(UiAction::Confirm);
            }
            return;
        }
        case Screen::Streaming: {
            if (stream_pad_lost_overlay_.load(std::memory_order_acquire) &&
                hit_id == kStreamPadLostContinue) {
                std::lock_guard<std::mutex> lock(m_);
                if (stream_pad_watch_.dismiss()) {
                    stream_pad_lost_overlay_.store(false, std::memory_order_release);
                    if (!menu_open_) clear_pointer_hover();
                    mark_stream_dirty();
                }
                return;
            }
            if (!menu_open_) return;
            std::unique_lock<std::mutex> lock(m_);
            if (stream_confirm_ != 0) {
                if (hit_id == kDialogConfirm) {
                    stream_dialog_focus_ = 0;
                    lock.unlock();
                    on_key(UiAction::Confirm);
                } else if (hit_id == kDialogCancel) {
                    stream_confirm_ = 0;
                    stream_dialog_focus_ = 1;
                }
                return;
            }
            if (hit_id == kGuideClose) {
                lock.unlock();
                on_key(UiAction::Back);
                return;
            }
            if (hit_id >= kStreamTabBase && hit_id < kStreamTabBase + screens::guide_tab::kCount) {
                switch_stream_menu_tab_locked(hit_id - kStreamTabBase);
                stream_social_view_.tab_bar_focused = false;
                mark_stream_dirty();
                return;
            }
            if (stream_menu_tab_ != screens::guide_tab::kPrimary) return;
            const int menu_count = stream_kind_cloud_ ? 7 : 8;
            if (hit_id >= kStreamItemBase && hit_id < kStreamItemBase + menu_count) {
                menu_focus_ = hit_id - kStreamItemBase;
                stream_social_view_.tab_bar_focused = false;
                lock.unlock();
                on_key(UiAction::Confirm);
            }
            return;
        }
        default:
            return;
    }
}

}  // namespace xs::tv::app_detail
