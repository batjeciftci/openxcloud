#include "app/tv/tv_app.hpp"

namespace xs::tv::app_detail {

bool App::guide_focus_ok_locked(int f) const {
    return !(f == screens::guide_focus::kLastPlayed && !shell_.has_last_played);
}

void App::activate_header_locked(int cursor, std::unique_lock<std::mutex> &lock) {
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
            shell_.overlay = screens::Overlay::Profile;
            shell_.overlay_focus = screens::profile_focus::kConsoles;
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
            library_.filters = catalog_filter::kRecent;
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

void App::activate_profile_locked(int row, std::unique_lock<std::mutex> &lock) {
    switch (row) {
        case screens::profile_focus::kConsoles:
            shell_.overlay = screens::Overlay::None;
            open_consoles_locked();
            break;
        case screens::profile_focus::kControllers:
            shell_.overlay = screens::Overlay::None;
            lock.unlock();
            open_controllers();
            break;
        case screens::profile_focus::kSettings:
            shell_.overlay = screens::Overlay::None;
            open_settings_locked();
            break;
        case screens::profile_focus::kSearch:
            shell_.overlay = screens::Overlay::None;
            open_library_search_locked();
            break;
        case screens::profile_focus::kSignOut:
            shell_.confirm = screens::kConfirmSignOut;
            shell_.confirm_session = false;
            shell_.dialog_focus = 1;
            break;
        default:
            break;
    }
}

// Guide/Profile/quit/sign-out modals own input on all shell screens.
bool App::shell_modal_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
    if (preflight_state_.open) {
        if (k == UiAction::Up || k == UiAction::Down || k == UiAction::Left || k == UiAction::Right) {
            const int dir = (k == UiAction::Down || k == UiAction::Right) ? 1 : -1;
            preflight_state_.move_focus(dir);
        } else if (k == UiAction::Back || k == UiAction::Exit) {
            preflight_state_.close();
            preflight_open_.store(false, std::memory_order_release);
        } else if (k == UiAction::Confirm) {
            const int f = preflight_state_.focus;
            const auto kind = preflight_state_.target_kind;
            Game g = preflight_game_;
            Console c = preflight_console_;
            preflight_state_.close();
            preflight_open_.store(false, std::memory_order_release);
            if (f == 0) {
                lock.unlock();
                open_controllers();
            } else if (f == 1 && kind == ui::ControllerPreflightState::TargetKind::Cloud) {
                lock.unlock();
                connect_cloud(g, true);
            } else if (f == 1 && kind == ui::ControllerPreflightState::TargetKind::Console) {
                lock.unlock();
                connect_console(c, true);
            }
        }
        return true;
    }
    if (shell_.confirm != screens::kConfirmNone) {
        if (k == UiAction::Left || k == UiAction::Right) {
            shell_.dialog_focus ^= 1;
        } else if (k == UiAction::Back || k == UiAction::Exit) {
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
        if (k == UiAction::Back || k == UiAction::Exit) {
            shell_.overlay = screens::Overlay::None;
            shell_.social.tab_bar_focused = false;
            normalize_shell_focus_locked();
            return true;
        }
        if (k == UiAction::PageUp || k == UiAction::PageDown) {
            const int dir = k == UiAction::PageDown ? 1 : -1;
            switch_guide_tab_locked((shell_.guide_tab + dir + screens::guide_tab::kCount) %
                                    screens::guide_tab::kCount);
            return true;
        }
        if (shell_.social.tab_bar_focused) {
            if (k == UiAction::Left || k == UiAction::Right) {
                const int dir = k == UiAction::Right ? 1 : -1;
                switch_guide_tab_locked((shell_.guide_tab + dir + screens::guide_tab::kCount) %
                                        screens::guide_tab::kCount);
            } else if (k == UiAction::Down || k == UiAction::Confirm) {
                shell_.social.tab_bar_focused = false;
            }
            return true;
        }
        if (shell_.guide_tab != screens::guide_tab::kPrimary) {
            const int total = static_cast<int>(
                shell_.guide_tab == screens::guide_tab::kAchievements
                    ? shell_.social.achievements.size()
                    : shell_.social.friends.size());
            const int visible = screens::guide_social_visible_rows(shell_.guide_tab, ui_.height(), false);
            if (k == UiAction::Up) {
                if (shell_.social.scroll > 0)
                    shell_.social.scroll =
                        application::clamp_social_scroll(shell_.social.scroll - 1, total, visible);
                else
                    shell_.social.tab_bar_focused = true;
            } else if (k == UiAction::Down) {
                shell_.social.scroll =
                    application::clamp_social_scroll(shell_.social.scroll + 1, total, visible);
            }
            return true;
        }
        if (k == UiAction::Up || k == UiAction::Down || k == UiAction::Left || k == UiAction::Right) {
            const int dir = (k == UiAction::Up || k == UiAction::Left) ? -1 : 1;
            if (k == UiAction::Up && shell_.overlay_focus == screens::guide_focus::kProfile) {
                shell_.social.tab_bar_focused = true;
                return true;
            }
            int f = shell_.overlay_focus;
            for (int step = 0; step < screens::guide_focus::kCount; step++) {
                f = (f + dir + screens::guide_focus::kCount) % screens::guide_focus::kCount;
                if (guide_focus_ok_locked(f)) break;
            }
            shell_.overlay_focus = f;
            return true;
        }
        if (k == UiAction::Confirm) {
            activate_guide_locked(shell_.overlay_focus, lock);
            return true;
        }
        return true;
    }
    if (shell_.overlay == screens::Overlay::Profile) {
        if (k == UiAction::Back || k == UiAction::Exit) {
            shell_.overlay = screens::Overlay::None;
            normalize_shell_focus_locked();
            return true;
        }
        if (k == UiAction::Up || k == UiAction::Down || k == UiAction::PageUp || k == UiAction::PageDown) {
            const int dir = (k == UiAction::Up || k == UiAction::PageUp) ? -1 : 1;
            shell_.overlay_focus = (shell_.overlay_focus + dir + screens::profile_focus::kCount) %
                                   screens::profile_focus::kCount;
            return true;
        }
        if (k == UiAction::Confirm) {
            activate_profile_locked(shell_.overlay_focus, lock);
            return true;
        }
        return true;
    }
    return false;
}

bool App::shell_header_key_locked(UiAction k, std::unique_lock<std::mutex> &lock) {
    if (!shell_.header_focused) return false;
    if (k == UiAction::Left || k == UiAction::Right || k == UiAction::PageUp || k == UiAction::PageDown) {
        const int dir = (k == UiAction::Left || k == UiAction::PageUp) ? -1 : 1;
        shell_.header_cursor = (shell_.header_cursor + dir + screens::shell_focus::kCount) %
                               screens::shell_focus::kCount;
        return true;
    }
    if (k == UiAction::Confirm) {
        activate_header_locked(shell_.header_cursor, lock);
        return true;
    }
    if (k == UiAction::Up) return true;
    return false;
}

void App::focus_header_from_content_locked(int dir, int from_cursor) {
    if (!shell_.header_focused) {
        shell_.header_focused = true;
        shell_.header_cursor = from_cursor;
    }
    shell_.header_cursor = (shell_.header_cursor + dir + screens::shell_focus::kCount) %
                           screens::shell_focus::kCount;
}

// Home: shared for remote D-pad and pointer clicks.
void App::home_key(UiAction k) {
    std::unique_lock<std::mutex> lock(m_);
    if (shell_modal_key_locked(k, lock)) return;
    normalize_shell_focus_locked();
    if (shell_header_key_locked(k, lock)) return;
    auto &h = home_;
    const int titles_n = static_cast<int>(h.titles.size());
    const bool has_recent_tile = titles_n > 5;
    const int jump_slots = has_recent_tile ? 6 : titles_n;
    const int lower_n = static_cast<int>(h.consoles.size()) + static_cast<int>(h.featured.size());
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
    if (k == UiAction::PageUp || k == UiAction::PageDown) {
        focus_header_from_content_locked(k == UiAction::PageUp ? -1 : 1, screens::shell_focus::kHome);
        return;
    }
    switch (k) {
        case UiAction::Left:
            if (h.focus == -4) {
                if (h.lower_focus > 0) h.lower_focus--;
            } else if (h.focus >= 1 && h.focus > 1) {
                h.focus--;
                h.saved_jump_focus = h.focus;
            }
            break;
        case UiAction::Right:
            if (h.focus == -4) {
                if (h.lower_focus + 1 < lower_n) h.lower_focus++;
            } else if (h.focus >= 1 && h.focus < jump_slots) {
                h.focus++;
                h.saved_jump_focus = h.focus;
            }
            break;
        case UiAction::Up:
            if (h.focus == -4) {
                if (jump_slots > 0) {
                    h.focus = std::clamp(h.saved_jump_focus, 1, jump_slots);
                } else {
                    shell_.header_focused = true;
                    shell_.header_cursor = screens::shell_focus::kHome;
                }
            } else if (h.focus >= 1) {
                shell_.header_focused = true;
                shell_.header_cursor = screens::shell_focus::kHome;
            }
            break;
        case UiAction::Down:
            if (h.focus >= 1 && has_lower) h.focus = -4;
            break;
        case UiAction::Confirm:
            if (has_recent_tile && h.focus == 6) {
                library_.search_mode = false;
                library_.filters = catalog_filter::kRecent;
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
        if (k == UiAction::Back || k == UiAction::Exit) {
            l.keyboard_open = false;
            l.focus = screens::kLibraryFocusSearch;
            return;
        }
        auto rows = screens::keyboard_rows();
        int total = 0;
        for (const auto &r : rows) total += static_cast<int>(r.size());
        l.key_focus = std::clamp(l.key_focus, 0, std::max(0, total - 1));
        auto locate = [&](int flat, int &row, int &col) {
            row = 0;
            col = 0;
            int base = 0;
            for (size_t r = 0; r < rows.size(); r++) {
                int sz = static_cast<int>(rows[r].size());
                if (flat < base + sz) {
                    row = static_cast<int>(r);
                    col = flat - base;
                    return;
                }
                base += sz;
            }
            row = static_cast<int>(rows.size()) - 1;
            col = static_cast<int>(rows[row].size()) - 1;
        };
        auto row_start = [&](int r) {
            int base = 0;
            for (int i = 0; i < r; i++) base += static_cast<int>(rows[i].size());
            return base;
        };
        int row = 0, col = 0;
        locate(l.key_focus, row, col);
        switch (k) {
            case UiAction::Left:
                if (col > 0) l.key_focus--;
                break;
            case UiAction::Right:
                if (col + 1 < static_cast<int>(rows[row].size())) l.key_focus++;
                break;
            case UiAction::Up:
                if (row > 0) {
                    const int nr = row - 1;
                    const int nc = std::min(col, static_cast<int>(rows[nr].size()) - 1);
                    l.key_focus = row_start(nr) + nc;
                }
                break;
            case UiAction::Down:
                if (row + 1 < static_cast<int>(rows.size())) {
                    const int nr = row + 1;
                    const int nc = std::min(col, static_cast<int>(rows[nr].size()) - 1);
                    l.key_focus = row_start(nr) + nc;
                }
                break;
            case UiAction::Confirm: {
                const std::string &key = rows[row][col];
                if (key == "DEL") {
                    if (!l.query.empty()) l.query.pop_back();
                } else if (key == "CLEAR") {
                    l.query.clear();
                } else if (key == "SPACE") {
                    l.query.push_back(' ');
                } else if (key == "SEARCH") {
                    l.keyboard_open = false;
                    l.scroll_row = 0;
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
                break;
            }
            default:
                break;
        }
        return;
    }
    if (k == UiAction::Back || k == UiAction::Exit) {
        if (l.focus == screens::kLibraryFocusSearch && !l.query.empty() && k == UiAction::Back) {
            clear_library_query_locked();
            return;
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
        if (k == UiAction::PageUp || k == UiAction::PageDown) {
            focus_header_from_content_locked(k == UiAction::PageUp ? -1 : 1,
                                             l.search_mode ? screens::shell_focus::kSearch
                                                           : screens::shell_focus::kLibrary);
        } else if (k == UiAction::Confirm) {
            l.keyboard_open = true;
            l.key_focus = std::clamp(l.key_focus, 0, 30);
        } else if (k == UiAction::Down) {
            if (l.search_mode) {
                if (n > 0) {
                    l.focus = std::clamp(std::max(1, l.saved_focus), 1, n);
                    l.saved_focus = l.focus;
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
        if (k == UiAction::PageUp || k == UiAction::PageDown) {
            focus_header_from_content_locked(k == UiAction::PageUp ? -1 : 1,
                                             screens::shell_focus::kLibrary);
        } else if (k == UiAction::Left) {
            if (l.filter_cursor > 0) l.filter_cursor--;
        } else if (k == UiAction::Right) {
            if (l.filter_cursor < 5) l.filter_cursor++;
        } else if (k == UiAction::Up) {
            if (l.search_mode) {
                l.focus = screens::kLibraryFocusSearch;
            } else {
                shell_.header_focused = true;
                shell_.header_cursor = screens::shell_focus::kLibrary;
            }
        } else if (k == UiAction::Confirm) {
            toggle_library_facet_locked(l.filter_cursor);
        } else if (k == UiAction::Down) {
            if (n > 0) {
                l.focus = std::clamp(std::max(1, l.saved_focus), 1, n);
                l.saved_focus = l.focus;
                const int visible_rows = screens::library_visible_rows(ui_.height(), false);
                l.scroll_row = application::grid_scroll_row_for_focus(
                    l.scroll_row, l.focus - 1, n, screens::kLibraryColumns, visible_rows);
            }
        }
        return;
    }
    if (l.focus >= 1 && l.focus <= n) {
        const int idx = l.focus - 1;
        const int cols = screens::kLibraryColumns;
        const int visible_rows = screens::library_visible_rows(ui_.height(), false);
        auto sync_scroll = [&] {
            l.scroll_row = application::grid_scroll_row_for_focus(
                l.scroll_row, l.focus - 1, n, cols, visible_rows);
        };
        if (k == UiAction::PageUp || k == UiAction::PageDown) {
            const auto step = application::grid_page_step(
                idx, n, cols, visible_rows, l.scroll_row, k == UiAction::PageDown ? 1 : -1);
            l.focus = step.focus_index + 1;
            l.saved_focus = l.focus;
            l.scroll_row = step.scroll_row;
            return;
        }
        switch (k) {
            case UiAction::Left:
                if (l.focus > 1) {
                    l.focus--;
                    l.saved_focus = l.focus;
                    sync_scroll();
                }
                break;
            case UiAction::Right:
                if (l.focus < n) {
                    l.focus++;
                    l.saved_focus = l.focus;
                    sync_scroll();
                }
                break;
            case UiAction::Up: {
                const int target = application::grid_vertical_focus(idx, n, cols, -1);
                if (target >= 0) {
                    l.focus = target + 1;
                    l.saved_focus = l.focus;
                    sync_scroll();
                } else {
                    l.focus = l.search_mode ? screens::kLibraryFocusSearch
                                            : screens::kLibraryFocusFilters;
                    l.scroll_row = 0;
                }
                break;
            }
            case UiAction::Down: {
                const int target = application::grid_vertical_focus(idx, n, cols, 1);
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
    normalize_shell_focus_locked();
    if (shell_header_key_locked(k, lock)) return;
    auto &c = consoles_view_;
    const int n = static_cast<int>(consoles_.size());
    if (shell_.header_focused && k == UiAction::Down) {
        if (n > 0) {
            shell_.header_focused = false;
            c.focus = std::clamp(c.saved_focus, 0, n - 1);
        } else {
            shell_.header_focused = false;
            c.focus = application::kConsolesFocusRefresh;
        }
        return;
    }
    if (k == UiAction::PageUp || k == UiAction::PageDown) {
        focus_header_from_content_locked(k == UiAction::PageUp ? -1 : 1, screens::shell_focus::kConsoles);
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
                shell_.header_cursor = screens::shell_focus::kConsoles;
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
    switch (k) {
        case UiAction::Left: {
            const auto next = application::consoles_step_focus(
                n, c.focus, c.saved_focus, screens::kConsolesPerPage, -1);
            c.focus = next.focus;
            c.saved_focus = next.saved_focus;
            break;
        }
        case UiAction::Right: {
            const auto next = application::consoles_step_focus(
                n, c.focus, c.saved_focus, screens::kConsolesPerPage, 1);
            c.focus = next.focus;
            c.saved_focus = next.saved_focus;
            break;
        }
        case UiAction::Up:
            shell_.header_focused = true;
            shell_.header_cursor = screens::shell_focus::kConsoles;
            break;
        case UiAction::Confirm:
            if (c.focus >= 0 && c.focus < static_cast<int>(consoles_.size())) {
                Console con = consoles_[static_cast<size_t>(c.focus)];
                lock.unlock();
                connect_console(con);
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
    if (shell_header_key_locked(k, lock)) return;
    if (shell_.header_focused && k == UiAction::Down) {
        shell_.header_focused = false;
        detail_.focus = screens::detail_layout::initial_focus(detail_game_.cloud_playable);
        return;
    }
    if (k == UiAction::PageUp || k == UiAction::PageDown) {
        focus_header_from_content_locked(k == UiAction::PageUp ? -1 : 1, screens::shell_focus::kHome);
        return;
    }
    if (k == UiAction::Up) {
        shell_.header_focused = true;
        shell_.header_cursor = screens::shell_focus::kHome;
    } else if (k == UiAction::Left) {
        detail_.focus = detail_game_.cloud_playable
                            ? screens::detail_focus::kPlay
                            : screens::detail_layout::move_focus(detail_.focus, -1);
    } else if (k == UiAction::Right || k == UiAction::Down) {
        detail_.focus = detail_game_.cloud_playable
                            ? screens::detail_focus::kPlay
                            : screens::detail_layout::move_focus(detail_.focus, 1);
    } else if (k == UiAction::Back || k == UiAction::Exit) {
        close_game_detail_locked();
    } else if (k == UiAction::Confirm) {
        if (detail_.focus == screens::detail_focus::kPlay && detail_game_.cloud_playable) {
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
            const int titles_n = static_cast<int>(recent_titles_.size());
            const int game_slots = titles_n > 5 ? 5 : titles_n;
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
    if (preflight_state_.open) return true;
    if (screen_ == Screen::Home || screen_ == Screen::Library || screen_ == Screen::Consoles ||
        screen_ == Screen::GameDetail)
        return shell_.overlay != screens::Overlay::None || shell_.confirm != screens::kConfirmNone;
    if (screen_ == Screen::Settings)
        return settings_confirm_action_ != 0 || update_dialog_ != screens::update_dialog::kNone;
    if (screen_ == Screen::Pair) return pair_state_.confirm_unpair;
    if (screen_ == Screen::Streaming) return stream_confirm_ != 0 || stream_pad_lost_overlay_.load(std::memory_order_acquire);
    return false;
}

}  // namespace xs::tv::app_detail
