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

std::string trim_copy(const std::string &s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

bool alpha_less(const Game *a, const Game *b) {
    const std::string la = lower_copy(a->name);
    const std::string lb = lower_copy(b->name);
    if (la != lb) return la < lb;
    return a->id < b->id;
}

bool default_less(const Game *a, const Game *b, bool recent_mode) {
    if (recent_mode && a->recent_rank != b->recent_rank) return a->recent_rank < b->recent_rank;
    return alpha_less(a, b);
}

}  // namespace

std::string normalize_search(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

bool matches_filters(const Game &game, CatalogFilterMask filters, bool is_favorite) {
    if ((filters & catalog_filter::kRecent) && !game.recent) return false;
    if ((filters & catalog_filter::kGamePass) && !game.entitlement.game_pass) return false;
    if ((filters & catalog_filter::kCloudPlayable) && !game.cloud_playable) return false;
    if ((filters & catalog_filter::kFreeToPlay) && !game.entitlement.free_to_play) return false;
    if ((filters & catalog_filter::kOwned) && !game.entitlement.owned) return false;
    if ((filters & catalog_filter::kFavorites) && !is_favorite) return false;
    if ((filters & catalog_filter::kTouchControls) && !game.capabilities.touch_controls) return false;
    if ((filters & catalog_filter::kMouseKeyboard) && !game.capabilities.mouse_keyboard) return false;
    return true;
}

bool matches_genre(const Game &game, const std::string &genre) {
    const std::string target = lower_copy(trim_copy(genre));
    if (target.empty()) return true;
    return lower_copy(trim_copy(game.genre)) == target;
}

std::vector<std::string> collect_catalog_genres(const std::vector<Game> &games) {
    std::vector<std::string> out;
    std::unordered_set<std::string> seen;
    for (const auto &g : games) {
        const std::string trimmed = trim_copy(g.genre);
        if (trimmed.empty()) continue;
        const std::string key = lower_copy(trimmed);
        if (seen.insert(key).second) out.push_back(trimmed);
    }
    std::sort(out.begin(), out.end(), [](const std::string &a, const std::string &b) {
        const std::string la = lower_copy(a);
        const std::string lb = lower_copy(b);
        if (la != lb) return la < lb;
        return a < b;
    });
    return out;
}

std::string sanitize_genre_selection(const std::string &current_genre,
                                     const std::vector<std::string> &available_genres) {
    const std::string key = lower_copy(trim_copy(current_genre));
    if (key.empty()) return {};
    for (const auto &g : available_genres) {
        if (lower_copy(trim_copy(g)) == key) return g;
    }
    return {};
}

std::string next_catalog_genre(const std::string &current_genre,
                               const std::vector<std::string> &available_genres) {
    if (available_genres.empty()) return {};
    const std::string key = lower_copy(trim_copy(current_genre));
    if (key.empty()) return available_genres.front();
    for (size_t i = 0; i < available_genres.size(); ++i) {
        if (lower_copy(trim_copy(available_genres[i])) == key) {
            return (i + 1 < available_genres.size()) ? available_genres[i + 1] : std::string{};
        }
    }
    return available_genres.front();
}

CatalogFacetCounts filter_facet_counts(const std::vector<Game> &games, const std::string &query,
                                       const std::unordered_set<GameId> &favorites) {
    CatalogFacetCounts counts;
    for (const auto &game : games) {
        if (!matches_query(game, "", query)) continue;
        counts.all++;
        if (game.recent) counts.recent++;
        if (game.entitlement.game_pass) counts.game_pass++;
        if (game.cloud_playable) counts.cloud_playable++;
        if (game.entitlement.free_to_play) counts.free_to_play++;
        if (game.entitlement.owned) counts.owned++;
        if (favorites.count(game.id) != 0) counts.favorites++;
        if (game.capabilities.touch_controls) counts.touch_controls++;
        if (game.capabilities.mouse_keyboard) counts.mouse_keyboard++;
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
    if (!data.game_pass_ok && !data.owned_and_free_ok)
        return Result<std::vector<Game>>::failure(data.game_pass_error);
    std::vector<std::vector<Game>> scopes;
    if (data.game_pass_ok) scopes.push_back(std::move(data.game_pass));
    if (data.owned_and_free_ok) scopes.push_back(std::move(data.owned_and_free));
    auto loaded = merge_games(std::move(scopes));
    mark_recent_entries(loaded, data.recent);
    return loaded;
}

std::vector<Game> filter_games(const std::vector<Game> &games, const CatalogQuery &q,
                               const std::unordered_set<GameId> &favorites) {
    const CatalogFilterMask effective_filters =
        q.filters | (q.favorites_only ? catalog_filter::kFavorites : catalog_filter::kAll);
    std::vector<const Game *> selected;
    selected.reserve(games.size());
    for (const auto &g : games) {
        const bool is_fav = favorites.count(g.id) != 0;
        if (matches_filters(g, effective_filters, is_fav) && matches_genre(g, q.genre) &&
            matches_query(g, "", q.text)) {
            selected.push_back(&g);
        }
    }
    const bool recent_mode = (effective_filters & catalog_filter::kRecent) != 0;
    const LibrarySort sort = clamp_library_sort(static_cast<int>(q.sort));
    switch (sort) {
        case LibrarySort::Default:
            if (recent_mode) {
                std::sort(selected.begin(), selected.end(),
                          [](const Game *a, const Game *b) { return default_less(a, b, true); });
            } else {
                std::sort(selected.begin(), selected.end(), alpha_less);
            }
            break;
        case LibrarySort::Alphabetical:
            std::sort(selected.begin(), selected.end(), alpha_less);
            break;
        case LibrarySort::RecentlyAdded:
            std::sort(selected.begin(), selected.end(), [](const Game *a, const Game *b) {
                const bool a_known = a->added_rank >= 0;
                const bool b_known = b->added_rank >= 0;
                if (a_known != b_known) return a_known;
                if (a_known && a->added_rank != b->added_rank) return a->added_rank < b->added_rank;
                return alpha_less(a, b);
            });
            break;
        case LibrarySort::FavoritesFirst:
            std::sort(selected.begin(), selected.end(), [&](const Game *a, const Game *b) {
                const bool fa = favorites.count(a->id) != 0;
                const bool fb = favorites.count(b->id) != 0;
                if (fa != fb) return fa;
                if (fa) return alpha_less(a, b);
                return default_less(a, b, recent_mode);
            });
            break;
        case LibrarySort::OwnedFirst:
            std::sort(selected.begin(), selected.end(), [&](const Game *a, const Game *b) {
                if (a->entitlement.owned != b->entitlement.owned) return a->entitlement.owned;
                if (a->entitlement.owned) return alpha_less(a, b);
                return default_less(a, b, recent_mode);
            });
            break;
    }
    std::vector<Game> out;
    out.reserve(selected.size());
    for (const Game *g : selected) out.push_back(*g);
    return out;
}

std::vector<Game> select_home_featured(const std::vector<Game> &games,
                                       const std::unordered_set<GameId> &favorites,
                                       size_t max_count) {
    std::vector<Game> out;
    if (max_count == 0) return out;
    out.reserve(max_count);

    // Collect the top-5 playable recently-played IDs already displayed in Jump Back In.
    std::vector<const Game *> recents;
    for (const auto &g : games)
        if (g.recent && g.cloud_playable) recents.push_back(&g);
    std::sort(recents.begin(), recents.end(),
              [](const Game *a, const Game *b) { return default_less(a, b, true); });
    std::unordered_set<GameId> top_jump_ids;
    for (size_t i = 0; i < recents.size() && i < 5u; ++i) top_jump_ids.insert(recents[i]->id);

    std::unordered_set<GameId> added;
    auto push_if_new = [&](const Game &g) {
        if (out.size() >= max_count) return;
        if (added.insert(g.id).second) out.push_back(g);
    };

    // Pin favorited cloud-playable titles not already visible in Jump Back In first (A-Z).
    if (!favorites.empty()) {
        std::vector<const Game *> fav_named;
        std::vector<const Game *> fav_unnamed;
        for (const auto &g : games) {
            if (!g.cloud_playable || favorites.count(g.id) == 0 || top_jump_ids.count(g.id) != 0) continue;
            if (game_has_display_name(g)) fav_named.push_back(&g);
            else fav_unnamed.push_back(&g);
        }
        std::sort(fav_named.begin(), fav_named.end(), alpha_less);
        std::sort(fav_unnamed.begin(), fav_unnamed.end(), alpha_less);
        for (const Game *g : fav_named) push_if_new(*g);
        for (const Game *g : fav_unnamed) push_if_new(*g);
    }

    for (const auto &g : games) {
        if (out.size() >= max_count) break;
        if (g.cloud_playable && !g.recent && game_has_display_name(g)) push_if_new(g);
    }
    if (out.size() < max_count) {
        for (const auto &g : games) {
            if (out.size() >= max_count) break;
            if (g.cloud_playable && !g.recent && !game_has_display_name(g)) push_if_new(g);
        }
    }
    if (out.empty()) {
        for (const auto &g : games) {
            if (out.size() >= max_count) break;
            if (g.cloud_playable && favorites.count(g.id) != 0) push_if_new(g);
        }
        for (const auto &g : games) {
            if (out.size() >= max_count) break;
            if (g.cloud_playable) push_if_new(g);
        }
    }
    return out;
}

std::vector<Game> CatalogUseCase::query(const std::vector<Game> &games, const CatalogQuery &q,
                                        const std::unordered_set<GameId> &favorites) const {
    return filter_games(games, q, favorites);
}

}  // namespace xs::application
