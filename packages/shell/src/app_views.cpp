#include "tv_app.hpp"

namespace xs::tv::app_detail {

bool App::has_display_name(const Game &t) {
    return !t.name.empty() && t.name != t.id && t.name != t.product_id;
}

std::string App::game_label(const Game &t) {
    return has_display_name(t) ? t.name : std::string(i18n::tr("Cloud game"));
}

std::string App::console_label(const Console &c) {
    return c.name.empty() || c.name == c.id ? std::string(i18n::tr("Xbox console")) : c.name;
}

std::string App::tile_label(const screens::TitleTile &t) {
    return t.name.empty() || t.name == t.game_id || t.name == t.product_id
               ? std::string(i18n::tr("Cloud game"))
               : t.name;
}

bool App::apply_meta_to_game(Game &g, const TitleMeta &m) {
    bool changed = false;
    if (!m.name.empty() && g.name != m.name) {
        g.name = m.name;
        changed = true;
    }
    if (!m.publisher.empty() && g.publisher != m.publisher) {
        g.publisher = m.publisher;
        changed = true;
    }
    if (!m.description.empty() && g.description != m.description) {
        g.description = m.description;
        changed = true;
    }
    if (!m.genre.empty() && g.genre != m.genre) {
        g.genre = m.genre;
        changed = true;
    }
    if (!m.age_rating.empty() && g.age_rating != m.age_rating) {
        g.age_rating = m.age_rating;
        changed = true;
    }
    if (m.supported_language_count > g.supported_language_count) {
        g.supported_language_count = m.supported_language_count;
        changed = true;
    }
    auto merge_flag = [&](bool &dst, bool src) {
        if (src && !dst) {
            dst = true;
            changed = true;
        }
    };
    merge_flag(g.capabilities.optimized_nextgen, m.capabilities.optimized_nextgen);
    merge_flag(g.capabilities.smart_delivery, m.capabilities.smart_delivery);
    merge_flag(g.capabilities.achievements, m.capabilities.achievements);
    merge_flag(g.capabilities.cloud_saves, m.capabilities.cloud_saves);
    merge_flag(g.capabilities.mouse_keyboard, m.capabilities.mouse_keyboard);
    merge_flag(g.capabilities.touch_controls, m.capabilities.touch_controls);
    return changed;
}

void App::apply_meta_to_tile(screens::TitleTile &tile, const TitleMeta &m) {
    if (!m.name.empty()) tile.name = m.name;
    if (!m.publisher.empty()) tile.publisher = m.publisher;
    if (!m.description.empty()) tile.description = m.description;
    if (!m.genre.empty()) tile.genre = m.genre;
    if (!m.age_rating.empty()) tile.age_rating = m.age_rating;
    if (m.supported_language_count > tile.supported_language_count)
        tile.supported_language_count = m.supported_language_count;
    tile.capabilities.optimized_nextgen =
        tile.capabilities.optimized_nextgen || m.capabilities.optimized_nextgen;
    tile.capabilities.smart_delivery =
        tile.capabilities.smart_delivery || m.capabilities.smart_delivery;
    tile.capabilities.achievements =
        tile.capabilities.achievements || m.capabilities.achievements;
    tile.capabilities.cloud_saves =
        tile.capabilities.cloud_saves || m.capabilities.cloud_saves;
    tile.capabilities.mouse_keyboard =
        tile.capabilities.mouse_keyboard || m.capabilities.mouse_keyboard;
    tile.capabilities.touch_controls =
        tile.capabilities.touch_controls || m.capabilities.touch_controls;
}

screens::TitleTile App::make_tile(const Game &t) const {
    screens::TitleTile tile;
    tile.game_id = t.id;
    tile.product_id = t.product_id;
    tile.name = has_display_name(t) ? t.name : std::string();
    tile.publisher = t.publisher;
    tile.description = t.description;
    tile.genre = t.genre;
    tile.age_rating = t.age_rating;
    tile.supported_language_count = t.supported_language_count;
    tile.last_played_epoch = t.last_played_epoch;
    tile.capabilities = t.capabilities;
    tile.badges = {t.entitlement.game_pass, t.entitlement.free_to_play, t.entitlement.owned,
                   t.entitlement.early_access, t.cloud_playable, t.entitlement.ea_play,
                   t.entitlement.ubisoft_plus};
    // Thumbnails are cheap per-card art; hero art is bound only by refresh_art_pointers_locked()
    // for active hero/featured contexts so Library tiles never retain hero textures.
    tile.art = art_texture(t.product_id, false);
    tile.hero_art = nullptr;
    tile.meta_loaded = t.meta_loaded;
    tile.favorite = favorites_.count(t.id) != 0;
    return tile;
}

const Game *App::find_game_by_id_locked(const std::string &id) const {
    for (const auto &t : all_titles_)
        if (t.id == id) return &t;
    return nullptr;
}

int App::first_row_in_group_locked(int g) const {
    for (int i = 0; i < static_cast<int>(settings_rows_.size()); i++)
        if (settings_rows_[static_cast<size_t>(i)].group == g) return i;
    return -1;
}

void App::sync_settings_selection_locked() {
    if (settings_rows_.empty()) {
        settings_category_ = 0;
        settings_focus_ = 0;
        return;
    }
    settings_category_ = std::clamp(settings_category_, 0, screens::kSettingCategories - 1);
    int first = first_row_in_group_locked(settings_category_);
    if (first < 0) {
        settings_focus_ = std::clamp(settings_focus_, 0, static_cast<int>(settings_rows_.size()) - 1);
        settings_category_ = std::clamp(settings_rows_[static_cast<size_t>(settings_focus_)].group, 0,
                                        screens::kSettingCategories - 1);
        first = first_row_in_group_locked(settings_category_);
    }
    if (settings_focus_ < 0 || settings_focus_ >= static_cast<int>(settings_rows_.size()) ||
        settings_rows_[static_cast<size_t>(settings_focus_)].group != settings_category_) {
        settings_focus_ = std::max(0, first);
    }
}

void App::refresh_shell_locked() {
    shell_.cloud_count = static_cast<int>(all_titles_.size());
    shell_.console_count = static_cast<int>(consoles_.size());
    shell_.has_last_played = !home_.titles.empty();
    shell_.last_played = home_.titles.empty() ? screens::TitleTile{} : home_.titles[0];
}

// With m_ held: enforce the Home/Consoles D-pad focus invariant after state transitions.
void App::normalize_shell_focus_locked() {
    application::ShellFocusState f;
    if (screen_ == Screen::Home) f.screen = application::ShellFocusScreen::Home;
    else if (screen_ == Screen::Library) f.screen = application::ShellFocusScreen::Library;
    else if (screen_ == Screen::Consoles) f.screen = application::ShellFocusScreen::Consoles;
    f.modal_open = shell_.overlay != screens::Overlay::None || shell_.confirm != screens::kConfirmNone;
    f.header_focused = shell_.header_focused;
    f.header_cursor = shell_.header_cursor;
    f.home_header_cursor = screens::shell_focus::kHome;
    f.consoles_header_cursor = screens::shell_focus::kConsoles;
    const ui::HomeLayoutDescriptor hl = ui::home_layout_for_mode(ui_.layout_mode());
    f.home_focus = home_.focus;
    f.home_saved_focus = home_.saved_jump_focus;
    f.home_jump_count = hl.jump_slot_count(static_cast<int>(home_.titles.size()));
    f.home_lower_count = hl.clamped_lower_count(
        static_cast<int>(home_.consoles.size()) + static_cast<int>(home_.featured.size()));
    f.home_lower_focus = home_.lower_focus;
    f.consoles_focus = consoles_view_.focus;
    f.consoles_saved_focus = consoles_view_.saved_focus;
    f.consoles_count = static_cast<int>(consoles_.size());
    const int resp_cols = ui::consoles_columns_for_mode(ui_.layout_mode());
    f.consoles_per_page = (resp_cols <= 2) ? (std::max(1, f.consoles_count) + 1) : screens::kConsolesPerPage;
    application::normalize_shell_focus(f);
    shell_.header_focused = f.header_focused;
    shell_.header_cursor = f.header_cursor;
    home_.focus = f.home_focus;
    home_.saved_jump_focus = f.home_saved_focus;
    home_.lower_focus = f.home_lower_focus;
    consoles_view_.focus = f.consoles_focus;
    consoles_view_.saved_focus = f.consoles_saved_focus;
}

// With m_ held: rebuild Home recent/featured tiles from playable cloud titles.
void App::rebuild_home_tiles_locked() {
    recent_titles_.clear();
    for (const auto &t : all_titles_)
        if (t.recent && t.cloud_playable) recent_titles_.push_back(t);
    std::sort(recent_titles_.begin(), recent_titles_.end(),
              [](const Game &a, const Game &b) { return a.recent_rank < b.recent_rank; });
    home_.titles.clear();
    for (const auto &t : recent_titles_) home_.titles.push_back(make_tile(t));
    home_.featured.clear();
    constexpr size_t kMaxHomeFeatured = 6;
    const auto featured = application::select_home_featured(all_titles_, favorites_, kMaxHomeFeatured);
    for (const auto &t : featured) home_.featured.push_back(make_tile(t));
    const ui::HomeLayoutDescriptor hl = ui::home_layout_for_mode(ui_.layout_mode());
    const int lower_n = hl.clamped_lower_count(
        static_cast<int>(home_.consoles.size()) + static_cast<int>(home_.featured.size()));
    const int jump_slots = hl.jump_slot_count(static_cast<int>(home_.titles.size()));
    if (home_.lower_focus < 0) home_.lower_focus = 0;
    if (lower_n > 0 && home_.lower_focus >= lower_n) home_.lower_focus = lower_n - 1;
    if (home_.focus >= 1) {
        if (jump_slots == 0) {
            home_.focus = lower_n > 0 ? -4 : -2;
            home_.saved_jump_focus = 1;
        } else {
            home_.focus = std::clamp(home_.focus, 1, jump_slots);
        }
    }
    if (home_.focus == -4 && lower_n == 0)
        home_.focus = jump_slots == 0 ? -2 : 1;
    if (jump_slots > 0)
        home_.saved_jump_focus = std::clamp(home_.saved_jump_focus, 1, jump_slots);
    refresh_shell_locked();
    normalize_shell_focus_locked();
}

// With m_ held: single-source grouped/flat Library grid layout matching draw & hit-testing.
application::LibraryGridLayout App::library_grid_layout_locked() const {
    const int64_t now =
        library_.now_epoch > 0 ? library_.now_epoch : static_cast<int64_t>(clock_.unix_seconds());
    return screens::library_grid_layout(library_, ui_.height(), now, ui_.width(), ui_.safe_insets(),
                                        ui_.layout_mode());
}

// With m_ held: rebuild Library results from AND-combined filters and the inline query.
void App::apply_filter_locked() {
    std::string focused_id;
    if (library_.focus >= 1 && library_.focus <= static_cast<int>(library_titles_.size()))
        focused_id = library_titles_[static_cast<size_t>(library_.focus - 1)].id;
    library_.filters &= (catalog_filter::kRecent | catalog_filter::kGamePass |
                         catalog_filter::kCloudPlayable | catalog_filter::kFreeToPlay |
                         catalog_filter::kOwned | catalog_filter::kFavorites |
                         catalog_filter::kTouchControls | catalog_filter::kMouseKeyboard);
    library_.available_genres = application::collect_catalog_genres(all_titles_);
    library_.selected_genre =
        application::sanitize_genre_selection(library_.selected_genre, library_.available_genres);
    const auto counts = application::filter_facet_counts(all_titles_, library_.query, favorites_);
    library_.facet_counts[0] = counts.recent;
    library_.facet_counts[1] = counts.all;
    library_.facet_counts[2] = counts.game_pass;
    library_.facet_counts[3] = counts.cloud_playable;
    library_.facet_counts[4] = counts.free_to_play;
    library_.facet_counts[5] = counts.owned;
    library_.facet_counts[6] = counts.favorites;
    library_.touch_count = counts.touch_controls;
    library_.mouse_keyboard_count = counts.mouse_keyboard;
    library_titles_.clear();
    library_.titles.clear();
    CatalogQuery query;
    query.text = library_.query;
    query.filters = library_.filters;
    query.sort = library_.sort;
    query.genre = library_.selected_genre;
    library_titles_ = application::filter_games(all_titles_, query, favorites_);
    library_.titles.reserve(library_titles_.size());
    for (const auto &t : library_titles_) library_.titles.push_back(make_tile(t));
    const int n = static_cast<int>(library_titles_.size());
    if (library_.saved_focus <= 0) library_.saved_focus = 1;
    if (n > 0) library_.saved_focus = std::clamp(library_.saved_focus, 1, n);
    else library_.saved_focus = 1;
    if (library_.focus >= 1) {
        if (n == 0) {
            library_.focus = screens::kLibraryFocusFilters;
        } else {
            library_.focus = std::min(library_.focus, n);
            for (int i = 0; i < n; i++)
                if (library_titles_[static_cast<size_t>(i)].id == focused_id) {
                    library_.focus = i + 1;
                    break;
                }
            library_.saved_focus = library_.focus;
        }
    }
    library_.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
    if (n == 0 || library_.focus < 1 || library_.keyboard_open) {
        library_.scroll_row = 0;
        library_.scroll_px = 0;
        library_.touch_scroll_active = false;
    } else {
        const auto layout = library_grid_layout_locked();
        if (ui_.layout_mode() == ui::LayoutMode::Tv) {
            library_.scroll_row = layout.scroll_row_for_focus(library_.scroll_row, library_.focus - 1);
            library_.scroll_px = 0;
            library_.touch_scroll_active = false;
        } else {
            library_.scroll_px = layout.scroll_px_for_focus(library_.scroll_px, library_.focus - 1);
            library_.scroll_row = layout.first_visible_row_px(library_.scroll_px);
            library_.touch_scroll_active = false;
        }
    }
}

// With m_ held: stores the full catalog and rebuilds Home and Library views.
void App::set_titles(const std::vector<Game> &titles) {
    all_titles_ = titles;
    // Warm metadata cache entries are never re-fetched, so apply their names before first paint.
    for (auto &t : all_titles_) {
        if (t.product_id.empty()) continue;
        TitleMeta cached = art_.meta(t.product_id);
        if (cached.product_id.empty()) continue;
        apply_meta_to_game(t, cached);
        if (!cached.name.empty()) t.meta_loaded = true;
    }
    rebuild_home_tiles_locked();
    apply_filter_locked();
    refresh_art_pointers_locked();
}

// With m_ held.
void App::set_consoles(const std::vector<Console> &consoles) {
    consoles_ = consoles;
    home_.consoles.clear();
    consoles_view_.consoles.clear();
    for (const auto &c : consoles) {
        screens::ConsoleTile tile{c.name, c.type, c.status};
        home_.consoles.push_back(tile);
        consoles_view_.consoles.push_back(tile);
    }
    const int n = static_cast<int>(consoles_.size());
    if (n == 0) {
        consoles_view_.focus = 0;
        consoles_view_.saved_focus = 0;
        consoles_view_.scroll_row = 0;
    } else if (consoles_view_.focus == application::kConsolesFocusRefresh &&
               application::consoles_page_window(n, application::kConsolesFocusRefresh, n - 1,
                                                 screens::kConsolesPerPage)
                   .connect_card_visible) {
        consoles_view_.saved_focus = n - 1;
    } else {
        consoles_view_.focus = std::clamp(consoles_view_.focus, 0, n - 1);
        consoles_view_.saved_focus = std::clamp(consoles_view_.saved_focus, 0, n - 1);
    }
    const int resp_cols = ui::consoles_columns_for_mode(ui_.layout_mode());
    if (n > 0 && resp_cols <= 2) {
        const auto cm = screens::consoles_scroll_metrics(ui_, n);
        if (consoles_view_.touch_scroll_active) {
            consoles_view_.scroll_px =
                ui::clamp_scroll_px(consoles_view_.scroll_px, cm.max_scroll_px, ui_.layout_mode());
            consoles_view_.scroll_row = cm.pitch > 0 ? (consoles_view_.scroll_px / cm.pitch) : 0;
        } else {
            const int focus_item = (consoles_view_.focus == application::kConsolesFocusRefresh)
                                       ? n
                                       : std::clamp(consoles_view_.focus, 0, n - 1);
            consoles_view_.scroll_row = ui::responsive_scroll_row_for_focus(
                consoles_view_.scroll_row, focus_item, n + 1, resp_cols,
                screens::consoles_responsive_visible_rows(ui_));
            consoles_view_.scroll_px = ui::clamp_scroll_px(
                consoles_view_.scroll_row * cm.pitch, cm.max_scroll_px, ui_.layout_mode());
        }
    } else {
        consoles_view_.scroll_row = 0;
        consoles_view_.scroll_px = 0;
        consoles_view_.touch_scroll_active = false;
    }
    const ui::HomeLayoutDescriptor hl = ui::home_layout_for_mode(ui_.layout_mode());
    const int lower_n = hl.clamped_lower_count(n + static_cast<int>(home_.featured.size()));
    if (home_.lower_focus >= lower_n) home_.lower_focus = std::max(0, lower_n - 1);
    if (home_.focus == -4 && lower_n == 0) {
        const int jump_slots = hl.jump_slot_count(static_cast<int>(home_.titles.size()));
        home_.focus = jump_slots == 0 ? -2 : std::clamp(home_.saved_jump_focus, 1, jump_slots);
    }
    shell_.console_count = n;
    refresh_art_pointers_locked();
    normalize_shell_focus_locked();
}

void App::open_guide_overlay_locked() {
    shell_.overlay = screens::Overlay::Guide;
    shell_.guide_tab = screens::guide_tab::kPrimary;
    shell_.social.scroll = 0;
    shell_.social.tab_bar_focused = false;
    guide_dock_focus_ = 0;
    shell_.overlay_focus = shell_.has_last_played ? screens::guide_focus::kLastPlayed
                                                 : screens::guide_focus::kHome;
    shell_.header_focused = false;
    maybe_fetch_own_presence_locked();
}

void App::open_profile_overlay_locked() {
    sync_shell_accounts_locked();
    shell_.overlay = screens::Overlay::Profile;
    shell_.profile_account_scroll = 0;
    shell_.overlay_focus = 0;
    shell_.header_focused = false;
    maybe_fetch_own_presence_locked();
}

void App::sync_shell_accounts_locked() {
    shell_.other_accounts.clear();
    const auto others = application::other_accounts_sorted(roster_);
    shell_.other_accounts.reserve(others.size());
    for (const auto &acct : others) {
        shell_.other_accounts.push_back({acct.id, acct.gamertag, acct.display_name});
    }
    shell_.can_add_account = roster_.accounts.size() < kMaxSavedAccounts;
    const auto win = application::profile_switch_account_window(
        shell_.overlay_focus, shell_.profile_account_scroll,
        static_cast<int>(shell_.other_accounts.size()));
    shell_.profile_account_scroll = win.start;
}

void App::open_home_locked() {
    screen_ = Screen::Home;
    library_.keyboard_open = false;
    shell_.overlay = screens::Overlay::None;
    shell_.confirm = screens::kConfirmNone;
    shell_.header_focused = false;
    shell_.header_cursor = screens::shell_focus::kHome;
    normalize_shell_focus_locked();
}

void App::open_library_locked(bool search_ready) {
    screen_ = Screen::Library;
    library_.search_mode = search_ready;
    shell_.overlay = screens::Overlay::None;
    shell_.confirm = screens::kConfirmNone;
    shell_.header_focused = false;
    shell_.header_cursor = search_ready ? screens::shell_focus::kSearch : screens::shell_focus::kLibrary;
    const int n = static_cast<int>(library_titles_.size());
    library_.now_epoch = static_cast<int64_t>(clock_.unix_seconds());
    if (search_ready) {
        library_.focus = screens::kLibraryFocusSearch;
        library_.keyboard_open = true;
        library_.key_focus = std::clamp(library_.key_focus, 0, 39);
        library_.scroll_row = 0;
        library_.scroll_px = 0;
        library_.touch_scroll_active = false;
    } else {
        library_.keyboard_open = false;
        library_.focus = n > 0 ? std::clamp(std::max(1, library_.saved_focus), 1, n)
                               : screens::kLibraryFocusFilters;
        if (n > 0) {
            const auto layout = library_grid_layout_locked();
            if (ui_.layout_mode() == ui::LayoutMode::Tv) {
                library_.scroll_row = layout.scroll_row_for_focus(library_.scroll_row, library_.focus - 1);
                library_.scroll_px = 0;
                library_.touch_scroll_active = false;
            } else if (library_.touch_scroll_active) {
                library_.scroll_px =
                    ui::clamp_scroll_px(library_.scroll_px, layout.max_scroll_px(), ui_.layout_mode());
                library_.scroll_row = layout.first_visible_row_px(library_.scroll_px);
            } else {
                library_.scroll_px = layout.scroll_px_for_focus(library_.scroll_px, library_.focus - 1);
                library_.scroll_row = layout.first_visible_row_px(library_.scroll_px);
            }
        } else {
            library_.scroll_row = 0;
            library_.scroll_px = 0;
            library_.touch_scroll_active = false;
        }
    }
}

void App::open_library_search_locked() { open_library_locked(true); }

void App::open_consoles_locked() {
    screen_ = Screen::Consoles;
    library_.keyboard_open = false;
    shell_.overlay = screens::Overlay::None;
    shell_.confirm = screens::kConfirmNone;
    shell_.header_focused = false;
    shell_.header_cursor = screens::shell_focus::kConsoles;
    const int n = static_cast<int>(consoles_.size());
    consoles_view_.focus = n > 0 ? std::clamp(consoles_view_.saved_focus, 0, n - 1) : 0;
    const int resp_cols = ui::consoles_columns_for_mode(ui_.layout_mode());
    if (n > 0 && resp_cols <= 2) {
        const auto cm = screens::consoles_scroll_metrics(ui_, n);
        if (consoles_view_.touch_scroll_active) {
            consoles_view_.scroll_px =
                ui::clamp_scroll_px(consoles_view_.scroll_px, cm.max_scroll_px, ui_.layout_mode());
            consoles_view_.scroll_row = cm.pitch > 0 ? (consoles_view_.scroll_px / cm.pitch) : 0;
        } else {
            consoles_view_.scroll_row = ui::responsive_scroll_row_for_focus(
                consoles_view_.scroll_row, consoles_view_.focus, n + 1, resp_cols,
                screens::consoles_responsive_visible_rows(ui_));
            consoles_view_.scroll_px = ui::clamp_scroll_px(
                consoles_view_.scroll_row * cm.pitch, cm.max_scroll_px, ui_.layout_mode());
        }
    } else {
        consoles_view_.scroll_row = 0;
        consoles_view_.scroll_px = 0;
        consoles_view_.touch_scroll_active = false;
    }
    normalize_shell_focus_locked();
}

void App::open_settings_locked() {
    if (screen_ != Screen::Settings) {
        settings_return_screen_ = (screen_ == Screen::Library || screen_ == Screen::Consoles) ? screen_
                                                                                           : Screen::Home;
    }
    close_update_dialog_locked();
    close_rollback_dialog_locked();
    close_diagnostics_dialog_locked();
    sync_display_mode_from_window_locked();
    refresh_settings_rows();
    screen_ = Screen::Settings;
    library_.keyboard_open = false;
    settings_focus_ = 0;
    settings_category_ = settings_rows_.empty() ? 0 : settings_rows_[0].group;
    settings_category_focus_ = false;
    settings_editing_ = false;
    settings_scroll_px_ = 0;
    settings_touch_scroll_active_ = false;
    settings_confirm_action_ = 0;
    settings_dialog_focus_ = 1;
    shell_.header_focused = false;
    shell_.overlay = screens::Overlay::None;
    shell_.confirm = screens::kConfirmNone;
    sync_settings_selection_locked();
}

void App::close_settings_locked() {
    screen_ = (settings_return_screen_ == Screen::Library || settings_return_screen_ == Screen::Consoles)
                  ? settings_return_screen_
                  : Screen::Home;
    settings_confirm_action_ = 0;
    settings_dialog_focus_ = 1;
    settings_editing_ = false;
    settings_scroll_px_ = 0;
    settings_touch_scroll_active_ = false;
    close_update_dialog_locked();
    close_rollback_dialog_locked();
    close_diagnostics_dialog_locked();
    shell_.confirm = screens::kConfirmNone;
    shell_.overlay = screens::Overlay::None;
    shell_.header_focused = false;
    shell_.header_cursor = screen_ == Screen::Library   ? screens::shell_focus::kLibrary
                             : screen_ == Screen::Consoles ? screens::shell_focus::kConsoles
                                                           : screens::shell_focus::kHome;
    normalize_shell_focus_locked();
}

void App::load_favorites_locked() {
    storage::FavoritesStore store(account_storage_);
    favorite_order_ = store.load();
    favorites_.clear();
    favorites_.insert(favorite_order_.begin(), favorite_order_.end());
    favorites_version_++;
}

bool App::toggle_favorite_locked(const GameId &id) {
    if (id.empty()) return false;
    const bool added = storage::toggle_favorite_id(favorite_order_, id);
    favorites_.clear();
    favorites_.insert(favorite_order_.begin(), favorite_order_.end());
    favorites_version_++;
    storage::FavoritesStore store(account_storage_);
    store.save(favorite_order_);
    if (detail_game_.id == id) detail_.tile.favorite = added;
    rebuild_home_tiles_locked();
    apply_filter_locked();
    art_hash_valid_ = false;
    request_visible_art_locked(true);
    toasts_.push("favorite", i18n::tr(added ? "Added to Favorites" : "Removed from Favorites"),
                 clock_.monotonic_ms(), 3000);
    mark_ui_dirty();
    LOGI("favorites", "%s %s (%zu total)", added ? "Pinned" : "Unpinned", id.c_str(), favorites_.size());
    return added;
}

void App::cycle_library_sort_locked() {
    library_.search_mode = false;
    library_.sort = next_library_sort(library_.sort);
    library_.filter_cursor = application::library_filter_nav::kSort;
    library_.saved_focus = 1;
    library_.scroll_row = 0;
    library_.scroll_px = 0;
    library_.touch_scroll_active = false;
    settings_.library_sort = static_cast<int>(library_.sort);
    settings_.save(storage_);
    apply_filter_locked();
    art_hash_valid_ = false;
    request_visible_art_locked(true);
    LOGI("library", "Library sort -> %d (%zu titles)", static_cast<int>(library_.sort),
         library_titles_.size());
}

void App::cycle_library_genre_locked() {
    library_.search_mode = false;
    library_.available_genres = application::collect_catalog_genres(all_titles_);
    library_.selected_genre =
        application::next_catalog_genre(library_.selected_genre, library_.available_genres);
    library_.filter_cursor = application::library_filter_nav::kGenre;
    library_.saved_focus = 1;
    library_.scroll_row = 0;
    library_.scroll_px = 0;
    library_.touch_scroll_active = false;
    apply_filter_locked();
    art_hash_valid_ = false;
    request_visible_art_locked(true);
    LOGI("library", "Library genre -> %s (%zu titles)",
         library_.selected_genre.empty() ? "all" : library_.selected_genre.c_str(),
         library_titles_.size());
}

void App::toggle_library_facet_locked(int facet) {
    if (facet == application::library_filter_nav::kSort) {
        cycle_library_sort_locked();
        return;
    }
    if (facet == application::library_filter_nav::kGenre) {
        cycle_library_genre_locked();
        return;
    }
    if (facet < 0 || facet >= application::library_filter_nav::kCount) facet = 1;
    library_.search_mode = false;
    if (facet == 0) {
        // Top-level tabs (Recently played, My games, Owned) are mutually exclusive.
        library_.filters = (library_.filters & ~catalog_filter::kOwned) | catalog_filter::kRecent;
        library_.scroll_row = 0;
        library_.scroll_px = 0;
        library_.touch_scroll_active = false;
        library_.saved_focus = 1;
    } else if (facet == 1) {
        library_.filters = catalog_filter::kAll;
        library_.selected_genre.clear();
        library_.scroll_row = 0;
        library_.scroll_px = 0;
        library_.touch_scroll_active = false;
        library_.saved_focus = 1;
    } else if (facet == 5) {
        library_.filters = (library_.filters & ~catalog_filter::kRecent) | catalog_filter::kOwned;
        library_.scroll_row = 0;
        library_.scroll_px = 0;
        library_.touch_scroll_active = false;
        library_.saved_focus = 1;
    } else {
        library_.filters ^= library_facet_bit(facet);
        library_.saved_focus = 1;
        library_.scroll_row = 0;
        library_.scroll_px = 0;
        library_.touch_scroll_active = false;
    }
    library_.filter_cursor = facet;
    apply_filter_locked();
    LOGI("main", "Library filters 0x%x: %zu titles", static_cast<unsigned>(library_.filters),
         library_titles_.size());
}

void App::clear_library_query_locked() {
    library_.query.clear();
    library_.saved_focus = 1;
    library_.focus = screens::kLibraryFocusSearch;
    library_.scroll_row = 0;
    library_.scroll_px = 0;
    library_.touch_scroll_active = false;
    apply_filter_locked();
}

}  // namespace xs::tv::app_detail
