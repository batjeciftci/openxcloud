// Versioned, atomic persistence for the household account roster (accounts.json) plus
// crash-safe legacy single-account migration. Stores non-secret metadata only (never tokens).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "domain/account_roster.hpp"
#include "ports/storage_port.hpp"

namespace xs::storage {

inline constexpr const char *kAccountRosterKey = "accounts.json";
inline constexpr int kAccountRosterVersion = 1;
inline constexpr const char *kLegacyDefaultAccountId = "default";

// Pure JSON parse/serialize helpers (never throw; reject invalid/traversal account IDs).
AccountRoster parse_account_roster_text(const std::string &text, bool *valid = nullptr);
std::string serialize_account_roster_text(const AccountRoster &roster);

class AccountRosterStore {
public:
    explicit AccountRosterStore(ports::StoragePort &root_storage) : storage_(root_storage) {}

    AccountRoster load(bool *valid = nullptr);
    bool save(const AccountRoster &roster);

    // Loads accounts.json, or performs crash-safe legacy single-account migration from
    // top-level tokens.json/cache/favorites.json into accounts/default/ when absent.
    AccountRoster load_or_migrate(int64_t now_s = 0);

    // Deletes isolated per-account files for `account_id` without touching other accounts or settings.json.
    static void purge_account_files(ports::StoragePort &root_storage, std::string_view account_id);

    // Copies tokens.json from `src_id` to `dst_id` (used when finalizing/deduplicating Add account).
    static bool copy_account_tokens(ports::StoragePort &root_storage, std::string_view src_id,
                                    std::string_view dst_id);

    // Copies tokens.json from `src_id` to `dst_id` and purges `src_id` when `src_id != dst_id`.
    // When `purge_src_on_failure` is true, also purges stale `src_id` files if the copy fails.
    static bool commit_account_tokens(ports::StoragePort &root_storage, std::string_view src_id,
                                      std::string_view dst_id, bool purge_src_on_failure = true);

    struct ActiveProfileCommitResult {
        bool committed = false;
        std::string final_id;
        bool slot_changed = false;
    };

    // Reconciles the active slot `current_slot_id` against `roster` after loading profile details:
    // migrates tokens before mutating `roster`, removes any superseded slot on gamertag dedup so
    // no zombie entry with purged tokens remains, and persists `accounts.json`.
    static ActiveProfileCommitResult commit_active_account_profile(
        ports::StoragePort &root_storage, AccountRoster &roster, std::string_view current_slot_id,
        const std::string &gamertag, const std::string &display_name, int64_t now_s);

private:
    ports::StoragePort &storage_;
};

}  // namespace xs::storage
