// Pure Home tab-bar navigation: Cloud / Consoles content tabs plus the Settings entry tab.
// The tab bar cursor is 0 (Cloud), 1 (Consoles) or 2 (Settings); content_tab is 0 or 1.
#pragma once

namespace xs::application {

struct HomeTabs {
    int content_tab = 0;  // active content tab: 0 = Cloud, 1 = Consoles
    int cursor = 0;       // focused tab: 0 = Cloud, 1 = Consoles, 2 = Settings
};

enum class HomeTabAction { None, SwitchContent, OpenSettings };

// Left/Right on the tab bar. dir = -1 moves left, +1 moves right.
inline HomeTabAction home_tab_move(HomeTabs &tabs, int dir) {
    int next = tabs.cursor + (dir < 0 ? -1 : 1);
    if (next < 0 || next > 2) return HomeTabAction::None;
    tabs.cursor = next;
    if (next < 2) {
        tabs.content_tab = next;
        return HomeTabAction::SwitchContent;
    }
    return HomeTabAction::None;
}

// Confirm on the tab bar: content tabs activate their tab; Settings opens the Settings screen.
inline HomeTabAction home_tab_confirm(HomeTabs &tabs) {
    if (tabs.cursor == 2) return HomeTabAction::OpenSettings;
    tabs.content_tab = tabs.cursor;
    return HomeTabAction::SwitchContent;
}

}  // namespace xs::application
