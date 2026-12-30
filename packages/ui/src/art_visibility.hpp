// Pure artwork visibility gating and upload policy shared by the webOS App loop (no SDL).
#pragma once

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>

namespace xs::tv::art {

constexpr uint64_t kLibraryDirtyFlag = 1ull << 63;
// First 5 Home Jump Back In cards + up to 4 thumbnails for the 6th "Recently played" 2x2 collage.
constexpr int kHomeCollageTileLimit = 9;

struct HomeHeroTarget {
    bool from_featured = false;
    int index = -1;
};

struct HomeFeaturedRange {
    int start = 0;
    int end = 0;
};

inline int home_jump_tile_count(int title_count) {
    return std::min(std::max(0, title_count), kHomeCollageTileLimit);
}

inline HomeHeroTarget home_hero_target(int focus, int saved_jump_focus, int title_count, int console_count,
                                       int featured_count, int lower_focus) {
    if (focus == -4) {
        const int fi = lower_focus - std::max(0, console_count);
        if (fi >= 0 && fi < featured_count) return {true, fi};
    }
    if (title_count > 0) {
        const int game_slots = title_count > 5 ? 5 : title_count;
        if (focus >= 1 && focus <= game_slots) return {false, focus - 1};
        if (focus == 6 && title_count > 5) return {false, 0};
        return {false, std::clamp(std::max(1, saved_jump_focus) - 1, 0, game_slots - 1)};
    }
    return {};
}

// Single source of truth for Home lower-shelf horizontal scroll offset (left-aligns focused
// card up to max_scroll) shared by draw, backdrop cache key, and artwork visibility gating.
inline int home_lower_shelf_scroll_x(int focus, int lower_focus, int lower_count, int screen_w,
                                     int margin, int card_w, int gap) {
    if (focus != -4 || lower_count <= 0 || card_w <= 0) return 0;
    const int w = screen_w > 0 ? screen_w : 1920;
    const int pitch = card_w + gap;
    const int viewport_w = std::max(card_w, w - 2 * margin);
    const int total_w = lower_count * card_w + (lower_count - 1) * gap;
    const int max_scroll = std::max(0, total_w - viewport_w);
    const int fi = std::clamp(lower_focus, 0, lower_count - 1);
    return std::clamp(fi * pitch, 0, max_scroll);
}

// Computes the [start, end) featured indices intersecting [0, screen_w) in the combined
// consoles + featured Home lower shelf, matching screens_home.cpp scroll geometry.
inline HomeFeaturedRange home_visible_featured_range(int focus, int lower_focus, int console_count,
                                                     int featured_count, int screen_w, int margin,
                                                     int card_w, int gap) {
    const int cn = std::max(0, console_count);
    const int fn = std::max(0, featured_count);
    if (fn == 0 || card_w <= 0) return {};
    const int w = screen_w > 0 ? screen_w : 1920;
    const int lower_n = cn + fn;
    const int pitch = card_w + gap;
    const int scroll_x = home_lower_shelf_scroll_x(focus, lower_focus, lower_n, w, margin, card_w, gap);
    int start = fn;
    int end = 0;
    for (int i = cn; i < lower_n; i++) {
        const int x = margin + i * pitch - scroll_x;
        if (x + card_w <= 0 || x >= w) continue;
        const int fi = i - cn;
        start = std::min(start, fi);
        end = std::max(end, fi + 1);
    }
    if (start >= end) return {};
    return {start, end};
}

struct ViewState {
    int screen = 0;
    int home_focus = 0;
    int home_saved_jump_focus = 1;
    int home_lower_focus = 0;
    int home_title_count = 0;
    int home_featured_count = 0;
    int home_console_count = 0;
    int library_focus = 1;
    int library_saved_focus = 1;
    int library_scroll_row = 0;
    int library_scroll_px = 0;
    int library_title_count = 0;
    bool library_keyboard_open = false;
    unsigned library_filters = 0;
    int library_sort = 0;
    uint64_t favorites_version = 0;
    std::string library_query;
    int overlay = 0;
    bool has_last_played = false;
    std::string last_played_product_id;
    int ui_width = 0;
    int ui_height = 0;
};

inline uint64_t mix_value(uint64_t h, uint64_t v) {
    h ^= v;
    h *= 1099511628211ull;
    return h;
}

inline uint64_t mix_text(uint64_t h, const std::string &s) {
    for (unsigned char c : s) h = mix_value(h, c);
    return mix_value(h, 0xff);
}

// Stable fingerprint of every App field that influences collect_art_needs_locked().
// The top bit is reserved for the deferred Library-filter dirty flag.
inline uint64_t view_fingerprint(const ViewState &v) {
    uint64_t h = 1469598103934665603ull;
    h = mix_value(h, static_cast<uint64_t>(v.screen));
    h = mix_value(h, static_cast<uint64_t>(v.home_focus));
    h = mix_value(h, static_cast<uint64_t>(v.home_saved_jump_focus));
    h = mix_value(h, static_cast<uint64_t>(v.home_lower_focus));
    h = mix_value(h, static_cast<uint64_t>(v.home_title_count));
    h = mix_value(h, static_cast<uint64_t>(v.home_featured_count));
    h = mix_value(h, static_cast<uint64_t>(v.home_console_count));
    h = mix_value(h, static_cast<uint64_t>(v.library_focus));
    h = mix_value(h, static_cast<uint64_t>(v.library_saved_focus));
    h = mix_value(h, static_cast<uint64_t>(v.library_scroll_row));
    h = mix_value(h, static_cast<uint64_t>(static_cast<int64_t>(v.library_scroll_px)));
    h = mix_value(h, static_cast<uint64_t>(v.library_title_count));
    h = mix_value(h, v.library_keyboard_open ? 1u : 0u);
    h = mix_value(h, v.library_filters);
    h = mix_value(h, static_cast<uint64_t>(v.library_sort));
    h = mix_value(h, v.favorites_version);
    h = mix_text(h, v.library_query);
    h = mix_value(h, static_cast<uint64_t>(v.overlay));
    h = mix_value(h, v.has_last_played ? 1u : 0u);
    h = mix_text(h, v.last_played_product_id);
    h = mix_value(h, static_cast<uint64_t>(v.ui_width));
    h = mix_value(h, static_cast<uint64_t>(v.ui_height));
    return h & ~kLibraryDirtyFlag;
}

// Decode worker gate: stopped workers drain/exit; active-session suspension blocks decoding.
inline bool art_decode_allowed(bool background_allowed, bool stopped) {
    return background_allowed && !stopped;
}

// Drop decoded uploads that are stale, no longer needed, already resident or gate-blocked.
inline bool decoded_upload_wanted(const std::string &key, bool have_texture,
                                  const std::set<std::string> &visible_keys, bool background_allowed) {
    return background_allowed && !have_texture && visible_keys.count(key) != 0;
}

// Metadata name updates require refiltering Library only while it is the active screen;
// otherwise the rebuild is deferred until Library is entered.
inline bool should_refilter_library(bool library_active, bool filter_dirty) {
    return library_active && filter_dirty;
}

// Binds resident cover textures for indices in [vis_start, vis_end) or [next_start, next_end)
// and clears all out-of-range tiles to nullptr so evicted SDL_Texture* pointers can never dangle.
template <typename TileVec, typename LookupFn>
inline void bind_library_art_pointers(TileVec &tiles, int vis_start, int vis_end,
                                      int next_start, int next_end, LookupFn &&lookup_tile_art) {
    const int n = static_cast<int>(tiles.size());
    for (int i = 0; i < n; ++i) {
        const bool keep = (i >= vis_start && i < vis_end) || (i >= next_start && i < next_end);
        auto &tile = tiles[static_cast<size_t>(i)];
        tile.art = keep ? lookup_tile_art(tile.product_id) : nullptr;
        tile.hero_art = nullptr;
    }
}

}  // namespace xs::tv::art
