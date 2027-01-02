#include "tv_app.hpp"

namespace xs::tv::app_detail {

void App::activate_header_locked(int cursor, std::unique_lock<std::mutex> &lock) {
    if (cursor == screens::shell_focus::kGuide &&
        ui_.layout_mode() == ui::LayoutMode::PhonePortrait && shell_.show_back_button) {
        shell_.header_focused = false;
        if (screen_ == Screen::GameDetail) {
            close_game_detail_locked();
        } else if (screen_ == Screen::Library || screen_ == Screen::Consoles) {
            open_home_locked();
        }
        return;
    }
    switch (cursor) {
        case screens::shell_focus::kGuide:
            shell_.header_focused = false;
            open_guide_overlay_locked();
            break;
        case screens::shell_focus::kHome:
            open_home_locked();
            break;
        case screens::shell_focus::kConsoles:
            open_consoles_locked();
            break;
        case screens::shell_focus::kLibrary:
            open_library_locked();
            break;
        case screens::shell_focus::kSearch:
            open_library_search_locked();
            break;
        case screens::shell_focus::kControllers:
            shell_.header_focused = false;
            lock.unlock();
            open_controllers();
            break;
        case screens::shell_focus::kProfile:
            shell_.header_focused = false;
            open_profile_overlay_locked();
            break;
        default:
            break;
    }
}

void App::activate_guide_locked(int f, std::unique_lock<std::mutex> &lock) {
    switch (f) {
        case screens::guide_focus::kProfile:
            open_profile_overlay_locked();
            break;
        case screens::guide_focus::kLastPlayed:
            if (!recent_titles_.empty()) {
                Game t = recent_titles_[0];
                shell_.overlay = screens::Overlay::None;
                lock.unlock();
                connect_cloud(t);
            }
            break;
        case screens::guide_focus::kHome:
            shell_.overlay = screens::Overlay::None;
            open_home_locked();
            break;
        case screens::guide_focus::kLibrary:
            shell_.overlay = screens::Overlay::None;
            open_library_locked();
            break;
        case screens::guide_focus::kConsoles:
            shell_.overlay = screens::Overlay::None;
            open_consoles_locked();
            break;
        case screens::guide_focus::kRecent:
            shell_.overlay = screens::Overlay::None;
            apply_recent_library_shortcut(library_.filters, library_.selected_genre);
            library_.saved_focus = 1;
            apply_filter_locked();
            open_library_locked();
            if (!library_titles_.empty()) {
                library_.focus = 1;
                library_.saved_focus = 1;
            }
            break;
        case screens::guide_focus::kSearch:
            shell_.overlay = screens::Overlay::None;
            open_library_search_locked();
            break;
        case screens::guide_focus::kControllers:
            shell_.overlay = screens::Overlay::None;
            lock.unlock();
            open_controllers();
            break;
        case screens::guide_focus::kSettings:
            shell_.overlay = screens::Overlay::None;
            open_settings_locked();
            break;
        case screens::guide_focus::kSignOut:
            if (application::session_is_active(session_activity_locked())) {
                shell_.overlay = screens::Overlay::None;
                normalize_shell_focus_locked();
                toasts_.push("account_switch", i18n::tr("Quit the current game before switching accounts"),
                             clock_.monotonic_ms(), 5000);
                mark_ui_dirty();
                break;
            }
            shell_.confirm = screens::kConfirmSignOut;
            shell_.confirm_session = false;
            shell_.dialog_focus = 1;
            break;
        case screens::guide_focus::kQuit:
            shell_.confirm = screens::kConfirmQuit;
            shell_.confirm_session = session_overlay_ && stream_ != nullptr;
            shell_.dialog_focus = 1;
            break;
        default:
            break;
    }
}

void App::activate_profile_item_locked(const application::ProfileRowItem &item,
                                         std::unique_lock<std::mutex> &lock) {
    using application::ProfileRowKind;
    switch (item.kind) {
        case ProfileRowKind::SwitchAccount: {
            if (item.account_index < 0 ||
                item.account_index >= static_cast<int>(shell_.other_accounts.size())) {
                return;
            }
            if (application::session_is_active(session_activity_locked())) {
                shell_.overlay = screens::Overlay::None;
                normalize_shell_focus_locked();
                toasts_.push("account_switch", i18n::tr("Quit the current game before switching accounts"),
                             clock_.monotonic_ms(), 5000);
                mark_ui_dirty();
                return;
            }
            std::string target_id = shell_.other_accounts[static_cast<size_t>(item.account_index)].id;
            shell_.overlay = screens::Overlay::None;
            normalize_shell_focus_locked();
            lock.unlock();
            switch_account(std::move(target_id));
            break;
        }
        case ProfileRowKind::AddAccount: {
            if (application::session_is_active(session_activity_locked())) {
                shell_.overlay = screens::Overlay::None;
                normalize_shell_focus_locked();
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
            shell_.overlay = screens::Overlay::None;
            normalize_shell_focus_locked();
            lock.unlock();
            start_add_account();
            break;
        }
        case ProfileRowKind::Consoles:
            shell_.overlay = screens::Overlay::None;
            open_consoles_locked();
            break;
        case ProfileRowKind::Controllers:
            shell_.overlay = screens::Overlay::None;
            lock.unlock();
            open_controllers();
            break;
        case ProfileRowKind::Settings:
            shell_.overlay = screens::Overlay::None;
            open_settings_locked();
            break;
        case ProfileRowKind::Search:
            shell_.overlay = screens::Overlay::None;
            open_library_search_locked();
            break;
        case ProfileRowKind::SignOut:
            if (application::session_is_active(session_activity_locked())) {
                shell_.overlay = screens::Overlay::None;
                normalize_shell_focus_locked();
                toasts_.push("account_switch", i18n::tr("Quit the current game before switching accounts"),
                             clock_.monotonic_ms(), 5000);
                mark_ui_dirty();
                return;
            }
            shell_.confirm = screens::kConfirmSignOut;
            shell_.confirm_session = false;
            shell_.dialog_focus = 1;
            break;
    }
}

// Guide/Profile/quit/sign-out modals own input on all shell screens.
bool App::shell_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
    if (preflight_state_.open) {
        if (k == UiAction::Up) preflight_state_.move_focus_2d(0, -1);
        else if (k == UiAction::Down) preflight_state_.move_focus_2d(0, 1);
        else if (k == UiAction::Left) preflight_state_.move_focus_2d(-1, 0);
        else if (k == UiAction::Right) preflight_state_.move_focus_2d(1, 0);
        else if (k == UiAction::Back || k == UiAction::Exit) {
            preflight_state_.close();
            preflight_open_.store(false, std::memory_order_release);
        } else if (k == UiAction::Confirm) {
            const int f = preflight_state_.focus;
            const auto kind = preflight_state_.target_kind;
            Game g = preflight_game_;
            Console c = preflight_console_;
            preflight_state_.close();
            preflight_open_.store(false, std::memory_order_release);
            if (f == 0 && kind == ui::ControllerPreflightState::TargetKind::Cloud) {
                lock.unlock();
                connect_cloud(g, true);
            } else if (f == 0 && kind == ui::ControllerPreflightState::TargetKind::Console) {
                lock.unlock();
                connect_console(c, true);
            }
        }
        return true;
    }
    if (shell_.confirm != screens::kConfirmNone) {
        if (k == UiAction::Back || k == UiAction::Exit) {
            shell_.confirm = screens::kConfirmNone;
            shell_.dialog_focus = 1;
            normalize_shell_focus_locked();
        } else if (k == UiAction::Confirm) {
            const int c = shell_.confirm;
            const int f = shell_.dialog_focus;
            shell_.confirm = screens::kConfirmNone;
            shell_.dialog_focus = 1;
            if (f == 0) {
                if (c == screens::kConfirmQuit) {
                    quit_ = true;
                } else if (c == screens::kConfirmSignOut) {
                    lock.unlock();
                    sign_out();
                }
            } else {
                normalize_shell_focus_locked();
            }
        } else {
            shell_.dialog_focus = application::step_two_button_dialog_focus(shell_.dialog_focus, k, true);
        }
        return true;
    }
    if (k == UiAction::Menu) {
        if (shell_.overlay == screens::Overlay::Guide) {
            shell_.overlay = screens::Overlay::None;
            normalize_shell_focus_locked();
        } else {
            open_guide_overlay_locked();
        }
        return true;
    }
    if (shell_.overlay == screens::Overlay::Guide) {
        const int social_total = static_cast<int>(
            shell_.guide_tab == screens::guide_tab::kAchievements
                ? shell_.social.achievements.size()
                : shell_.social.friends.size());
        const int social_visible =
            screens::guide_social_visible_rows(shell_.guide_tab, ui_.height(), false);
        application::GuideNavState nav{shell_.guide_tab, shell_.social.tab_bar_focused,
                                       shell_.overlay_focus, guide_dock_focus_, shell_.social.scroll};
        const auto outcome = application::step_guide_navigation(nav, k, shell_.has_last_played,
                                                                social_total, social_visible);
        shell_.social.tab_bar_focused = nav.tab_bar_focused;
        shell_.overlay_focus = nav.focus;
        guide_dock_focus_ = nav.saved_dock_index;
        shell_.social.scroll = nav.social_scroll;
        if (outcome == application::GuideNavOutcome::CloseGuide) {
            shell_.overlay = screens::Overlay::None;
            shell_.social.tab_bar_focused = false;
            normalize_shell_focus_locked();
        } else if (outcome == application::GuideNavOutcome::SwitchTab) {
            switch_guide_tab_locked(nav.tab);
        } else if (outcome == application::GuideNavOutcome::ActivateItem) {
            activate_guide_locked(shell_.overlay_focus, lock);
        }
        return true;
    }
    if (shell_.overlay == screens::Overlay::Profile) {
        const auto outcome = application::step_profile_navigation(
            shell_.overlay_focus, shell_.profile_account_scroll, shell_.other_accounts.size(),
            shell_.can_add_account, k, application::kProfileMaxVisibleSwitchAccounts);
        if (outcome == application::ProfileNavOutcome::CloseProfile) {
            shell_.overlay = screens::Overlay::None;
            normalize_shell_focus_locked();
            return true;
        }
        if (outcome == application::ProfileNavOutcome::Activate) {
            const auto rows = application::build_profile_rows(
                shell_.other_accounts.size(), shell_.can_add_account);
            if (shell_.overlay_focus >= 0 && shell_.overlay_focus < static_cast<int>(rows.size())) {
                activate_profile_item_locked(rows[static_cast<size_t>(shell_.overlay_focus)], lock);
            }
            return true;
        }
        return true;
    }
    return false;
}

void App::switch_top_shell_section_locked(int dir) {
    using application::TopShellSection;
    TopShellSection cur = TopShellSection::Home;
    if (screen_ == Screen::Library) {
        cur = library_.search_mode ? TopShellSection::Search : TopShellSection::Library;
    } else if (screen_ == Screen::Consoles) {
        cur = TopShellSection::Consoles;
    } else if (screen_ == Screen::GameDetail && detail_return_screen_ == Screen::Library) {
        cur = library_.search_mode ? TopShellSection::Search : TopShellSection::Library;
    }
    switch (application::next_top_shell_section(cur, dir)) {
        case TopShellSection::Home:
            open_home_locked();
            break;
        case TopShellSection::Library:
            open_library_locked(false);
            break;
        case TopShellSection::Search:
            open_library_search_locked();
            break;
        case TopShellSection::Consoles:
            open_consoles_locked();
            break;
        case TopShellSection::Count:
            break;
    }
}

bool App::shell_header_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
    if (!shell_.header_focused) return false;
    if (k == UiAction::Left || k == UiAction::Right) {
        const int dir = (k == UiAction::Right) ? 1 : -1;
        shell_.header_cursor =
            application::step_header_cursor(shell_.header_cursor, dir, screens::shell_focus::kCount);
        return true;
    }
    if (k == UiAction::Confirm) {
        activate_header_locked(shell_.header_cursor, lock);
        return true;
    }
    if (k == UiAction::Up) return true;
    return false;
}

// Home: shared for remote D-pad and pointer clicks.
void App::home_key(UiAction k) {
    std::unique_lock<std::mutex> lock(m_);
    if (shell_modal_key_locked(k, lock)) return;
    if (k == UiAction::PageUp || k == UiAction::PageDown) {
        switch_top_shell_section_locked(k == UiAction::PageDown ? 1 : -1);
        return;
    }
    normalize_shell_focus_locked();
    if (shell_header_key_locked(k, lock)) return;
    auto &h = home_;
    const ui::HomeLayoutDescriptor hl = ui::home_layout_for_mode(ui_.layout_mode());
    const int titles_n = static_cast<int>(h.titles.size());
    const bool has_recent_tile = hl.has_recent_tile(titles_n);
    const int jump_slots = hl.jump_slot_count(titles_n);
    const int raw_lower_n = static_cast<int>(h.consoles.size()) + static_cast<int>(h.featured.size());
    const int lower_n = hl.clamped_lower_count(raw_lower_n);
    const bool has_lower = lower_n > 0;
    if (shell_.header_focused && k == UiAction::Down) {
        shell_.header_focused = false;
        if (jump_slots > 0) {
            h.focus = std::clamp(h.saved_jump_focus, 1, jump_slots);
        } else if (has_lower) {
            h.focus = -4;
            h.lower_focus = std::clamp(h.lower_focus, 0, lower_n - 1);
        } else {
            shell_.header_focused = true;
        }
        return;
    }
    switch (k) {
        case UiAction::Left:
        case UiAction::Right: {
            const int dx = (k == UiAction::Right) ? 1 : -1;
            if (h.focus == -4) {
                const int next = ui::home_step_lower_focus(hl, raw_lower_n, h.lower_focus, dx, 0);
                if (next >= 0) h.lower_focus = next;
            } else if (h.focus >= 1) {
                h.focus = ui::home_step_jump_focus(hl, titles_n, h.focus, dx, 0);
                h.saved_jump_focus = h.focus;
            }
            break;
        }
        case UiAction::Up:
            if (h.focus == -4) {
                const int next = ui::home_step_lower_focus(hl, raw_lower_n, h.lower_focus, 0, -1);
                if (next >= 0) {
                    h.lower_focus = next;
                } else if (jump_slots > 0) {
                    h.focus = std::clamp(h.saved_jump_focus, 1, jump_slots);
                } else {
                    shell_.header_focused = true;
                    shell_.header_cursor = application::header_cursor_for_home_lower(h.lower_focus);
                }
            } else if (h.focus >= 1) {
                const int next = ui::home_step_jump_focus(hl, titles_n, h.focus, 0, -1);
                if (next == 0) {
                    shell_.header_focused = true;
                    shell_.header_cursor = application::header_cursor_for_home_jump(h.focus);
                } else {
                    h.focus = next;
                    h.saved_jump_focus = h.focus;
                }
            }
            break;
        case UiAction::Down:
            if (h.focus == -4) {
                const int next = ui::home_step_lower_focus(hl, raw_lower_n, h.lower_focus, 0, 1);
                if (next >= 0) h.lower_focus = next;
            } else if (h.focus >= 1) {
                const int next = ui::home_step_jump_focus(hl, titles_n, h.focus, 0, 1);
                if (next == -4) {
                    if (has_lower) {
                        h.focus = -4;
                        h.lower_focus = std::clamp(h.lower_focus, 0, lower_n - 1);
                    }
                } else if (next >= 1) {
                    h.focus = next;
                    h.saved_jump_focus = h.focus;
                }
            }
            break;
        case UiAction::Confirm:
            if (has_recent_tile && h.focus == hl.max_jump_slots) {
                library_.search_mode = false;
                apply_recent_library_shortcut(library_.filters, library_.selected_genre);
                library_.saved_focus = 1;
                apply_filter_locked();
                open_library_locked();
                if (!library_titles_.empty()) {
                    library_.focus = 1;
                    library_.saved_focus = 1;
                }
            } else if (h.focus >= 1 && h.focus <= titles_n) {
                Game t = recent_titles_[static_cast<size_t>(h.focus - 1)];
                lock.unlock();
                open_game_detail(t);
            } else if (h.focus == -4) {
                const int cn = static_cast<int>(consoles_.size());
                if (h.lower_focus >= 0 && h.lower_focus < cn) {
                    Console c = consoles_[static_cast<size_t>(h.lower_focus)];
                    lock.unlock();
                    connect_console(c);
                } else if (h.lower_focus >= cn &&
                           h.lower_focus - cn < static_cast<int>(home_.featured.size())) {
                    const Game *g = find_game_by_id_locked(
                        home_.featured[static_cast<size_t>(h.lower_focus - cn)].game_id);
                    if (g) {
                        Game t = *g;
                        lock.unlock();
                        open_game_detail(t);
                    }
                }
            }
            break;
        case UiAction::Back:
            shell_.header_focused = false;
            if (session_overlay_ && stream_) {
                lock.unlock();
                resume_session();
            } else {
                shell_.confirm = screens::kConfirmQuit;
                shell_.confirm_session = false;
                shell_.dialog_focus = 1;
            }
            break;
        case UiAction::Exit:
            shell_.header_focused = false;
            shell_.confirm = screens::kConfirmQuit;
            shell_.confirm_session = session_overlay_ && stream_ != nullptr;
            shell_.dialog_focus = 1;
            break;
        default:
            break;
    }
}

void App::library_key(UiAction k) {
    std::unique_lock<std::mutex> lock(m_);
    if (shell_modal_key_locked(k, lock)) return;
    if (k == UiAction::PageUp || k == UiAction::PageDown) {
        switch_top_shell_section_locked(k == UiAction::PageDown ? 1 : -1);
        return;
    }
    if (shell_header_key_locked(k, lock)) return;
    auto &l = library_;
    const int n = static_cast<int>(library_titles_.size());
    if (shell_.header_focused && k == UiAction::Down) {
        shell_.header_focused = false;
        l.keyboard_open = false;
        l.focus = l.search_mode ? screens::kLibraryFocusSearch : screens::kLibraryFocusFilters;
        return;
    }
    if (l.keyboard_open) {
        auto rows = screens::keyboard_rows();
        std::vector<int> row_sizes;
        row_sizes.reserve(rows.size());
        for (const auto &r : rows) row_sizes.push_back(static_cast<int>(r.size()));
        if (k != UiAction::Confirm) {
            const auto res = application::step_osk_navigation(l.key_focus, row_sizes, k, n > 0);
            l.key_focus = res.key_focus;
            if (res.outcome == application::OskNavOutcome::ExitToSearchCapsule) {
                l.keyboard_open = false;
                l.focus = screens::kLibraryFocusSearch;
            } else if (res.outcome == application::OskNavOutcome::ExitToFirstResult && n > 0) {
                l.keyboard_open = false;
                l.scroll_row = 0;
                l.scroll_px = 0;
                l.touch_scroll_active = false;
                l.focus = 1;
                l.saved_focus = 1;
            }
            return;
        }
        int total = 0;
        for (int sz : row_sizes) total += sz;
        l.key_focus = std::clamp(l.key_focus, 0, std::max(0, total - 1));
        int row = 0, col = 0, base = 0;
        for (size_t r = 0; r < rows.size(); r++) {
            const int sz = static_cast<int>(rows[r].size());
            if (l.key_focus < base + sz) {
                row = static_cast<int>(r);
                col = l.key_focus - base;
                break;
            }
            base += sz;
        }
        const std::string &key = rows[static_cast<size_t>(row)][static_cast<size_t>(col)];
        if (key == "DEL" || key == "BKSP") {
            if (!l.query.empty()) l.query.pop_back();
        } else if (key == "CLEAR") {
            l.query.clear();
        } else if (key == "SPACE") {
            l.query.push_back(' ');
        } else if (key == "SEARCH" || key == "DONE") {
            l.keyboard_open = false;
            l.scroll_row = 0;
            l.scroll_px = 0;
            l.touch_scroll_active = false;
            if (n > 0) {
                l.focus = 1;
                l.saved_focus = 1;
            } else {
                l.focus = l.search_mode ? screens::kLibraryFocusSearch
                                        : screens::kLibraryFocusFilters;
            }
            return;
        } else if (key.size() == 1) {
            l.query.push_back(key[0]);
        }
        l.focus = screens::kLibraryFocusSearch;
        l.saved_focus = 1;
        apply_filter_locked();
        LOGI("library", "query '%s' -> %zu results", l.query.c_str(), library_titles_.size());
        return;
    }
    if (k == UiAction::Back || k == UiAction::Exit) {
        if (k == UiAction::Back) {
            const int effective_scroll = std::max(l.scroll_row, l.scroll_px > 0 ? 1 : 0);
            const auto back_act = application::resolve_library_back_action(
                l.focus, effective_scroll, l.search_mode, !l.query.empty(), screens::kLibraryFocusSearch);
            if (back_act == application::LibraryBackAction::ClearQuery) {
                clear_library_query_locked();
                return;
            }
            if (back_act == application::LibraryBackAction::JumpToFilters) {
                shell_.header_focused = false;
                l.focus = screens::kLibraryFocusFilters;
                l.saved_focus = 1;
                l.scroll_row = 0;
                l.scroll_px = 0;
                l.touch_scroll_active = false;
                return;
            }
        }
        shell_.header_focused = false;
        if (k == UiAction::Exit) {
            shell_.confirm = screens::kConfirmQuit;
            shell_.confirm_session = session_overlay_ && stream_ != nullptr;
            shell_.dialog_focus = 1;
        } else {
            open_home_locked();
        }
        return;
    }
    if (l.focus == screens::kLibraryFocusSearch) {
        if (k == UiAction::Confirm) {
            l.keyboard_open = true;
            l.key_focus = std::clamp(l.key_focus, 0, 39);
        } else if (k == UiAction::Down) {
            if (l.search_mode) {
                if (n > 0) {
                    l.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
                    l.focus = std::clamp(std::max(1, l.saved_focus), 1, n);
                    l.saved_focus = l.focus;
                    const auto layout = library_grid_layout_locked();
                    if (ui_.layout_mode() == ui::LayoutMode::Tv) {
                        l.scroll_row = layout.scroll_row_for_focus(l.scroll_row, l.focus - 1);
                    } else {
                        l.touch_scroll_active = false;
                        l.scroll_px = layout.scroll_px_for_focus(l.scroll_px, l.focus - 1);
                        l.scroll_row = layout.first_visible_row_px(l.scroll_px);
                    }
                }
            } else {
                l.focus = screens::kLibraryFocusFilters;
            }
        } else if (k == UiAction::Up) {
            shell_.header_focused = true;
            shell_.header_cursor =
                l.search_mode ? screens::shell_focus::kSearch : screens::shell_focus::kLibrary;
        }
        return;
    }
    if (l.focus == screens::kLibraryFocusFilters) {
        const auto nav = application::step_library_filter_navigation(l.filter_cursor, k, l.search_mode, n > 0);
        l.filter_cursor = nav.cursor;
        switch (nav.outcome) {
            case application::LibraryFilterNavOutcome::FocusHeader:
                shell_.header_focused = true;
                shell_.header_cursor = screens::shell_focus::kLibrary;
                break;
            case application::LibraryFilterNavOutcome::FocusSearch:
                l.focus = screens::kLibraryFocusSearch;
                break;
            case application::LibraryFilterNavOutcome::FocusGrid:
                if (n > 0) {
                    l.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
                    l.focus = std::clamp(std::max(1, l.saved_focus), 1, n);
                    l.saved_focus = l.focus;
                    const auto layout = library_grid_layout_locked();
                    if (ui_.layout_mode() == ui::LayoutMode::Tv) {
                        l.scroll_row = layout.scroll_row_for_focus(l.scroll_row, l.focus - 1);
                    } else {
                        l.touch_scroll_active = false;
                        l.scroll_px = layout.scroll_px_for_focus(l.scroll_px, l.focus - 1);
                        l.scroll_row = layout.first_visible_row_px(l.scroll_px);
                    }
                }
                break;
            case application::LibraryFilterNavOutcome::Activate:
                if (l.filter_cursor == application::library_filter_nav::kSort) {
                    cycle_library_sort_locked();
                } else if (l.filter_cursor == application::library_filter_nav::kGenre) {
                    cycle_library_genre_locked();
                } else {
                    toggle_library_facet_locked(l.filter_cursor);
                }
                break;
            case application::LibraryFilterNavOutcome::Stay:
                break;
        }
        return;
    }
    if (l.focus >= 1 && l.focus <= n) {
        l.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
        const int idx = l.focus - 1;
        const auto layout = library_grid_layout_locked();
        auto sync_scroll = [&] {
            if (ui_.layout_mode() == ui::LayoutMode::Tv) {
                l.scroll_row = layout.scroll_row_for_focus(l.scroll_row, l.focus - 1);
                l.scroll_px = 0;
                l.touch_scroll_active = false;
            } else {
                l.touch_scroll_active = false;
                l.scroll_px = layout.scroll_px_for_focus(l.scroll_px, l.focus - 1);
                l.scroll_row = layout.first_visible_row_px(l.scroll_px);
            }
        };
        switch (k) {
            case UiAction::Left: {
                const int target = layout.horizontal_focus(idx, -1);
                if (target >= 0 && target != idx) {
                    l.focus = target + 1;
                    l.saved_focus = l.focus;
                    sync_scroll();
                }
                break;
            }
            case UiAction::Right: {
                const int target = layout.horizontal_focus(idx, 1);
                if (target >= 0 && target != idx) {
                    l.focus = target + 1;
                    l.saved_focus = l.focus;
                    sync_scroll();
                }
                break;
            }
            case UiAction::Up: {
                const int target = layout.vertical_focus(idx, -1);
                if (target >= 0) {
                    l.focus = target + 1;
                    l.saved_focus = l.focus;
                    sync_scroll();
                } else {
                    l.focus = l.search_mode ? screens::kLibraryFocusSearch
                                            : screens::kLibraryFocusFilters;
                    if (!l.search_mode) {
                        if (l.filter_cursor == application::library_filter_nav::kRecent)
                            l.filter_cursor = application::library_filter_nav::kTouch;
                        else if (l.filter_cursor == application::library_filter_nav::kAll)
                            l.filter_cursor = application::library_filter_nav::kMouseKeyboard;
                        else if (l.filter_cursor == application::library_filter_nav::kOwned)
                            l.filter_cursor = application::library_filter_nav::kGenre;
                    }
                    l.scroll_row = 0;
                    l.scroll_px = 0;
                    l.touch_scroll_active = false;
                }
                break;
            }
            case UiAction::Down: {
                const int target = layout.vertical_focus(idx, 1);
                if (target >= 0 && target != idx) {
                    l.focus = target + 1;
                    l.saved_focus = l.focus;
                    sync_scroll();
                }
                break;
            }
            case UiAction::Confirm:
                if (l.focus >= 1 && l.focus <= static_cast<int>(library_titles_.size())) {
                    Game t = library_titles_[static_cast<size_t>(l.focus - 1)];
                    lock.unlock();
                    open_game_detail(t);
                }
                break;
            default:
                break;
        }
    } else if (n == 0 && k == UiAction::Up) {
        l.focus = screens::kLibraryFocusFilters;
    }
}

void App::consoles_key(UiAction k) {
    std::unique_lock<std::mutex> lock(m_);
    if (shell_modal_key_locked(k, lock)) return;
    if (k == UiAction::PageUp || k == UiAction::PageDown) {
        switch_top_shell_section_locked(k == UiAction::PageDown ? 1 : -1);
        return;
    }
    normalize_shell_focus_locked();
    if (shell_header_key_locked(k, lock)) return;
    auto &c = consoles_view_;
    const int n = static_cast<int>(consoles_.size());
    if (shell_.header_focused && k == UiAction::Down) {
        shell_.header_focused = false;
        if (n > 0) {
            c.focus = std::clamp(c.saved_focus, 0, n - 1);
        } else {
            c.focus = application::kConsolesFocusRefresh;
        }
        if (n > 0 && ui::supports_touch_drag_scroll(ui_.layout_mode())) {
            const auto cm = screens::consoles_scroll_metrics(ui_, n);
            if (cm.responsive) {
                const int focus_item =
                    (c.focus == application::kConsolesFocusRefresh) ? n : std::clamp(c.focus, 0, n - 1);
                const int row = focus_item / std::max(1, cm.cols);
                c.scroll_px = ui::sync_scroll_px_for_item(
                    c.scroll_px, row * cm.pitch, cm.card_h, cm.avail_h, cm.max_scroll_px, 0,
                    ui_.layout_mode());
                c.scroll_row = cm.pitch > 0 ? (c.scroll_px / cm.pitch) : 0;
                c.touch_scroll_active = false;
            }
        }
        return;
    }
    if (k == UiAction::Back || k == UiAction::Exit) {
        shell_.header_focused = false;
        if (k == UiAction::Exit) {
            shell_.confirm = screens::kConfirmQuit;
            shell_.confirm_session = session_overlay_ && stream_ != nullptr;
            shell_.dialog_focus = 1;
        } else {
            open_home_locked();
        }
        return;
    }
    if (n == 0) {
        if (k == UiAction::Confirm && c.focus == application::kConsolesFocusRefresh) {
            lock.unlock();
            request_refresh();
            return;
        }
        if (k == UiAction::Up) {
            c.focus = 0;
            shell_.header_focused = true;
            shell_.header_cursor = screens::shell_focus::kConsoles;
        }
        return;
    }
    const int resp_cols = ui::consoles_columns_for_mode(ui_.layout_mode());
    if (resp_cols <= 2) {
        const int total_items = n + 1;  // consoles + "Connect a console" card
        const int cur_item = (c.focus == application::kConsolesFocusRefresh)
                                 ? n
                                 : std::clamp(c.focus, 0, n - 1);
        const bool can_cast_console = google_cast_enabled() && cur_item < n;
        if (!can_cast_console) c.cast_subfocus = false;
        if (k == UiAction::Confirm) {
            if (cur_item == n) {
                lock.unlock();
                request_refresh();
            } else if (can_cast_console && c.cast_subfocus) {
                Console con = consoles_[static_cast<size_t>(cur_item)];
                c.cast_subfocus = false;
                lock.unlock();
                open_google_cast_modal_for_console(con);
            } else {
                Console con = consoles_[static_cast<size_t>(cur_item)];
                lock.unlock();
                connect_console(con);
            }
            return;
        }
        if (can_cast_console && resp_cols == 1) {
            if (k == UiAction::Right && !c.cast_subfocus) {
                c.cast_subfocus = true;
                return;
            }
            if (k == UiAction::Left && c.cast_subfocus) {
                c.cast_subfocus = false;
                return;
            }
        } else if (can_cast_console && resp_cols == 2) {
            if (k == UiAction::Right && !c.cast_subfocus) {
                c.cast_subfocus = true;
                return;
            }
            if (k == UiAction::Left && c.cast_subfocus) {
                c.cast_subfocus = false;
                return;
            }
        }
        int dx = 0, dy = 0;
        if (k == UiAction::Left) dx = -1;
        else if (k == UiAction::Right) dx = 1;
        else if (k == UiAction::Up) dy = -1;
        else if (k == UiAction::Down) dy = 1;
        else return;
        c.cast_subfocus = false;
        const int next = ui::consoles_step_grid_item(total_items, cur_item, resp_cols, dx, dy);
        const auto cm = screens::consoles_scroll_metrics(ui_, n);
        if (next < 0) {
            shell_.header_focused = true;
            shell_.header_cursor = screens::shell_focus::kConsoles;
            c.scroll_row = 0;
            c.scroll_px = 0;
            c.touch_scroll_active = false;
        } else if (next == n) {
            c.focus = application::kConsolesFocusRefresh;
            c.saved_focus = n - 1;
            const int row = n / std::max(1, cm.cols);
            c.scroll_px = ui::sync_scroll_px_for_item(c.scroll_px, row * cm.pitch, cm.card_h,
                                                      cm.avail_h, cm.max_scroll_px, 0, ui_.layout_mode());
            c.scroll_row = cm.pitch > 0 ? (c.scroll_px / cm.pitch) : 0;
            c.touch_scroll_active = false;
        } else {
            c.focus = next;
            c.saved_focus = next;
            const int row = next / std::max(1, cm.cols);
            c.scroll_px = ui::sync_scroll_px_for_item(c.scroll_px, row * cm.pitch, cm.card_h,
                                                      cm.avail_h, cm.max_scroll_px, 0, ui_.layout_mode());
            c.scroll_row = cm.pitch > 0 ? (c.scroll_px / cm.pitch) : 0;
            c.touch_scroll_active = false;
        }
        return;
    }
    const auto win =
        application::consoles_page_window(n, c.focus, c.saved_focus, screens::kConsolesPerPage);
    if (c.focus == application::kConsolesFocusRefresh) {
        switch (k) {
            case UiAction::Left: {
                const auto next = application::consoles_step_focus(
                    n, c.focus, c.saved_focus, screens::kConsolesPerPage, -1);
                c.focus = next.focus;
                c.saved_focus = next.saved_focus;
                break;
            }
            case UiAction::Up:
                shell_.header_focused = true;
                shell_.header_cursor = application::header_cursor_for_consoles_slot(win.shown);
                break;
            case UiAction::Confirm:
                lock.unlock();
                request_refresh();
                break;
            default:
                break;
        }
        return;
    }
    c.focus = std::clamp(c.focus, 0, n - 1);
    const bool can_cast_wide = google_cast_enabled() && ui_.layout_mode() != ui::LayoutMode::Tv;
    if (!can_cast_wide) c.cast_subfocus = false;
    switch (k) {
        case UiAction::Left: {
            if (can_cast_wide && c.cast_subfocus) {
                c.cast_subfocus = false;
                break;
            }
            c.cast_subfocus = false;
            const auto next = application::consoles_step_focus(
                n, c.focus, c.saved_focus, screens::kConsolesPerPage, -1);
            c.focus = next.focus;
            c.saved_focus = next.saved_focus;
            break;
        }
        case UiAction::Right: {
            if (can_cast_wide && !c.cast_subfocus) {
                c.cast_subfocus = true;
                break;
            }
            c.cast_subfocus = false;
            const auto next = application::consoles_step_focus(
                n, c.focus, c.saved_focus, screens::kConsolesPerPage, 1);
            c.focus = next.focus;
            c.saved_focus = next.saved_focus;
            break;
        }
        case UiAction::Up:
            c.cast_subfocus = false;
            shell_.header_focused = true;
            shell_.header_cursor =
                application::header_cursor_for_consoles_slot(std::max(0, c.focus - win.start));
            break;
        case UiAction::Confirm:
            if (c.focus >= 0 && c.focus < static_cast<int>(consoles_.size())) {
                Console con = consoles_[static_cast<size_t>(c.focus)];
                const bool cast_now = can_cast_wide && c.cast_subfocus;
                c.cast_subfocus = false;
                lock.unlock();
                if (cast_now) open_google_cast_modal_for_console(con);
                else connect_console(con);
            }
            break;
        default:
            break;
    }
}

void App::open_game_detail(const Game &t) {
    if (t.id.empty()) return;
    {
        std::lock_guard<std::mutex> lock(m_);
        detail_return_screen_ = (screen_ == Screen::Library) ? Screen::Library : Screen::Home;
        detail_game_ = t;
        detail_.tile = make_tile(t);
        detail_.tile.art = art_texture(t.product_id, false);
        detail_.tile.hero_art = art_texture(t.product_id, true);
        detail_.focus = screens::detail_layout::initial_focus(t.cloud_playable);
        detail_.scroll_px = 0;
        detail_.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
        auto pt_it = playtime_minutes_cache_.find(t.id);
        if (pt_it == playtime_minutes_cache_.end()) {
            const std::string social_id =
                application::resolve_social_title_id(t, shell_.social.achievements);
            if (!social_id.empty()) pt_it = playtime_minutes_cache_.find(social_id);
        }
        detail_.total_playtime_minutes = pt_it == playtime_minutes_cache_.end() ? 0 : pt_it->second;
        maybe_fetch_playtime_locked(t);
        shell_.overlay = screens::Overlay::None;
        shell_.confirm = screens::kConfirmNone;
        shell_.header_focused = false;
        screen_ = Screen::GameDetail;
        art_hash_valid_ = false;
        request_visible_art_locked(true);
    }
    mark_ui_dirty();
    wake_ui();
}

void App::close_game_detail_locked() {
    screen_ = (detail_return_screen_ == Screen::Library) ? Screen::Library : Screen::Home;
    shell_.header_focused = false;
    shell_.header_cursor = (screen_ == Screen::Library) ? screens::shell_focus::kLibrary
                                                        : screens::shell_focus::kHome;
    art_hash_valid_ = false;
    request_visible_art_locked(true);
    normalize_shell_focus_locked();
}

void App::detail_key(UiAction k) {
    std::unique_lock<std::mutex> lock(m_);
    if (shell_modal_key_locked(k, lock)) return;
    if (k == UiAction::PageUp || k == UiAction::PageDown) {
        switch_top_shell_section_locked(k == UiAction::PageDown ? 1 : -1);
        return;
    }
    if (shell_header_key_locked(k, lock)) return;
    if (shell_.header_focused && k == UiAction::Down) {
        shell_.header_focused = false;
        detail_.focus = screens::detail_layout::initial_focus(detail_game_.cloud_playable);
        if (ui::supports_touch_drag_scroll(ui_.layout_mode())) {
            const auto dm = screens::detail_scroll_metrics(ui_, detail_);
            if (dm.scrollable && dm.max_scroll_px > 0) {
                detail_.scroll_px = ui::sync_scroll_px_for_item(
                    detail_.scroll_px, std::max(0, dm.buttons_top - dm.content_top), dm.buttons_h,
                    dm.viewport_h, dm.max_scroll_px, 16, ui_.layout_mode());
            }
        }
        return;
    }
    if (k == UiAction::Up || k == UiAction::Down || k == UiAction::Left || k == UiAction::Right) {
        const int dx = (k == UiAction::Right) ? 1 : (k == UiAction::Left ? -1 : 0);
        const int dy = (k == UiAction::Down) ? 1 : (k == UiAction::Up ? -1 : 0);
        const int next = ui::detail_step_focus_for_mode(ui_.layout_mode(), detail_.focus,
                                                        detail_game_.cloud_playable, dx, dy,
                                                        google_cast_enabled());
        if (next < 0) {
            shell_.header_focused = true;
            detail_.scroll_px = 0;
            shell_.header_cursor = (detail_return_screen_ == Screen::Library)
                                       ? (library_.search_mode ? screens::shell_focus::kSearch
                                                               : screens::shell_focus::kLibrary)
                                       : screens::shell_focus::kHome;
        } else {
            detail_.focus = next;
            if (ui::supports_touch_drag_scroll(ui_.layout_mode())) {
                const auto dm = screens::detail_scroll_metrics(ui_, detail_);
                if (dm.scrollable && dm.max_scroll_px > 0) {
                    detail_.scroll_px = ui::sync_scroll_px_for_item(
                        detail_.scroll_px, std::max(0, dm.buttons_top - dm.content_top), dm.buttons_h,
                        dm.viewport_h, dm.max_scroll_px, 16, ui_.layout_mode());
                }
            }
        }
    } else if (k == UiAction::Back || k == UiAction::Exit) {
        close_game_detail_locked();
    } else if (k == UiAction::Confirm) {
        if (detail_.focus == screens::detail_focus::kFavorite) {
            toggle_favorite_locked(detail_game_.id);
        } else if (detail_.focus == screens::detail_focus::kCast && detail_game_.cloud_playable &&
                   google_cast_enabled()) {
            Game t = detail_game_;
            lock.unlock();
            open_google_cast_modal_for_game(t);
        } else if (detail_.focus == screens::detail_focus::kPlay && detail_game_.cloud_playable) {
            Game t = detail_game_;
            lock.unlock();
            connect_cloud(t);
        } else if (detail_.focus == screens::detail_focus::kBack || !detail_game_.cloud_playable) {
            close_game_detail_locked();
        }
    }
}

void App::preflight_key(UiAction k) {
    std::unique_lock<std::mutex> lock(m_);
    (void)shell_modal_key_locked(k, lock);
}

void App::resume_preflight_launch() {
    Game g;
    Console c;
    auto kind = ui::ControllerPreflightState::TargetKind::None;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!preflight_state_.on_pad_activity(physical_pads_mask_.load(std::memory_order_acquire) != 0))
            return;
        preflight_open_.store(false, std::memory_order_release);
        kind = preflight_state_.target_kind;
        g = preflight_game_;
        c = preflight_console_;
        preflight_state_.target_kind = ui::ControllerPreflightState::TargetKind::None;
    }
    LOGI("input", "Controller detected during pre-flight; auto-resuming launch");
    if (kind == ui::ControllerPreflightState::TargetKind::Cloud && !g.id.empty()) {
        connect_cloud(g, true);
    } else if (kind == ui::ControllerPreflightState::TargetKind::Console && !c.id.empty()) {
        connect_console(c, true);
    }
}

void App::quick_launch_focused() {
    Game g;
    bool have = false;
    {
        std::lock_guard<std::mutex> lock(m_);
        if (preflight_state_.open || modal_owns_input_locked() || shell_.header_focused) return;
        if (screen_ == Screen::Home) {
            const ui::HomeLayoutDescriptor hl = ui::home_layout_for_mode(ui_.layout_mode());
            const int titles_n = static_cast<int>(recent_titles_.size());
            const int game_slots = hl.jump_game_slots(titles_n);
            if (home_.focus >= 1 && home_.focus <= game_slots) {
                g = recent_titles_[static_cast<size_t>(home_.focus - 1)];
                have = true;
            } else if (home_.focus == -4) {
                const int cn = static_cast<int>(home_.consoles.size());
                const int fi = home_.lower_focus - cn;
                if (fi >= 0 && fi < static_cast<int>(home_.featured.size())) {
                    if (const Game *found = find_game_by_id_locked(
                            home_.featured[static_cast<size_t>(fi)].game_id)) {
                        g = *found;
                        have = true;
                    }
                }
            }
        } else if (screen_ == Screen::Library && !library_.keyboard_open) {
            if (library_.focus >= 1 && library_.focus <= static_cast<int>(library_titles_.size())) {
                g = library_titles_[static_cast<size_t>(library_.focus - 1)];
                have = true;
            }
        } else if (screen_ == Screen::GameDetail && detail_game_.cloud_playable) {
            g = detail_game_;
            have = true;
        }
    }
    if (have) connect_cloud(g);
}

// With m_ held: true when a modal overlay owns input on the current screen.
bool App::modal_owns_input_locked() const {
    if (tv_approval_modal_.open || tv_pair_modal_.open || cast_modal_.open ||
        google_cast_modal_.open || preflight_state_.open)
        return true;
    if (screen_ == Screen::Home || screen_ == Screen::Library || screen_ == Screen::Consoles ||
        screen_ == Screen::GameDetail)
        return shell_.overlay != screens::Overlay::None || shell_.confirm != screens::kConfirmNone;
    if (screen_ == Screen::Settings)
        return settings_confirm_action_ != 0 || update_dialog_ != screens::update_dialog::kNone ||
               rollback_dialog_ || diagnostics_dialog_;
    if (screen_ == Screen::SignIn || screen_ == Screen::Error)
        return diagnostics_dialog_ || shell_.confirm != screens::kConfirmNone;
    if (screen_ == Screen::Pair) return pair_state_.confirm_unpair;
    if (screen_ == Screen::CompanionController) return companion_ctrl_.confirm_open;
    if (screen_ == Screen::GoogleCastController) return google_cast_ctrl_.confirm_open;
    if (screen_ == Screen::Streaming) return stream_confirm_ != 0 || stream_pad_lost_overlay_.load(std::memory_order_acquire);
    return false;
}

}  // namespace xs::tv::app_detail
