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

// Raw Home refresh inputs; adapters may fetch the independent scopes concurrently.
struct HomeCatalogData {
    std::vector<Game> game_pass;
    bool game_pass_ok = false;
    DomainError game_pass_error;
    std::vector<Game> owned_and_free;
    bool owned_and_free_ok = false;
    std::vector<RecentlyPlayedEntry> recent;
};

class CatalogPort {
public:
    virtual ~CatalogPort() = default;
    virtual Result<std::vector<Game>> list_games(CatalogOffering offering) = 0;
    virtual Result<RecentlyPlayed> recently_played(int max) = 0;
    virtual Result<std::vector<Console>> list_consoles() = 0;
    virtual Result<std::string> wait_text(const GameId &game_id) = 0;

    // Default preserves the sequential scope semantics; adapters override to parallelize I/O.
    virtual HomeCatalogData home_catalog(int recent_limit) {
        HomeCatalogData data;
        auto game_pass = list_games(CatalogOffering::GamePass);
        if (!game_pass) {
            data.game_pass_error = game_pass.error();
            return data;
        }
        data.game_pass_ok = true;
        data.game_pass = *game_pass;
        auto owned = list_games(CatalogOffering::OwnedAndFree);
        if (owned) {
            data.owned_and_free_ok = true;
            data.owned_and_free = *owned;
        }
        auto recent = recently_played(recent_limit);
        if (recent) data.recent = recent->entries;
        return data;
    }
};

}  // namespace xs::ports
