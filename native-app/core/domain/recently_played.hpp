// Ordered recently-played list (most recent first).
#pragma once

#include <vector>

#include "domain/game.hpp"

namespace xs {

struct RecentlyPlayedEntry {
    GameId game_id;
    int rank = 0;
};

struct RecentlyPlayed {
    std::vector<RecentlyPlayedEntry> entries;
};

}  // namespace xs
