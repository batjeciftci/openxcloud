// Pure artwork visibility gating and upload policy shared by the webOS App loop (no SDL).
#pragma once

#include <cstdint>
#include <set>
#include <string>

namespace xs::webos::art {

constexpr uint64_t kLibraryDirtyFlag = 1ull << 63;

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
    int library_title_count = 0;
    bool library_keyboard_open = false;
    unsigned library_filters = 0;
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
    h = mix_value(h, static_cast<uint64_t>(v.library_title_count));
    h = mix_value(h, v.library_keyboard_open ? 1u : 0u);
    h = mix_value(h, v.library_filters);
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

}  // namespace xs::webos::art
