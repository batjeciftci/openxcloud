// Stateful account-switch recovery and SignIn/Error Back-cancel transition controller shared by
// App (packages/shell/src/) and host tests. Zero SDL headers.
#pragma once

#include <string>
#include <string_view>
#include <utility>

#include "application/account_roster_policy.hpp"

namespace xs::tv::app_detail {

enum class SignInCancelAction {
    None,
    CancelAddAccount,
    CancelAccountSwitch,
};

enum class AccountSwitchErrorMode {
    RestorePreviousAccount,
    SignOutOrQuit,
    QuitOnly,
};

struct AccountSwitchCancelResult {
    bool restore_account = false;
    std::string target_account_id;
};

class AccountSwitchTransitionState {
public:
    // Records a recoverable fallback account when switching away from a valid signed-in account.
    void begin_switch(const AccountRoster &roster, std::string_view prev_id,
                      std::string_view target_id, bool prev_had_session, bool record_recovery) {
        cancel_pending_ = false;
        if (record_recovery && prev_had_session && application::is_valid_account_id(prev_id) &&
            prev_id != target_id && application::find_account_by_id(roster, prev_id) != nullptr) {
            prev_account_id_ = std::string(prev_id);
        } else {
            prev_account_id_.clear();
        }
    }

    // Clears recovery state once live Home loads or on explicit sign-out / add-account transitions.
    void clear() {
        prev_account_id_.clear();
        cancel_pending_ = false;
    }

    void clear_cancel_pending() { cancel_pending_ = false; }

    std::string recoverable_account_id(const AccountRoster &roster) const {
        return application::recoverable_switch_account_id(roster, prev_account_id_, roster.active_id);
    }

    bool can_cancel_signin(bool add_account_active, const AccountRoster &roster) const {
        return application::can_cancel_signin_screen(add_account_active, roster, prev_account_id_,
                                                     roster.active_id);
    }

    // Resolves Back/Cancel on Screen::SignIn; arms cancel_pending_ when returning from a switch.
    SignInCancelAction request_signin_cancel(bool add_account_active, const AccountRoster &roster) {
        if (add_account_active) return SignInCancelAction::CancelAddAccount;
        if (recoverable_account_id(roster).empty()) return SignInCancelAction::None;
        cancel_pending_ = true;
        return SignInCancelAction::CancelAccountSwitch;
    }

    // Consumes a pending account-switch cancel once the SignIn worker exits.
    bool consume_cancel_pending() {
        const bool was = cancel_pending_;
        cancel_pending_ = false;
        return was;
    }

    // Resolves Back/alt wiring on Screen::Error for load_home().
    AccountSwitchErrorMode resolve_load_home_error_mode(const AccountRoster &roster,
                                                        bool has_session) const {
        if (!recoverable_account_id(roster).empty()) {
            return AccountSwitchErrorMode::RestorePreviousAccount;
        }
        return has_session ? AccountSwitchErrorMode::SignOutOrQuit
                           : AccountSwitchErrorMode::QuitOnly;
    }

    // Finalizes a cancelled or failed switch by returning the previous account ID (if still
    // present in `roster`) and clearing recovery state so a failure on that account cannot loop.
    AccountSwitchCancelResult take_restore_target(const AccountRoster &roster) {
        std::string prev = recoverable_account_id(roster);
        clear();
        if (prev.empty()) return {false, {}};
        return {true, std::move(prev)};
    }

    const std::string &prev_account_id() const { return prev_account_id_; }
    bool cancel_pending() const { return cancel_pending_; }

private:
    std::string prev_account_id_;
    bool cancel_pending_ = false;
};

}  // namespace xs::tv::app_detail
