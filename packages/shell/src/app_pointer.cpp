#include "tv_app.hpp"
#include "app_clock_internal.hpp"

namespace xs::tv::app_detail {

void App::set_touch_input_mode(bool enabled) {
    const bool clamped = ui::resolve_touch_input_mode(platform_.capabilities().form_factor, enabled);
    const bool prev = touch_input_mode_.exchange(clamped, std::memory_order_acq_rel);
    ui_.set_touch_mode(clamped);
    if (prev != clamped) mark_ui_dirty();
}

void App::cancel_scroll_momentum_locked() { scroll_momentum_.cancel(); }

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
            if (menu_open_ || stream_pad_lost_overlay_.load(std::memory_order_acquire) ||
                platform_.external_display_active()) {
                mark_stream_dirty();
            }
        } else {
            mark_ui_dirty();
        }
    }
}

void App::set_pointer_from_window(int wx, int wy, Uint32 window_id) {
    int ren_lw = 0, ren_lh = 0;
    if (ui_.renderer()) SDL_RenderGetLogicalSize(ui_.renderer(), &ren_lw, &ren_lh);
    int ww = 0, wh = 0;
    if (SDL_Window *win = SDL_GetWindowFromID(window_id)) SDL_GetWindowSize(win, &ww, &wh);
    const ui::PointerCoords pt =
        ui::resolve_pointer_from_window(wx, wy, ren_lw, ren_lh, ww, wh, ui_.width(), ui_.height());
    set_pointer_logical(pt.x, pt.y);
}

// Magic Remote / mouse click path shared by real pointer events and virtual pointer automation.
void App::click_pointer_logical(int lx, int ly) {
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_scroll_momentum_locked();
    }
    set_touch_input_mode(true);
    set_pointer_logical(lx, ly);
    int hit = ui_.hit_at(pointer_x_, pointer_y_);
    if (hit) dispatch_pointer(hit);
}

bool App::apply_portable_scroll_delta_locked(float dy_logical) {
    const ui::LayoutMode mode = ui_.layout_mode();
    if (!ui::supports_touch_drag_scroll(mode) || modal_owns_input_locked()) return false;
    switch (screen_) {
        case Screen::Library: {
            if (library_.keyboard_open || library_.loading || library_.titles.empty()) return false;
            const auto layout = library_grid_layout_locked();
            const int max_scroll = layout.max_scroll_px();
            if (max_scroll <= 0) return false;
            const int base_px = layout.effective_portable_scroll_px(
                false, library_.touch_scroll_active, library_.scroll_px, library_.scroll_row,
                library_.focus, library_.saved_focus);
            const int next_px = ui::apply_touch_scroll_delta(base_px, dy_logical, max_scroll, mode);
            library_.scroll_px = next_px;
            library_.scroll_row = layout.first_visible_row_px(next_px);
            library_.touch_scroll_active = true;
            if (next_px != base_px) {
                request_visible_art_locked();
                return true;
            }
            return false;
        }
        case Screen::Settings: {
            const auto m =
                screens::settings_scroll_metrics(ui_, settings_rows_, settings_category_, settings_focus_);
            if (m.max_scroll_px <= 0) return false;
            const int base_px =
                (settings_touch_scroll_active_ || settings_scroll_px_ > 0)
                    ? settings_scroll_px_
                    : m.focus_centered_scroll_px;
            const int next_px = ui::apply_touch_scroll_delta(base_px, dy_logical, m.max_scroll_px, mode);
            const bool was_active = settings_touch_scroll_active_;
            settings_scroll_px_ = next_px;
            settings_touch_scroll_active_ = true;
            return next_px != base_px || !was_active;
        }
        case Screen::Consoles: {
            if (consoles_view_.loading || consoles_.empty()) return false;
            const auto m =
                screens::consoles_scroll_metrics(ui_, static_cast<int>(consoles_.size()));
            if (!m.responsive || m.max_scroll_px <= 0) return false;
            const int base_px = ui::effective_consoles_portable_scroll_px(
                true, consoles_view_.touch_scroll_active, consoles_view_.scroll_px,
                consoles_view_.scroll_row, consoles_view_.focus, consoles_view_.saved_focus,
                shell_.header_focused, static_cast<int>(consoles_.size()), m.cols,
                screens::consoles_responsive_visible_rows(ui_), m.pitch, m.max_scroll_px,
                application::kConsolesFocusRefresh);
            const int next_px = ui::apply_touch_scroll_delta(base_px, dy_logical, m.max_scroll_px, mode);
            consoles_view_.scroll_px = next_px;
            consoles_view_.scroll_row = m.pitch > 0 ? (next_px / m.pitch) : 0;
            consoles_view_.touch_scroll_active = true;
            return next_px != base_px;
        }
        case Screen::GameDetail: {
            if (detail_.loading) return false;
            const auto m = screens::detail_scroll_metrics(ui_, detail_);
            if (!m.scrollable || m.max_scroll_px <= 0) return false;
            const int prev_px = detail_.scroll_px;
            const int next_px = ui::apply_touch_scroll_delta(prev_px, dy_logical, m.max_scroll_px, mode);
            detail_.scroll_px = next_px;
            return next_px != prev_px;
        }
        default:
            return false;
    }
}

// Continuous vertical scroll from portable touch drag or mouse wheel (no-op on FormFactor::Tv).
void App::scroll_pointer_logical(float dy_logical, bool track_momentum) {
    if (!std::isfinite(dy_logical) || dy_logical == 0.0f) return;
    const ui::LayoutMode mode = ui_.layout_mode();
    if (!ui::supports_touch_drag_scroll(mode)) return;
    set_touch_input_mode(true);

    const double now_s = static_cast<double>(steady_now_us()) / 1000000.0;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (modal_owns_input_locked()) return;
        if (scroll_momentum_screen_ != screen_) scroll_momentum_.cancel();
        changed = apply_portable_scroll_delta_locked(dy_logical);
        if (changed && track_momentum) {
            scroll_momentum_screen_ = screen_;
            scroll_momentum_.note_drag(dy_logical, now_s);
        } else {
            scroll_momentum_.cancel();
        }
    }
    if (changed) {
        clear_pointer_hover();
        mark_ui_dirty();
    }
}

void App::cancel_scroll_momentum() {
    std::lock_guard<std::mutex> lock(m_);
    cancel_scroll_momentum_locked();
}

void App::handle_touch_swipe(UiAction action) {
    if (action == UiAction::None) return;
    clear_pointer_hover();
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_scroll_momentum_locked();
    }
    set_touch_input_mode(true);
    on_key(action);
}

void App::end_scroll_pointer() {
    const double now_s = static_cast<double>(steady_now_us()) / 1000000.0;
    bool started = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (ui::supports_touch_drag_scroll(ui_.layout_mode()) && !modal_owns_input_locked() &&
            scroll_momentum_screen_ == screen_) {
            started = scroll_momentum_.start_coast(now_s);
        } else {
            scroll_momentum_.cancel();
        }
    }
    if (started) mark_ui_dirty();
}

void App::step_scroll_momentum(double now_s) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!scroll_momentum_.needs_tick()) return;
        if (screen_ != scroll_momentum_screen_ || modal_owns_input_locked() ||
            !ui::supports_touch_drag_scroll(ui_.layout_mode())) {
            scroll_momentum_.cancel();
            return;
        }
        const float dy = scroll_momentum_.step(now_s);
        if (dy != 0.0f) {
            if (!apply_portable_scroll_delta_locked(dy)) {
                scroll_momentum_.cancel();
            } else {
                changed = true;
            }
        }
    }
    if (changed) {
        clear_pointer_hover();
        mark_ui_dirty();
    }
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
            !stream_pad_lost_overlay_.load(std::memory_order_acquire) &&
            !stream_external_bar_visible())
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
            (ev.hit_id >= screens::hit::kFilterBase && ev.hit_id <= screens::hit::kLibraryGenre)) {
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
    {
        std::lock_guard<std::mutex> lock(m_);
        cancel_scroll_momentum_locked();
    }
    set_touch_input_mode(false);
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
        if (menu_open_ || stream_pad_lost_overlay_.load(std::memory_order_acquire) ||
            platform_.external_display_active()) {
            mark_stream_dirty();
        }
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
    {
        std::unique_lock<std::mutex> lock(m_);
        if (tv_approval_modal_.open) {
            tv_approval_modal_pointer_locked(hit_id, lock);
            return;
        }
        if (tv_pair_modal_.open) {
            tv_pair_modal_pointer_locked(hit_id, lock);
            return;
        }
        if (cast_modal_.open) {
            cast_modal_pointer_locked(hit_id, lock);
            return;
        }
        if (google_cast_modal_.open) {
            google_cast_modal_pointer_locked(hit_id, lock);
            return;
        }
    }
    if (hit_id == kPip && session_overlay_ && stream_) {
        resume_session();
        return;
    }
    if (hit_id == kHeaderBack) {
        on_key(UiAction::Back);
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
    if (hit_id >= kFilterBase && hit_id <= kLibraryGenre) {
        std::unique_lock<std::mutex> lock(m_);
        if (modal_owns_input_locked()) return;
        open_library_locked();
        library_.focus = screens::kLibraryFocusFilters;
        library_.keyboard_open = false;
        if (hit_id == kLibrarySort) {
            cycle_library_sort_locked();
        } else if (hit_id == kLibraryGenre) {
            cycle_library_genre_locked();
        } else {
            toggle_library_facet_locked(hit_id - kFilterBase);
        }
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
            if (hit_id == kPreflightContinue) {
                preflight_state_.focus = 0;
                shell_modal_key_locked(UiAction::Confirm, lock);
            } else if (hit_id == kPreflightConnect) {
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
                open_profile_overlay_locked();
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
            if (const auto item = screens::profile_item_for_hit(hit_id, shell_.other_accounts.size(),
                                                                shell_.can_add_account)) {
                const auto rows = application::build_profile_rows(
                    shell_.other_accounts.size(), shell_.can_add_account);
                const int idx = application::find_profile_row_index(rows, item->kind, item->account_index);
                if (idx >= 0) shell_.overlay_focus = idx;
                activate_profile_item_locked(*item, lock);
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
            } else if (hit_id == kDetailFavorite) {
                shell_.header_focused = false;
                detail_.focus = screens::detail_focus::kFavorite;
                toggle_favorite_locked(detail_game_.id);
            } else if (hit_id == kDetailCast && detail_game_.cloud_playable &&
                       google_cast_enabled()) {
                shell_.header_focused = false;
                detail_.focus = screens::detail_focus::kCast;
                Game t = detail_game_;
                lock.unlock();
                open_google_cast_modal_for_game(t);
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
                apply_recent_library_shortcut(library_.filters, library_.selected_genre);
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
                library_.key_focus = std::clamp(library_.key_focus, 0, 39);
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
                    library_.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
                    library_.focus = i + 1;
                    library_.saved_focus = i + 1;
                    library_.keyboard_open = false;
                    const auto layout = library_grid_layout_locked();
                    if (ui_.layout_mode() == ui::LayoutMode::Tv) {
                        library_.scroll_row = layout.scroll_row_for_focus(library_.scroll_row, i);
                    } else {
                        library_.scroll_px = layout.scroll_px_for_focus(library_.scroll_px, i);
                        library_.scroll_row = layout.first_visible_row_px(library_.scroll_px);
                    }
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
                const int resp_cols = ui::consoles_columns_for_mode(ui_.layout_mode());
                if (resp_cols <= 2) {
                    const int n = static_cast<int>(consoles_.size());
                    const auto cm = screens::consoles_scroll_metrics(ui_, n);
                    const int row = n / std::max(1, cm.cols);
                    consoles_view_.scroll_px = ui::sync_scroll_px_for_item(
                        consoles_view_.scroll_px, row * cm.pitch, cm.card_h, cm.avail_h,
                        cm.max_scroll_px, 0, ui_.layout_mode());
                    consoles_view_.scroll_row = cm.pitch > 0 ? (consoles_view_.scroll_px / cm.pitch) : 0;
                }
                lock.unlock();
                request_refresh();
                return;
            }
            if (hit_id >= kConsoleCastBase &&
                hit_id < kConsoleCastBase + screens::hit::kConsoleCastCapacity &&
                google_cast_enabled()) {
                const int i = hit_id - kConsoleCastBase;
                if (i >= 0 && i < static_cast<int>(consoles_.size())) {
                    consoles_view_.focus = i;
                    consoles_view_.saved_focus = i;
                    consoles_view_.cast_subfocus = false;
                    Console c = consoles_[static_cast<size_t>(i)];
                    lock.unlock();
                    open_google_cast_modal_for_console(c);
                }
                return;
            }
            if (hit_id >= kConsoleCardBase &&
                hit_id < kConsoleCardBase + screens::hit::kConsoleCardCapacity) {
                const int i = hit_id - kConsoleCardBase;
                if (i >= 0 && i < static_cast<int>(consoles_.size())) {
                    consoles_view_.focus = i;
                    consoles_view_.saved_focus = i;
                    const int resp_cols = ui::consoles_columns_for_mode(ui_.layout_mode());
                    if (resp_cols <= 2) {
                        const int n = static_cast<int>(consoles_.size());
                        const auto cm = screens::consoles_scroll_metrics(ui_, n);
                        const int row = i / std::max(1, cm.cols);
                        consoles_view_.scroll_px = ui::sync_scroll_px_for_item(
                            consoles_view_.scroll_px, row * cm.pitch, cm.card_h, cm.avail_h,
                            cm.max_scroll_px, 0, ui_.layout_mode());
                        consoles_view_.scroll_row =
                            cm.pitch > 0 ? (consoles_view_.scroll_px / cm.pitch) : 0;
                    }
                    Console c = consoles_[static_cast<size_t>(i)];
                    lock.unlock();
                    connect_console(c);
                }
            }
            return;
        }
    }

    switch (cur) {
        case Screen::SignIn: {
            bool do_open = false;
            bool do_cancel = false;
            {
                std::lock_guard<std::mutex> lock(m_);
                if (diagnostics_dialog_) {
                    if (hit_id == kDialogConfirm || hit_id == kDialogCancel) {
                        close_diagnostics_dialog_locked();
                    }
                    return;
                }
                if (handle_quit_confirm_pointer_locked(hit_id)) return;
                if (hit_id == kSignInOpenBrowser) {
                    signin_.focus = application::signin_focus::kOpenBrowser;
                    do_open = true;
                } else if (hit_id == kSignInCancel) {
                    if (account_switch_.can_cancel_signin(
                            add_account_active_.load(std::memory_order_acquire), roster_)) {
                        signin_.focus = application::signin_focus::kCancel;
                        do_cancel = true;
                    }
                } else if (hit_id == kSignInDiagnostics) {
                    signin_.focus = application::signin_focus::kDiagnostics;
                    open_diagnostics_dialog_locked();
                }
            }
            if (do_open) launch_signin_browser();
            else if (do_cancel) cancel_signin_return();
            return;
        }
        case Screen::Settings: {
            std::unique_lock<std::mutex> lock(m_);
            if (diagnostics_dialog_) {
                if (hit_id == kDialogConfirm || hit_id == kDialogCancel) {
                    close_diagnostics_dialog_locked();
                }
                return;
            }
            if (rollback_dialog_) {
                if (hit_id == kDialogConfirm) {
                    rollback_dialog_focus_ = platform_.capabilities().supports_browser_open ? 0 : 1;
                    settings_key_locked(UiAction::Confirm, lock);
                } else if (hit_id == kDialogCancel) {
                    close_rollback_dialog_locked();
                }
                return;
            }
            if (update_dialog_ != screens::update_dialog::kNone) {
                if (hit_id == kDialogConfirm) {
                    update_dialog_focus_ = 0;
                    settings_key_locked(UiAction::Confirm, lock);
                } else if (hit_id == kDialogCancel) {
                    if (screens::update_dialog::two_buttons(update_dialog_)) {
                        update_dialog_focus_ = 1;
                        settings_key_locked(UiAction::Confirm, lock);
                    } else {
                        close_update_dialog_locked();
                    }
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
                settings_editing_ = false;
                settings_.save(storage_);
                close_settings_locked();
                return;
            }
            if (hit_id >= kSettingCategoryBase && hit_id < kSettingCategoryBase + screens::kSettingCategories) {
                settings_editing_ = false;
                settings_category_ = hit_id - kSettingCategoryBase;
                settings_category_focus_ = false;
                settings_scroll_px_ = 0;
                settings_touch_scroll_active_ = false;
                const int first = first_row_in_group_locked(settings_category_);
                if (first >= 0) settings_focus_ = first;
                return;
            }
            if (hit_id >= kSettingRowBase && hit_id < kSettingRowBase + 32) {
                const int i = hit_id - kSettingRowBase;
                if (i >= 0 && i < static_cast<int>(settings_rows_.size())) {
                    settings_editing_ = false;
                    settings_category_ = std::clamp(settings_rows_[static_cast<size_t>(i)].group, 0,
                                                    screens::kSettingCategories - 1);
                    settings_focus_ = i;
                    settings_category_focus_ = false;
                    if (settings_rows_[static_cast<size_t>(i)].action) {
                        activate_settings_action_locked(lock);
                    } else {
                        apply_cycle_settings_locked(1, lock);
                    }
                }
            }
            return;
        }
        case Screen::Pair: {
            if (hit_id == kPairPhoneController && companion_sender_enabled()) {
                open_cast_modal(true);
                return;
            }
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
        case Screen::Busy: {
            if (hit_id == kBusyGuide) on_key(UiAction::Back);
            return;
        }
        case Screen::Error: {
            std::unique_lock<std::mutex> lock(m_);
            if (diagnostics_dialog_) {
                if (hit_id == kDialogConfirm || hit_id == kDialogCancel) {
                    close_diagnostics_dialog_locked();
                }
                return;
            }
            if (handle_quit_confirm_pointer_locked(hit_id)) return;
            const bool has_alt = !err_alt_label_.empty();
            if (hit_id == kErrorOk) {
                err_focus_ = 0;
                lock.unlock();
                on_key(UiAction::Confirm);
            } else if (hit_id == kErrorAlt && has_alt) {
                err_focus_ = 1;
                lock.unlock();
                on_key(UiAction::Confirm);
            } else if (hit_id == kErrorDiagnostics) {
                err_focus_ = application::error_diagnostics_focus(has_alt);
                open_diagnostics_dialog_locked();
            }
            return;
        }
        case Screen::CompanionController: {
            companion_controller_pointer(hit_id);
            return;
        }
        case Screen::GoogleCastController: {
            google_cast_controller_pointer(hit_id);
            return;
        }
        case Screen::Streaming: {
            if (stream_pad_lost_overlay_.load(std::memory_order_acquire) &&
                hit_id == kStreamPadLostContinue) {
                std::lock_guard<std::mutex> lock(m_);
                if (stream_pad_watch_.dismiss()) {
                    stream_menu_closed_at_seq_.store(
                        stream_non_menu_present_seq_.load(std::memory_order_acquire),
                        std::memory_order_release);
                    stream_pad_lost_overlay_.store(false, std::memory_order_release);
                    if (!menu_open_) clear_pointer_hover();
                    mark_stream_dirty();
                }
                return;
            }
            if (stream_external_bar_visible()) {
                if (hit_id == kExternalDisplayMenu) {
                    open_stream_menu();
                    return;
                }
                if (hit_id == kExternalDisplayEnd) {
                    open_stream_menu_end_confirm();
                    return;
                }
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
            if (hit_id == kGuideClose || hit_id == kStreamMenuDismiss) {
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
            const int menu_count = application::stream_menu_row_count(stream_kind_cloud_);
            if (hit_id >= kStreamDockBase && hit_id < kStreamDockBase + application::kStreamMenuDockCount) {
                stream_menu_tab_ = screens::guide_tab::kPrimary;
                menu_focus_ = menu_count + (hit_id - kStreamDockBase);
                stream_social_view_.tab_bar_focused = false;
                lock.unlock();
                on_key(UiAction::Confirm);
                return;
            }
            if (stream_menu_tab_ != screens::guide_tab::kPrimary) return;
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
