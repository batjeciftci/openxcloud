// Pure rejected-node scan cache keyed by device node identity and a bounded revalidation TTL.
// Pre-created /dev/input/eventN nodes keep the same inode/rdev/ctime when their backing device
// changes, so a rejected node is skipped only until the TTL expires; a recreated node or one
// whose backing device changed at the same path is rescanned immediately or on expiry.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace xs::evdev {

struct DeviceNodeIdentity {
    uint64_t rdev = 0;  // st_rdev: char device number
    uint64_t inode = 0; // st_ino
    int64_t ctime_sec = 0;
    int64_t ctime_nsec = 0;
    bool valid = false;
};

inline bool same_device_node(const DeviceNodeIdentity &a, const DeviceNodeIdentity &b) {
    return a.valid && b.valid && a.rdev == b.rdev && a.inode == b.inode && a.ctime_sec == b.ctime_sec &&
           a.ctime_nsec == b.ctime_nsec;
}

inline constexpr int64_t kRejectedNodeRevalidateMs = 20000;

struct RejectedNode {
    std::string path;
    DeviceNodeIdentity identity;
    int64_t rejected_at_ms = 0;
};

inline bool rejected_entry_expired(const RejectedNode &entry, int64_t now_ms) {
    return now_ms >= entry.rejected_at_ms + kRejectedNodeRevalidateMs;
}

inline bool rejected_node_matches(const std::vector<RejectedNode> &rejected, const std::string &path,
                                  const DeviceNodeIdentity &identity, int64_t now_ms) {
    if (!identity.valid) return false;
    for (const auto &entry : rejected)
        if (entry.path == path && same_device_node(entry.identity, identity) &&
            !rejected_entry_expired(entry, now_ms))
            return true;
    return false;
}

inline void remember_rejected_node(std::vector<RejectedNode> &rejected, const std::string &path,
                                   const DeviceNodeIdentity &identity, int64_t now_ms,
                                   size_t max_entries = 64) {
    if (!identity.valid || max_entries == 0) return;
    for (auto &entry : rejected) {
        if (entry.path != path) continue;
        entry.identity = identity;  // recreate replaced the old node at this path
        entry.rejected_at_ms = now_ms;
        return;
    }
    if (rejected.size() >= max_entries) rejected.erase(rejected.begin());
    rejected.push_back({path, identity, now_ms});
}

inline void prune_rejected_nodes(std::vector<RejectedNode> &rejected, int64_t now_ms) {
    for (size_t i = 0; i < rejected.size();) {
        if (rejected_entry_expired(rejected[i], now_ms))
            rejected.erase(rejected.begin() + static_cast<std::ptrdiff_t>(i));
        else
            ++i;
    }
}

inline void forget_rejected_node(std::vector<RejectedNode> &rejected, const std::string &path) {
    for (size_t i = 0; i < rejected.size();) {
        if (rejected[i].path == path)
            rejected.erase(rejected.begin() + static_cast<std::ptrdiff_t>(i));
        else
            ++i;
    }
}

// Returns claimed paths whose node disappeared or now refers to a different device node; the
// caller queues Remove updates and erases the claims.
template <typename IdentityLookup>
inline std::vector<std::string> stale_claim_paths(const std::map<std::string, DeviceNodeIdentity> &claimed,
                                                  const std::set<std::string> &present_paths,
                                                  IdentityLookup identity_of) {
    std::vector<std::string> stale;
    for (const auto &claim : claimed) {
        if (present_paths.find(claim.first) == present_paths.end()) {
            stale.push_back(claim.first);
            continue;
        }
        const DeviceNodeIdentity identity = identity_of(claim.first);
        if (!identity.valid || !same_device_node(identity, claim.second)) stale.push_back(claim.first);
    }
    return stale;
}

}  // namespace xs::evdev
