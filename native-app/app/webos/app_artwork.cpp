#include "app/webos/app_webos.hpp"

namespace xs::webos::app_detail {

void App::art_decode_loop() {
    for (;;) {
        ImageResult job;
        {
            std::unique_lock<std::mutex> lock(art_decode_mutex_);
            art_decode_cv_.wait(lock, [this] { return art_decode_stop_ || !art_decode_in_.empty(); });
            if (art_decode_stop_ && art_decode_in_.empty()) break;
            job = std::move(art_decode_in_.front());
            art_decode_in_.pop_front();
        }
        if (!job.ok || job.bytes.empty()) continue;
        ui::DecodedImage im = ui::decode_image(job.bytes);
        if (im.rgba.empty()) continue;
        {
            std::lock_guard<std::mutex> lock(art_decode_mutex_);
            // Main thread uploads one texture per frame; bound the decoded backlog on legacy TVs.
            if (art_decode_out_.size() >= 12) {
                art_.release_image(art_decode_out_.front().key);
                art_decode_out_.pop_front();
                art_req_dirty_ = true;
            }
            art_decode_out_.push_back({job.key, im.width, im.height, std::move(im.rgba)});
        }
        wake_ui();
    }
}

void App::stop_art_decoder() {
    {
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        art_decode_stop_ = true;
    }
    art_decode_cv_.notify_all();
    if (art_decode_thread_.joinable()) art_decode_thread_.join();
    std::lock_guard<std::mutex> lock(art_decode_mutex_);
    art_decode_in_.clear();
    art_decode_out_.clear();
}

SDL_Texture *App::art_texture(const std::string &product_id, bool hero) const {
    if (product_id.empty()) return nullptr;
    auto it = art_tex_.find(product_id + (hero ? "|h" : "|t"));
    return it == art_tex_.end() ? nullptr : it->second;
}

std::string App::home_hero_product_id_locked() const {
    if (home_.focus == -4 && home_.consoles.empty() && !home_.featured.empty()) {
        const int idx = std::clamp(home_.lower_focus, 0, static_cast<int>(home_.featured.size()) - 1);
        return home_.featured[static_cast<size_t>(idx)].product_id;
    }
    if (!home_.titles.empty()) {
        const int n = static_cast<int>(home_.titles.size());
        const int idx = (home_.focus >= 1 && home_.focus <= n)
                            ? home_.focus - 1
                            : std::clamp(std::max(1, home_.saved_jump_focus) - 1, 0, n - 1);
        return home_.titles[static_cast<size_t>(idx)].product_id;
    }
    return "";
}

std::vector<App::ArtNeed> App::collect_art_needs_locked() const {
    std::vector<ArtNeed> needs;
    const size_t max_textures = g_modern_tv ? 36 : 22;
    auto has = [&](const std::string &pid, bool hero) {
        for (const auto &n : needs)
            if (n.product_id == pid && n.hero == hero) return true;
        return false;
    };
    auto add = [&](const std::string &pid, bool hero) {
        if (pid.empty() || needs.size() >= max_textures || has(pid, hero)) return;
        needs.push_back({pid, hero});
    };
    const bool want_home = screen_ == Screen::Home || screen_ == Screen::Settings;
    // The Guide card is the only shell surface that draws last-played artwork.
    if (shell_.overlay == screens::Overlay::Guide && shell_.has_last_played)
        add(shell_.last_played.product_id, false);
    if (want_home && !home_.titles.empty()) {
        const int n = static_cast<int>(home_.titles.size());
        const int focus_idx = (home_.focus >= 1 && home_.focus <= n)
                                  ? home_.focus - 1
                                  : std::clamp(std::max(1, home_.saved_jump_focus) - 1, 0, n - 1);
        const int page = focus_idx / screens::kJumpPerPage;
        for (int i = page * screens::kJumpPerPage;
             i < n && i < (page + 1) * screens::kJumpPerPage; i++)
            add(home_.titles[static_cast<size_t>(i)].product_id, false);
    }
    if (want_home && home_.consoles.empty() && !home_.featured.empty()) {
        const int n = static_cast<int>(home_.featured.size());
        const int page = std::clamp(home_.lower_focus, 0, n - 1) / screens::kLowerPerPage;
        for (int i = page * screens::kLowerPerPage;
             i < n && i < (page + 1) * screens::kLowerPerPage; i++) {
            const std::string &pid = home_.featured[static_cast<size_t>(i)].product_id;
            add(pid, false);
            add(pid, true);
        }
    }
    if (want_home) add(home_hero_product_id_locked(), true);
    if (screen_ == Screen::Library && !library_.titles.empty()) {
        const int n = static_cast<int>(library_.titles.size());
        const int cols = screens::kLibraryColumns;
        const int visible_rows = screens::library_visible_rows(ui_.height(), library_.keyboard_open);
        const int focus_idx = (library_.focus >= 1 && library_.focus <= n) ? library_.focus - 1 : -1;
        const int saved = std::clamp(std::max(1, library_.saved_focus) - 1, 0, n - 1);
        const int scroll_row =
            library_.keyboard_open
                ? 0
                : application::grid_scroll_row_for_focus(
                      library_.scroll_row, focus_idx >= 0 ? focus_idx : saved, n, cols, visible_rows);
        const int start = scroll_row * cols;
        const int end = std::min(n, start + visible_rows * cols);
        for (int i = start; i < end; i++)
            add(library_.titles[static_cast<size_t>(i)].product_id, false);
    }
    auto add_lookahead = [&](const std::string &pid, bool hero) {
        if (needs.size() >= max_textures) return;
        add(pid, hero);
    };
    // Home Jump back in: prefetch next page thumbnails and the next card hero near the row end.
    if (want_home && home_.focus >= 1 && home_.focus <= static_cast<int>(home_.titles.size())) {
        const int focus = home_.focus - 1;
        const int n = static_cast<int>(home_.titles.size());
        const auto win = application::lookahead_window(focus, n, screens::kJumpPerPage, 2, 4);
        if (win.prefetch_next) {
            for (int i = win.next_start; i < win.next_start + win.next_count; i++)
                add_lookahead(home_.titles[static_cast<size_t>(i)].product_id, false);
            add_lookahead(home_.titles[static_cast<size_t>(win.next_start)].product_id, true);
        }
    }
    // Home featured lower row: prefetch next page tile + hero pairs near the row end.
    if (want_home && home_.focus == -4 && home_.consoles.empty() && !home_.featured.empty()) {
        const int n = static_cast<int>(home_.featured.size());
        const int focus = std::clamp(home_.lower_focus, 0, n - 1);
        const auto win = application::lookahead_window(focus, n, screens::kLowerPerPage, 2, 2);
        if (win.prefetch_next) {
            for (int i = win.next_start; i < win.next_start + win.next_count; i++) {
                const std::string &pid = home_.featured[static_cast<size_t>(i)].product_id;
                add_lookahead(pid, false);
                add_lookahead(pid, true);
            }
        }
    }
    // Library vertical grid: next-row thumbnails when focus nears the bottom visible row.
    if (screen_ == Screen::Library && !library_.keyboard_open && !library_.titles.empty()) {
        const int n = static_cast<int>(library_.titles.size());
        const int cols = screens::kLibraryColumns;
        const int visible_rows = screens::library_visible_rows(ui_.height(), false);
        const int focus_idx =
            (library_.focus >= 1 && library_.focus <= n) ? library_.focus - 1 : -1;
        const auto win = application::grid_window(
            focus_idx, n, cols, visible_rows, library_.scroll_row, 1, 1);
        if (win.prefetch_next) {
            for (int i = win.next_row_start; i < win.next_row_start + win.next_row_count; i++)
                add_lookahead(library_.titles[static_cast<size_t>(i)].product_id, false);
        }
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
    auto bind_thumbs = [&](std::vector<screens::TitleTile> &tiles) {
        for (auto &t : tiles) {
            t.art = art_texture(t.product_id, false);
            t.hero_art = nullptr;
        }
    };
    bind_thumbs(home_.titles);
    bind_thumbs(home_.featured);
    bind_thumbs(library_.titles);
    const bool want_home = screen_ == Screen::Home || screen_ == Screen::Settings;
    if (want_home) {
        const bool lower_hero = home_.focus == -4 && home_.consoles.empty() && !home_.featured.empty();
        if (!lower_hero && !home_.titles.empty()) {
            const int n = static_cast<int>(home_.titles.size());
            const int idx = (home_.focus >= 1 && home_.focus <= n)
                                ? home_.focus - 1
                                : std::clamp(std::max(1, home_.saved_jump_focus) - 1, 0, n - 1);
            home_.titles[static_cast<size_t>(idx)].hero_art =
                art_texture(home_.titles[static_cast<size_t>(idx)].product_id, true);
        }
        if (home_.consoles.empty() && !home_.featured.empty()) {
            const int n = static_cast<int>(home_.featured.size());
            const int page = std::clamp(home_.lower_focus, 0, n - 1) / screens::kLowerPerPage;
            for (int i = page * screens::kLowerPerPage;
                 i < n && i < (page + 1) * screens::kLowerPerPage; i++) {
                auto &tile = home_.featured[static_cast<size_t>(i)];
                tile.hero_art = art_texture(tile.product_id, true);
            }
        }
    }
    refresh_shell_locked();
}

void App::evict_art_locked() {
    const size_t max_textures = g_modern_tv ? 36 : 22;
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
                SDL_DestroyTexture(tx->second);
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
    auto wants = collect_art_needs_locked();
    std::vector<std::string> product_ids;
    product_ids.reserve(wants.size());
    for (const auto &w : wants) {
        if (std::find(product_ids.begin(), product_ids.end(), w.product_id) == product_ids.end())
            product_ids.push_back(w.product_id);
    }
    uint64_t sig = 1469598103934665603ULL;
    auto mix = [&](uint64_t v) {
        sig ^= v;
        sig *= 1099511628211ULL;
    };
    auto mixs = [&](const std::string &str) {
        for (unsigned char c : str) {
            sig ^= c;
            sig *= 1099511628211ULL;
        }
        sig ^= 0xff;
        sig *= 1099511628211ULL;
    };
    mix(static_cast<int>(screen_));
    for (const auto &w : wants) {
        mixs(w.product_id);
        mix(w.hero ? 1 : 0);
    }
    if (art_req_dirty_.exchange(false)) force = true;
    if (!force && art_hash_valid_ && sig == art_visible_hash_) return;
    art_visible_hash_ = sig;
    art_hash_valid_ = true;
    refresh_art_pointers_locked();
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
    DecodedArt dec;
    bool have_decode = false;
    {
        std::lock_guard<std::mutex> lock(art_decode_mutex_);
        if (!art_decode_out_.empty()) {
            dec = std::move(art_decode_out_.front());
            art_decode_out_.pop_front();
            have_decode = true;
        }
    }
    SDL_Texture *new_tex = nullptr;
    if (have_decode) new_tex = ui_.load_image_rgba(dec.rgba.data(), dec.w, dec.h);
    std::unique_lock<std::mutex> lock(m_);
    bool decoded = false;
    if (new_tex) {
        if (!art_tex_.count(dec.key)) {
            art_tex_[dec.key] = new_tex;
            art_order_.push_front(dec.key);
            decoded = true;
        } else {
            SDL_DestroyTexture(new_tex);
        }
    }
    std::unordered_map<std::string, std::string> names;
    std::set<std::string> loaded_ids;
    for (const auto &mu : metas) {
        loaded_ids.insert(mu.product_id);
        if (!mu.meta.name.empty()) names[mu.product_id] = mu.meta.name;
    }
    bool meta_changed = false;
    for (auto &t : all_titles_) {
        if (!loaded_ids.count(t.product_id)) continue;
        if (!t.meta_loaded) {
            t.meta_loaded = true;
            meta_changed = true;
        }
        auto it = names.find(t.product_id);
        if (it != names.end() && t.name != it->second) {
            t.name = it->second;
            meta_changed = true;
        }
    }
    if (meta_changed) {
        auto apply_games = [&](std::vector<Game> &vec) {
            for (auto &t : vec) {
                auto it = names.find(t.product_id);
                if (it != names.end()) t.name = it->second;
                if (loaded_ids.count(t.product_id)) t.meta_loaded = true;
            }
        };
        apply_games(recent_titles_);
        auto apply_tiles = [&](std::vector<screens::TitleTile> &tiles) {
            for (auto &t : tiles) {
                auto it = names.find(t.product_id);
                if (it != names.end()) t.name = it->second;
                if (loaded_ids.count(t.product_id)) t.meta_loaded = true;
            }
        };
        apply_tiles(home_.titles);
        apply_tiles(home_.featured);
        // Names arriving after first paint can add/remove matches for the active Library
        // query and change facet counts; rebuild the filtered results while keeping focus.
        apply_filter_locked();
        refresh_art_pointers_locked();
    }
    if (decoded) {
        evict_art_locked();
        refresh_art_pointers_locked();
    }
    request_visible_art_locked(meta_changed || !metas.empty());
    if (decoded || meta_changed || !metas.empty()) mark_ui_dirty();
}

}  // namespace xs::webos::app_detail
