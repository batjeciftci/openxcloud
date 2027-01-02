// Pure focus navigation over a list/grid: semantic UiActions -> next focus index, plus gamepad
// report gating between UI navigation and active streaming.
#pragma once

#include "domain/input.hpp"

namespace xs::application {

// Returns focus in [0, count) or -1 when count <= 0. `columns` > 1 enables 2D grid movement.
inline int navigate_focus(int focus, int count, UiAction action, int columns = 1) {
    if (count <= 0) return -1;
    if (focus < 0 || focus >= count) focus = 0;
    const int cols = columns > 0 ? columns : 1;
    switch (action) {
        case UiAction::Left:
        case UiAction::Back: return focus > 0 ? focus - 1 : 0;
        case UiAction::Right:
        case UiAction::Confirm: return focus + 1 < count ? focus + 1 : focus;
        case UiAction::Up: return focus - cols >= 0 ? focus - cols : focus;
        case UiAction::Down: return focus + cols < count ? focus + cols : focus;
        case UiAction::PageUp: return focus - cols >= 0 ? focus - cols : 0;
        case UiAction::PageDown: return focus + cols < count ? focus + cols : count - 1;
        default: return focus;
    }
}

namespace signin_focus {
constexpr int kOpenBrowser = 0;
constexpr int kCancel = 1;
constexpr int kDiagnostics = 2;
}  // namespace signin_focus

inline int normalize_signin_focus(int focus, bool can_open_browser, bool can_cancel) {
    if (focus == signin_focus::kOpenBrowser && can_open_browser) return focus;
    if (focus == signin_focus::kCancel && can_cancel) return focus;
    if (focus == signin_focus::kDiagnostics) return focus;
    if (can_open_browser) return signin_focus::kOpenBrowser;
    if (can_cancel) return signin_focus::kCancel;
    return signin_focus::kDiagnostics;
}

inline int step_signin_focus(int focus, bool can_open_browser, bool can_cancel, UiAction action) {
    const int cur = normalize_signin_focus(focus, can_open_browser, can_cancel);
    if (can_open_browser && can_cancel) {
        if (cur == signin_focus::kOpenBrowser) {
            return (action == UiAction::Down || action == UiAction::Right) ? signin_focus::kCancel : cur;
        }
        if (cur == signin_focus::kCancel) {
            if (action == UiAction::Up) return signin_focus::kOpenBrowser;
            if (action == UiAction::Right || action == UiAction::Down) return signin_focus::kDiagnostics;
            return cur;
        }
        if (action == UiAction::Up) return signin_focus::kOpenBrowser;
        if (action == UiAction::Left) return signin_focus::kCancel;
        return cur;
    }
    if (can_open_browser) {
        if (cur == signin_focus::kOpenBrowser &&
            (action == UiAction::Down || action == UiAction::Right)) {
            return signin_focus::kDiagnostics;
        }
        if (cur == signin_focus::kDiagnostics &&
            (action == UiAction::Up || action == UiAction::Left)) {
            return signin_focus::kOpenBrowser;
        }
        return cur;
    }
    if (can_cancel) {
        if (cur == signin_focus::kCancel &&
            (action == UiAction::Right || action == UiAction::Down)) {
            return signin_focus::kDiagnostics;
        }
        if (cur == signin_focus::kDiagnostics &&
            (action == UiAction::Left || action == UiAction::Up)) {
            return signin_focus::kCancel;
        }
        return cur;
    }
    return signin_focus::kDiagnostics;
}

inline int error_diagnostics_focus(bool has_alt) { return has_alt ? 2 : 1; }

inline int normalize_error_focus(int focus, bool has_alt) {
    const int max_idx = error_diagnostics_focus(has_alt);
    if (focus < 0) return 0;
    if (focus > max_idx) return max_idx;
    return focus;
}

inline int step_error_focus(int focus, bool has_alt, UiAction action) {
    const int cur = normalize_error_focus(focus, has_alt);
    if (!has_alt) {
        if (action == UiAction::Down || action == UiAction::Right) return 1;
        if (action == UiAction::Up || action == UiAction::Left) return 0;
        return cur;
    }
    if (cur == 0) {
        return (action == UiAction::Down || action == UiAction::Right) ? 1 : 0;
    }
    if (cur == 1) {
        if (action == UiAction::Up) return 0;
        if (action == UiAction::Right || action == UiAction::Down) return 2;
        return 1;
    }
    if (action == UiAction::Up) return 0;
    if (action == UiAction::Left) return 1;
    return 2;
}

}  // namespace xs::application
