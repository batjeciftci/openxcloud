// Catalog scope, multi-select filter facets and query vocabulary.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "domain/game.hpp"

namespace xs {

enum class CatalogOffering { GamePass = 0, OwnedAndFree = 1 };

using CatalogFilterMask = uint32_t;
namespace catalog_filter {
inline constexpr CatalogFilterMask kRecent = 1u << 0;
inline constexpr CatalogFilterMask kGamePass = 1u << 1;
inline constexpr CatalogFilterMask kCloudPlayable = 1u << 2;
inline constexpr CatalogFilterMask kFreeToPlay = 1u << 3;
inline constexpr CatalogFilterMask kOwned = 1u << 4;
inline constexpr CatalogFilterMask kAll = 0u;
}  // namespace catalog_filter

struct CatalogQuery {
    std::string text;
    CatalogFilterMask filters = catalog_filter::kAll;
};

struct GameCatalog {
    std::vector<Game> games;
};

}  // namespace xs
