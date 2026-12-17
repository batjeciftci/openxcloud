// Pure shell focus normalization for Home/Consoles D-pad invariants.
// An empty shell screen must always expose the header as a visible focus target; overlays and
// modal dialogs own focus while open and restore it when they close.
#pragma once

#include <algorithm>

namespace xs::application {

enum class ShellFocusScreen { Home, Library, Consoles, Other };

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
            s.consoles_focus = 0;
            s.consoles_saved_focus = 0;
            if (!s.modal_open) {
                s.header_focused = true;
                s.header_cursor = s.consoles_header_cursor;
            }
        } else {
            s.consoles_focus = std::clamp(s.consoles_focus, 0, s.consoles_count - 1);
            s.consoles_saved_focus = std::clamp(s.consoles_saved_focus, 0, s.consoles_count - 1);
        }
    }
}

}  // namespace xs::application
