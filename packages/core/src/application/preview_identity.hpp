// Deterministic non-PII identity substitution for preview builds only.
// Preview builds keep real tokens/catalog data and the avatar photo for network/display use,
// but never show real profile text or user-defined console names.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "domain/console.hpp"
#include "domain/player_profile.hpp"
#include "domain/social.hpp"

namespace xs::application {

inline PlayerProfile preview_identity_profile(const std::string &picture_url = {}) {
    return PlayerProfile{"Player#1234", "Alex Example", "", picture_url};
}

inline void apply_preview_identity(PlayerProfile &profile) {
    // The avatar photo is allowed; only PII text identity is replaced.
    profile = preview_identity_profile(profile.picture_url);
}

inline std::string preview_identity_console_name(std::size_t index) {
    static const char *const names[] = {"Living Room", "Bedroom", "Studio"};
    return names[index % (sizeof(names) / sizeof(names[0]))];
}

inline void apply_preview_identity(Console &console, std::size_t index) {
    console.name = preview_identity_console_name(index);
}

inline void apply_preview_identity(std::vector<Console> &consoles) {
    for (std::size_t i = 0; i < consoles.size(); i++) apply_preview_identity(consoles[i], i);
}

inline void apply_preview_identity(FriendPresence &friend_presence, std::size_t index) {
    friend_presence.gamertag = "Friend " + std::to_string(index + 1);
    friend_presence.display_name.clear();
    friend_presence.avatar_url.clear();
}

inline void apply_preview_identity(std::vector<FriendPresence> &friends) {
    for (std::size_t i = 0; i < friends.size(); i++) apply_preview_identity(friends[i], i);
}

}  // namespace xs::application
