// Catalog use cases: merge scopes, recently played marking, filtering and search.
// Pure logic over domain types; loading adapters are reached through CatalogPort.
#pragma once

#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

#include "domain/catalog.hpp"
#include "domain/game.hpp"
#include "domain/recently_played.hpp"
#include "ports/catalog_port.hpp"

namespace xs::application {

struct CatalogFacetCounts {
    int recent = 0;
    int all = 0;
    int game_pass = 0;
    int cloud_playable = 0;
    int free_to_play = 0;
    int owned = 0;
    int favorites = 0;
    int touch_controls = 0;
    int mouse_keyboard = 0;
};

std::string normalize_search(const std::string &s);
bool matches_filters(const Game &game, CatalogFilterMask filters, bool is_favorite = false);
bool matches_genre(const Game &game, const std::string &genre);
// Sorted distinct non-empty trimmed Game::genre values present in games (case-insensitive dedup).
std::vector<std::string> collect_catalog_genres(const std::vector<Game> &games);
// Keeps current_genre (normalized to canonical casing) if present in available_genres, else "".
std::string sanitize_genre_selection(const std::string &current_genre,
                                     const std::vector<std::string> &available_genres);
// Cycles "" (All genres) -> available_genres[0] -> ... -> available_genres.back() -> "".
std::string next_catalog_genre(const std::string &current_genre,
                               const std::vector<std::string> &available_genres);
// Counts each facet independently among titles matching the optional query.
CatalogFacetCounts filter_facet_counts(const std::vector<Game> &games, const std::string &query = {},
                                       const std::unordered_set<GameId> &favorites = {});
bool matches_query(const Game &game, const std::string &display_name, const std::string &query);
// Marks games from an ordered recent list; clears previous marks.
void mark_recent(std::vector<Game> &games, const std::vector<GameId> &ids);
// Marks games from recently-played entries, preserving MRU timestamps when present.
void mark_recent_entries(std::vector<Game> &games, const std::vector<RecentlyPlayedEntry> &entries);
// Merges duplicate GameIds without losing access facts and sorts case-insensitively by name then id.
std::vector<Game> merge_games(std::vector<std::vector<Game>> scopes);
// Applies AND-combined facets, optional favorites filter, search query, and deterministic sort.
std::vector<Game> filter_games(const std::vector<Game> &games, const CatalogQuery &q,
                               const std::unordered_set<GameId> &favorites = {});
// Selects up to max_count Home lower-shelf featured games, prioritizing pinned favorites not
// already shown in the top-5 Jump Back In slots while staying within the fixed texture budget.
std::vector<Game> select_home_featured(const std::vector<Game> &games,
                                       const std::unordered_set<GameId> &favorites = {},
                                       size_t max_count = 6);

class CatalogUseCase {
public:
    explicit CatalogUseCase(ports::CatalogPort &catalog) : catalog_(catalog) {}

    Result<std::vector<Game>> load(CatalogOffering offering);
    Result<std::vector<Game>> load_with_recent(CatalogOffering offering, int recent_limit);
    // Home startup load: one adapter snapshot over Game Pass, owned/free and recent scopes.
    Result<std::vector<Game>> load_home(int recent_limit);
    std::vector<Game> query(const std::vector<Game> &games, const CatalogQuery &q,
                            const std::unordered_set<GameId> &favorites = {}) const;
    Result<std::vector<Console>> consoles() { return catalog_.list_consoles(); }
    Result<std::string> wait_text(const GameId &game_id) { return catalog_.wait_text(game_id); }

private:
    ports::CatalogPort &catalog_;
};

}  // namespace xs::application
