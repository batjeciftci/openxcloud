#include "tv_app.hpp"

namespace xs::tv::app_detail {

// Sanitized state snapshot for the dev bridge (contains no tokens, codes, emails, gamertag or IPs).
ports::DiagnosticState App::build_diagnostics_state() {
    ports::DiagnosticState st;
    std::lock_guard<std::mutex> lock(m_);
    auto screen_name = [](Screen s) -> std::string {
        switch (s) {
            case Screen::BootIntro: return "boot_intro";
            case Screen::SignIn: return "signin";
            case Screen::Busy: return "busy";
            case Screen::Home: return "home";
            case Screen::Library: return "library";
            case Screen::Consoles: return "consoles";
            case Screen::GameDetail: return "game_detail";
            case Screen::Settings: return "settings";
            case Screen::Pair: return "pair";
            case Screen::Streaming: return "streaming";
            case Screen::CompanionController: return "companion_controller";
            case Screen::GoogleCastController: return "google_cast_controller";
            case Screen::Error: return "error";
        }
        return "unknown";
    };
    st.screen = screen_name(screen_);
    st.busy = screen_ == Screen::Busy;
    st.loading = st.busy || startup_refreshing_;
    if (st.busy) {
        st.busy_title = busy_title_;
        st.busy_detail = busy_detail_;
    }
    st.has_error = screen_ == Screen::Error;
    if (st.has_error) {
        st.error_title = err_title_;
        st.error_message = err_msg_;
        st.error_ok_label = err_ok_label_;
    }
    {
        const int n = static_cast<int>(library_titles_.size());
        const auto layout = library_grid_layout_locked();
        int scroll_row = 0;
        if (n > 0) {
            const int focus_idx = library_.focus >= 1 ? library_.focus - 1 : -1;
            const int saved = std::clamp(std::max(1, library_.saved_focus) - 1, 0, n - 1);
            scroll_row =
                library_.keyboard_open ? 0
                                       : layout.scroll_row_for_focus(library_.scroll_row,
                                                                     focus_idx >= 0 ? focus_idx : saved);
        }
        st.search_query = library_.query;
        st.search_results = n;
        st.search_visible_rows = library_.keyboard_open ? 1 : std::max(1, layout.visible_row_span(scroll_row));
        if (n > 0) st.search_scroll_row = scroll_row;
    }
    st.idle = worker_.finished() && screen_ != Screen::Busy && !after_cancel_;

    auto add_action = [&](const std::string &id, const std::string &label, const std::string &kind,
                          bool selected, bool focused) {
        ports::DiagnosticActionView a;
        a.id = id;
        a.label = label;
        a.kind = kind;
        a.selected = selected;
        a.focused = focused;
        st.actions.push_back(std::move(a));
    };
    auto add_dialog = [&](const std::string &confirm_label, int dialog_focus) {
        std::string confirm = i18n::tr(confirm_label.c_str());
        std::string cancel = i18n::tr("Cancel");
        add_action("dialog:confirm", confirm, "dialog", dialog_focus == 0, dialog_focus == 0);
        add_action("dialog:cancel", cancel, "dialog", dialog_focus == 1, dialog_focus == 1);
        st.focus.kind = "dialog";
        st.focus.id = dialog_focus == 0 ? "dialog:confirm" : "dialog:cancel";
        st.focus.label = dialog_focus == 0 ? confirm : cancel;
        st.focus.path = st.screen + "/dialog/" + st.focus.id;
    };
    auto header_id = [](int cursor) -> std::string {
        switch (cursor) {
            case screens::shell_focus::kGuide: return "nav:guide";
            case screens::shell_focus::kHome: return "nav:home";
            case screens::shell_focus::kLibrary: return "nav:library";
            case screens::shell_focus::kSearch: return "nav:search";
            case screens::shell_focus::kConsoles: return "nav:consoles";
            case screens::shell_focus::kControllers: return "nav:controllers";
            default: return "nav:profile";
        }
    };
    auto header_label = [&](int cursor) -> std::string {
        switch (cursor) {
            case screens::shell_focus::kGuide: return i18n::tr("Guide");
            case screens::shell_focus::kHome: return i18n::tr("Home");
            case screens::shell_focus::kLibrary: return i18n::tr("Library");
            case screens::shell_focus::kSearch: return i18n::tr("Search");
            case screens::shell_focus::kConsoles: return i18n::tr("Consoles");
            case screens::shell_focus::kControllers: return i18n::tr("Controllers");
            default: return i18n::tr("Profile");
        }
    };
    auto add_header_actions = [&]() {
        add_action("nav:guide", i18n::tr("Guide"), "nav", shell_.overlay == screens::Overlay::Guide,
                   shell_.header_focused && shell_.header_cursor == screens::shell_focus::kGuide);
        add_action("nav:home", i18n::tr("Home"), "nav", screen_ == Screen::Home,
                   shell_.header_focused && shell_.header_cursor == screens::shell_focus::kHome);
        add_action("nav:library", i18n::tr("Library"), "nav", screen_ == Screen::Library,
                   shell_.header_focused && shell_.header_cursor == screens::shell_focus::kLibrary);
        add_action("nav:search", i18n::tr("Search"), "search", false,
                   shell_.header_focused && shell_.header_cursor == screens::shell_focus::kSearch);
        add_action("nav:consoles", i18n::tr("Consoles"), "nav", screen_ == Screen::Consoles,
                   shell_.header_focused && shell_.header_cursor == screens::shell_focus::kConsoles);
        add_action("nav:controllers", i18n::tr("Controllers"), "nav", false,
                   shell_.header_focused && shell_.header_cursor == screens::shell_focus::kControllers);
        add_action("nav:profile", i18n::tr("Profile"), "nav", shell_.overlay == screens::Overlay::Profile,
                   shell_.header_focused && shell_.header_cursor == screens::shell_focus::kProfile);
    };
    auto set_header_focus = [&](const std::string &prefix) {
        st.focus.kind = "nav";
        st.focus.id = header_id(shell_.header_cursor);
        st.focus.label = header_label(shell_.header_cursor);
        st.focus.path = prefix + "/header/" + st.focus.id;
    };
    auto add_shell_modal = [&](const std::string &prefix) -> bool {
        if (tv_approval_modal_.open) {
            st.modal = "companion_tv_approval";
            st.focus.kind = "dialog";
            st.focus.id = tv_approval_modal_.focus == 0 ? "companion_tv_approval:allow"
                                                        : "companion_tv_approval:decline";
            st.focus.label = i18n::tr(tv_approval_modal_.focus == 0 ? "Allow" : "Decline");
            st.focus.path = prefix + "/companion_tv_approval/" + st.focus.id;
            return true;
        }
        if (tv_pair_modal_.open) {
            st.modal = "companion_tv_pair";
            st.focus.kind = "dialog";
            st.focus.id = "companion_tv_pair";
            st.focus.label = i18n::tr("Pair phone controller");
            st.focus.path = prefix + "/companion_tv_pair";
            return true;
        }
        if (cast_modal_.open) {
            st.modal = "companion_cast";
            st.focus.kind = "dialog";
            st.focus.id = "companion_cast";
            st.focus.label = i18n::tr("Phone controller");
            st.focus.path = prefix + "/companion_cast";
            return true;
        }
        if (google_cast_modal_.open) {
            st.modal = "google_cast_picker";
            st.focus.kind = "dialog";
            st.focus.id = "google_cast_picker";
            st.focus.label = i18n::tr("Cast to device");
            st.focus.path = prefix + "/google_cast_picker";
            return true;
        }
        if (shell_.confirm != screens::kConfirmNone) {
            st.modal = shell_.confirm == screens::kConfirmQuit ? "home_quit" : "profile_sign_out";
            add_dialog(shell_.confirm == screens::kConfirmQuit ? "Quit" : "Sign out", shell_.dialog_focus);
            return true;
        }
        if (shell_.overlay == screens::Overlay::Guide) {
            st.modal = "guide";
            static const char *const tab_ids[screens::guide_tab::kCount] = {
                "guide:tab:home", "guide:tab:achievements", "guide:tab:friends"};
            static const char *const tab_labels[screens::guide_tab::kCount] = {
                "Home", "Achievements", "Friends"};
            const int active_tab = std::clamp(shell_.guide_tab, 0, screens::guide_tab::kCount - 1);
            for (int i = 0; i < screens::guide_tab::kCount; i++) {
                add_action(tab_ids[i], i18n::tr(tab_labels[i]), "tab", active_tab == i,
                           shell_.social.tab_bar_focused && active_tab == i);
            }
            add_action("guide:close", i18n::tr("Close"), "action", false, false);
            if (shell_.social.tab_bar_focused) {
                st.focus.kind = "guide_tab";
                st.focus.id = tab_ids[active_tab];
                st.focus.label = i18n::tr(tab_labels[active_tab]);
                st.focus.path = prefix + "/guide/" + st.focus.id;
                return true;
            }
            if (active_tab != screens::guide_tab::kPrimary) {
                st.focus.kind = "guide_tab";
                st.focus.id = tab_ids[active_tab];
                st.focus.label = i18n::tr(tab_labels[active_tab]);
                st.focus.path = prefix + "/guide/" + st.focus.id;
                return true;
            }
            add_action("guide:profile", shell_.gamertag.empty() ? i18n::tr("Profile") : shell_.gamertag,
                       "profile", shell_.overlay_focus == screens::guide_focus::kProfile,
                       shell_.overlay_focus == screens::guide_focus::kProfile);
            if (shell_.has_last_played)
                add_action("guide:play", tile_label(shell_.last_played), "title",
                           shell_.overlay_focus == screens::guide_focus::kLastPlayed,
                           shell_.overlay_focus == screens::guide_focus::kLastPlayed);
            add_action("guide:home", i18n::tr("Home"), "nav", false,
                       shell_.overlay_focus == screens::guide_focus::kHome);
            add_action("guide:library", i18n::tr("Library"), "nav", false,
                       shell_.overlay_focus == screens::guide_focus::kLibrary);
            add_action("guide:consoles", i18n::tr("My consoles"), "nav", false,
                       shell_.overlay_focus == screens::guide_focus::kConsoles);
            add_action("guide:recent", i18n::tr("Recently played"), "nav", false,
                       shell_.overlay_focus == screens::guide_focus::kRecent);
            add_action("guide:search", i18n::tr("Search"), "search", false,
                       shell_.overlay_focus == screens::guide_focus::kSearch);
            add_action("guide:controllers", i18n::tr("Controllers"), "nav", false,
                       shell_.overlay_focus == screens::guide_focus::kControllers);
            add_action("guide:settings", i18n::tr("Settings"), "nav", false,
                       shell_.overlay_focus == screens::guide_focus::kSettings);
            add_action("guide:sign_out", i18n::tr("Sign out"), "action", false,
                       shell_.overlay_focus == screens::guide_focus::kSignOut);
            add_action("guide:quit", i18n::tr("Quit"), "action", false,
                       shell_.overlay_focus == screens::guide_focus::kQuit);
            static const char *const ids[screens::guide_focus::kCount] = {
                "guide:profile", "guide:play", "guide:home", "guide:library", "guide:consoles",
                "guide:recent", "guide:search", "guide:controllers", "guide:settings", "guide:sign_out",
                "guide:quit"};
            static const char *const labels[screens::guide_focus::kCount] = {
                "Profile", "Play", "Home", "Library", "My consoles", "Recently played", "Search",
                "Controllers", "Settings", "Sign out", "Quit"};
            const int f = std::clamp(shell_.overlay_focus, 0, screens::guide_focus::kCount - 1);
            st.focus.kind = "guide";
            st.focus.id = ids[f];
            st.focus.label = i18n::tr(labels[f]);
            st.focus.path = prefix + "/guide/" + st.focus.id;
            return true;
        }
        if (shell_.overlay == screens::Overlay::Profile) {
            st.modal = "profile";
            const auto rows = application::build_profile_rows(
                shell_.other_accounts.size(), shell_.can_add_account);
            const bool has_others = !shell_.other_accounts.empty();
            const int f = rows.empty() ? 0 : std::clamp(shell_.overlay_focus, 0, static_cast<int>(rows.size()) - 1);
            auto row_id = [](const application::ProfileRowItem &item) -> std::string {
                switch (item.kind) {
                    case application::ProfileRowKind::SwitchAccount:
                        return "profile:switch:" + std::to_string(item.account_index);
                    case application::ProfileRowKind::AddAccount: return "profile:add_account";
                    case application::ProfileRowKind::Consoles: return "profile:consoles";
                    case application::ProfileRowKind::Controllers: return "profile:controllers";
                    case application::ProfileRowKind::Settings: return "profile:settings";
                    case application::ProfileRowKind::Search: return "profile:search";
                    case application::ProfileRowKind::SignOut: return "profile:sign_out";
                }
                return "profile:unknown";
            };
            auto row_label = [&](const application::ProfileRowItem &item) -> std::string {
                switch (item.kind) {
                    case application::ProfileRowKind::SwitchAccount:
                        return std::string(i18n::tr("Switch account")) + " " +
                               std::to_string(item.account_index + 1);
                    case application::ProfileRowKind::AddAccount: return i18n::tr("Add account");
                    case application::ProfileRowKind::Consoles: return i18n::tr("My consoles");
                    case application::ProfileRowKind::Controllers: return i18n::tr("Controllers");
                    case application::ProfileRowKind::Settings: return i18n::tr("Settings");
                    case application::ProfileRowKind::Search: return i18n::tr("Search");
                    case application::ProfileRowKind::SignOut:
                        return i18n::tr(has_others ? "Remove account" : "Sign out");
                }
                return "";
            };
            for (int i = 0; i < static_cast<int>(rows.size()); i++) {
                const auto &item = rows[static_cast<size_t>(i)];
                const bool is_action = item.kind == application::ProfileRowKind::SwitchAccount ||
                                       item.kind == application::ProfileRowKind::AddAccount ||
                                       item.kind == application::ProfileRowKind::SignOut;
                add_action(row_id(item), row_label(item), is_action ? "action" : "nav", false, f == i);
            }
            add_action("profile:close", i18n::tr("Close"), "action", false, false);
            if (!rows.empty()) {
                const auto &focused = rows[static_cast<size_t>(f)];
                st.focus.kind = "profile";
                st.focus.id = row_id(focused);
                st.focus.label = row_label(focused);
                st.focus.path = prefix + "/profile/" + st.focus.id;
            }
            return true;
        }
        return false;
    };

    if (screen_ == Screen::Home) {
        if (!add_shell_modal("home")) {
            add_header_actions();
            const ui::HomeLayoutDescriptor hl = ui::home_layout_for_mode(ui_.layout_mode());
            const int n = static_cast<int>(recent_titles_.size());
            const int end = hl.jump_game_slots(n);
            for (int i = 0; i < end; i++) {
                const Game &t = recent_titles_[static_cast<size_t>(i)];
                add_action("title:" + t.id, game_label(t), "title", home_.focus == i + 1,
                           home_.focus == i + 1);
            }
            const int cn = static_cast<int>(consoles_.size());
            const int fn = static_cast<int>(home_.featured.size());
            const int raw_lower_n = cn + fn;
            const int lower_n = hl.clamped_lower_count(raw_lower_n);
            const int lower_start = hl.responsive ? 0 : (std::max(0, home_.lower_focus) / screens::kLowerPerPage) * screens::kLowerPerPage;
            const int lower_end = hl.responsive ? lower_n : std::min(lower_n, lower_start + screens::kLowerPerPage);
            for (int i = lower_start; i < lower_end; i++) {
                const bool f = home_.focus == -4 && home_.lower_focus == i;
                if (i < cn) {
                    const Console &c = consoles_[static_cast<size_t>(i)];
                    add_action("console:" + std::to_string(i), console_label(c), "console", f, f);
                } else {
                    const auto &t = home_.featured[static_cast<size_t>(i - cn)];
                    add_action("featured:" + t.game_id, tile_label(t), "title", f, f);
                }
            }
            if (shell_.header_focused) {
                set_header_focus("home");
            } else if (home_.focus == -4 && lower_n > 0) {
                const int i = std::clamp(home_.lower_focus, 0, lower_n - 1);
                if (i < cn) {
                    st.focus.kind = "console";
                    st.focus.id = "console:" + std::to_string(i);
                    st.focus.label = console_label(consoles_[static_cast<size_t>(i)]);
                } else {
                    const auto &t = home_.featured[static_cast<size_t>(i - cn)];
                    st.focus.kind = "title";
                    st.focus.id = "featured:" + t.game_id;
                    st.focus.label = tile_label(t);
                }
                st.focus.path = "home/lower/" + st.focus.id;
            } else if (hl.has_recent_tile(n) && home_.focus == hl.max_jump_slots) {
                st.focus.kind = "action";
                st.focus.id = "home:recently_played";
                st.focus.label = i18n::tr("Recently played");
                st.focus.path = "home/jump/home:recently_played";
            } else if (home_.focus >= 1 && home_.focus <= n) {
                const Game &t = recent_titles_[static_cast<size_t>(home_.focus - 1)];
                st.focus.kind = "title";
                st.focus.id = "title:" + t.id;
                st.focus.label = game_label(t);
                st.focus.path = "home/jump/" + st.focus.id;
            } else {
                st.focus.kind = "none";
                st.focus.path = "home";
            }
        }
    } else if (screen_ == Screen::Library) {
        if (!add_shell_modal("library")) {
            add_header_actions();
            const bool search_focus = !shell_.header_focused && !library_.keyboard_open &&
                                      library_.focus == screens::kLibraryFocusSearch;
            add_action("search:field",
                       library_.query.empty() ? std::string(i18n::tr("Search games")) : library_.query,
                       "search", library_.keyboard_open || search_focus, search_focus);
            if (!library_.query.empty())
                add_action("search:clear", i18n::tr("Clear"), "action", false, false);
            for (int i : {0, 1, 2, 3, 4, 5, 6, 8, 9}) {
                const bool sel = library_facet_selected(library_.filters, i);
                const bool foc = !shell_.header_focused && library_.focus == screens::kLibraryFocusFilters &&
                                 library_.filter_cursor == i;
                add_action(std::string("filter:") + library_facet_slug(i), i18n::tr(library_facet_name(i)),
                           "filter", sel, foc);
            }
            {
                const bool foc = !shell_.header_focused && library_.focus == screens::kLibraryFocusFilters &&
                                 library_.filter_cursor == application::library_filter_nav::kGenre;
                const std::string glabel = library_.selected_genre.empty()
                                               ? std::string(i18n::tr("All genres"))
                                               : (std::string(i18n::tr("Genre")) + ": " + library_.selected_genre);
                add_action("library:genre", glabel, "filter", !library_.selected_genre.empty(), foc);
            }
            {
                const bool foc = !shell_.header_focused && library_.focus == screens::kLibraryFocusFilters &&
                                 library_.filter_cursor == application::library_filter_nav::kSort;
                add_action("library:sort", i18n::tr(library_sort_name(library_.sort)), "filter",
                           library_.sort != LibrarySort::Default, foc);
            }
            std::string focused_key_label;
            if (library_.keyboard_open) {
                auto rows = screens::keyboard_rows();
                int flat = 0;
                for (const auto &row : rows) {
                    for (const auto &key : row) {
                        std::string shown = key;
                        if (key == "SPACE") shown = i18n::tr("Space");
                        else if (key == "CLEAR") shown = i18n::tr("Clear");
                        else if (key == "SEARCH") shown = i18n::tr("Search");
                        else if (key == "DONE") shown = i18n::tr("Done");
                        else if (key == "DEL" || key == "BKSP") shown = i18n::tr("Del");
                        const bool focused = library_.key_focus == flat;
                        add_action("key:" + key, shown, "key", focused, focused);
                        if (focused) focused_key_label = shown;
                        flat++;
                    }
                }
            }
            const int n = static_cast<int>(library_titles_.size());
            const int focus_idx = library_.focus >= 1 ? library_.focus - 1 : -1;
            const int saved = std::clamp(std::max(1, library_.saved_focus) - 1, 0, std::max(0, n - 1));
            const auto layout = library_grid_layout_locked();
            const int scroll_row =
                n > 0 && !library_.keyboard_open
                    ? layout.scroll_row_for_focus(library_.scroll_row, focus_idx >= 0 ? focus_idx : saved)
                    : 0;
            const auto vis = layout.visible_index_range(scroll_row);
            for (int i = vis.start; i < vis.end; i++) {
                const Game &t = library_titles_[static_cast<size_t>(i)];
                add_action("title:" + t.id, game_label(t), "title", library_.focus == i + 1,
                           library_.focus == i + 1);
            }
            if (shell_.header_focused) {
                set_header_focus("library");
            } else if (library_.keyboard_open && !focused_key_label.empty()) {
                const int kf = std::clamp(library_.key_focus, 0, 39);
                auto rows = screens::keyboard_rows();
                std::string key_id;
                int flat = 0;
                for (const auto &row : rows)
                    for (const auto &key : row) {
                        if (flat == kf) key_id = key;
                        flat++;
                    }
                st.focus.kind = "key";
                st.focus.id = "key:" + key_id;
                st.focus.label = focused_key_label;
                st.focus.path = "library/search/keyboard/" + st.focus.id;
            } else if (library_.focus == screens::kLibraryFocusSearch) {
                st.focus.kind = "search";
                st.focus.id = "search:field";
                st.focus.label =
                    library_.query.empty() ? std::string(i18n::tr("Search games")) : library_.query;
                st.focus.path = "library/search/search:field";
            } else if (library_.focus == screens::kLibraryFocusFilters) {
                const int f = std::clamp(library_.filter_cursor, 0, application::library_filter_nav::kCount - 1);
                st.focus.kind = "filter";
                if (f == application::library_filter_nav::kSort) {
                    st.focus.id = "library:sort";
                    st.focus.label = i18n::tr(library_sort_name(library_.sort));
                } else if (f == application::library_filter_nav::kGenre) {
                    st.focus.id = "library:genre";
                    st.focus.label = library_.selected_genre.empty()
                                         ? std::string(i18n::tr("All genres"))
                                         : (std::string(i18n::tr("Genre")) + ": " + library_.selected_genre);
                } else {
                    st.focus.id = std::string("filter:") + library_facet_slug(f);
                    st.focus.label = i18n::tr(library_facet_name(f));
                }
                st.focus.path = "library/filters/" + st.focus.id;
            } else if (library_.focus >= 1 && library_.focus <= n) {
                const Game &t = library_titles_[static_cast<size_t>(library_.focus - 1)];
                st.focus.kind = "title";
                st.focus.id = "title:" + t.id;
                st.focus.label = game_label(t);
                st.focus.path = "library/grid/" + st.focus.id;
            } else {
                st.focus.kind = "none";
                st.focus.path = "library";
            }
        }
    } else if (screen_ == Screen::Consoles) {
        if (!add_shell_modal("consoles")) {
            add_header_actions();
            const int console_n = static_cast<int>(consoles_.size());
            const int focus_idx = consoles_view_.focus >= 0 ? consoles_view_.focus : -1;
            const bool resp_consoles = ui::consoles_columns_for_mode(ui_.layout_mode()) <= 2;
            const auto win = resp_consoles
                                 ? application::consoles_page_window(console_n, focus_idx,
                                                                     consoles_view_.saved_focus,
                                                                     std::max(1, console_n) + 1)
                                 : application::consoles_page_window(console_n, focus_idx,
                                                                     consoles_view_.saved_focus,
                                                                     screens::kConsolesPerPage);
            for (int i = win.start; i < win.end; i++) {
                const Console &c = consoles_[static_cast<size_t>(i)];
                add_action("console:" + std::to_string(i), console_label(c), "console",
                           consoles_view_.focus == i, consoles_view_.focus == i);
            }
            if (win.connect_card_visible) {
                const bool refresh_focused =
                    !shell_.header_focused && consoles_view_.focus == application::kConsolesFocusRefresh;
                add_action("consoles:refresh",
                           i18n::tr(console_n == 0 ? "Refresh" : "Connect a console"), "action",
                           refresh_focused, refresh_focused);
            }
            if (shell_.header_focused) {
                set_header_focus("consoles");
            } else if (consoles_view_.focus == application::kConsolesFocusRefresh) {
                st.focus.kind = "action";
                st.focus.id = "consoles:refresh";
                st.focus.label = i18n::tr(console_n == 0 ? "Refresh" : "Connect a console");
                st.focus.path = "consoles/action/consoles:refresh";
            } else if (consoles_view_.focus >= 0 &&
                       consoles_view_.focus < static_cast<int>(consoles_.size())) {
                const Console &c = consoles_[static_cast<size_t>(consoles_view_.focus)];
                st.focus.kind = "console";
                st.focus.id = "console:" + std::to_string(consoles_view_.focus);
                st.focus.label = console_label(c);
                st.focus.path = "consoles/grid/" + st.focus.id;
            } else {
                st.focus.kind = "none";
                st.focus.path = "consoles";
            }
        }
    } else if (screen_ == Screen::GameDetail) {
        if (!add_shell_modal("game_detail")) {
            add_header_actions();
            const bool play_foc = !shell_.header_focused && detail_.focus == screens::detail_focus::kPlay;
            const bool fav_foc = !shell_.header_focused && detail_.focus == screens::detail_focus::kFavorite;
            const bool back_foc = !shell_.header_focused && detail_.focus == screens::detail_focus::kBack;
            const bool cast_foc = !shell_.header_focused && detail_.focus == screens::detail_focus::kCast;
            add_action("detail:play",
                       i18n::tr(detail_game_.cloud_playable ? "Play with cloud" : "Requires purchase"),
                       "action", play_foc, play_foc);
            add_action("detail:favorite",
                       i18n::tr(detail_.tile.favorite ? "Favorited" : "Favorite"),
                       "action", detail_.tile.favorite, fav_foc);
            if (detail_game_.cloud_playable && google_cast_enabled()) {
                add_action("detail:cast", i18n::tr("Cast"), "action", cast_foc, cast_foc);
            }
            if (!detail_game_.cloud_playable) {
                add_action("detail:back", i18n::tr("Back"), "action", back_foc, back_foc);
            }
            if (shell_.header_focused) {
                set_header_focus("game_detail");
            } else if (detail_.focus == screens::detail_focus::kCast &&
                       detail_game_.cloud_playable && google_cast_enabled()) {
                st.focus.kind = "action";
                st.focus.id = "detail:cast";
                st.focus.label = i18n::tr("Cast");
                st.focus.path = "game_detail/detail:cast";
            } else if (detail_.focus == screens::detail_focus::kFavorite) {
                st.focus.kind = "action";
                st.focus.id = "detail:favorite";
                st.focus.label = i18n::tr(detail_.tile.favorite ? "Favorited" : "Favorite");
                st.focus.path = "game_detail/detail:favorite";
            } else if (!detail_game_.cloud_playable && detail_.focus == screens::detail_focus::kBack) {
                st.focus.kind = "action";
                st.focus.id = "detail:back";
                st.focus.label = i18n::tr("Back");
                st.focus.path = "game_detail/detail:back";
            } else {
                st.focus.kind = "action";
                st.focus.id = "detail:play";
                st.focus.label = i18n::tr(detail_game_.cloud_playable ? "Play with cloud" : "Requires purchase");
                st.focus.path = "game_detail/detail:play";
            }
        }
    } else if (screen_ == Screen::Settings) {
        if (tv_approval_modal_.open) {
            st.modal = "companion_tv_approval";
            st.focus.kind = "dialog";
            st.focus.id = tv_approval_modal_.focus == 0 ? "companion_tv_approval:allow"
                                                        : "companion_tv_approval:decline";
            st.focus.label = i18n::tr(tv_approval_modal_.focus == 0 ? "Allow" : "Decline");
            st.focus.path = "settings/companion_tv_approval/" + st.focus.id;
        } else if (tv_pair_modal_.open) {
            st.modal = "companion_tv_pair";
            st.focus.kind = "dialog";
            st.focus.id = "companion_tv_pair";
            st.focus.label = i18n::tr("Pair phone controller");
            st.focus.path = "settings/companion_tv_pair";
        } else if (cast_modal_.open) {
            st.modal = "companion_cast";
            st.focus.kind = "dialog";
            st.focus.id = "companion_cast";
            st.focus.label = i18n::tr("Phone controller");
            st.focus.path = "settings/companion_cast";
        } else if (diagnostics_dialog_) {
            st.modal = "diagnostics";
            const std::string close_label = i18n::tr("Close");
            add_action("dialog:confirm", close_label, "dialog", true, true);
            st.focus.kind = "dialog";
            st.focus.id = "dialog:confirm";
            st.focus.label = close_label;
            st.focus.path = st.screen + "/dialog/dialog:confirm";
        } else if (rollback_dialog_) {
            st.modal = "rollback";
            const bool two = platform_.capabilities().supports_browser_open;
            const int focus = two ? (rollback_dialog_focus_ == 1 ? 1 : 0) : 0;
            const std::string primary_label = i18n::tr(two ? "Open Releases" : "Close");
            add_action("dialog:confirm", primary_label, "dialog", focus == 0, focus == 0);
            if (two) add_action("dialog:cancel", i18n::tr("Close"), "dialog", focus == 1, focus == 1);
            st.focus.kind = "dialog";
            st.focus.id = focus == 0 ? "dialog:confirm" : "dialog:cancel";
            st.focus.label = focus == 0 ? primary_label : std::string(i18n::tr("Close"));
            st.focus.path = st.screen + "/dialog/" + st.focus.id;
        } else if (update_dialog_ != screens::update_dialog::kNone) {
            st.modal = update_dialog_modal_name(update_dialog_);
            const bool two = screens::update_dialog::two_buttons(update_dialog_);
            const int focus = two ? (update_dialog_focus_ == 1 ? 1 : 0) : 0;
            const std::string primary_label = i18n::tr(screens::update_dialog::primary_action_label(
                update_dialog_, platform_.capabilities().supports_store_update));
            add_action("dialog:confirm", primary_label, "dialog", focus == 0, focus == 0);
            if (two) add_action("dialog:cancel", i18n::tr("Close"), "dialog", focus == 1, focus == 1);
            st.focus.kind = "dialog";
            st.focus.id = focus == 0 ? "dialog:confirm" : "dialog:cancel";
            st.focus.label = focus == 0 ? primary_label : std::string(i18n::tr("Close"));
            st.focus.path = st.screen + "/dialog/" + st.focus.id;
        } else if (settings_confirm_action_ != 0) {
            st.modal = settings_confirm_action_ == 1 ? "settings_sign_out" : "settings_restore_defaults";
            add_dialog(settings_confirm_action_ == 1 ? "Sign out" : "Reset", settings_dialog_focus_);
        } else if (!settings_rows_.empty()) {
            static const char *const cat_ids[] = {"audio_video", "streaming", "input", "account"};
            const int cat = std::clamp(settings_category_, 0, screens::kSettingCategories - 1);
            for (int g = 0; g < screens::kSettingCategories; g++) {
                const bool sel = cat == g;
                const bool foc = settings_category_focus_ && sel;
                add_action(std::string("category:") + cat_ids[g], screens::setting_group_label(g), "category",
                           sel, foc);
            }
            const int focus = std::clamp(settings_focus_, 0, static_cast<int>(settings_rows_.size()) - 1);
            for (int i = 0; i < static_cast<int>(settings_rows_.size()); i++) {
                const auto &row = settings_rows_[static_cast<size_t>(i)];
                if (row.group != cat) continue;
                const bool foc = !settings_category_focus_ && i == focus;
                add_action("setting:" + setting_slug(row.label), i18n::tr(row.label.c_str()),
                           row.action ? "action" : "setting", i == focus, foc);
            }
            if (settings_category_focus_) {
                st.focus.kind = "category";
                st.focus.id = std::string("category:") + cat_ids[cat];
                st.focus.label = screens::setting_group_label(cat);
                st.focus.path = "settings/categories/" + st.focus.id;
            } else {
                const auto &row = settings_rows_[static_cast<size_t>(focus)];
                st.focus.kind = "setting";
                st.focus.id = "setting:" + setting_slug(row.label);
                st.focus.label = i18n::tr(row.label.c_str());
                st.focus.path = "settings/rows/" + st.focus.id;
            }
        } else {
            st.focus.kind = "none";
            st.focus.path = "settings";
        }
    } else if (screen_ == Screen::Pair) {
        st.pair_can_pair = pair_state_.can_pair;
        st.pair_scanning = pair_state_.scanning;
        st.pair_busy = pair_state_.busy;
        st.pair_paired = pair_state_.paired.size();
        st.pair_devices = pair_state_.devices.size();
        st.pair_status = pair_state_.status;
        if (tv_approval_modal_.open) {
            st.modal = "companion_tv_approval";
            st.focus.kind = "dialog";
            st.focus.id = tv_approval_modal_.focus == 0 ? "companion_tv_approval:allow"
                                                        : "companion_tv_approval:decline";
            st.focus.label = i18n::tr(tv_approval_modal_.focus == 0 ? "Allow" : "Decline");
            st.focus.path = "pair/companion_tv_approval/" + st.focus.id;
        } else if (cast_modal_.open) {
            st.modal = "companion_cast";
            st.focus.kind = "dialog";
            st.focus.id = "companion_cast";
            st.focus.label = i18n::tr("Phone controller");
            st.focus.path = "pair/companion_cast";
        } else if (pair_state_.confirm_unpair) {
            st.modal = "pair_unpair";
            add_dialog("Unpair", pair_state_.confirm_focus);
        } else if (pair_state_.can_pair && platform_.capabilities().in_app_bluetooth_pairing) {
            int paired_n = static_cast<int>(pair_state_.paired.size());
            int disc_n = static_cast<int>(pair_state_.devices.size());
            int total = 1 + paired_n + disc_n;
            int focus = std::clamp(pair_state_.focus, 0, std::max(0, total - 1));
            int connected_n = 0;
            const auto pair_pad_snapshot = active_input_snapshot();
            for (int i = 0; i < 4; i++)
                if ((pair_pad_snapshot.pads_mask & (1u << i)) &&
                    !pair_pad_snapshot.pad_names[static_cast<size_t>(i)].empty())
                    connected_n++;
            const int need_slots = std::max(total, 1 + std::min(4, connected_n) + 1);
            const int slots = std::clamp(need_slots, 3, 7);
            const int start = std::clamp(focus - std::max(1, slots - 1) / 2, 0, std::max(0, total - slots));
            const int end = std::min(total, start + slots);
            for (int i = start; i < end; i++) {
                if (i == 0) {
                    add_action("pair:scan", i18n::tr(pair_state_.scanning ? "Scanning" : "Scan for controllers"),
                               "action", focus == 0, focus == 0);
                } else if (i <= paired_n) {
                    const auto &d = pair_state_.paired[static_cast<size_t>(i - 1)];
                    add_action("pair:paired:" + std::to_string(i - 1), d.name, "pair_row", focus == i, focus == i);
                } else {
                    const auto &d = pair_state_.devices[static_cast<size_t>(i - 1 - paired_n)];
                    add_action("pair:device:" + std::to_string(i - 1 - paired_n), d.name, "pair_row", focus == i,
                               focus == i);
                }
            }
            st.focus.kind = "pair_row";
            st.focus.id = focus == 0 ? "pair:scan"
                                     : (focus <= paired_n ? "pair:paired:" + std::to_string(focus - 1)
                                                          : "pair:device:" + std::to_string(focus - 1 - paired_n));
            st.focus.label = focus == 0 ? i18n::tr("Scan for controllers") : "";
            for (const auto &a : st.actions)
                if (a.id == st.focus.id) st.focus.label = a.label;
            st.focus.path = "pair/" + st.focus.id;
        } else if (companion_sender_enabled()) {
            const std::string lbl = i18n::tr("Use as TV controller");
            add_action("pair:phone_controller", lbl, "action", true, true);
            st.focus.kind = "action";
            st.focus.id = "pair:phone_controller";
            st.focus.label = lbl;
            st.focus.path = "pair/pair:phone_controller";
        } else {
            st.focus.kind = "none";
            st.focus.path = "pair";
        }
    } else if (screen_ == Screen::Busy) {
        st.focus.kind = "none";
        st.focus.path = "busy";
        add_action("action:cancel", i18n::tr("Cancel"), "action", false, false);
    } else if (screen_ == Screen::Error) {
        if (diagnostics_dialog_) {
            st.modal = "diagnostics";
            const std::string close_label = i18n::tr("Close");
            add_action("dialog:confirm", close_label, "dialog", true, true);
            st.focus.kind = "dialog";
            st.focus.id = "dialog:confirm";
            st.focus.label = close_label;
            st.focus.path = "error/dialog/dialog:confirm";
        } else if (shell_.confirm == screens::kConfirmQuit) {
            st.modal = "quit_confirm";
            add_dialog("Quit", shell_.dialog_focus);
        } else {
            std::string ok = err_ok_label_.empty() ? "Try again" : err_ok_label_;
            const bool has_alt = !err_alt_label_.empty();
            const int focus = application::normalize_error_focus(err_focus_, has_alt);
            const int diag_idx = application::error_diagnostics_focus(has_alt);
            const std::string ok_label = i18n::tr(ok.c_str());
            const std::string diag_label = i18n::tr("Diagnostics");
            add_action("action:ok", ok_label, "action", focus == 0, focus == 0);
            if (has_alt) {
                const std::string alt_label = i18n::tr(err_alt_label_.c_str());
                add_action("action:alt", alt_label, "action", focus == 1, focus == 1);
            }
            add_action("action:diagnostics", diag_label, "action", focus == diag_idx, focus == diag_idx);
            add_action("action:back", i18n::tr("Back"), "action", false, false);
            st.focus.kind = "action";
            if (focus == diag_idx) {
                st.focus.id = "action:diagnostics";
                st.focus.label = diag_label;
            } else if (has_alt && focus == 1) {
                st.focus.id = "action:alt";
                st.focus.label = i18n::tr(err_alt_label_.c_str());
            } else {
                st.focus.id = "action:ok";
                st.focus.label = ok_label;
            }
            st.focus.path = std::string("error/") + st.focus.id;
        }
    } else if (screen_ == Screen::SignIn) {
        st.signin_waiting = true;
        st.signin_code_ready = !signin_.code.empty();
        st.signin_seconds_left = std::max(
            0, static_cast<int>(std::chrono::duration<double>(code_deadline_ - std::chrono::steady_clock::now()).count()));
        st.signin_error = signin_.error;
        if (diagnostics_dialog_) {
            st.modal = "diagnostics";
            const std::string close_label = i18n::tr("Close");
            add_action("dialog:confirm", close_label, "dialog", true, true);
            st.focus.kind = "dialog";
            st.focus.id = "dialog:confirm";
            st.focus.label = close_label;
            st.focus.path = "signin/dialog/dialog:confirm";
        } else if (shell_.confirm == screens::kConfirmQuit) {
            st.modal = "quit_confirm";
            add_dialog("Quit", shell_.dialog_focus);
        } else {
            const bool can_open =
                ports::can_open_signin_in_browser(platform_.capabilities(), signin_.code);
            const bool can_cancel = account_switch_.can_cancel_signin(
                add_account_active_.load(std::memory_order_acquire), roster_);
            const int focus = application::normalize_signin_focus(signin_.focus, can_open, can_cancel);
            const std::string diag_label = i18n::tr("Diagnostics");
            if (can_open) {
                add_action("action:open_browser", i18n::tr("Sign in in browser"), "action",
                           focus == application::signin_focus::kOpenBrowser,
                           focus == application::signin_focus::kOpenBrowser);
            }
            if (can_cancel) {
                add_action("action:cancel", i18n::tr("Cancel"), "action",
                           focus == application::signin_focus::kCancel,
                           focus == application::signin_focus::kCancel);
            }
            add_action("action:diagnostics", diag_label, "action",
                       focus == application::signin_focus::kDiagnostics,
                       focus == application::signin_focus::kDiagnostics);
            add_action("action:back", i18n::tr(can_cancel ? "Back" : "Exit"), "action", false, false);
            st.focus.kind = "action";
            if (focus == application::signin_focus::kOpenBrowser && can_open) {
                st.focus.id = "action:open_browser";
                st.focus.label = i18n::tr("Sign in in browser");
            } else if (focus == application::signin_focus::kCancel && can_cancel) {
                st.focus.id = "action:cancel";
                st.focus.label = i18n::tr("Cancel");
            } else {
                st.focus.id = "action:diagnostics";
                st.focus.label = diag_label;
            }
            st.focus.path = std::string("signin/") + st.focus.id;
        }
    } else if (screen_ == Screen::CompanionController) {
        if (companion_ctrl_.confirm_open) {
            st.modal = "companion_controller_disconnect";
            const std::string disc = i18n::tr("Disconnect");
            const std::string keep = i18n::tr("Keep playing");
            add_action("dialog:confirm", disc, "dialog", companion_ctrl_.confirm_focus == 0,
                       companion_ctrl_.confirm_focus == 0);
            add_action("dialog:cancel", keep, "dialog", companion_ctrl_.confirm_focus == 1,
                       companion_ctrl_.confirm_focus == 1);
            st.focus.kind = "dialog";
            st.focus.id = companion_ctrl_.confirm_focus == 0 ? "dialog:confirm" : "dialog:cancel";
            st.focus.label = companion_ctrl_.confirm_focus == 0 ? disc : keep;
            st.focus.path = "companion_controller/dialog/" + st.focus.id;
        } else {
            const std::string disc = i18n::tr("Disconnect");
            add_action("companion_controller:disconnect", disc, "action", false, true);
            st.focus.kind = "action";
            st.focus.id = "companion_controller:disconnect";
            st.focus.label = disc;
            st.focus.path = "companion_controller/disconnect";
        }
    } else if (screen_ == Screen::GoogleCastController) {
        if (google_cast_ctrl_.confirm_open) {
            st.modal = "google_cast_stop";
            const std::string stop = i18n::tr("Stop");
            const std::string keep = i18n::tr("Keep playing");
            add_action("dialog:confirm", stop, "dialog", google_cast_ctrl_.confirm_focus == 0,
                       google_cast_ctrl_.confirm_focus == 0);
            add_action("dialog:cancel", keep, "dialog", google_cast_ctrl_.confirm_focus == 1,
                       google_cast_ctrl_.confirm_focus == 1);
            st.focus.kind = "dialog";
            st.focus.id = google_cast_ctrl_.confirm_focus == 0 ? "dialog:confirm" : "dialog:cancel";
            st.focus.label = google_cast_ctrl_.confirm_focus == 0 ? stop : keep;
            st.focus.path = "google_cast_controller/dialog/" + st.focus.id;
        } else {
            const std::string stop = i18n::tr("Stop");
            add_action("google_cast:stop", stop, "action", false, true);
            st.focus.kind = "action";
            st.focus.id = "google_cast:stop";
            st.focus.label = stop;
            st.focus.path = "google_cast_controller/stop";
        }
    } else if (screen_ == Screen::Streaming) {
        if (menu_open_) {
            st.stream.menu_open = true;
            static const char *const tab_ids[screens::guide_tab::kCount] = {
                "menu:tab:session", "menu:tab:achievements", "menu:tab:friends"};
            static const char *const tab_labels[screens::guide_tab::kCount] = {
                "Session", "Achievements", "Friends"};
            const int active_tab = std::clamp(stream_menu_tab_, 0, screens::guide_tab::kCount - 1);
            if (stream_confirm_ != 0) {
                st.modal = stream_confirm_ == 1 ? "stream_end_session"
                         : stream_confirm_ == 2 ? "stream_quit_app" : "stream_restart_console";
                add_dialog(stream_confirm_ == 1 ? "End" : stream_confirm_ == 2 ? "Quit" : "Restart",
                           stream_dialog_focus_);
            } else if (stream_social_view_.tab_bar_focused || active_tab != screens::guide_tab::kPrimary) {
                for (int i = 0; i < screens::guide_tab::kCount; i++) {
                    add_action(tab_ids[i], i18n::tr(tab_labels[i]), "tab", active_tab == i,
                               stream_social_view_.tab_bar_focused && active_tab == i);
                }
                st.focus.kind = "menu_tab";
                st.focus.id = tab_ids[active_tab];
                st.focus.label = i18n::tr(tab_labels[active_tab]);
                st.focus.path = "streaming/menu/" + st.focus.id;
            } else {
                static const char *const dock_ids[application::kStreamMenuDockCount] = {
                    "menu:dock:notifications", "menu:dock:controllers", "menu:dock:settings",
                    "menu:dock:power"};
                static const char *const dock_labels[application::kStreamMenuDockCount] = {
                    "Notifications", "Controllers", "Settings", "Power"};
                const int menu_count = application::stream_menu_row_count(stream_kind_cloud_);
                const auto *rows = application::stream_menu_rows(stream_kind_cloud_);
                for (int i = 0; i < menu_count; i++) {
                    add_action(rows[i].diag_id, i18n::tr(rows[i].label), "menu", i == menu_focus_,
                               i == menu_focus_);
                }
                for (int i = 0; i < application::kStreamMenuDockCount; i++) {
                    const bool f = menu_focus_ == menu_count + i;
                    add_action(dock_ids[i], i18n::tr(dock_labels[i]), "menu", f, f);
                }
                const int focus =
                    std::clamp(menu_focus_, 0, menu_count + application::kStreamMenuDockCount - 1);
                st.focus.kind = "menu";
                if (focus < menu_count) {
                    st.focus.id = rows[focus].diag_id;
                    st.focus.label = i18n::tr(rows[focus].label);
                } else {
                    const int d = focus - menu_count;
                    st.focus.id = dock_ids[d];
                    st.focus.label = i18n::tr(dock_labels[d]);
                }
                st.focus.path = "streaming/menu/" + st.focus.id;
            }
        } else {
            st.focus.kind = "none";
            st.focus.path = "streaming";
        }
    }

    const bool modern_decoder = platform_.capabilities().modern_decoder;
    auto &sv = st.settings;
    sv.resolution = settings_.effective_resolution(modern_decoder, supports_1440p_);
    sv.fps_mode = settings_.fps_mode;
    sv.bitrate = settings_.bitrate;
    sv.audio = settings_.audio;
    sv.locale = settings_.locale;
    sv.hud = settings_.hud;
    sv.layout = settings_.layout;
    sv.deadzone = settings_.deadzone;
    sv.logs = settings_.logs;
    sv.codec_profile = settings_.codec_profile;
    sv.prefer_ipv6 = settings_.prefer_ipv6;
    sv.local_coop = settings_.local_coop;
    sv.resolution_label = settings_.resolution_label(modern_decoder, supports_1440p_);
    sv.fps_label = settings_.fps_label(modern_decoder);
    int bi = std::clamp(settings_.bitrate, 0, Settings::kBitrateCount - 1);
    sv.bitrate_label = Settings::kBitrates[bi] ? std::to_string(Settings::kBitrates[bi] / 1000) + " Mbit/s"
                                               : std::string(i18n::tr("Auto"));
    sv.audio_label = std::to_string(Settings::kAudio[std::clamp(settings_.audio, 0, Settings::kAudioCount - 1)]) + " ms";
    sv.locale_label = Settings::kLocales[std::clamp(settings_.locale, 0, Settings::kLocaleCount - 1)];
    sv.codec_label = Settings::kCodecLabels[std::clamp(settings_.codec_profile, 0, 2)];
    sv.layout_label = Settings::kLayouts[std::clamp(settings_.layout, 0, 3)];
    sv.deadzone_label = Settings::kDeadzones[std::clamp(settings_.deadzone, 0, 3)];
    sv.region = settings_.region;
    sv.region_bypass = settings_.region_bypass;

    auto &upv = st.update;
    upv.current_version = current_version_;
    upv.auto_check = true;
    upv.checking = update_check_running_.load() || update_dialog_ == screens::update_dialog::kChecking;
    upv.dialog = update_dialog_name(update_dialog_);
    upv.latest_version = update_latest_version_;
    upv.release_url = update_dialog_url_;
    upv.toast_count = toasts_.size();
    upv.toast_visible = toast_visible_locked() && !toasts_.empty();
    if (!toasts_.entries().empty()) upv.toast_text = toasts_.entries().back().text;

    auto &stv = st.stream;
    stv.active = stream_ != nullptr;
    stv.streaming_screen = screen_ == Screen::Streaming;
    stv.menu_open = menu_open_;
    stv.pip = session_overlay_ && stream_ != nullptr;
    stv.pip_live = pip_live_;
    stv.pip_paused = pip_paused_;
    stv.background = session_use_case_.background();
    stv.cloud = stream_kind_cloud_;
    stv.item = stream_desc_;
    stv.width = stream_width_.load();
    stv.height = stream_height_.load();
    stv.max_fps = settings_.effective_fps(platform_.capabilities().modern_decoder);
    if (stream_) {
        StreamStats stats = stream_adapter_.stats_snapshot();
        stv.region = stats.region;
        stv.video_frames = stats.video_frames;
        stv.video_bytes = stats.video_bytes;
        stv.keyframes = stats.keyframes;
        stv.audio_packets = stats.audio_packets;
        stv.video_queue_overflows = stats.video_queue_overflows;
        stv.video_queue_oversize = stats.video_queue_oversize;
        stv.audio_queue_drops = stats.audio_queue_drops;
        stv.resync_dropped_frames = stats.resync_dropped_frames;
        stv.resync_keyframe_requests = stats.resync_keyframe_requests;
        stv.resync_keyframe_request_attempts = stats.resync_keyframe_request_attempts;
        stv.decoded_frames = sink_.fed();
        stv.decode_errors = sink_.errors();
        stv.audio_dropped_samples = sink_.audio_dropped();
        stv.audio_feed_errors = sink_.audio_feed_errors();
        stv.bitrate_cap_kbps = stats.effective_cap_kbps;
        stv.codec = stats.video_codec;
        stv.rtp_packets = stats.recovery.packets;
        stv.rtp_lost = stats.recovery.lost;
        stv.rtp_recovered = stats.recovery.recovered;
        stv.rtp_nacks = stats.recovery.nacks;
        stv.rtp_plis = stats.recovery.plis;
    }

    auto &iv = st.input;
    iv.capabilities = {"up", "down", "left", "right", "confirm", "back", "exit", "menu", "page_up",
                       "page_down", "tab", "filter", "pointer_move", "pointer_click"};
    const auto pad_snapshot = active_input_snapshot();
    iv.physical_gamepad = pad_snapshot.pad_present;
    iv.pad_name = pad_snapshot.pad_name;
    iv.physical_pads = application::present_pad_count(pad_snapshot.pads_mask);
    iv.local_coop = settings_.local_coop != 0;
    if (stream_) {
        iv.transport = stream_modern_input_ ? "v2" : "legacy";
        iv.aggregation = stream_modern_input_ ? "shared_slot0" : "per_controller";
        iv.local_coop_requested = stream_local_coop_;
        iv.local_coop_effective = application::effective_local_coop(stream_modern_input_);
        iv.fallback_reason = application::input_coop_fallback_reason(stream_local_coop_, stream_modern_input_);
    } else {
        iv.local_coop_requested = settings_.local_coop != 0;
        iv.local_coop_effective = false;
    }
    iv.pointer_active = pointer_active_;
    iv.pointer_visible = cursor_shown_;
    iv.pointer_x = pointer_x_;
    iv.pointer_y = pointer_y_;
    iv.virtual_input = virtual_input_ != nullptr;
    iv.pending_virtual = virtual_input_ ? virtual_input_->pending() : 0;

    st.webos_release = platform_release_;
    st.modern_tv = platform_.capabilities().modern_decoder;
    st.cloudgame_capable = platform_.capabilities().exclusive_gamepad_hint;
    return st;
}

}  // namespace xs::tv::app_detail
