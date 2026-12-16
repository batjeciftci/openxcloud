// Catalog use cases: merge scopes, recently played marking, filtering and search.
// Pure logic over domain types; loading adapters are reached through CatalogPort.
#pragma once

#include <string>
#include <vector>

#include "domain/catalog.hpp"
#include "domain/game.hpp"
#include "domain/recently_played.hpp"
#include "ports/catalog_port.hpp"

namespace xs::application {

std::string normalize_search(const std::string &s);
bool matches_filter(const Game &game, CatalogFilter filter);
bool matches_query(const Game &game, const std::string &display_name, const std::string &query);
// Marks games from an ordered recent list; clears previous marks.
void mark_recent(std::vector<Game> &games, const std::vector<GameId> &ids);
// Deduplicates by GameId (first scope wins) and sorts case-insensitively by name then id.
std::vector<Game> merge_games(std::vector<std::vector<Game>> scopes);

class CatalogUseCase {
public:
    explicit CatalogUseCase(ports::CatalogPort &catalog) : catalog_(catalog) {}

    Result<std::vector<Game>> load(CatalogOffering offering);
    Result<std::vector<Game>> load_with_recent(CatalogOffering offering, int recent_limit);
    std::vector<Game> query(const std::vector<Game> &games, const CatalogQuery &q) const;
    Result<std::vector<Console>> consoles() { return catalog_.list_consoles(); }
    Result<std::string> wait_text(const GameId &game_id) { return catalog_.wait_text(game_id); }

private:
    ports::CatalogPort &catalog_;
};

}  // namespace xs::application
