// Ordered recently-played list (most recent first).
#pragma once

#include <cstdint>
#include <vector>

#include "domain/game.hpp"

namespace xs {

struct RecentlyPlayedEntry {
    GameId game_id;
    int rank = 0;
    int64_t last_played_epoch = 0;  // Unix seconds, 0 if unknown
};

struct RecentlyPlayed {
    std::vector<RecentlyPlayedEntry> entries;
};

}  // namespace xs
