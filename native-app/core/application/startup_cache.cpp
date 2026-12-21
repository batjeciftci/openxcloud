#include "application/startup_cache.hpp"

namespace xs::application {

bool startup_snapshot_usable(const StartupSnapshot &snapshot) {
    if (snapshot.version != kStartupSnapshotVersion) return false;
    if (snapshot.profile.gamertag.empty() && snapshot.profile.display_name.empty()) return false;
    if (snapshot.titles.empty() && snapshot.consoles.empty()) return false;
    for (const auto &title : snapshot.titles)
        if (title.id.empty()) return false;
    for (const auto &console : snapshot.consoles)
        if (console.id.empty()) return false;
    return true;
}

StartupMode startup_mode(bool has_session, bool cache_usable) {
    if (!has_session) return StartupMode::SignIn;
    return cache_usable ? StartupMode::Warm : StartupMode::Cold;
}

const char *startup_mode_name(StartupMode mode) {
    switch (mode) {
        case StartupMode::SignIn: return "signin";
        case StartupMode::Cold: return "cold";
        case StartupMode::Warm: return "warm";
    }
    return "unknown";
}

StartupRefreshAction startup_refresh_action(StartupRefreshOutcome outcome, bool cached_home_visible) {
    switch (outcome) {
        case StartupRefreshOutcome::Success: return StartupRefreshAction::PublishFresh;
        case StartupRefreshOutcome::AuthRejected: return StartupRefreshAction::ClearCacheAndSignIn;
        case StartupRefreshOutcome::TransientError:
            return cached_home_visible ? StartupRefreshAction::KeepCachedWithRetry
                                       : StartupRefreshAction::ShowError;
    }
    return StartupRefreshAction::ShowError;
}

}  // namespace xs::application
