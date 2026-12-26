// Pure enrichment of catalog games from Xbox Live achievement summaries: real recency and
// numeric title ids for userstats playtime queries. Zero OS or JSON headers.
#pragma once

#include <cctype>
#include <string>
#include <string_view>
#include <vector>

#include "domain/game.hpp"
#include "domain/social.hpp"

namespace xs::application {

// Case-insensitive alphanumeric title key used to match Xbox Live titles to catalog rows.
inline std::string normalize_title_key(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text)
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

inline bool is_numeric_title_id(std::string_view id) {
    if (id.empty()) return false;
    for (unsigned char c : id)
        if (!std::isdigit(c)) return false;
    return true;
}

inline bool achievement_matches_title(const Game &game, const AchievementSummary &achievement) {
    if (!achievement.title_id.empty() && achievement.title_id == game.id) return true;
    const std::string key = normalize_title_key(game.name);
    return !key.empty() && normalize_title_key(achievement.title_name) == key;
}

// Applies the newest matching last-played timestamp from Xbox Live title history.
// Returns true when the game timestamp advanced.
inline bool apply_social_recency(Game &game, const std::vector<AchievementSummary> &achievements) {
    bool changed = false;
    for (const auto &achievement : achievements) {
        if (achievement.last_played_epoch <= game.last_played_epoch) continue;
        if (!achievement_matches_title(game, achievement)) continue;
        game.last_played_epoch = achievement.last_played_epoch;
        changed = true;
    }
    return changed;
}

// Applies the newest matching last-played timestamp to every game.
// Returns true when any game timestamp advanced.
inline bool apply_social_recency(std::vector<Game> &games,
                                 const std::vector<AchievementSummary> &achievements) {
    bool changed = false;
    for (auto &game : games)
        if (apply_social_recency(game, achievements)) changed = true;
    return changed;
}

// Resolves the numeric Xbox Live title id required by userstats, using the catalog id directly
// when already numeric or a matching achievement title id otherwise. Empty when unresolved.
inline std::string resolve_social_title_id(const Game &game,
                                           const std::vector<AchievementSummary> &achievements) {
    if (is_numeric_title_id(game.id)) return game.id;
    for (const auto &achievement : achievements) {
        if (!is_numeric_title_id(achievement.title_id)) continue;
        if (achievement_matches_title(game, achievement)) return achievement.title_id;
    }
    return {};
}

}  // namespace xs::application
