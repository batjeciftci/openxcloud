// Catalog scope, filter and query vocabulary.
#pragma once

#include <string>
#include <vector>

#include "domain/game.hpp"

namespace xs {

enum class CatalogOffering { GamePass = 0, OwnedAndFree = 1 };

enum class CatalogFilter { Recent = 0, All = 1, GamePass = 2, FreeToPlay = 3, Owned = 4 };

struct CatalogQuery {
    std::string text;
    CatalogFilter filter = CatalogFilter::All;
};

struct GameCatalog {
    std::vector<Game> games;
};

}  // namespace xs
