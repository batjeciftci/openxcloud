// Catalog scope, multi-select filter facets and query vocabulary.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "domain/game.hpp"

namespace xs {

enum class CatalogOffering { GamePass = 0, OwnedAndFree = 1 };

enum class LibrarySort : uint8_t {
    Default = 0,
    Alphabetical = 1,
    RecentlyAdded = 2,
    FavoritesFirst = 3,
    OwnedFirst = 4,
};

inline constexpr int kLibrarySortCount = 5;

inline LibrarySort clamp_library_sort(int value) {
    if (value < 0 || value >= kLibrarySortCount) return LibrarySort::Default;
    return static_cast<LibrarySort>(value);
}

inline LibrarySort next_library_sort(LibrarySort sort) {
    const int idx = static_cast<int>(clamp_library_sort(static_cast<int>(sort)));
    return static_cast<LibrarySort>((idx + 1) % kLibrarySortCount);
}

using CatalogFilterMask = uint32_t;
namespace catalog_filter {
inline constexpr CatalogFilterMask kRecent = 1u << 0;
inline constexpr CatalogFilterMask kGamePass = 1u << 1;
inline constexpr CatalogFilterMask kCloudPlayable = 1u << 2;
inline constexpr CatalogFilterMask kFreeToPlay = 1u << 3;
inline constexpr CatalogFilterMask kOwned = 1u << 4;
inline constexpr CatalogFilterMask kFavorites = 1u << 5;
inline constexpr CatalogFilterMask kTouchControls = 1u << 6;
inline constexpr CatalogFilterMask kMouseKeyboard = 1u << 7;
inline constexpr CatalogFilterMask kAll = 0u;
}  // namespace catalog_filter

inline constexpr CatalogFilterMask catalog_filter_bit(int facet) {
    switch (facet) {
        case 0: return catalog_filter::kRecent;
        case 2: return catalog_filter::kGamePass;
        case 3: return catalog_filter::kCloudPlayable;
        case 4: return catalog_filter::kFreeToPlay;
        case 5: return catalog_filter::kOwned;
        case 6: return catalog_filter::kFavorites;
        case 8: return catalog_filter::kTouchControls;
        case 9: return catalog_filter::kMouseKeyboard;
        default: return catalog_filter::kAll;
    }
}

// Top-level "My games" (facet 1) stays active whenever neither kRecent nor kOwned is set.
inline constexpr bool catalog_filter_selected(CatalogFilterMask filters, int facet) {
    if (facet == 1) return (filters & (catalog_filter::kRecent | catalog_filter::kOwned)) == 0;
    return (filters & catalog_filter_bit(facet)) != 0;
}

// Resets Library filter facets and genre selection to the clean "Recently played" entry shortcut.
inline void apply_recent_library_shortcut(CatalogFilterMask &filters, std::string &selected_genre) {
    filters = catalog_filter::kRecent;
    selected_genre.clear();
}

struct CatalogQuery {
    std::string text;
    CatalogFilterMask filters = catalog_filter::kAll;
    bool favorites_only = false;
    LibrarySort sort = LibrarySort::Default;
    std::string genre;  // empty = all genres; case-insensitive trimmed match against Game::genre
};

struct GameCatalog {
    std::vector<Game> games;
};

}  // namespace xs
