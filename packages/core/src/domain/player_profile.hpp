// Account profile as displayed by the UI. Account emails are never part of the domain profile.
#pragma once

#include <string>

namespace xs {

struct PlayerProfile {
    std::string gamertag;
    std::string display_name;
    std::string real_name;
    std::string picture_url;
};

}  // namespace xs
