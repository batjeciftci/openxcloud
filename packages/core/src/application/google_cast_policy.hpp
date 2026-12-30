// Pure application policy and UI state machines for native Google Cast picker and controller.
// Pure C++17: no SDL, OS, socket, OpenSSL, JSON, thread, chrono, atomic or wire headers.
#pragma once

#include <cstdint>
#include <string>
#include <utility>

#include "domain/google_cast.hpp"
#include "domain/input.hpp"

namespace xs::application {

enum class GoogleCastRpcOp : uint8_t {
    None = 0,
    Discover = 1,
    StartSession = 2,
};

struct GoogleCastRpcCancelPlan {
    bool bump_generation = false;
    bool set_cancel_flag = false;
    bool clear_queued_result = false;
    bool clear_pending_launch = false;
};

// Closing the Google Cast Picker modal always invalidates any in-flight discovery or launch so
// a late completion can never hijack the UI or start a stale Cast session.
inline GoogleCastRpcCancelPlan plan_close_google_cast_modal(bool rpc_running,
                                                            bool has_queued_result) {
    GoogleCastRpcCancelPlan plan;
    plan.bump_generation = true;
    plan.set_cancel_flag = rpc_running;
    plan.clear_queued_result = has_queued_result;
    plan.clear_pending_launch = true;
    return plan;
}

// Backgrounding the app cancels any in-flight picker discovery or launch without tearing down an
// already-streaming Cast session (which instead neutralizes gamepad input immediately).
inline GoogleCastRpcCancelPlan plan_background_google_cast_cancel(bool rpc_running,
                                                                  GoogleCastRpcOp active_op,
                                                                  bool has_queued_result) {
    GoogleCastRpcCancelPlan plan;
    const bool modal_op = (active_op == GoogleCastRpcOp::Discover ||
                           active_op == GoogleCastRpcOp::StartSession);
    plan.bump_generation = rpc_running || has_queued_result;
    plan.set_cancel_flag = rpc_running && modal_op;
    plan.clear_queued_result = has_queued_result;
    plan.clear_pending_launch = true;
    return plan;
}

// Guard ensuring stale post-cancel, post-close, or backgrounded RPC results are never applied.
inline bool should_apply_google_cast_result(uint32_t result_gen, uint32_t current_gen,
                                            bool app_backgrounded, bool modal_open) {
    return result_gen == current_gen && !app_backgrounded && modal_open;
}

enum class GoogleCastControllerAction : uint8_t {
    None = 0,
    OpenConfirm = 1,
    CloseConfirm = 2,
    StopConfirmed = 3,
};

struct GoogleCastControllerUiState {
    bool active = false;
    std::string device_name;
    std::string title;
    cast::CastInputRoute input_route = cast::CastInputRoute::LocalUdp;
    int idle_warning_seconds = 0;
    bool confirm_open = false;
    int confirm_focus = 1;  // 0 = Stop, 1 = Keep playing (safe default)

    void enter(std::string dev_name, std::string target_title,
               cast::CastInputRoute route = cast::CastInputRoute::LocalUdp) {
        active = true;
        device_name = std::move(dev_name);
        title = std::move(target_title);
        input_route = route;
        idle_warning_seconds = 0;
        confirm_open = false;
        confirm_focus = 1;
    }

    bool exit() {
        const bool was_active = active;
        active = false;
        device_name.clear();
        title.clear();
        input_route = cast::CastInputRoute::LocalUdp;
        idle_warning_seconds = 0;
        confirm_open = false;
        confirm_focus = 1;
        return was_active;
    }

    GoogleCastControllerAction open_confirm() {
        if (!active || confirm_open) return GoogleCastControllerAction::None;
        confirm_open = true;
        confirm_focus = 1;
        return GoogleCastControllerAction::OpenConfirm;
    }

    GoogleCastControllerAction handle_action(UiAction k) {
        if (!active) return GoogleCastControllerAction::None;
        if (!confirm_open) {
            if (k == UiAction::Back || k == UiAction::Exit || k == UiAction::Menu) {
                confirm_open = true;
                confirm_focus = 1;
                return GoogleCastControllerAction::OpenConfirm;
            }
            return GoogleCastControllerAction::None;
        }
        if (k == UiAction::Back || k == UiAction::Exit) {
            confirm_open = false;
            confirm_focus = 1;
            return GoogleCastControllerAction::CloseConfirm;
        }
        if (k == UiAction::Confirm) {
            if (confirm_focus == 0) return GoogleCastControllerAction::StopConfirmed;
            confirm_open = false;
            confirm_focus = 1;
            return GoogleCastControllerAction::CloseConfirm;
        }
        if (k == UiAction::Up || k == UiAction::Left) {
            confirm_focus = 0;
        } else if (k == UiAction::Down || k == UiAction::Right) {
            confirm_focus = 1;
        }
        return GoogleCastControllerAction::None;
    }

    // Applies an asynchronous status update from GoogleCastPort.
    // Returns true when the active session ended remotely (Error or Idle).
    bool apply_status(const cast::CastSessionStatus &st) {
        if (!active) return false;
        input_route = st.input_route;
        idle_warning_seconds = st.idle_warning_seconds;
        if (st.state == cast::CastSessionState::Error ||
            st.state == cast::CastSessionState::Idle) {
            return true;
        }
        return false;
    }
};

}  // namespace xs::application
