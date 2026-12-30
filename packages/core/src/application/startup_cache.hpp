// Warm-start snapshot model and pure startup decisions over cached account data.
#pragma once

#include <string>
#include <vector>

#include "domain/console.hpp"
#include "domain/game.hpp"
#include "domain/player_profile.hpp"

namespace xs::application {

inline constexpr int kStartupSnapshotVersion = 1;

struct StartupSnapshot {
    int version = kStartupSnapshotVersion;
    PlayerProfile profile;
    std::vector<Game> titles;
    std::vector<Console> consoles;
};

// A snapshot may be shown before network refresh only when it has a usable profile and at
// least one playable source (titles or consoles) with valid ids.
bool startup_snapshot_usable(const StartupSnapshot &snapshot);

enum class StartupMode { SignIn, Cold, Warm };

// Cached Home is published only when a refresh token/session is present. Without a session the
// cache is never exposed; without a usable snapshot the app takes the cold network path.
StartupMode startup_mode(bool has_session, bool cache_usable);
const char *startup_mode_name(StartupMode mode);

enum class StartupRefreshOutcome { Success, AuthRejected, TransientError };

enum class StartupRefreshAction { PublishFresh, ClearCacheAndSignIn, KeepCachedWithRetry, ShowError };

// Auth rejection always clears account caches and returns to sign-in. A transient failure keeps a
// cached Home usable and schedules retry; a cold start without cached Home shows the error path.
StartupRefreshAction startup_refresh_action(StartupRefreshOutcome outcome, bool cached_home_visible);

}  // namespace xs::application
