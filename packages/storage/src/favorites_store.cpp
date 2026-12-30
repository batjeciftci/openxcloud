#include "favorites_store.hpp"

#include <algorithm>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "ports/log_port.hpp"

namespace xs::storage {
namespace {

using nlohmann::json;

constexpr size_t kMaxFavoritesBytes = 64u * 1024u;

}  // namespace

std::vector<GameId> parse_favorites_text(const std::string &text, bool *valid) {
    if (valid) *valid = false;
    std::vector<GameId> out;
    if (text.empty() || text.size() > kMaxFavoritesBytes) return out;
    json j = json::parse(text, nullptr, false);
    if (!j.is_object()) return out;
    auto version = j.find("version");
    if (version == j.end() || !version->is_number_integer() ||
        version->get<int>() != kFavoritesVersion) {
        return out;
    }
    auto favs = j.find("favorites");
    if (favs == j.end() || !favs->is_array()) return out;
    std::unordered_set<GameId> seen;
    seen.reserve(std::min(favs->size(), kMaxFavorites));
    for (const auto &item : *favs) {
        if (out.size() >= kMaxFavorites) break;
        if (!item.is_string()) continue;
        std::string id = item.get<std::string>();
        if (id.empty()) continue;
        if (seen.insert(id).second) out.push_back(std::move(id));
    }
    if (valid) *valid = true;
    return out;
}

std::string serialize_favorites_text(const std::vector<GameId> &favorites) {
    json list = json::array();
    std::unordered_set<GameId> seen;
    seen.reserve(std::min(favorites.size(), kMaxFavorites));
    for (const auto &id : favorites) {
        if (list.size() >= kMaxFavorites) break;
        if (id.empty()) continue;
        if (seen.insert(id).second) list.push_back(id);
    }
    return json{{"version", kFavoritesVersion}, {"favorites", std::move(list)}}.dump(2);
}

bool toggle_favorite_id(std::vector<GameId> &order, const GameId &id, size_t max_count) {
    if (id.empty() || max_count == 0) return false;
    auto it = std::find(order.begin(), order.end(), id);
    if (it != order.end()) {
        order.erase(it);
        return false;
    }
    while (order.size() >= max_count) order.erase(order.begin());
    order.push_back(id);
    return true;
}

std::vector<GameId> FavoritesStore::load() {
    auto loaded = storage_.load(kFavoritesKey);
    if (!loaded) {
        LOGW("storage", "Favorites load failed: %s", loaded.error().message_key.c_str());
        return {};
    }
    if (!loaded->has_value() || (*loaded)->empty()) return {};
    bool valid = false;
    auto ids = parse_favorites_text(**loaded, &valid);
    if (!valid) {
        LOGW("storage", "Ignoring corrupted or unsupported %s", kFavoritesKey);
        return {};
    }
    return ids;
}

bool FavoritesStore::save(const std::vector<GameId> &favorites) {
    const std::string text = serialize_favorites_text(favorites);
    if (text.size() > kMaxFavoritesBytes) {
        LOGW("storage", "Favorites payload too large (%zu bytes); not saved", text.size());
        return false;
    }
    auto saved = storage_.save(kFavoritesKey, text);
    if (!saved) {
        LOGW("storage", "Favorites save failed: %s", saved.error().message_key.c_str());
        return false;
    }
    return true;
}

}  // namespace xs::storage
