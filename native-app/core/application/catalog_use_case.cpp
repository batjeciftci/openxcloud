#include "application/catalog_use_case.hpp"

#include <algorithm>
#include <cctype>

namespace xs::application {
namespace {

std::string lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

std::string normalize_search(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

bool matches_filters(const Game &game, CatalogFilterMask filters) {
    if ((filters & catalog_filter::kRecent) && !game.recent) return false;
    if ((filters & catalog_filter::kGamePass) && !game.entitlement.game_pass) return false;
    if ((filters & catalog_filter::kCloudPlayable) && !game.cloud_playable) return false;
    if ((filters & catalog_filter::kFreeToPlay) && !game.entitlement.free_to_play) return false;
    if ((filters & catalog_filter::kOwned) && !game.entitlement.owned) return false;
    return true;
}

CatalogFacetCounts filter_facet_counts(const std::vector<Game> &games, const std::string &query) {
    CatalogFacetCounts counts;
    for (const auto &game : games) {
        if (!matches_query(game, "", query)) continue;
        counts.all++;
        if (game.recent) counts.recent++;
        if (game.entitlement.game_pass) counts.game_pass++;
        if (game.cloud_playable) counts.cloud_playable++;
        if (game.entitlement.free_to_play) counts.free_to_play++;
        if (game.entitlement.owned) counts.owned++;
    }
    return counts;
}

bool matches_query(const Game &game, const std::string &display_name, const std::string &query) {
    std::string q = normalize_search(query);
    if (q.empty()) return true;
    std::string n = normalize_search(display_name.empty() ? game.name : display_name);
    std::string id = normalize_search(game.id);
    return n.find(q) != std::string::npos || id.find(q) != std::string::npos;
}

void mark_recent(std::vector<Game> &games, const std::vector<GameId> &ids) {
    for (auto &g : games) {
        g.recent = false;
        g.recent_rank = 0;
    }
    int rank = 0;
    for (const auto &id : ids) {
        for (auto &g : games) {
            if (g.id == id && !g.recent) {
                g.recent = true;
                g.recent_rank = rank++;
                break;
            }
        }
    }
}

void mark_recent_entries(std::vector<Game> &games, const std::vector<RecentlyPlayedEntry> &entries) {
    for (auto &g : games) {
        g.recent = false;
        g.recent_rank = 0;
    }
    int rank = 0;
    for (const auto &entry : entries) {
        for (auto &g : games) {
            if (g.id == entry.game_id && !g.recent) {
                g.recent = true;
                g.recent_rank = rank++;
                if (entry.last_played_epoch > g.last_played_epoch)
                    g.last_played_epoch = entry.last_played_epoch;
                break;
            }
        }
    }
}

std::vector<Game> merge_games(std::vector<std::vector<Game>> scopes) {
    std::vector<Game> merged;
    for (auto &scope : scopes)
        for (auto &game : scope) {
            bool dup = false;
            for (auto &existing : merged)
                if (existing.id == game.id) {
                    merge_game_record(existing, game);
                    dup = true;
                    break;
                }
            if (!dup) merged.push_back(std::move(game));
        }
    std::sort(merged.begin(), merged.end(), [](const Game &a, const Game &b) {
        std::string la = lower_copy(a.name), lb = lower_copy(b.name);
        if (la != lb) return la < lb;
        return a.id < b.id;
    });
    return merged;
}

Result<std::vector<Game>> CatalogUseCase::load(CatalogOffering offering) {
    auto first = catalog_.list_games(offering);
    if (!first) return Result<std::vector<Game>>::failure(first.error());
    if (offering == CatalogOffering::OwnedAndFree) return first;
    auto second = catalog_.list_games(CatalogOffering::OwnedAndFree);
    if (!second) return first;
    return merge_games({*first, *second});
}

Result<std::vector<Game>> CatalogUseCase::load_with_recent(CatalogOffering offering, int recent_limit) {
    auto loaded = load(offering);
    if (!loaded) return loaded;
    auto recent = catalog_.recently_played(recent_limit);
    if (recent) mark_recent_entries(*loaded, recent->entries);
    return loaded;
}

Result<std::vector<Game>> CatalogUseCase::load_home(int recent_limit) {
    auto data = catalog_.home_catalog(recent_limit);
    if (!data.game_pass_ok) return Result<std::vector<Game>>::failure(data.game_pass_error);
    std::vector<std::vector<Game>> scopes;
    scopes.push_back(std::move(data.game_pass));
    if (data.owned_and_free_ok) scopes.push_back(std::move(data.owned_and_free));
    auto loaded = merge_games(std::move(scopes));
    mark_recent_entries(loaded, data.recent);
    return loaded;
}

std::vector<Game> filter_games(const std::vector<Game> &games, const CatalogQuery &q) {
    std::vector<const Game *> selected;
    for (const auto &g : games)
        if (matches_filters(g, q.filters) && matches_query(g, "", q.text)) selected.push_back(&g);
    if (q.filters & catalog_filter::kRecent)
        std::sort(selected.begin(), selected.end(),
                  [](const Game *a, const Game *b) { return a->recent_rank < b->recent_rank; });
    std::vector<Game> out;
    out.reserve(selected.size());
    for (const Game *g : selected) out.push_back(*g);
    return out;
}

std::vector<Game> CatalogUseCase::query(const std::vector<Game> &games, const CatalogQuery &q) const {
    return filter_games(games, q);
}

}  // namespace xs::application
