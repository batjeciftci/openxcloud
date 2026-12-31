// Single source of truth for In-Stream Guide rows across draw, D-pad, pointer and diagnostics.
// No OS, SDL or platform headers.
#pragma once

#include <cstdint>

#include "domain/input.hpp"

namespace xs::application {

enum class StreamMenuAction : uint8_t {
    ResumeOrXboxHome = 0,
    RestartStream,
    EndSession,
    BrowsePip,
    PerformanceOverlay,
    LocalCoop,
    RestartConsole,
    QuitApp,
};

struct StreamMenuRowSpec {
    StreamMenuAction action;
    const char *diag_id;
    const char *label;
    bool danger;
};

inline constexpr StreamMenuRowSpec kCloudStreamMenuRows[] = {
    {StreamMenuAction::ResumeOrXboxHome, "menu:resume", "Resume game", false},
    {StreamMenuAction::RestartStream, "menu:restart_stream", "Restart stream", false},
    {StreamMenuAction::EndSession, "menu:end_session", "Quit game", true},
    {StreamMenuAction::BrowsePip, "menu:pip", "Browse while playing", false},
    {StreamMenuAction::PerformanceOverlay, "menu:performance_overlay", "Performance overlay", false},
    {StreamMenuAction::LocalCoop, "menu:local_coop", "Local co-op", false},
    {StreamMenuAction::QuitApp, "menu:quit_app", "Quit app", true},
};

inline constexpr StreamMenuRowSpec kRemoteStreamMenuRows[] = {
    {StreamMenuAction::ResumeOrXboxHome, "menu:xbox_home", "Xbox Home button", false},
    {StreamMenuAction::RestartStream, "menu:restart_stream", "Restart stream", false},
    {StreamMenuAction::EndSession, "menu:end_session", "Disconnect console", true},
    {StreamMenuAction::BrowsePip, "menu:pip", "Browse while playing", false},
    {StreamMenuAction::PerformanceOverlay, "menu:performance_overlay", "Performance overlay", false},
    {StreamMenuAction::LocalCoop, "menu:local_coop", "Local co-op", false},
    {StreamMenuAction::RestartConsole, "menu:restart_console", "Restart Xbox", false},
    {StreamMenuAction::QuitApp, "menu:quit_app", "Quit app", true},
};

inline constexpr int kStreamMenuDockCount = 4;

inline constexpr int stream_menu_row_count(bool cloud) {
    return cloud ? static_cast<int>(sizeof(kCloudStreamMenuRows) / sizeof(kCloudStreamMenuRows[0]))
                 : static_cast<int>(sizeof(kRemoteStreamMenuRows) / sizeof(kRemoteStreamMenuRows[0]));
}

inline const StreamMenuRowSpec *stream_menu_rows(bool cloud) {
    return cloud ? kCloudStreamMenuRows : kRemoteStreamMenuRows;
}

inline int stream_menu_row_index(bool cloud, StreamMenuAction action) {
    const int n = stream_menu_row_count(cloud);
    const StreamMenuRowSpec *rows = stream_menu_rows(cloud);
    for (int i = 0; i < n; ++i) {
        if (rows[i].action == action) return i;
    }
    return -1;
}

inline int stream_menu_focus_for_hit(int hit_id, int item_base, int dock_base, bool cloud) {
    const int count = stream_menu_row_count(cloud);
    if (hit_id >= item_base && hit_id < item_base + count) return hit_id - item_base;
    if (hit_id >= dock_base && hit_id < dock_base + kStreamMenuDockCount)
        return count + (hit_id - dock_base);
    return -1;
}

// Accidental-exit guard for shell keys reaching Screen::Streaming while the In-Stream Guide is
// closed: Back/Exit/Menu open the Guide safely instead of firing a hidden menu action or exiting.
enum class ClosedStreamMenuKeyAction : uint8_t { Ignore = 0, OpenMenu = 1 };

inline ClosedStreamMenuKeyAction resolve_closed_stream_menu_key(UiAction action) {
    if (action == UiAction::Menu || action == UiAction::Exit || action == UiAction::Back) {
        return ClosedStreamMenuKeyAction::OpenMenu;
    }
    return ClosedStreamMenuKeyAction::Ignore;
}

}  // namespace xs::application
