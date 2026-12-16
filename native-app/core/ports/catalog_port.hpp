// Catalog port: games per offering scope, recently played and linked consoles.
#pragma once

#include <string>
#include <vector>

#include "domain/catalog.hpp"
#include "domain/console.hpp"
#include "domain/errors.hpp"
#include "domain/game.hpp"
#include "domain/recently_played.hpp"

namespace xs::ports {

class CatalogPort {
public:
    virtual ~CatalogPort() = default;
    virtual Result<std::vector<Game>> list_games(CatalogOffering offering) = 0;
    virtual Result<RecentlyPlayed> recently_played(int max) = 0;
    virtual Result<std::vector<Console>> list_consoles() = 0;
    virtual Result<std::string> wait_text(const GameId &game_id) = 0;
};

}  // namespace xs::ports
