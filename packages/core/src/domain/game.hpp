// Pure game identity, entitlement badges and catalog entry.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace xs {

using GameId = std::string;
using ProductId = std::string;

struct GameIdHash {
    size_t operator()(const GameId &id) const noexcept { return std::hash<std::string>{}(id); }
};

enum class GameBadge { GamePass, FreeToPlay, Owned, EarlyAccess, EaPlay, UbisoftPlus };

struct Entitlement {
    bool owned = false;
    bool game_pass = false;
    bool free_to_play = false;
    bool early_access = false;
    bool ea_play = false;
    bool ubisoft_plus = false;
};

struct GameCapabilities {
    bool optimized_nextgen = false;
    bool smart_delivery = false;
    bool achievements = false;
    bool cloud_saves = false;
    bool mouse_keyboard = false;
    bool touch_controls = false;
};

// A playable catalog entry. Accessors are value-based; IDs stay opaque.
struct Game {
    GameId id;
    ProductId product_id;
    std::string name;              // display name (id until metadata loads)
    std::string artwork;           // cover/hero reference, resolved by the artwork adapter
    std::string publisher;
    std::string description;
    std::string genre;
    std::string age_rating;
    int supported_language_count = 0;
    int64_t last_played_epoch = 0;  // Unix seconds, 0 if unknown
    GameCapabilities capabilities;
    Entitlement entitlement;
    // True only when the cloud catalog confirms stream playability for this account.
    bool cloud_playable = false;
    bool recent = false;
    int recent_rank = 0;           // 0 = most recent
    int added_rank = -1;           // 0 = newest catalog arrival order, -1 = unknown
    bool meta_loaded = false;
    std::vector<std::string> programs;
};

// True when the game has a human-readable name rather than an opaque id fallback.
inline bool game_has_display_name(const Game &game) {
    return !game.name.empty() && game.name != game.id && game.name != game.product_id;
}

// Game Pass/Ultimate program identifiers used by the store/cloud catalog.
inline bool is_game_pass_program(const std::string &program) {
    if (program.size() < 2) return false;
    const auto upper = [](char c) {
        return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    };
    const char a = upper(program[0]);
    const char b = upper(program[1]);
    if (a == 'G' && b == 'P') return true;
    return program.size() >= 3 && a == 'X' && b == 'G' && upper(program[2]) == 'P';
}

// Compact uppercase program token: ignores separators and case.
inline std::string normalized_program(const std::string &program) {
    std::string out;
    out.reserve(program.size());
    for (char c : program) {
        if (c == ' ' || c == '\t' || c == '_' || c == '-') continue;
        out.push_back(c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c);
    }
    return out;
}

// EA Play subscription program identifiers (EAPLAY, EA_PLAY, EAACCESS, EA_ACCESS).
inline bool is_ea_play_program(const std::string &program) {
    const std::string token = normalized_program(program);
    return token.compare(0, 6, "EAPLAY") == 0 || token == "EAACCESS";
}

// Ubisoft+ subscription program identifiers (UBISOFT, UBISOFTPLUS, UBISOFT+, UBIPLUS, UPLAY).
inline bool is_ubisoft_plus_program(const std::string &program) {
    const std::string token = normalized_program(program);
    return token.compare(0, 7, "UBISOFT") == 0 || token.compare(0, 7, "UBIPLUS") == 0 ||
           token.compare(0, 5, "UPLAY") == 0;
}

// Combines duplicate catalog rows without losing access facts from any scope.
inline void merge_game_record(Game &into, const Game &from) {
    if (into.product_id.empty()) into.product_id = from.product_id;
    if (!game_has_display_name(into) && game_has_display_name(from)) into.name = from.name;
    else if (into.name.empty() && !from.name.empty()) into.name = from.name;
    if (into.artwork.empty()) into.artwork = from.artwork;
    if (into.publisher.empty()) into.publisher = from.publisher;
    if (into.description.empty()) into.description = from.description;
    if (into.genre.empty()) into.genre = from.genre;
    if (into.age_rating.empty()) into.age_rating = from.age_rating;
    if (from.supported_language_count > into.supported_language_count)
        into.supported_language_count = from.supported_language_count;
    if (from.last_played_epoch > into.last_played_epoch)
        into.last_played_epoch = from.last_played_epoch;
    into.capabilities.optimized_nextgen =
        into.capabilities.optimized_nextgen || from.capabilities.optimized_nextgen;
    into.capabilities.smart_delivery =
        into.capabilities.smart_delivery || from.capabilities.smart_delivery;
    into.capabilities.achievements =
        into.capabilities.achievements || from.capabilities.achievements;
    into.capabilities.cloud_saves =
        into.capabilities.cloud_saves || from.capabilities.cloud_saves;
    into.capabilities.mouse_keyboard =
        into.capabilities.mouse_keyboard || from.capabilities.mouse_keyboard;
    into.capabilities.touch_controls =
        into.capabilities.touch_controls || from.capabilities.touch_controls;
    into.entitlement.owned = into.entitlement.owned || from.entitlement.owned;
    into.entitlement.game_pass = into.entitlement.game_pass || from.entitlement.game_pass;
    into.entitlement.free_to_play = into.entitlement.free_to_play || from.entitlement.free_to_play;
    into.entitlement.early_access = into.entitlement.early_access || from.entitlement.early_access;
    into.entitlement.ea_play = into.entitlement.ea_play || from.entitlement.ea_play;
    into.entitlement.ubisoft_plus = into.entitlement.ubisoft_plus || from.entitlement.ubisoft_plus;
    into.cloud_playable = into.cloud_playable || from.cloud_playable;
    const bool had_recent = into.recent;
    if (!had_recent || (from.recent && from.recent_rank < into.recent_rank))
        into.recent_rank = from.recent_rank;
    into.recent = into.recent || from.recent;
    if (from.added_rank >= 0 && (into.added_rank < 0 || from.added_rank < into.added_rank))
        into.added_rank = from.added_rank;
    into.meta_loaded = into.meta_loaded || from.meta_loaded;
    for (const auto &p : from.programs) {
        if (is_game_pass_program(p)) into.entitlement.game_pass = true;
        if (is_ea_play_program(p)) into.entitlement.ea_play = true;
        if (is_ubisoft_plus_program(p)) into.entitlement.ubisoft_plus = true;
        bool exists = false;
        for (const auto &existing : into.programs)
            if (existing == p) {
                exists = true;
                break;
            }
        if (!exists) into.programs.push_back(p);
    }
}

}  // namespace xs
