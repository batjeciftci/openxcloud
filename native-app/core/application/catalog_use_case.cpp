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

bool matches_filter(const Game &game, CatalogFilter filter) {
    switch (filter) {
        case CatalogFilter::Recent: return game.recent;
        case CatalogFilter::GamePass: return game.entitlement.game_pass;
        case CatalogFilter::FreeToPlay: return game.entitlement.free_to_play;
        case CatalogFilter::Owned: return game.entitlement.owned;
        case CatalogFilter::All:
        default: return true;
    }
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

std::vector<Game> merge_games(std::vector<std::vector<Game>> scopes) {
    std::vector<Game> merged;
    for (auto &scope : scopes)
        for (auto &game : scope) {
            bool dup = false;
            for (const auto &existing : merged)
                if (existing.id == game.id) {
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
    if (recent) {
        std::vector<GameId> ids;
        ids.reserve(recent->entries.size());
        for (const auto &entry : recent->entries) ids.push_back(entry.game_id);
        mark_recent(*loaded, ids);
    }
    return loaded;
}

std::vector<Game> CatalogUseCase::query(const std::vector<Game> &games, const CatalogQuery &q) const {
    std::vector<const Game *> selected;
    for (const auto &g : games)
        if (matches_filter(g, q.filter) && matches_query(g, "", q.text)) selected.push_back(&g);
    if (q.filter == CatalogFilter::Recent)
        std::sort(selected.begin(), selected.end(),
                  [](const Game *a, const Game *b) { return a->recent_rank < b->recent_rank; });
    std::vector<Game> out;
    out.reserve(selected.size());
    for (const Game *g : selected) out.push_back(*g);
    return out;
}

}  // namespace xs::application
