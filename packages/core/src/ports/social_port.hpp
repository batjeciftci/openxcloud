// Social port: read-only achievement summaries and friend presence.
#pragma once

#include <string>
#include <vector>

#include "domain/errors.hpp"
#include "domain/social.hpp"

namespace xs::ports {

class SocialPort {
public:
    virtual ~SocialPort() = default;
    virtual Result<std::vector<AchievementSummary>> fetch_recent_achievements(int max_items = 25) = 0;
    virtual Result<std::vector<FriendPresence>> fetch_friends(int max_items = 40) = 0;
    virtual Result<std::vector<PlaytimeSummary>> fetch_playtimes(const std::vector<std::string> &title_ids) = 0;
    virtual Result<OwnPresenceStatus> fetch_own_presence() = 0;
};

}  // namespace xs::ports
