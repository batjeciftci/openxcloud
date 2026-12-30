// Household multi-account roster metadata (pure domain model; never stores tokens or secrets).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xs {

inline constexpr size_t kMaxSavedAccounts = 8;

struct SavedAccount {
    std::string id;
    std::string gamertag;
    std::string display_name;
    int64_t last_used_s = 0;
};

struct AccountRoster {
    std::string active_id;
    std::vector<SavedAccount> accounts;
};

}  // namespace xs
