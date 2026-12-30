// Game Pass membership over catalog identities; holds no tokens or endpoints.
#pragma once

#include <algorithm>
#include <vector>

#include "domain/game.hpp"

namespace xs {

struct GamePass {
    bool active = false;
    std::vector<GameId> included;

    bool entitles(const GameId &id) const {
        return active && std::find(included.begin(), included.end(), id) != included.end();
    }
};

}  // namespace xs
