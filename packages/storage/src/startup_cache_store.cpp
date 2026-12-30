#include "startup_cache_store.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "ports/log_port.hpp"

namespace xs::storage {
namespace {

using nlohmann::json;

constexpr size_t kMaxSnapshotBytes = 2u * 1024u * 1024u;
constexpr size_t kMaxAvatarBytes = 512u * 1024u;
constexpr size_t kMaxTitles = 1500;
constexpr size_t kMaxConsoles = 64;

std::string string_field(const json &j, const char *key) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

bool bool_field(const json &j, const char *key) {
    auto it = j.find(key);
    return it != j.end() && it->is_boolean() && it->get<bool>();
}

int int_field(const json &j, const char *key, int fallback = 0) {
    auto it = j.find(key);
    return it != j.end() && it->is_number_integer() ? it->get<int>() : fallback;
}

int64_t int64_field(const json &j, const char *key, int64_t fallback = 0) {
    auto it = j.find(key);
    if (it == j.end()) return fallback;
    if (it->is_number_unsigned()) {
        const uint64_t v = it->get<uint64_t>();
        return v > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
                   ? std::numeric_limits<int64_t>::max()
                   : static_cast<int64_t>(v);
    }
    return it->is_number_integer() ? it->get<int64_t>() : fallback;
}

std::vector<std::string> strings_field(const json &j, const char *key) {
    std::vector<std::string> out;
    auto it = j.find(key);
    if (it == j.end() || !it->is_array()) return out;
    for (const auto &item : *it)
        if (item.is_string()) out.push_back(item.get<std::string>());
    return out;
}

json game_to_json(const Game &game) {
    return json{{"id", game.id},
                {"product_id", game.product_id},
                {"name", game.name},
                {"artwork", game.artwork},
                {"owned", game.entitlement.owned},
                {"game_pass", game.entitlement.game_pass},
                {"free_to_play", game.entitlement.free_to_play},
                {"early_access", game.entitlement.early_access},
                {"cloud_playable", game.cloud_playable},
                {"recent", game.recent},
                {"recent_rank", game.recent_rank},
                {"added_rank", game.added_rank},
                {"meta_loaded", game.meta_loaded},
                {"programs", game.programs},
                {"last_played_epoch", game.last_played_epoch},
                {"ea_play", game.entitlement.ea_play},
                {"ubisoft_plus", game.entitlement.ubisoft_plus},
                {"publisher", game.publisher},
                {"description", game.description},
                {"genre", game.genre},
                {"age_rating", game.age_rating},
                {"supported_language_count", game.supported_language_count},
                {"optimized_nextgen", game.capabilities.optimized_nextgen},
                {"smart_delivery", game.capabilities.smart_delivery},
                {"achievements", game.capabilities.achievements},
                {"cloud_saves", game.capabilities.cloud_saves},
                {"mouse_keyboard", game.capabilities.mouse_keyboard},
                {"touch_controls", game.capabilities.touch_controls}};
}

bool game_from_json(const json &j, Game &game) {
    if (!j.is_object()) return false;
    game.id = string_field(j, "id");
    if (game.id.empty()) return false;
    game.product_id = string_field(j, "product_id");
    game.name = string_field(j, "name");
    game.artwork = string_field(j, "artwork");
    game.entitlement.owned = bool_field(j, "owned");
    game.entitlement.game_pass = bool_field(j, "game_pass");
    game.entitlement.free_to_play = bool_field(j, "free_to_play");
    game.entitlement.early_access = bool_field(j, "early_access");
    game.cloud_playable = bool_field(j, "cloud_playable");
    game.recent = bool_field(j, "recent");
    game.recent_rank = int_field(j, "recent_rank");
    game.added_rank = int_field(j, "added_rank", -1);
    game.meta_loaded = bool_field(j, "meta_loaded");
    game.programs = strings_field(j, "programs");
    game.last_played_epoch = std::max<int64_t>(0, int64_field(j, "last_played_epoch"));
    game.entitlement.ea_play = bool_field(j, "ea_play");
    game.entitlement.ubisoft_plus = bool_field(j, "ubisoft_plus");
    game.publisher = string_field(j, "publisher");
    game.description = string_field(j, "description");
    game.genre = string_field(j, "genre");
    game.age_rating = string_field(j, "age_rating");
    game.supported_language_count = std::max(0, int_field(j, "supported_language_count"));
    game.capabilities.optimized_nextgen = bool_field(j, "optimized_nextgen");
    game.capabilities.smart_delivery = bool_field(j, "smart_delivery");
    game.capabilities.achievements = bool_field(j, "achievements");
    game.capabilities.cloud_saves = bool_field(j, "cloud_saves");
    game.capabilities.mouse_keyboard = bool_field(j, "mouse_keyboard");
    game.capabilities.touch_controls = bool_field(j, "touch_controls");
    return true;
}

json console_to_json(const Console &console) {
    return json{{"id", console.id},
                {"name", console.name},
                {"type", console.type},
                {"status", static_cast<int>(console.status)}};
}

bool console_from_json(const json &j, Console &console) {
    if (!j.is_object()) return false;
    console.id = string_field(j, "id");
    if (console.id.empty()) return false;
    console.name = string_field(j, "name");
    console.type = string_field(j, "type");
    console.status =
        static_cast<ConsoleStatus>(std::clamp(int_field(j, "status", 3), 0, 3));
    return true;
}

}  // namespace

std::optional<application::StartupSnapshot> StartupCacheStore::load_snapshot() {
    auto loaded = storage_.load(kSnapshotKey);
    if (!loaded || !loaded->has_value()) return std::nullopt;
    const std::string &text = **loaded;
    if (text.empty() || text.size() > kMaxSnapshotBytes) return std::nullopt;
    json j = json::parse(text, nullptr, false);
    if (!j.is_object()) return std::nullopt;
    auto version = j.find("version");
    if (version == j.end() || !version->is_number_integer() ||
        version->get<int>() != application::kStartupSnapshotVersion)
        return std::nullopt;
    auto profile_it = j.find("profile");
    if (profile_it == j.end() || !profile_it->is_object()) return std::nullopt;
    application::StartupSnapshot snapshot;
    snapshot.version = application::kStartupSnapshotVersion;
    snapshot.profile.gamertag = string_field(*profile_it, "gamertag");
    snapshot.profile.display_name = string_field(*profile_it, "display_name");
    snapshot.profile.real_name = string_field(*profile_it, "real_name");
    snapshot.profile.picture_url = string_field(*profile_it, "picture_url");
    auto titles_it = j.find("titles");
    if (titles_it != j.end()) {
        if (!titles_it->is_array()) return std::nullopt;
        for (const auto &item : *titles_it) {
            if (snapshot.titles.size() >= kMaxTitles) break;
            Game game;
            if (game_from_json(item, game)) snapshot.titles.push_back(std::move(game));
        }
    }
    auto consoles_it = j.find("consoles");
    if (consoles_it != j.end()) {
        if (!consoles_it->is_array()) return std::nullopt;
        for (const auto &item : *consoles_it) {
            if (snapshot.consoles.size() >= kMaxConsoles) break;
            Console console;
            if (console_from_json(item, console)) snapshot.consoles.push_back(std::move(console));
        }
    }
    return snapshot;
}

bool StartupCacheStore::save_snapshot(const application::StartupSnapshot &snapshot) {
    if (snapshot.version != application::kStartupSnapshotVersion) return false;
    json titles = json::array();
    // Keep recent titles first so a capped cache still preserves the Home "Jump back in" row.
    size_t stored = 0;
    auto append_title = [&](const Game &game) {
        if (stored >= kMaxTitles || game.id.empty()) return;
        titles.push_back(game_to_json(game));
        stored++;
    };
    for (const auto &game : snapshot.titles)
        if (game.recent) append_title(game);
    for (const auto &game : snapshot.titles)
        if (!game.recent) append_title(game);
    json consoles = json::array();
    for (size_t i = 0; i < snapshot.consoles.size() && i < kMaxConsoles; i++)
        if (!snapshot.consoles[i].id.empty()) consoles.push_back(console_to_json(snapshot.consoles[i]));
    json j = {{"version", application::kStartupSnapshotVersion},
              {"profile",
               {{"gamertag", snapshot.profile.gamertag},
                {"display_name", snapshot.profile.display_name},
                {"real_name", snapshot.profile.real_name},
                {"picture_url", snapshot.profile.picture_url}}},
              {"titles", std::move(titles)},
              {"consoles", std::move(consoles)}};
    std::string text = j.dump();
    if (text.size() > kMaxSnapshotBytes) {
        LOGW("storage", "Startup snapshot too large (%zu bytes); not saved", text.size());
        return false;
    }
    auto saved = storage_.save(kSnapshotKey, text);
    if (!saved) {
        LOGW("storage", "Startup snapshot save failed: %s", saved.error().message_key.c_str());
        return false;
    }
    return true;
}

std::optional<std::string> StartupCacheStore::load_avatar() {
    auto loaded = storage_.load(kAvatarKey);
    if (!loaded || !loaded->has_value()) return std::nullopt;
    const std::string &bytes = **loaded;
    if (bytes.empty() || bytes.size() > kMaxAvatarBytes) return std::nullopt;
    return bytes;
}

bool StartupCacheStore::save_avatar(const std::string &bytes) {
    if (bytes.empty() || bytes.size() > kMaxAvatarBytes) return false;
    auto saved = storage_.save(kAvatarKey, bytes);
    if (!saved) {
        LOGW("storage", "Startup avatar save failed: %s", saved.error().message_key.c_str());
        return false;
    }
    return true;
}

void StartupCacheStore::clear() {
    auto snapshot_removed = storage_.remove(kSnapshotKey);
    if (!snapshot_removed)
        LOGW("storage", "Startup snapshot remove failed: %s", snapshot_removed.error().message_key.c_str());
    auto avatar_removed = storage_.remove(kAvatarKey);
    if (!avatar_removed)
        LOGW("storage", "Startup avatar remove failed: %s", avatar_removed.error().message_key.c_str());
}

}  // namespace xs::storage
