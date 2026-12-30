// Pure shell focus normalization for Home/Consoles D-pad invariants.
// An empty shell screen must always expose the header as a visible focus target; overlays and
// modal dialogs own focus while open and restore it when they close.
#pragma once

#include <algorithm>

namespace xs::application {

constexpr int kConsolesFocusRefresh = -1;

enum class ShellFocusScreen { Home, Library, Consoles, Other };

inline int social_visible_rows(int list_h, int item_h, int gap) {
    if (list_h <= 0 || item_h <= 0) return 1;
    return std::max(1, (list_h + gap) / (item_h + gap));
}

inline int clamp_social_scroll(int scroll, int total, int visible) {
    const int max_scroll = std::max(0, total - std::max(1, visible));
    return std::clamp(scroll, 0, max_scroll);
}

struct ConsolesPageWindow {
    int page = 0;
    int start = 0;
    int end = 0;
    int shown = 0;
    bool connect_card_visible = false;
};

struct ConsolesFocusPair {
    int focus = 0;
    int saved_focus = 0;
};

inline ConsolesPageWindow consoles_page_window(int consoles_count, int focus, int saved_focus,
                                               int per_page) {
    ConsolesPageWindow w;
    const int n = std::max(0, consoles_count);
    const int pp = std::max(1, per_page);
    if (n == 0) {
        w.connect_card_visible = true;
        return w;
    }
    const int clamped_saved = std::clamp(saved_focus, 0, n - 1);
    const int anchor = (focus >= 0 && focus < n) ? focus : clamped_saved;
    w.page = anchor / pp;
    w.start = w.page * pp;
    w.end = std::min(n, w.start + pp);
    w.shown = w.end - w.start;
    w.connect_card_visible = w.shown < pp;
    return w;
}

inline ConsolesFocusPair consoles_step_focus(int consoles_count, int focus, int saved_focus,
                                             int per_page, int dir) {
    const int n = std::max(0, consoles_count);
    if (n == 0) return {focus, 0};
    if (focus == kConsolesFocusRefresh) {
        if (dir < 0) return {n - 1, n - 1};
        return {kConsolesFocusRefresh, std::clamp(saved_focus, 0, n - 1)};
    }
    const int cur = std::clamp(focus, 0, n - 1);
    if (dir < 0) {
        const int next = cur > 0 ? cur - 1 : 0;
        return {next, next};
    }
    if (dir > 0) {
        if (cur + 1 < n) return {cur + 1, cur + 1};
        if (consoles_page_window(n, cur, cur, per_page).connect_card_visible)
            return {kConsolesFocusRefresh, cur};
        return {cur, cur};
    }
    return {cur, cur};
}

struct ShellFocusState {
    ShellFocusScreen screen = ShellFocusScreen::Other;
    bool modal_open = false;  // Guide/Profile overlay or confirmation dialog owns input
    bool header_focused = false;
    int header_cursor = 0;
    int home_header_cursor = 0;
    int consoles_header_cursor = 0;
    int home_focus = -2;  // -2 empty/header only, -4 lower row, >=1 jump title
    int home_saved_focus = 1;
    int home_jump_count = 0;
    int home_lower_count = 0;
    int home_lower_focus = 0;
    int consoles_focus = 0;
    int consoles_saved_focus = 0;
    int consoles_count = 0;
    int consoles_per_page = 6;
};

inline void normalize_shell_focus(ShellFocusState &s) {
    if (s.screen == ShellFocusScreen::Home) {
        const int jump = std::max(0, s.home_jump_count);
        const int lower = std::max(0, s.home_lower_count);
        s.home_saved_focus = std::clamp(s.home_saved_focus < 1 ? 1 : s.home_saved_focus, 1,
                                        std::max(1, jump));
        s.home_lower_focus = lower > 0 ? std::clamp(s.home_lower_focus, 0, lower - 1) : 0;
        const bool valid_jump = s.home_focus >= 1 && s.home_focus <= jump;
        const bool valid_lower = s.home_focus == -4 && lower > 0;
        if (!valid_jump && !valid_lower) {
            if (jump > 0) s.home_focus = std::clamp(std::max(1, s.home_saved_focus), 1, jump);
            else if (lower > 0) s.home_focus = -4;
            else s.home_focus = -2;
        }
        if (s.home_focus >= 1 && s.home_focus <= jump) s.home_saved_focus = s.home_focus;
        if (s.home_focus == -2 && !s.modal_open) {
            s.header_focused = true;
            s.header_cursor = s.home_header_cursor;
        }
    } else if (s.screen == ShellFocusScreen::Consoles) {
        if (s.consoles_count <= 0) {
            if (s.consoles_focus == kConsolesFocusRefresh) {
                s.consoles_saved_focus = 0;
            } else {
                s.consoles_focus = 0;
                s.consoles_saved_focus = 0;
                if (!s.modal_open) {
                    s.header_focused = true;
                    s.header_cursor = s.consoles_header_cursor;
                }
            }
        } else {
            if (s.consoles_focus == kConsolesFocusRefresh) {
                s.consoles_saved_focus = std::clamp(s.consoles_saved_focus, 0, s.consoles_count - 1);
                if (!consoles_page_window(s.consoles_count, kConsolesFocusRefresh, s.consoles_saved_focus,
                                          s.consoles_per_page)
                         .connect_card_visible) {
                    s.consoles_focus = s.consoles_saved_focus;
                }
            } else {
                s.consoles_focus = std::clamp(s.consoles_focus, 0, s.consoles_count - 1);
                s.consoles_saved_focus = std::clamp(s.consoles_saved_focus, 0, s.consoles_count - 1);
            }
        }
    }
}

}  // namespace xs::application
