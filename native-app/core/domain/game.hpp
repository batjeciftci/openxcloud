// Pure game identity, entitlement badges and catalog entry.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace xs {

using GameId = std::string;
using ProductId = std::string;

struct GameIdHash {
    size_t operator()(const GameId &id) const noexcept { return std::hash<std::string>{}(id); }
};

enum class GameBadge { GamePass, FreeToPlay, Owned, EarlyAccess };

struct Entitlement {
    bool owned = false;
    bool game_pass = false;
    bool free_to_play = false;
    bool early_access = false;
};

// A playable catalog entry. Accessors are value-based; IDs stay opaque.
struct Game {
    GameId id;
    ProductId product_id;
    std::string name;              // display name (id until metadata loads)
    std::string artwork;           // cover/hero reference, resolved by the artwork adapter
    Entitlement entitlement;
    bool cloud_playable = true;
    bool recent = false;
    int recent_rank = 0;           // 0 = most recent
    bool meta_loaded = false;
    std::vector<std::string> programs;
};

}  // namespace xs
