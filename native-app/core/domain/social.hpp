// Social domain types: achievement progress summaries and friend presence snapshots.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace xs {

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

struct SocialSnapshot {
    int total_gamerscore = 0;
    std::vector<AchievementSummary> recent_achievements;
    std::vector<FriendPresence> friends;
};

}  // namespace xs
