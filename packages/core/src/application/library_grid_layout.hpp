// Pure C++17 single-source layout, navigation, scroll, and visible-range engine for the Library
// screen (both chronological Recently Played grouped grids and flat 6-column grids).
// Zero SDL or OS headers; consumed identically by draw, hit-testing, D-pad navigation, pointer
// clicks, backdrop cache keys, and artwork prefetch.
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

#include "application/time_format.hpp"

namespace xs::application {

struct LibraryGridMetrics {
    int origin_x = 80;
    int section_y = 355;
    int header_h = 48;
    int card_w = 280;
    int card_h = 280;
    int gap_x = 16;
    int gap_y = 20;
    int group_gap_y = 20;
    int columns = 6;
    int viewport_bottom = 1056;
    int viewport_top = -1;     // < 0 defaults to section_y; portable Search sets section_y + header_h
    int render_bottom = -1;    // < 0 defaults to viewport_bottom; portable sets content_bottom_y
    bool grouped = false;
};

struct LibraryGridGroup {
    RecencyBucket bucket = RecencyBucket::None;
    int start_index = 0;
    int count = 0;
    int first_visual_row = 0;
    int row_count = 0;
};

struct LibraryGridRow {
    int group_index = 0;
    int start_index = 0;
    int count = 0;
    bool starts_group = false;
    int header_y_unscrolled = 0;
    int y_unscrolled = 0;
};

struct LibraryGridCell {
    int index = -1;
    int group_index = 0;
    int visual_row = 0;
    int col = 0;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

struct LibraryIndexRange {
    int start = 0;
    int end = 0;  // exclusive
};

struct LibraryGridPageStep {
    int focus_index = 0;
    int scroll_row = 0;
};

struct TileCornerRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    bool overlaps(const TileCornerRect &other) const {
        return x < other.x + other.w && other.x < x + w &&
               y < other.y + other.h && other.y < y + h;
    }
};

// Pure TV Search viewport bottom invariant:
// - Keyboard open: reserves the single preview row beneath the floating TV OSK.
// - Keyboard closed: stays strictly inside the visible screen height minus footer/safe margin
//   so focusing the last row (2 rows or 3+ rows) always scrolls the entire poster + bottom label
//   above the bottom edge (0 px clipped).
inline int tv_search_viewport_bottom(int screen_h, int safe_bottom, int footer_safe,
                                     bool keyboard_open, int osk_section_y, int osk_header_h,
                                     int poster_h) {
    if (keyboard_open) return osk_section_y + osk_header_h + poster_h;
    return std::max(poster_h, screen_h - footer_safe - safe_bottom);
}

// Top-right favorite star badge rect on a tile (30x30 inset 12px from top-right).
inline TileCornerRect tile_favorite_badge_rect(int card_x, int card_y, int card_w) {
    constexpr int kSize = 30;
    constexpr int kInset = 12;
    return {card_x + card_w - kInset - kSize, card_y + kInset, kSize, kSize};
}

// Top-left status badge rect (Game Pass / EA Play / Ubisoft+ / Owned / Requires purchase).
// Anchored top-left so it never collides with the top-right favorite star and stays
// completely above the focused bottom title/metadata bar in both unfocused and focused states.
inline TileCornerRect tile_status_badge_rect(int card_x, int card_y, int card_w,
                                             int badge_w, int badge_h, bool has_favorite) {
    constexpr int kInset = 12;
    const int right_limit = has_favorite ? (card_x + card_w - kInset - 30 - 8)
                                         : (card_x + card_w - kInset);
    const int clamped_w = std::max(0, std::min(badge_w, right_limit - (card_x + kInset)));
    return {card_x + kInset, card_y + kInset, clamped_w, badge_h};
}

struct LibraryGridLayout {
    LibraryGridMetrics metrics;
    int item_count = 0;
    std::vector<LibraryGridGroup> groups;
    std::vector<LibraryGridRow> rows;
    std::vector<int> item_visual_row;
    std::vector<int> item_col;
    std::vector<int> item_group;

    int row_count() const { return static_cast<int>(rows.size()); }

    // Pixel offset applied to unscrolled row coordinates when `scroll_row` is pinned at top.
    int scroll_px_for_row(int scroll_row) const {
        if (rows.empty() || scroll_row <= 0) return 0;
        const int r = std::clamp(scroll_row, 0, row_count() - 1);
        const LibraryGridRow &row = rows[static_cast<size_t>(r)];
        if (row.starts_group) return row.header_y_unscrolled - metrics.section_y;
        return row.y_unscrolled - (metrics.section_y + metrics.header_h);
    }

    int row_y(int visual_row, int scroll_row) const {
        if (visual_row < 0 || visual_row >= row_count()) return metrics.section_y;
        return rows[static_cast<size_t>(visual_row)].y_unscrolled - scroll_px_for_row(scroll_row);
    }

    int row_header_y(int visual_row, int scroll_row) const {
        if (visual_row < 0 || visual_row >= row_count()) return metrics.section_y;
        return rows[static_cast<size_t>(visual_row)].header_y_unscrolled - scroll_px_for_row(scroll_row);
    }

    int content_bottom_unscrolled() const {
        if (rows.empty()) return metrics.section_y;
        return rows.back().y_unscrolled + metrics.card_h;
    }

    int max_scroll_px() const {
        if (rows.empty()) return 0;
        return std::max(0, content_bottom_unscrolled() - metrics.viewport_bottom);
    }

    int row_y_px(int visual_row, int scroll_px) const {
        if (visual_row < 0 || visual_row >= row_count()) return metrics.section_y;
        return rows[static_cast<size_t>(visual_row)].y_unscrolled - std::clamp(scroll_px, 0, max_scroll_px());
    }

    int row_header_y_px(int visual_row, int scroll_px) const {
        if (visual_row < 0 || visual_row >= row_count()) return metrics.section_y;
        return rows[static_cast<size_t>(visual_row)].header_y_unscrolled -
               std::clamp(scroll_px, 0, max_scroll_px());
    }

    int effective_viewport_top() const {
        return metrics.viewport_top >= 0 ? metrics.viewport_top : metrics.section_y;
    }

    int effective_render_bottom() const {
        return metrics.render_bottom >= 0 ? std::max(metrics.viewport_bottom, metrics.render_bottom)
                                          : metrics.viewport_bottom;
    }

    int first_visible_row_px(int scroll_px) const {
        if (rows.empty()) return 0;
        const int s = std::clamp(scroll_px, 0, max_scroll_px());
        const int vtop = effective_viewport_top();
        for (int r = 0; r < row_count(); ++r) {
            if (rows[static_cast<size_t>(r)].y_unscrolled - s + metrics.card_h > vtop) {
                return r;
            }
        }
        return row_count() - 1;
    }

    int scroll_px_for_focus(int current_scroll_px, int focus_index) const {
        if (rows.empty() || item_count <= 0) return 0;
        const int max_s = max_scroll_px();
        if (max_s <= 0) return 0;
        int s = std::clamp(current_scroll_px, 0, max_s);
        const int idx = std::clamp(focus_index, 0, item_count - 1);
        const LibraryGridRow &row = rows[static_cast<size_t>(item_visual_row[static_cast<size_t>(idx)])];
        const bool pinned_heading = metrics.viewport_top >= 0 && metrics.viewport_top > metrics.section_y;
        const int vtop = effective_viewport_top();
        const int top_y = (!pinned_heading && row.starts_group) ? row.header_y_unscrolled : row.y_unscrolled;
        const int bot_y = row.y_unscrolled + metrics.card_h;
        if (top_y - s < vtop) {
            s = top_y - vtop;
        } else if (bot_y - s > metrics.viewport_bottom) {
            s = bot_y - metrics.viewport_bottom;
        }
        return std::clamp(s, 0, max_s);
    }

    // Single-source effective portable scroll_px shared by draw, artwork visibility, backdrop key,
    // rotation clamp, and pointer scroll so touch drags always start from the exact displayed offset.
    int effective_portable_scroll_px(bool keyboard_open, bool touch_scroll_active, int scroll_px,
                                     int scroll_row, int focus, int saved_focus) const {
        if (keyboard_open || rows.empty() || item_count <= 0) return 0;
        const int max_s = max_scroll_px();
        if (max_s <= 0) return 0;
        if (touch_scroll_active || scroll_px > 0) {
            return std::clamp(scroll_px, 0, max_s);
        }
        if (focus < 1 && scroll_row <= 0) return 0;
        const int focus_idx = (focus >= 1 && focus <= item_count) ? (focus - 1) : -1;
        const int saved_idx = std::clamp(std::max(1, saved_focus) - 1, 0, item_count - 1);
        const int sr = scroll_row_for_focus(scroll_row, focus_idx >= 0 ? focus_idx : saved_idx);
        return std::clamp(scroll_px_for_row(sr), 0, max_s);
    }

    LibraryGridCell cell_for_index_px(int index, int scroll_px) const {
        LibraryGridCell c;
        if (index < 0 || index >= item_count) return c;
        c.index = index;
        c.group_index = item_group[static_cast<size_t>(index)];
        c.visual_row = item_visual_row[static_cast<size_t>(index)];
        c.col = item_col[static_cast<size_t>(index)];
        c.x = metrics.origin_x + c.col * (metrics.card_w + metrics.gap_x);
        c.y = row_y_px(c.visual_row, scroll_px);
        c.w = metrics.card_w;
        c.h = metrics.card_h;
        return c;
    }

    LibraryIndexRange visible_index_range_px(int scroll_px) const {
        if (rows.empty() || item_count <= 0) return {};
        const int s = std::clamp(scroll_px, 0, max_scroll_px());
        const int vtop = effective_viewport_top();
        const int rbot = effective_render_bottom();
        int start = item_count;
        int end = 0;
        for (int r = 0; r < row_count(); ++r) {
            const int y = rows[static_cast<size_t>(r)].y_unscrolled - s;
            if (y + metrics.card_h <= vtop) continue;
            if (y >= rbot) break;
            const LibraryGridRow &row = rows[static_cast<size_t>(r)];
            start = std::min(start, row.start_index);
            end = std::max(end, row.start_index + row.count);
        }
        if (start >= end) return {};
        return {start, std::min(item_count, end)};
    }

    LibraryIndexRange next_row_index_range_px(int scroll_px) const {
        if (rows.empty() || item_count <= 0) return {};
        const int s = std::clamp(scroll_px, 0, max_scroll_px());
        const int rbot = effective_render_bottom();
        for (int r = 0; r < row_count(); ++r) {
            const int y = rows[static_cast<size_t>(r)].y_unscrolled - s;
            if (y >= rbot) {
                const LibraryGridRow &row = rows[static_cast<size_t>(r)];
                return {row.start_index, std::min(item_count, row.start_index + row.count)};
            }
        }
        return {};
    }

    bool row_fits_in_viewport(int visual_row, int scroll_row) const {
        if (visual_row < scroll_row || visual_row >= row_count()) return false;
        const int y = row_y(visual_row, scroll_row);
        return y >= metrics.section_y && (y + metrics.card_h) <= metrics.viewport_bottom;
    }

    // Smallest scroll_row such that the bottom-most visual row fits in the viewport.
    int max_scroll_row() const {
        if (rows.empty()) return 0;
        const int last = row_count() - 1;
        for (int s = 0; s <= last; ++s) {
            if (row_fits_in_viewport(last, s)) return s;
        }
        return last;
    }

    // Minimal scroll update that keeps `focus_index` fully visible without snapping out of groups.
    int scroll_row_for_focus(int current_scroll_row, int focus_index) const {
        if (rows.empty() || item_count <= 0) return 0;
        const int max_s = max_scroll_row();
        int scroll = std::clamp(current_scroll_row, 0, max_s);
        const int idx = std::clamp(focus_index, 0, item_count - 1);
        const int focus_row = item_visual_row[static_cast<size_t>(idx)];
        if (focus_row < scroll) {
            scroll = focus_row;
        } else if (!row_fits_in_viewport(focus_row, scroll)) {
            int chosen = focus_row;
            for (int s = scroll + 1; s <= focus_row; ++s) {
                if (row_fits_in_viewport(focus_row, s)) {
                    chosen = s;
                    break;
                }
            }
            scroll = chosen;
        }
        return std::clamp(scroll, 0, max_s);
    }

    // Visual-row Left/Right navigation clamped strictly within the current visual row.
    int horizontal_focus(int focus_index, int direction) const {
        if (rows.empty() || item_count <= 0) return -1;
        const int idx = std::clamp(focus_index, 0, item_count - 1);
        const int cur_row = item_visual_row[static_cast<size_t>(idx)];
        const LibraryGridRow &row = rows[static_cast<size_t>(cur_row)];
        const int row_end = row.start_index + row.count - 1;
        if (direction < 0) return idx > row.start_index ? idx - 1 : idx;
        if (direction > 0) return idx < row_end ? idx + 1 : idx;
        return idx;
    }

    // Visual-row Up/Down navigation across group boundaries.
    // Returns -1 when moving Up from visual row 0 (caller moves focus to filters/search).
    int vertical_focus(int focus_index, int direction) const {
        if (rows.empty() || item_count <= 0) return -1;
        const int idx = std::clamp(focus_index, 0, item_count - 1);
        const int cur_row = item_visual_row[static_cast<size_t>(idx)];
        const int cur_col = item_col[static_cast<size_t>(idx)];
        if (direction < 0) {
            if (cur_row <= 0) return -1;
            const LibraryGridRow &prev = rows[static_cast<size_t>(cur_row - 1)];
            return prev.start_index + std::min(cur_col, prev.count - 1);
        }
        if (cur_row + 1 >= row_count()) return idx;
        const LibraryGridRow &next = rows[static_cast<size_t>(cur_row + 1)];
        return next.start_index + std::min(cur_col, next.count - 1);
    }

    int visible_row_span(int scroll_row) const {
        if (rows.empty()) return 0;
        const int s = std::clamp(scroll_row, 0, row_count() - 1);
        int count = 0;
        for (int r = s; r < row_count(); ++r) {
            if (row_y(r, s) >= metrics.viewport_bottom) break;
            count++;
        }
        return std::max(1, count);
    }

    LibraryGridPageStep page_step(int focus_index, int current_scroll_row, int direction) const {
        LibraryGridPageStep out;
        if (rows.empty() || item_count <= 0) return out;
        const int idx = std::clamp(focus_index, 0, item_count - 1);
        const int cur_row = item_visual_row[static_cast<size_t>(idx)];
        const int cur_col = item_col[static_cast<size_t>(idx)];
        const int step = std::max(1, visible_row_span(current_scroll_row));
        const int dir = direction >= 0 ? 1 : -1;
        const int target_row = std::clamp(cur_row + dir * step, 0, row_count() - 1);
        const LibraryGridRow &tr = rows[static_cast<size_t>(target_row)];
        out.focus_index = tr.start_index + std::min(cur_col, tr.count - 1);
        out.scroll_row = scroll_row_for_focus(std::clamp(current_scroll_row + dir * step, 0, max_scroll_row()),
                                              out.focus_index);
        return out;
    }

    // Exact screen rect for `index` at `scroll_row`.
    LibraryGridCell cell_for_index(int index, int scroll_row) const {
        LibraryGridCell c;
        if (index < 0 || index >= item_count) return c;
        c.index = index;
        c.group_index = item_group[static_cast<size_t>(index)];
        c.visual_row = item_visual_row[static_cast<size_t>(index)];
        c.col = item_col[static_cast<size_t>(index)];
        c.x = metrics.origin_x + c.col * (metrics.card_w + metrics.gap_x);
        c.y = row_y(c.visual_row, scroll_row);
        c.w = metrics.card_w;
        c.h = metrics.card_h;
        return c;
    }

    // Contiguous item index range [start, end) visible at `scroll_row`.
    LibraryIndexRange visible_index_range(int scroll_row) const {
        if (rows.empty() || item_count <= 0) return {};
        const int s = std::clamp(scroll_row, 0, row_count() - 1);
        const int start = rows[static_cast<size_t>(s)].start_index;
        int end = start;
        for (int r = s; r < row_count(); ++r) {
            if (row_y(r, s) >= metrics.viewport_bottom) break;
            const LibraryGridRow &row = rows[static_cast<size_t>(r)];
            end = row.start_index + row.count;
        }
        return {start, std::min(item_count, end)};
    }

    // Next-row prefetch item range immediately below the visible rows at `scroll_row`.
    LibraryIndexRange next_row_index_range(int scroll_row) const {
        if (rows.empty() || item_count <= 0) return {};
        const int s = std::clamp(scroll_row, 0, row_count() - 1);
        int next_r = s;
        while (next_r < row_count() && row_y(next_r, s) < metrics.viewport_bottom) {
            next_r++;
        }
        if (next_r >= row_count()) return {};
        const LibraryGridRow &row = rows[static_cast<size_t>(next_r)];
        return {row.start_index, std::min(item_count, row.start_index + row.count)};
    }
};

// Build a single-source grouped or flat Library grid layout from item last_played_epoch values.
inline LibraryGridLayout build_library_grid_layout(const std::vector<int64_t> &last_played_epochs,
                                                   int64_t now_epoch,
                                                   const LibraryGridMetrics &metrics) {
    LibraryGridLayout out;
    out.metrics = metrics;
    out.metrics.columns = std::max(1, metrics.columns);
    const int n = static_cast<int>(last_played_epochs.size());
    out.item_count = n;
    if (n <= 0) return out;

    out.item_visual_row.resize(static_cast<size_t>(n), 0);
    out.item_col.resize(static_cast<size_t>(n), 0);
    out.item_group.resize(static_cast<size_t>(n), 0);

    const bool use_groups = metrics.grouped && now_epoch > 0;
    if (!use_groups) {
        out.groups.push_back({RecencyBucket::None, 0, n, 0, 0});
    } else {
        for (int i = 0; i < n; ++i) {
            const RecencyBucket b = classify_recency_bucket(last_played_epochs[static_cast<size_t>(i)], now_epoch);
            if (out.groups.empty() || out.groups.back().bucket != b) {
                out.groups.push_back({b, i, 1, 0, 0});
            } else {
                out.groups.back().count++;
            }
        }
    }

    const int cols = out.metrics.columns;
    const int row_pitch = out.metrics.card_h + out.metrics.gap_y;
    int cur_y = out.metrics.section_y;

    for (int g = 0; g < static_cast<int>(out.groups.size()); ++g) {
        LibraryGridGroup &grp = out.groups[static_cast<size_t>(g)];
        grp.first_visual_row = static_cast<int>(out.rows.size());
        const int header_y = cur_y;
        const int first_tile_y = cur_y + out.metrics.header_h;
        const int rcount = (grp.count + cols - 1) / cols;
        grp.row_count = rcount;
        for (int r = 0; r < rcount; ++r) {
            const int start = grp.start_index + r * cols;
            const int cnt = std::min(cols, grp.start_index + grp.count - start);
            const int vrow = static_cast<int>(out.rows.size());
            out.rows.push_back({g, start, cnt, r == 0, header_y, first_tile_y + r * row_pitch});
            for (int c = 0; c < cnt; ++c) {
                const size_t idx = static_cast<size_t>(start + c);
                out.item_visual_row[idx] = vrow;
                out.item_col[idx] = c;
                out.item_group[idx] = g;
            }
        }
        cur_y = first_tile_y + rcount * row_pitch + out.metrics.group_gap_y;
    }

    return out;
}

}  // namespace xs::application
