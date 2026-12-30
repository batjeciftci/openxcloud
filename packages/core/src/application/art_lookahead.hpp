// Pure lookahead window helper for lazy artwork prefetch near row/page boundaries.
#pragma once

#include <algorithm>

namespace xs::application {

struct LookaheadWindow {
    int page = 0;
    int current_start = 0;
    int current_count = 0;
    int next_start = 0;
    int next_count = 0;
    bool prefetch_next = false;
};

inline LookaheadWindow lookahead_window(int focus_index, int item_count, int page_size, int near_end = 2,
                                        int lookahead = 4) {
    LookaheadWindow out;
    if (item_count <= 0 || page_size <= 0) return out;
    const int focus = std::clamp(focus_index, 0, item_count - 1);
    out.page = focus / page_size;
    out.current_start = out.page * page_size;
    out.current_count = std::min(page_size, item_count - out.current_start);
    out.next_start = out.current_start + page_size;
    const int remaining = std::max(0, item_count - out.next_start);
    out.next_count = std::min(std::max(0, lookahead), remaining);
    const int local = focus - out.current_start;
    out.prefetch_next = out.next_count > 0 && local >= std::max(0, out.current_count - std::max(0, near_end));
    return out;
}


// Continuous vertical grid helpers (Library/inline search): fixed columns, visible row window,
// focus-driven scroll offset and bounded next-row prefetch near the bottom visible row.
struct GridWindow {
    int first_row = 0;
    int visible_rows = 0;
    int max_first_row = 0;
    int start_index = 0;
    int end_index = 0;  // exclusive
    int next_row_start = 0;
    int next_row_count = 0;
    bool prefetch_next = false;
};

inline int grid_row_count(int item_count, int columns) {
    if (item_count <= 0 || columns <= 0) return 0;
    return (item_count + columns - 1) / columns;
}

inline int grid_max_scroll_row(int item_count, int columns, int visible_rows) {
    if (visible_rows <= 0) return 0;
    return std::max(0, grid_row_count(item_count, columns) - visible_rows);
}

// Minimal scroll update that keeps `focus_index` fully visible without jumping when possible.
inline int grid_scroll_row_for_focus(int scroll_row, int focus_index, int item_count, int columns,
                                     int visible_rows) {
    if (item_count <= 0 || columns <= 0 || visible_rows <= 0) return 0;
    const int max_scroll = grid_max_scroll_row(item_count, columns, visible_rows);
    int scroll = std::clamp(scroll_row, 0, max_scroll);
    const int focus = std::clamp(focus_index, 0, item_count - 1);
    const int focus_row = focus / columns;
    if (focus_row < scroll) scroll = focus_row;
    else if (focus_row >= scroll + visible_rows) scroll = focus_row - visible_rows + 1;
    return std::clamp(scroll, 0, max_scroll);
}

// Same-column Up/Down target; -1 means the caller handles moving out of the grid (e.g. filters).
inline int grid_vertical_focus(int focus_index, int item_count, int columns, int direction) {
    if (item_count <= 0 || columns <= 0) return -1;
    const int focus = std::clamp(focus_index, 0, item_count - 1);
    const int row = focus / columns;
    const int col = focus % columns;
    const int rows = grid_row_count(item_count, columns);
    if (direction < 0) return row > 0 ? (row - 1) * columns + col : -1;
    if (row + 1 >= rows) return focus;
    const int target_row = row + 1;
    const int remaining = item_count - target_row * columns;
    return target_row * columns + std::min(col, remaining - 1);
}

struct GridPageStep {
    int focus_index = 0;
    int scroll_row = 0;
};

// PageUp/PageDown jumps the viewport by `visible_rows` and keeps the current column when possible.
inline GridPageStep grid_page_step(int focus_index, int item_count, int columns, int visible_rows,
                                   int scroll_row, int direction) {
    GridPageStep out;
    if (item_count <= 0 || columns <= 0 || visible_rows <= 0) return out;
    const int focus = std::clamp(focus_index, 0, item_count - 1);
    const int rows = grid_row_count(item_count, columns);
    const int max_scroll = std::max(0, rows - visible_rows);
    const int dir = direction >= 0 ? 1 : -1;
    const int row = focus / columns;
    const int col = focus % columns;
    const int target_row = std::clamp(row + dir * visible_rows, 0, rows - 1);
    const int remaining = item_count - target_row * columns;
    out.focus_index = target_row * columns + std::min(col, remaining - 1);
    out.scroll_row = std::clamp(scroll_row + dir * visible_rows, 0, max_scroll);
    return out;
}

// Visible window + next-row lookahead once focus reaches the near-bottom row.
inline GridWindow grid_window(int focus_index, int item_count, int columns, int visible_rows,
                              int scroll_row, int lookahead_rows = 1, int near_bottom_rows = 1) {
    GridWindow out;
    if (item_count <= 0 || columns <= 0 || visible_rows <= 0) return out;
    out.visible_rows = visible_rows;
    out.max_first_row = grid_max_scroll_row(item_count, columns, visible_rows);
    int first = std::clamp(scroll_row, 0, out.max_first_row);
    if (focus_index >= 0) first = grid_scroll_row_for_focus(first, focus_index, item_count, columns, visible_rows);
    out.first_row = first;
    out.start_index = first * columns;
    out.end_index = std::min(item_count, (first + visible_rows) * columns);
    if (focus_index < 0) return out;
    const int focus = std::clamp(focus_index, 0, item_count - 1);
    const int focus_row = focus / columns;
    const int local_row = focus_row - first;
    const int near = std::clamp(near_bottom_rows, 1, visible_rows);
    if (local_row < visible_rows - near) return out;
    out.next_row_start = (first + visible_rows) * columns;
    if (out.next_row_start >= item_count) return out;
    out.next_row_count = std::min(std::max(0, lookahead_rows) * columns, item_count - out.next_row_start);
    out.prefetch_next = out.next_row_count > 0;
    return out;
}

}  // namespace xs::application
