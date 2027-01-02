// Pure C++17 2D spatial navigation state machines for Settings, Guide drawer, Top Shell Header,
// LB/RB top-section switching, and Search On-Screen Keyboard. Zero SDL or OS headers; shared
// identically by the TV shell and deterministic host unit tests.
#pragma once

#include <algorithm>
#include <vector>

#include "domain/input.hpp"

namespace xs::application {

// ---- Top Shell Sections & Spatially Aligned Header Mapping -----------------------------------

enum class TopShellSection : int {
    Home = 0,
    Library = 1,
    Search = 2,
    Consoles = 3,
    Count = 4
};

inline TopShellSection next_top_shell_section(TopShellSection current, int dir) {
    constexpr int kCount = static_cast<int>(TopShellSection::Count);
    const int cur = std::clamp(static_cast<int>(current), 0, kCount - 1);
    const int step = dir >= 0 ? 1 : -1;
    return static_cast<TopShellSection>((cur + step + kCount) % kCount);
}

// Header horizontal movement clamped strictly at [0, count - 1] (no wrap across screen edges).
inline int step_header_cursor(int cursor, int dir, int count = 7) {
    if (count <= 0) return 0;
    const int cur = std::clamp(cursor, 0, count - 1);
    if (dir < 0) return std::max(0, cur - 1);
    if (dir > 0) return std::min(count - 1, cur + 1);
    return cur;
}

// Maps Home Jump-back-in 1-based slot (1..6) monotonically across header icons
// {1: Home, 2: Library, 3: Search, 4: Consoles, 5: Controllers, 6: Profile}.
inline int header_cursor_for_home_jump(int jump_slot_1based) {
    return std::clamp(jump_slot_1based, 1, 6);
}

// Maps Home 3-wide lower shelf index (0..N) onto header icons {Home(1), Search(3), Consoles(4)}.
inline int header_cursor_for_home_lower(int lower_focus) {
    const int col = std::max(0, lower_focus) % 3;
    if (col == 0) return 1;  // Home
    if (col == 1) return 3;  // Search
    return 4;                // Consoles
}

// Maps Consoles 6-column slot (0..5) onto its active icon on left/center and right utility icons.
inline int header_cursor_for_consoles_slot(int col_in_page) {
    if (col_in_page <= 3) return 4;  // Consoles
    if (col_in_page == 4) return 5;  // Controllers
    return 6;                        // Profile
}

// ---- Settings Two-State Xbox/PS5 Navigation --------------------------------------------------

struct SettingsRowMeta {
    int group = 0;
    bool action = false;
    bool toggle = false;
};

struct SettingsNavState {
    int category = 0;
    int focus = 0;
    bool category_focus = false;
    bool editing = false;
};

enum class SettingsNavOutcome {
    None,
    CyclePrev,
    CycleNext,
    ToggleImmediate,
    TriggerAction,
    CloseSettings
};

inline int first_setting_row_in_group(const std::vector<SettingsRowMeta> &rows, int group) {
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        if (rows[static_cast<size_t>(i)].group == group) return i;
    }
    return -1;
}

inline int last_setting_row_in_group(const std::vector<SettingsRowMeta> &rows, int group) {
    int last = -1;
    for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
        if (rows[static_cast<size_t>(i)].group == group) last = i;
    }
    return last;
}

inline int wrap_setting_group(const std::vector<SettingsRowMeta> &rows, int from, int dir,
                              int category_count) {
    if (category_count <= 0) return 0;
    const int step = dir >= 0 ? 1 : -1;
    for (int i = 1; i <= category_count; ++i) {
        const int g = ((from + step * i) % category_count + category_count) % category_count;
        if (first_setting_row_in_group(rows, g) >= 0) return g;
    }
    return std::clamp(from, 0, category_count - 1);
}

inline int clamp_setting_group_step(const std::vector<SettingsRowMeta> &rows, int from, int dir,
                                    int category_count) {
    if (category_count <= 0) return 0;
    const int cur = std::clamp(from, 0, category_count - 1);
    const int step = dir >= 0 ? 1 : -1;
    for (int g = cur + step; g >= 0 && g < category_count; g += step) {
        if (first_setting_row_in_group(rows, g) >= 0) return g;
    }
    return cur;
}

inline SettingsNavOutcome step_settings_navigation(SettingsNavState &s,
                                                   const std::vector<SettingsRowMeta> &rows,
                                                   int category_count, UiAction action) {
    if (action == UiAction::Exit || action == UiAction::Menu) {
        s.editing = false;
        return SettingsNavOutcome::CloseSettings;
    }
    if (action == UiAction::Back) {
        if (s.editing) {
            s.editing = false;
            return SettingsNavOutcome::None;
        }
        if (!s.category_focus) {
            s.category_focus = true;
            return SettingsNavOutcome::None;
        }
        return SettingsNavOutcome::CloseSettings;
    }
    if (rows.empty() || category_count <= 0) return SettingsNavOutcome::None;

    if (action == UiAction::PageUp || action == UiAction::PageDown) {
        s.editing = false;
        s.category = wrap_setting_group(rows, s.category, action == UiAction::PageDown ? 1 : -1,
                                        category_count);
        s.category_focus = false;
        const int first = first_setting_row_in_group(rows, s.category);
        if (first >= 0) s.focus = first;
        return SettingsNavOutcome::None;
    }

    s.category = std::clamp(s.category, 0, category_count - 1);
    int first = first_setting_row_in_group(rows, s.category);
    if (first < 0) {
        s.focus = std::clamp(s.focus, 0, static_cast<int>(rows.size()) - 1);
        s.category = std::clamp(rows[static_cast<size_t>(s.focus)].group, 0, category_count - 1);
        first = first_setting_row_in_group(rows, s.category);
    }
    const int last = last_setting_row_in_group(rows, s.category);

    if (s.category_focus) {
        s.editing = false;
        if (action == UiAction::Up || action == UiAction::Down) {
            const int next_cat = clamp_setting_group_step(rows, s.category,
                                                          action == UiAction::Down ? 1 : -1,
                                                          category_count);
            if (next_cat != s.category) {
                s.category = next_cat;
                const int nf = first_setting_row_in_group(rows, s.category);
                if (nf >= 0) s.focus = nf;
            }
        } else if (action == UiAction::Right || action == UiAction::Confirm) {
            s.category_focus = false;
            if (s.focus < first || s.focus > last ||
                rows[static_cast<size_t>(s.focus)].group != s.category) {
                s.focus = std::max(0, first);
            }
        }
        return SettingsNavOutcome::None;
    }

    if (s.focus < first || s.focus > last ||
        rows[static_cast<size_t>(s.focus)].group != s.category) {
        s.focus = std::max(0, first);
    }
    const SettingsRowMeta &row = rows[static_cast<size_t>(s.focus)];

    auto step_row_vertical = [&](int dir) {
        if (dir < 0) {
            if (s.focus <= first) return;  // clamp at row 0; never jump sideways to sidebar
            for (int i = s.focus - 1; i >= first; --i) {
                if (rows[static_cast<size_t>(i)].group == s.category) {
                    s.focus = i;
                    return;
                }
            }
        } else if (dir > 0) {
            if (s.focus >= last) return;
            for (int i = s.focus + 1; i <= last; ++i) {
                if (rows[static_cast<size_t>(i)].group == s.category) {
                    s.focus = i;
                    return;
                }
            }
        }
    };

    if (s.editing) {
        if (row.action || row.toggle) {
            s.editing = false;
        } else {
            if (action == UiAction::Left) return SettingsNavOutcome::CyclePrev;
            if (action == UiAction::Right) return SettingsNavOutcome::CycleNext;
            if (action == UiAction::Confirm) {
                s.editing = false;
                return SettingsNavOutcome::None;
            }
            if (action == UiAction::Up) {
                s.editing = false;
                step_row_vertical(-1);
                return SettingsNavOutcome::None;
            }
            if (action == UiAction::Down) {
                s.editing = false;
                step_row_vertical(1);
                return SettingsNavOutcome::None;
            }
            return SettingsNavOutcome::None;
        }
    }

    switch (action) {
        case UiAction::Up:
            step_row_vertical(-1);
            return SettingsNavOutcome::None;
        case UiAction::Down:
            step_row_vertical(1);
            return SettingsNavOutcome::None;
        case UiAction::Left:
            s.category_focus = true;
            return SettingsNavOutcome::None;
        case UiAction::Right:
            // Never accidentally trigger actions or cycle values without entering edit mode.
            return SettingsNavOutcome::None;
        case UiAction::Confirm:
            if (row.action) return SettingsNavOutcome::TriggerAction;
            if (row.toggle) return SettingsNavOutcome::ToggleImmediate;
            s.editing = true;
            return SettingsNavOutcome::None;
        default:
            return SettingsNavOutcome::None;
    }
}

// ---- Guide Drawer Strict 2D Navigation -------------------------------------------------------

namespace guide_nav {
constexpr int kTabPrimary = 0;
constexpr int kTabCount = 3;
constexpr int kItemProfile = 0;
constexpr int kItemLastPlayed = 1;
constexpr int kItemHome = 2;
constexpr int kItemSearch = 6;
constexpr int kDockFirst = 7;   // Controllers
constexpr int kDockLast = 10;   // Quit
constexpr int kDockCount = 4;
}  // namespace guide_nav

struct GuideNavState {
    int tab = guide_nav::kTabPrimary;
    bool tab_bar_focused = false;
    int focus = guide_nav::kItemHome;
    int saved_dock_index = 0;  // 0..3
    int social_scroll = 0;
};

enum class GuideNavOutcome {
    None,
    CloseGuide,
    SwitchTab,
    ActivateItem
};

inline GuideNavOutcome step_guide_navigation(GuideNavState &s, UiAction action, bool has_last_played,
                                             int social_total = 0, int social_visible = 1) {
    if (action == UiAction::Back || action == UiAction::Exit) {
        s.tab_bar_focused = false;
        return GuideNavOutcome::CloseGuide;
    }
    if (action == UiAction::PageUp || action == UiAction::PageDown) {
        const int dir = action == UiAction::PageDown ? 1 : -1;
        s.tab = (s.tab + dir + guide_nav::kTabCount) % guide_nav::kTabCount;
        s.social_scroll = 0;
        return GuideNavOutcome::SwitchTab;
    }
    if (s.tab_bar_focused) {
        if (action == UiAction::Left || action == UiAction::Right) {
            const int next_tab = std::clamp(s.tab + (action == UiAction::Right ? 1 : -1), 0,
                                            guide_nav::kTabCount - 1);
            if (next_tab != s.tab) {
                s.tab = next_tab;
                s.social_scroll = 0;
                return GuideNavOutcome::SwitchTab;
            }
        } else if (action == UiAction::Down || action == UiAction::Confirm) {
            s.tab_bar_focused = false;
            if (s.tab == guide_nav::kTabPrimary) s.focus = guide_nav::kItemProfile;
        }
        return GuideNavOutcome::None;
    }
    if (s.tab != guide_nav::kTabPrimary) {
        const int max_scroll = std::max(0, social_total - std::max(1, social_visible));
        if (action == UiAction::Up) {
            if (s.social_scroll > 0) s.social_scroll = std::clamp(s.social_scroll - 1, 0, max_scroll);
            else s.tab_bar_focused = true;
        } else if (action == UiAction::Down) {
            s.social_scroll = std::clamp(s.social_scroll + 1, 0, max_scroll);
        } else if (action == UiAction::Right) {
            s.tab_bar_focused = false;
            return GuideNavOutcome::CloseGuide;
        }
        return GuideNavOutcome::None;
    }

    const bool in_dock = s.focus >= guide_nav::kDockFirst && s.focus <= guide_nav::kDockLast;
    if (in_dock) {
        s.saved_dock_index = std::clamp(s.focus - guide_nav::kDockFirst, 0, guide_nav::kDockCount - 1);
        switch (action) {
            case UiAction::Left:
                if (s.focus > guide_nav::kDockFirst) {
                    s.focus--;
                    s.saved_dock_index = s.focus - guide_nav::kDockFirst;
                }
                return GuideNavOutcome::None;
            case UiAction::Right:
                if (s.focus < guide_nav::kDockLast) {
                    s.focus++;
                    s.saved_dock_index = s.focus - guide_nav::kDockFirst;
                }
                return GuideNavOutcome::None;
            case UiAction::Up:
                s.focus = guide_nav::kItemSearch;
                return GuideNavOutcome::None;
            case UiAction::Down:
                return GuideNavOutcome::None;
            case UiAction::Confirm:
                return GuideNavOutcome::ActivateItem;
            default:
                return GuideNavOutcome::None;
        }
    }

    // Primary vertical list: Profile(0) .. Search(6).
    s.focus = std::clamp(s.focus, guide_nav::kItemProfile, guide_nav::kItemSearch);
    if (s.focus == guide_nav::kItemLastPlayed && !has_last_played) s.focus = guide_nav::kItemHome;
    switch (action) {
        case UiAction::Up:
            if (s.focus == guide_nav::kItemProfile) {
                s.tab_bar_focused = true;
            } else {
                int next = s.focus - 1;
                if (next == guide_nav::kItemLastPlayed && !has_last_played) next--;
                s.focus = std::max(guide_nav::kItemProfile, next);
            }
            return GuideNavOutcome::None;
        case UiAction::Down:
            if (s.focus == guide_nav::kItemSearch) {
                s.focus = guide_nav::kDockFirst + std::clamp(s.saved_dock_index, 0, guide_nav::kDockCount - 1);
            } else {
                int next = s.focus + 1;
                if (next == guide_nav::kItemLastPlayed && !has_last_played) next++;
                s.focus = std::min(guide_nav::kItemSearch, next);
            }
            return GuideNavOutcome::None;
        case UiAction::Right:
            s.tab_bar_focused = false;
            return GuideNavOutcome::CloseGuide;
        case UiAction::Left:
            return GuideNavOutcome::None;
        case UiAction::Confirm:
            return GuideNavOutcome::ActivateItem;
        default:
            return GuideNavOutcome::None;
    }
}

// ---- Search On-Screen Keyboard 2D Navigation -------------------------------------------------

enum class OskNavOutcome {
    Stay,
    ExitToSearchCapsule,
    ExitToFirstResult
};

struct OskNavResult {
    OskNavOutcome outcome = OskNavOutcome::Stay;
    int key_focus = 0;
};

inline OskNavResult step_osk_navigation(int key_focus, const std::vector<int> &row_sizes,
                                        UiAction action, bool has_results) {
    OskNavResult out;
    int total = 0;
    for (int sz : row_sizes) total += std::max(0, sz);
    if (row_sizes.empty() || total <= 0) return out;

    const int cur = std::clamp(key_focus, 0, total - 1);
    out.key_focus = cur;
    if (action == UiAction::Back || action == UiAction::Exit) {
        out.outcome = OskNavOutcome::ExitToSearchCapsule;
        return out;
    }

    int row = 0, col = 0, base = 0;
    for (size_t r = 0; r < row_sizes.size(); ++r) {
        const int sz = std::max(0, row_sizes[r]);
        if (cur < base + sz) {
            row = static_cast<int>(r);
            col = cur - base;
            break;
        }
        base += sz;
    }
    auto row_start = [&](int r) {
        int s = 0;
        for (int i = 0; i < r; ++i) s += std::max(0, row_sizes[static_cast<size_t>(i)]);
        return s;
    };
    const int row_len = std::max(0, row_sizes[static_cast<size_t>(row)]);
    const int last_row = static_cast<int>(row_sizes.size()) - 1;

    switch (action) {
        case UiAction::Left:
            if (col > 0) out.key_focus = cur - 1;
            break;
        case UiAction::Right:
            if (col + 1 < row_len) out.key_focus = cur + 1;
            break;
        case UiAction::Up:
            if (row == 0) {
                out.outcome = OskNavOutcome::ExitToSearchCapsule;
            } else {
                const int nr = row - 1;
                const int nlen = std::max(1, row_sizes[static_cast<size_t>(nr)]);
                out.key_focus = row_start(nr) + std::min(col, nlen - 1);
            }
            break;
        case UiAction::Down:
            if (row == last_row) {
                if (has_results) out.outcome = OskNavOutcome::ExitToFirstResult;
            } else {
                const int nr = row + 1;
                const int nlen = std::max(1, row_sizes[static_cast<size_t>(nr)]);
                out.key_focus = row_start(nr) + std::min(col, nlen - 1);
            }
            break;
        default:
            break;
    }
    return out;
}

// ---- Library Filter Tabs + Filter/Sort Row 2D Navigation -------------------------------------

namespace library_filter_nav {
constexpr int kRecent = 0;
constexpr int kAll = 1;
constexpr int kGamePass = 2;
constexpr int kCloud = 3;
constexpr int kFreeToPlay = 4;
constexpr int kOwned = 5;
constexpr int kFavorites = 6;
constexpr int kSort = 7;
constexpr int kTouch = 8;
constexpr int kMouseKeyboard = 9;
constexpr int kGenre = 10;
constexpr int kCount = 11;
}  // namespace library_filter_nav

enum class LibraryFilterNavOutcome {
    Stay,
    FocusHeader,
    FocusSearch,
    FocusGrid,
    Activate
};

struct LibraryFilterNavResult {
    LibraryFilterNavOutcome outcome = LibraryFilterNavOutcome::Stay;
    int cursor = library_filter_nav::kAll;
};

// Visual rows on Library:
//   Row 0 (top tabs):       {Recent(0), All(1), Owned(5)}
//   Row 1 (filter/sort):    {GamePass(2), Cloud(3), FreeToPlay(4), Favorites(6), Sort(7)}
//   Row 2 (input & genre):  {Touch(8), MouseKeyboard(9), Genre(10)}
inline LibraryFilterNavResult step_library_filter_navigation(int cursor, UiAction action,
                                                             bool search_mode, bool has_titles) {
    static constexpr int kRow0[3] = {library_filter_nav::kRecent, library_filter_nav::kAll,
                                     library_filter_nav::kOwned};
    static constexpr int kRow1[5] = {library_filter_nav::kGamePass, library_filter_nav::kCloud,
                                     library_filter_nav::kFreeToPlay, library_filter_nav::kFavorites,
                                     library_filter_nav::kSort};
    static constexpr int kRow2[3] = {library_filter_nav::kTouch, library_filter_nav::kMouseKeyboard,
                                     library_filter_nav::kGenre};
    int row = 0, col = 0;
    bool found = false;
    for (int i = 0; i < 3; ++i) {
        if (cursor == kRow0[i]) {
            row = 0;
            col = i;
            found = true;
            break;
        }
    }
    if (!found) {
        for (int i = 0; i < 5; ++i) {
            if (cursor == kRow1[i]) {
                row = 1;
                col = i;
                found = true;
                break;
            }
        }
    }
    if (!found) {
        for (int i = 0; i < 3; ++i) {
            if (cursor == kRow2[i]) {
                row = 2;
                col = i;
                found = true;
                break;
            }
        }
    }
    if (!found) {
        row = 0;
        col = 1;
    }

    auto cell_at = [](int r, int c) {
        if (r == 0) return kRow0[std::clamp(c, 0, 2)];
        if (r == 1) return kRow1[std::clamp(c, 0, 4)];
        return kRow2[std::clamp(c, 0, 2)];
    };
    const int row_len = (row == 1) ? 5 : 3;

    LibraryFilterNavResult out;
    out.cursor = cell_at(row, col);
    switch (action) {
        case UiAction::Left:
            if (col > 0) out.cursor = cell_at(row, col - 1);
            break;
        case UiAction::Right:
            if (col + 1 < row_len) out.cursor = cell_at(row, col + 1);
            break;
        case UiAction::Up:
            if (row == 2) {
                out.cursor = cell_at(1, col);
            } else if (row == 1) {
                out.cursor = cell_at(0, std::min(col, 2));
            } else {
                out.outcome = search_mode ? LibraryFilterNavOutcome::FocusSearch
                                          : LibraryFilterNavOutcome::FocusHeader;
            }
            break;
        case UiAction::Down:
            if (row == 0) {
                out.cursor = cell_at(1, col);
            } else if (row == 1) {
                out.cursor = cell_at(2, std::min(col, 2));
            } else if (has_titles) {
                out.outcome = LibraryFilterNavOutcome::FocusGrid;
            }
            break;
        case UiAction::Confirm:
            out.outcome = LibraryFilterNavOutcome::Activate;
            break;
        default:
            break;
    }
    return out;
}

// ---- Library Back Shortcut -------------------------------------------------------------------

enum class LibraryBackAction {
    ExitToHome,
    ClearQuery,
    JumpToFilters
};

// Resolves UiAction::Back on the Library screen (with OSK closed):
// - On search capsule with a non-empty query: clear query first.
// - Mid-scroll in Library grid (not search_mode, focus >= 1, scroll_row > 0): jump to filters.
// - Otherwise (already on filters or at scroll_row == 0): exit to Home.
inline LibraryBackAction resolve_library_back_action(int focus, int scroll_row, bool search_mode,
                                                     bool query_non_empty, int search_focus_id) {
    if (focus == search_focus_id && query_non_empty) return LibraryBackAction::ClearQuery;
    if (!search_mode && focus >= 1 && scroll_row > 0) return LibraryBackAction::JumpToFilters;
    return LibraryBackAction::ExitToHome;
}

// ---- Two-Button Modal / Confirmation Dialog Navigation ---------------------------------------

// Steps focus across a 2-button dialog (index 0 = primary/top/left, index 1 = secondary/bottom/right).
// Vertical modals map Up -> 0 and Down -> 1 directly, while Left/Right toggle for remote muscle memory.
// Horizontal dialogs map Left -> 0 and Right -> 1 directly, while Up/Down toggle.
inline int step_two_button_dialog_focus(int current_focus, UiAction action, bool vertical = true) {
    const int cur = std::clamp(current_focus, 0, 1);
    if (vertical) {
        switch (action) {
            case UiAction::Up: return 0;
            case UiAction::Down: return 1;
            case UiAction::Left:
            case UiAction::Right: return cur ^ 1;
            default: return cur;
        }
    }
    switch (action) {
        case UiAction::Left: return 0;
        case UiAction::Right: return 1;
        case UiAction::Up:
        case UiAction::Down: return cur ^ 1;
        default: return cur;
    }
}

inline constexpr int64_t kTvApprovalAllowArmDelayMs = 400;

enum class TvApprovalModalOutcome : uint8_t {
    None = 0,
    Allow,
    Decline,
};

// Horizontal 2-button TV Cast approval popup: 0 = Allow (initial focus), 1 = Decline.
// Left/Right moves between Allow and Decline; Back/Exit always declines immediately.
// Confirm on Allow requires >= 400 ms elapsed since modal open to block accidental presses.
inline TvApprovalModalOutcome step_tv_approval_modal(
    int &focus, UiAction action, int64_t elapsed_ms = kTvApprovalAllowArmDelayMs) {
    focus = std::clamp(focus, 0, 1);
    if (action == UiAction::Back || action == UiAction::Exit) {
        return TvApprovalModalOutcome::Decline;
    }
    if (action == UiAction::Confirm) {
        if (focus == 0) {
            return elapsed_ms >= kTvApprovalAllowArmDelayMs ? TvApprovalModalOutcome::Allow
                                                            : TvApprovalModalOutcome::None;
        }
        return TvApprovalModalOutcome::Decline;
    }
    if (action == UiAction::Left || action == UiAction::Right || action == UiAction::Up ||
        action == UiAction::Down) {
        focus = step_two_button_dialog_focus(focus, action, /*vertical=*/false);
    }
    return TvApprovalModalOutcome::None;
}

}  // namespace xs::application
