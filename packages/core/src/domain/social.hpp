// Social domain types: achievement progress summaries and friend presence snapshots.
#pragma once

#include <cstdint>
#include <string>

namespace xs {

enum class OwnPresenceStatus {
    Unknown,
    Online,
    Away,
    Offline,
    AppearOffline,
};

struct AchievementSummary {
    std::string title_id;
    std::string title_name;
    int unlocked = 0;
    int total = 0;
    int current_score = 0;
    int max_score = 0;
    int progress_pct = 0;
    int64_t last_played_epoch = 0;
};

struct PlaytimeSummary {
    std::string title_id;
    int minutes_played = 0;
};

struct FriendPresence {
    std::string id;
    std::string gamertag;
    std::string display_name;
    std::string avatar_url;
    bool online = false;
    bool in_game = false;
    std::string current_title;
    std::string presence_text;
};

}  // namespace xs
