// Versioned, bounded, atomic persistence for pinned favorite GameIds (favorites.json).
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "domain/game.hpp"
#include "ports/storage_port.hpp"

namespace xs::storage {

inline constexpr const char *kFavoritesKey = "favorites.json";
inline constexpr int kFavoritesVersion = 1;
inline constexpr size_t kMaxFavorites = 200;

// Pure JSON parse/serialize helpers (never throw; deduplicate and preserve insertion order).
std::vector<GameId> parse_favorites_text(const std::string &text, bool *valid = nullptr);
std::string serialize_favorites_text(const std::vector<GameId> &favorites);

// Pure toggle helper: removes `id` if present, otherwise appends (evicting oldest if at max_count).
// Returns true when `id` is favorited after the toggle.
bool toggle_favorite_id(std::vector<GameId> &order, const GameId &id, size_t max_count = kMaxFavorites);

class FavoritesStore {
public:
    explicit FavoritesStore(ports::StoragePort &storage) : storage_(storage) {}

    std::vector<GameId> load();
    bool save(const std::vector<GameId> &favorites);

private:
    ports::StoragePort &storage_;
};

}  // namespace xs::storage
