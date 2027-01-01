#include "tv_app.hpp"

#include "art_visibility.hpp"

namespace xs::tv::app_detail {

void App::art_decode_loop() {
    ThreadDoneGuard done{art_decode_thread_done_};
    for (;;) {
        ImageResult job;
        {
            std::unique_lock<std::mutex> lock(art_decode_mutex_);
            art_decode_cv_.wait(lock, [this] {
                return art_decode_stop_ ||
                       (art::art_decode_allowed(background_allowed_.load(std::memory_order_acquire), false) &&
                        !art_decode_in_.empty());
            });
            if (art_decode_stop_) break;
            if (!art::art_decode_allowed(background_allowed_.load(std::memory_order_acquire), false)) continue;
            job = std::move(art_decode_in_.front());
            art_decode_in_.pop_front();
        }
        if (!job.ok || job.bytes.empty()) {
            art_.release_image(job.key);
            continue;
        }
        ui::DecodedImage im = ui::decode_image(job.bytes);
        if (im.rgba.empty()) {
            art_.release_image(job.key);
            continue;
        }
        bool dropped = false;
        {
            std::lock_guard<std::mutex> lock(art_decode_mutex_);
            if (!art::art_decode_allowed(background_allowed_.load(std::memory_order_acquire), art_decode_stop_)) {
                dropped = true;
            } else {
                // Main thread uploads one texture per frame; bound the decoded backlog on legacy TVs.
                if (art_decode_out_.size() >= 12) {
                    art_.release_image(art_decode_out_.front().key);
                    art_decode_out_.pop_front();
                    art_req_dirty_ = true;
                }
                art_decode_out_.push_back({job.key, im.width, im.height, std::move(im.rgba)});
            }
        }
        if (dropped) {
            art_.release_image(job.key);
            continue;
        }
        wake_ui();
    }
}

bool App::stop_art_decoder() {
    {
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        art_decode_stop_ = true;
    }
    art_decode_cv_.notify_all();
    if (join_or_detach_thread(art_decode_thread_, nonblocking_wait_,
                              art_decode_thread_done_.load(std::memory_order_acquire))) {
        return true;
    }
    std::lock_guard<std::mutex> lock(art_decode_mutex_);
    for (const auto &job : art_decode_in_) art_.release_image(job.key);
    for (const auto &dec : art_decode_out_) art_.release_image(dec.key);
    art_decode_in_.clear();
    art_decode_out_.clear();
    return false;
}

SDL_Texture *App::art_texture(const std::string &product_id, bool hero) const {
    if (product_id.empty()) return nullptr;
    auto it = art_tex_.find(product_id + (hero ? "|h" : "|t"));
    return it == art_tex_.end() ? nullptr : it->second;
}

std::string App::home_hero_product_id_locked() const {
    const auto target = art::home_hero_target(
        home_.focus, home_.saved_jump_focus, static_cast<int>(home_.titles.size()),
        static_cast<int>(home_.consoles.size()), static_cast<int>(home_.featured.size()),
        home_.lower_focus);
    if (target.from_featured) return home_.featured[static_cast<size_t>(target.index)].product_id;
    if (target.index >= 0) return home_.titles[static_cast<size_t>(target.index)].product_id;
    return "";
}

std::vector<App::ArtNeed> App::collect_art_needs_locked() const {
    std::vector<ArtNeed> needs;
    const size_t max_textures = static_cast<size_t>(ui::tok::kMaxActiveArtworkTextures);
    auto has = [&](const std::string &pid, bool hero) {
        for (const auto &n : needs)
            if (n.product_id == pid && n.hero == hero) return true;
        return false;
    };
    auto add = [&](const std::string &pid, bool hero) {
        if (pid.empty() || needs.size() >= max_textures || has(pid, hero)) return;
        needs.push_back({pid, hero});
    };
    const bool want_home = screen_ == Screen::Home;
    // The Guide card is the only shell surface that draws last-played artwork.
    if (shell_.overlay == screens::Overlay::Guide && shell_.has_last_played)
        add(shell_.last_played.product_id, false);
    if (want_home) add(home_hero_product_id_locked(), true);
    const ui::HomeLayoutDescriptor hl = ui::home_layout_for_mode(ui_.layout_mode());
    if (want_home && !home_.titles.empty()) {
        const int limit = hl.jump_collage_limit(static_cast<int>(home_.titles.size()));
        for (int i = 0; i < limit; i++)
            add(home_.titles[static_cast<size_t>(i)].product_id, false);
    }
    art::HomeFeaturedRange lower_vis{};
    if (want_home && !home_.featured.empty()) {
        const int cn = static_cast<int>(home_.consoles.size());
        const int fn = static_cast<int>(home_.featured.size());
        if (hl.responsive) {
            const int vis_lower = hl.clamped_lower_count(cn + fn);
            if (vis_lower > cn) lower_vis = {0, std::min(fn, vis_lower - cn)};
        } else {
            const ui::HomeTvHorizontalMetrics hm =
                ui::compute_home_tv_horizontal_metrics(ui_.width(), ui_.safe_insets());
            lower_vis = art::home_visible_featured_range(
                home_.focus, home_.lower_focus, cn, fn, ui_.width(), hm.margin_x,
                hm.lower_w, ui::tok::kLowerGap);
        }
        for (int i = lower_vis.start; i < lower_vis.end; i++)
            add(home_.featured[static_cast<size_t>(i)].product_id, true);
        for (int i = lower_vis.start; i < lower_vis.end; i++)
            add(home_.featured[static_cast<size_t>(i)].product_id, false);
    }
    if (screen_ == Screen::GameDetail && !detail_.tile.product_id.empty()) {
        add(detail_.tile.product_id, true);
        add(detail_.tile.product_id, false);
    }
    if (screen_ == Screen::Busy && !busy_meta_.hero_product_id.empty()) {
        add(busy_meta_.hero_product_id, true);
        add(busy_meta_.hero_product_id, false);
    }
    if (screen_ == Screen::Library && !library_.titles.empty()) {
        const int n = static_cast<int>(library_.titles.size());
        const auto layout = library_grid_layout_locked();
        const int focus_idx = (library_.focus >= 1 && library_.focus <= n) ? library_.focus - 1 : -1;
        const int saved = std::clamp(std::max(1, library_.saved_focus) - 1, 0, n - 1);
        const bool portable = ui::supports_touch_drag_scroll(ui_.layout_mode()) && !library_.keyboard_open;
        const auto vis =
            portable ? layout.visible_index_range_px(layout.effective_portable_scroll_px(
                           false, library_.touch_scroll_active, library_.scroll_px, library_.scroll_row,
                           library_.focus, library_.saved_focus))
                     : layout.visible_index_range(library_.keyboard_open
                                                      ? 0
                                                      : layout.scroll_row_for_focus(
                                                            library_.scroll_row,
                                                            focus_idx >= 0 ? focus_idx : saved));
        for (int i = vis.start; i < vis.end; i++)
            add(library_.titles[static_cast<size_t>(i)].product_id, false);
    }
    auto add_lookahead = [&](const std::string &pid, bool hero) {
        if (needs.size() >= max_textures) return;
        add(pid, hero);
    };
    // Home lower shelf: prefetch the next featured card when scrolling across consoles + featured.
    if (want_home && home_.focus == -4 && !home_.featured.empty() &&
        lower_vis.end < static_cast<int>(home_.featured.size())) {
        const std::string &pid = home_.featured[static_cast<size_t>(lower_vis.end)].product_id;
        add_lookahead(pid, true);
        add_lookahead(pid, false);
    }
    // Library vertical grid: next-row thumbnails for grouped or flat layout.
    if (screen_ == Screen::Library && !library_.keyboard_open && !library_.titles.empty()) {
        const int n = static_cast<int>(library_.titles.size());
        const auto layout = library_grid_layout_locked();
        const int focus_idx = (library_.focus >= 1 && library_.focus <= n) ? library_.focus - 1 : -1;
        const int saved = std::clamp(std::max(1, library_.saved_focus) - 1, 0, n - 1);
        const bool portable = ui::supports_touch_drag_scroll(ui_.layout_mode());
        const auto next =
            portable ? layout.next_row_index_range_px(layout.effective_portable_scroll_px(
                           false, library_.touch_scroll_active, library_.scroll_px, library_.scroll_row,
                           library_.focus, library_.saved_focus))
                     : layout.next_row_index_range(
                           layout.scroll_row_for_focus(library_.scroll_row, focus_idx >= 0 ? focus_idx : saved));
        for (int i = next.start; i < next.end; i++)
            add_lookahead(library_.titles[static_cast<size_t>(i)].product_id, false);
    }
    return needs;
}

std::set<std::string> App::visible_art_keys_locked() const {
    std::set<std::string> keep;
    for (const auto &need : collect_art_needs_locked())
        keep.insert(need.product_id + (need.hero ? "|h" : "|t"));
    return keep;
}

void App::refresh_art_pointers_locked() {
    const bool want_home = screen_ == Screen::Home;
    if (want_home) {
        const int n = static_cast<int>(home_.titles.size());
        const int cn = static_cast<int>(home_.consoles.size());
        const int fn = static_cast<int>(home_.featured.size());
        const ui::HomeLayoutDescriptor hl = ui::home_layout_for_mode(ui_.layout_mode());
        const int tile_limit = hl.jump_collage_limit(n);
        const auto hero = art::home_hero_target(home_.focus, home_.saved_jump_focus, n, cn, fn,
                                                home_.lower_focus);
        for (int i = 0; i < n; i++) {
            auto &t = home_.titles[static_cast<size_t>(i)];
            t.art = i < tile_limit ? art_texture(t.product_id, false) : nullptr;
            t.hero_art = nullptr;
        }
        if (!hero.from_featured && hero.index >= 0 && hero.index < n) {
            auto &ht = home_.titles[static_cast<size_t>(hero.index)];
            ht.hero_art = art_texture(ht.product_id, true);
        }
        art::HomeFeaturedRange lower_vis{};
        if (hl.responsive) {
            const int vis_lower = hl.clamped_lower_count(cn + fn);
            if (vis_lower > cn) lower_vis = {0, std::min(fn, vis_lower - cn)};
        } else {
            const ui::HomeTvHorizontalMetrics hm =
                ui::compute_home_tv_horizontal_metrics(ui_.width(), ui_.safe_insets());
            lower_vis = art::home_visible_featured_range(
                home_.focus, home_.lower_focus, cn, fn, ui_.width(), hm.margin_x,
                hm.lower_w, ui::tok::kLowerGap);
        }
        for (int i = 0; i < fn; i++) {
            auto &tile = home_.featured[static_cast<size_t>(i)];
            const bool want_tile = (i >= lower_vis.start && i < lower_vis.end) ||
                                   (hero.from_featured && hero.index == i);
            tile.art = want_tile ? art_texture(tile.product_id, false) : nullptr;
            tile.hero_art = want_tile ? art_texture(tile.product_id, true) : nullptr;
        }
    }
    if (screen_ == Screen::Library && !library_.titles.empty()) {
        const int n = static_cast<int>(library_.titles.size());
        const auto layout = library_grid_layout_locked();
        const int focus_idx = (library_.focus >= 1 && library_.focus <= n) ? library_.focus - 1 : -1;
        const int saved = std::clamp(std::max(1, library_.saved_focus) - 1, 0, n - 1);
        const bool portable = ui::supports_touch_drag_scroll(ui_.layout_mode()) && !library_.keyboard_open;
        application::LibraryIndexRange vis{};
        application::LibraryIndexRange next{};
        if (portable) {
            const int eff_px = layout.effective_portable_scroll_px(
                false, library_.touch_scroll_active, library_.scroll_px, library_.scroll_row,
                library_.focus, library_.saved_focus);
            vis = layout.visible_index_range_px(eff_px);
            next = layout.next_row_index_range_px(eff_px);
        } else {
            const int scroll_row =
                library_.keyboard_open ? 0
                                       : layout.scroll_row_for_focus(library_.scroll_row,
                                                                     focus_idx >= 0 ? focus_idx : saved);
            vis = layout.visible_index_range(scroll_row);
            if (!library_.keyboard_open) next = layout.next_row_index_range(scroll_row);
        }
        art::bind_library_art_pointers(
            library_.titles, vis.start, vis.end, next.start, next.end,
            [&](const std::string &pid) { return art_texture(pid, false); });
    }
    if (screen_ == Screen::GameDetail && !detail_.tile.product_id.empty()) {
        detail_.tile.art = art_texture(detail_.tile.product_id, false);
        detail_.tile.hero_art = art_texture(detail_.tile.product_id, true);
    }
    refresh_shell_locked();
    shell_.last_played.art =
        shell_.last_played.product_id.empty() ? nullptr : art_texture(shell_.last_played.product_id, false);
    art_hash_valid_ = false;
}

void App::evict_art_locked() {
    const size_t max_textures = static_cast<size_t>(ui::tok::kMaxActiveArtworkTextures);
    if (art_tex_.size() <= max_textures) return;
    auto keep = visible_art_keys_locked();
    while (art_tex_.size() > max_textures) {
        bool removed = false;
        for (auto it = art_order_.rbegin(); it != art_order_.rend(); ++it) {
            if (keep.count(*it)) continue;
            std::string key = *it;
            art_order_.remove(key);
            auto tx = art_tex_.find(key);
            if (tx != art_tex_.end()) {
                SDL_Texture *victim = tx->second;
                if (prev_hero_tex_ == victim) {
                    prev_hero_tex_ = nullptr;
                    home_.prev_hero_art = nullptr;
                    home_.hero_blend = 1.0f;
                    if (cur_hero_tex_ == nullptr) {
                        motion_.clear_hero_fade();
                    } else {
                        motion_.prev_hero_key = 0;
                        motion_.hero_fade.snap(1.0f);
                    }
                }
                if (cur_hero_tex_ == victim) {
                    cur_hero_tex_ = nullptr;
                    home_.prev_hero_art = nullptr;
                    home_.hero_blend = 1.0f;
                    motion_.clear_hero_fade();
                }
                motion_.art_fades.erase(reinterpret_cast<uintptr_t>(victim));
                SDL_DestroyTexture(victim);
                art_tex_.erase(tx);
            }
            art_.release_image(key);
            removed = true;
            break;
        }
        if (!removed) break;
    }
    refresh_art_pointers_locked();
}

void App::request_visible_art_locked(bool force) {
    if (!background_allowed_.load(std::memory_order_acquire)) return;
    if (screen_ == Screen::Library && (art_visible_hash_ & art::kLibraryDirtyFlag)) {
        apply_filter_locked();
        art_visible_hash_ &= ~art::kLibraryDirtyFlag;
        art_hash_valid_ = false;
    }
    art::ViewState state;
    state.screen = static_cast<int>(screen_);
    state.home_focus = home_.focus;
    state.home_saved_jump_focus = home_.saved_jump_focus;
    state.home_lower_focus = home_.lower_focus;
    state.home_title_count = static_cast<int>(home_.titles.size());
    state.home_featured_count = static_cast<int>(home_.featured.size());
    state.home_console_count = static_cast<int>(home_.consoles.size());
    state.library_focus = library_.focus;
    state.library_saved_focus = library_.saved_focus;
    state.library_scroll_row = library_.scroll_row;
    state.library_scroll_px =
        (screen_ == Screen::Library && ui::supports_touch_drag_scroll(ui_.layout_mode()) &&
         !library_.titles.empty())
            ? library_grid_layout_locked().effective_portable_scroll_px(
                  library_.keyboard_open, library_.touch_scroll_active, library_.scroll_px,
                  library_.scroll_row, library_.focus, library_.saved_focus)
            : 0;
    state.library_title_count = static_cast<int>(library_.titles.size());
    state.library_keyboard_open = library_.keyboard_open;
    state.library_filters = static_cast<unsigned>(library_.filters);
    state.library_sort = static_cast<int>(library_.sort);
    state.favorites_version = favorites_version_;
    state.library_query = library_.query;
    state.overlay = static_cast<int>(shell_.overlay);
    state.has_last_played = shell_.has_last_played;
    state.last_played_product_id = shell_.last_played.product_id;
    state.ui_width = ui_.width();
    state.ui_height = ui_.height();
    const uint64_t fp = art::view_fingerprint(state);
    const uint64_t keep_dirty = screen_ == Screen::Library ? 0 : (art_visible_hash_ & art::kLibraryDirtyFlag);
    if (art_req_dirty_.exchange(false)) force = true;
    if (!force && art_hash_valid_ && (art_visible_hash_ & ~art::kLibraryDirtyFlag) == fp) return;

    auto wants = collect_art_needs_locked();
    std::vector<std::string> product_ids;
    product_ids.reserve(wants.size());
    for (const auto &w : wants) {
        if (std::find(product_ids.begin(), product_ids.end(), w.product_id) == product_ids.end())
            product_ids.push_back(w.product_id);
    }
    art_visible_hash_ = fp | keep_dirty;
    refresh_art_pointers_locked();
    art_hash_valid_ = true;
    if (product_ids.empty()) return;
    art_.request_meta(product_ids);
    for (const auto &w : wants) {
        const std::string key = w.product_id + (w.hero ? "|h" : "|t");
        if (art_tex_.count(key)) {
            art_order_.remove(key);
            art_order_.push_front(key);
            continue;
        }
        TitleMeta m = art_.meta(w.product_id);
        const std::string &url = w.hero ? m.hero_url : m.tile_url;
        if (!url.empty()) art_.request_image(key, url);
    }
}

void App::update_art() {
    if (!background_allowed_.load(std::memory_order_acquire)) {
        std::deque<ImageResult> drop_in;
        std::deque<DecodedArt> drop_out;
        {
            std::lock_guard<std::mutex> lock(art_decode_mutex_);
            drop_in.swap(art_decode_in_);
            drop_out.swap(art_decode_out_);
        }
        for (const auto &job : drop_in) art_.release_image(job.key);
        for (const auto &dec : drop_out) art_.release_image(dec.key);
        return;
    }
    apply_pending_home_refresh();
    auto metas = art_.take_meta_updates();
    auto images = art_.take_image_results();
    if (!images.empty()) {
        std::set<std::string> visible;
        {
            std::lock_guard<std::mutex> lock(m_);
            visible = visible_art_keys_locked();
        }
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        for (auto &im : images) {
            if (!visible.count(im.key)) {
                art_.release_image(im.key);
                continue;
            }
            if (art_decode_in_.size() >= 64) {
                art_.release_image(art_decode_in_.front().key);
                art_decode_in_.pop_front();
                art_req_dirty_ = true;
            }
            art_decode_in_.push_back(std::move(im));
        }
        art_decode_cv_.notify_one();
    }
    std::unique_lock<std::mutex> lock(m_);
    DecodedArt dec;
    bool have_decode = false;
    bool out_pending = false;
    {
        std::lock_guard<std::mutex> art_lock(art_decode_mutex_);
        out_pending = !art_decode_out_.empty();
    }
    std::set<std::string> visible;
    if (out_pending) {
        visible = visible_art_keys_locked();
        DecodedArt candidate;
        bool found = false;
        {
            std::lock_guard<std::mutex> art_lock(art_decode_mutex_);
            while (!art_decode_out_.empty()) {
                DecodedArt next = std::move(art_decode_out_.front());
                art_decode_out_.pop_front();
                if (!art::decoded_upload_wanted(next.key, art_tex_.count(next.key) != 0, visible,
                                                background_allowed_.load(std::memory_order_acquire))) {
                    art_.release_image(next.key);
                    continue;
                }
                candidate = std::move(next);
                found = true;
                break;
            }
        }
        if (found) {
            dec = std::move(candidate);
            have_decode = true;
        }
    }
    bool decoded = false;
    if (have_decode) {
        const std::string dec_key = std::move(dec.key);
        lock.unlock();
        SDL_Texture *new_tex = ui_.load_image_rgba(dec.rgba.data(), dec.w, dec.h);
        dec = DecodedArt{};
        lock.lock();
        if (new_tex) {
            if (art::decoded_upload_wanted(dec_key, art_tex_.count(dec_key) != 0, visible,
                                           background_allowed_.load(std::memory_order_acquire))) {
                art_tex_[dec_key] = new_tex;
                art_order_.push_front(dec_key);
                decoded = true;
            } else {
                SDL_DestroyTexture(new_tex);
                art_.release_image(dec_key);
            }
        } else {
            art_.release_image(dec_key);
        }
    }
    std::unordered_map<std::string, TitleMeta> meta_by_id;
    std::set<std::string> loaded_ids;
    for (const auto &mu : metas) {
        loaded_ids.insert(mu.product_id);
        meta_by_id[mu.product_id] = mu.meta;
    }
    bool meta_changed = false;
    bool filter_fields_changed = false;
    for (auto &t : all_titles_) {
        if (!loaded_ids.count(t.product_id)) continue;
        if (!t.meta_loaded) {
            t.meta_loaded = true;
            meta_changed = true;
        }
        auto it = meta_by_id.find(t.product_id);
        if (it != meta_by_id.end()) {
            const bool field_changed =
                (!it->second.name.empty() && t.name != it->second.name) ||
                (!it->second.genre.empty() && t.genre != it->second.genre) ||
                (it->second.capabilities.touch_controls && !t.capabilities.touch_controls) ||
                (it->second.capabilities.mouse_keyboard && !t.capabilities.mouse_keyboard);
            if (apply_meta_to_game(t, it->second)) meta_changed = true;
            if (field_changed) filter_fields_changed = true;
        }
    }
    if (meta_changed) {
        auto apply_games = [&](std::vector<Game> &vec) {
            for (auto &t : vec) {
                auto it = meta_by_id.find(t.product_id);
                if (it != meta_by_id.end()) apply_meta_to_game(t, it->second);
                if (loaded_ids.count(t.product_id)) t.meta_loaded = true;
            }
        };
        apply_games(recent_titles_);
        auto apply_tiles = [&](std::vector<screens::TitleTile> &tiles) {
            for (auto &t : tiles) {
                auto it = meta_by_id.find(t.product_id);
                if (it != meta_by_id.end()) apply_meta_to_tile(t, it->second);
                if (loaded_ids.count(t.product_id)) t.meta_loaded = true;
            }
        };
        apply_tiles(home_.titles);
        apply_tiles(home_.featured);
        if (!detail_.tile.product_id.empty()) {
            auto it = meta_by_id.find(detail_.tile.product_id);
            if (it != meta_by_id.end()) {
                apply_meta_to_tile(detail_.tile, it->second);
                apply_meta_to_game(detail_game_, it->second);
            }
            if (loaded_ids.count(detail_.tile.product_id)) {
                detail_.tile.meta_loaded = true;
                detail_game_.meta_loaded = true;
            }
        }
        if (filter_fields_changed) {
            // Names, genres, and input capability flags can change Library matches and facet counts;
            // refilter now when Library is visible, otherwise defer until Library is entered.
            if (screen_ == Screen::Library) {
                apply_filter_locked();
            } else {
                art_visible_hash_ |= art::kLibraryDirtyFlag;
            }
        } else {
            for (auto &t : library_.titles) {
                auto it = meta_by_id.find(t.product_id);
                if (it != meta_by_id.end()) apply_meta_to_tile(t, it->second);
                if (loaded_ids.count(t.product_id)) t.meta_loaded = true;
            }
        }
        refresh_art_pointers_locked();
    }
    if (decoded) {
        evict_art_locked();
        refresh_art_pointers_locked();
    }
    request_visible_art_locked(meta_changed || !metas.empty());
    if (decoded || meta_changed || !metas.empty()) mark_ui_dirty();
}

}  // namespace xs::tv::app_detail
