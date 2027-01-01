#include "account_roster_store.hpp"

#include <algorithm>
#include <limits>
#include <unordered_set>

#include <nlohmann/json.hpp>

#include "favorites_store.hpp"
#include "startup_cache_store.hpp"
#include "application/account_roster_policy.hpp"
#include "ports/log_port.hpp"

namespace xs::storage {
namespace {

using nlohmann::json;

constexpr size_t kMaxRosterBytes = 64u * 1024u;
constexpr size_t kMaxFieldBytes = 128u;
constexpr const char *kTokensKey = "tokens.json";
constexpr const char *kLegacyAvatarAltKey = "cache/avatar.bin";

std::string bounded_string_field(const json &j, const char *key) {
    auto it = j.find(key);
    if (it == j.end() || !it->is_string()) return {};
    std::string val = it->get<std::string>();
    if (val.size() > kMaxFieldBytes) val.resize(kMaxFieldBytes);
    return val;
}

int64_t int64_field(const json &j, const char *key) {
    auto it = j.find(key);
    if (it == j.end()) return 0;
    if (it->is_number_unsigned()) {
        const uint64_t v = it->get<uint64_t>();
        return v > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
                   ? std::numeric_limits<int64_t>::max()
                   : static_cast<int64_t>(v);
    }
    if (it->is_number_integer()) return std::max<int64_t>(0, it->get<int64_t>());
    return 0;
}

void extract_profile_from_startup_json(const std::string &text, std::string &gamertag,
                                       std::string &display_name) {
    if (text.empty()) return;
    json j = json::parse(text, nullptr, false);
    if (!j.is_object()) return;
    auto prof = j.find("profile");
    if (prof == j.end() || !prof->is_object()) return;
    gamertag = bounded_string_field(*prof, "gamertag");
    display_name = bounded_string_field(*prof, "display_name");
}

bool copy_optional_file(ports::StoragePort &storage, const std::string &src_key,
                        const std::string &dst_key, std::string *copied_bytes = nullptr) {
    auto loaded = storage.load(src_key);
    if (!loaded || !loaded->has_value() || (*loaded)->empty()) return false;
    auto saved = storage.save(dst_key, **loaded);
    if (!saved) {
        LOGW("storage", "Migration copy failed %s -> %s: %s", src_key.c_str(), dst_key.c_str(),
             saved.error().message_key.c_str());
        return false;
    }
    if (copied_bytes) *copied_bytes = std::move(**loaded);
    return true;
}

}  // namespace

AccountRoster parse_account_roster_text(const std::string &text, bool *valid) {
    if (valid) *valid = false;
    AccountRoster out;
    if (text.empty() || text.size() > kMaxRosterBytes) return out;
    json j = json::parse(text, nullptr, false);
    if (!j.is_object()) return out;

    auto version = j.find("version");
    if (version == j.end() || !version->is_number_integer() ||
        version->get<int>() != kAccountRosterVersion) {
        return out;
    }

    auto accounts = j.find("accounts");
    if (accounts == j.end() || !accounts->is_array()) return out;

    std::unordered_set<std::string> seen;
    seen.reserve(std::min(accounts->size(), kMaxSavedAccounts));
    for (const auto &item : *accounts) {
        if (out.accounts.size() >= kMaxSavedAccounts) break;
        if (!item.is_object()) continue;
        SavedAccount acct;
        acct.id = bounded_string_field(item, "id");
        if (!application::is_valid_account_id(acct.id)) continue;
        if (!seen.insert(acct.id).second) continue;
        acct.gamertag = bounded_string_field(item, "gamertag");
        acct.display_name = bounded_string_field(item, "display_name");
        acct.last_used_s = int64_field(item, "last_used_s");
        out.accounts.push_back(std::move(acct));
    }

    std::string active = bounded_string_field(j, "active_id");
    if (application::is_valid_account_id(active) &&
        application::find_account_by_id(out, active) != nullptr) {
        out.active_id = std::move(active);
    } else if (!out.accounts.empty()) {
        size_t best = 0;
        for (size_t i = 1; i < out.accounts.size(); ++i) {
            if (out.accounts[i].last_used_s > out.accounts[best].last_used_s) best = i;
        }
        out.active_id = out.accounts[best].id;
    }

    if (valid) *valid = true;
    return out;
}

std::string serialize_account_roster_text(const AccountRoster &roster) {
    json list = json::array();
    std::unordered_set<std::string> seen;
    seen.reserve(std::min(roster.accounts.size(), kMaxSavedAccounts));
    std::string active;
    for (const auto &acct : roster.accounts) {
        if (list.size() >= kMaxSavedAccounts) break;
        if (!application::is_valid_account_id(acct.id)) continue;
        if (!seen.insert(acct.id).second) continue;
        list.push_back(json{{"id", acct.id},
                            {"gamertag", acct.gamertag.substr(0, kMaxFieldBytes)},
                            {"display_name", acct.display_name.substr(0, kMaxFieldBytes)},
                            {"last_used_s", std::max<int64_t>(0, acct.last_used_s)}});
        if (acct.id == roster.active_id) active = acct.id;
    }
    if (active.empty() && !list.empty()) {
        active = list[0]["id"].get<std::string>();
    }
    return json{{"version", kAccountRosterVersion},
                {"active_id", active},
                {"accounts", std::move(list)}}
        .dump(2);
}

AccountRoster AccountRosterStore::load(bool *valid) {
    if (valid) *valid = false;
    auto loaded = storage_.load(kAccountRosterKey);
    if (!loaded) {
        LOGW("storage", "Account roster load failed: %s", loaded.error().message_key.c_str());
        return {};
    }
    if (!loaded->has_value() || (*loaded)->empty()) return {};
    bool ok = false;
    AccountRoster roster = parse_account_roster_text(**loaded, &ok);
    if (!ok) {
        LOGW("storage", "Ignoring corrupted or unsupported %s", kAccountRosterKey);
        return {};
    }
    if (valid) *valid = true;
    return roster;
}

bool AccountRosterStore::save(const AccountRoster &roster) {
    const std::string text = serialize_account_roster_text(roster);
    if (text.size() > kMaxRosterBytes) {
        LOGW("storage", "Account roster payload too large (%zu bytes); not saved", text.size());
        return false;
    }
    auto saved = storage_.save(kAccountRosterKey, text);
    if (!saved) {
        LOGW("storage", "Account roster save failed: %s", saved.error().message_key.c_str());
        return false;
    }
    return true;
}

AccountRoster AccountRosterStore::load_or_migrate(int64_t now_s) {
    bool valid = false;
    AccountRoster existing = load(&valid);
    if (valid) return existing;

    // Legacy single-account migration: copy top-level tokens/cache/favorites into accounts/default/,
    // write accounts.json, and remove legacy top-level files ONLY after both writes succeed.
    auto legacy_tokens = storage_.load(kTokensKey);
    if (legacy_tokens && legacy_tokens->has_value() && !(*legacy_tokens)->empty()) {
        const std::string dst_tokens =
            application::account_storage_key(kLegacyDefaultAccountId, kTokensKey);
        auto saved_tokens = storage_.save(dst_tokens, **legacy_tokens);
        if (!saved_tokens) {
            LOGW("storage", "Legacy token migration write failed: %s",
                 saved_tokens.error().message_key.c_str());
            return {};
        }

        std::string startup_json;
        const bool migrated_startup = copy_optional_file(
            storage_, StartupCacheStore::kSnapshotKey,
            application::account_storage_key(kLegacyDefaultAccountId, StartupCacheStore::kSnapshotKey),
            &startup_json);
        const bool migrated_startup_avatar = copy_optional_file(
            storage_, StartupCacheStore::kAvatarKey,
            application::account_storage_key(kLegacyDefaultAccountId, StartupCacheStore::kAvatarKey));
        std::string alt_avatar_bytes;
        const bool migrated_alt_avatar = copy_optional_file(
            storage_, kLegacyAvatarAltKey,
            application::account_storage_key(kLegacyDefaultAccountId, kLegacyAvatarAltKey),
            &alt_avatar_bytes);
        if (migrated_alt_avatar && !migrated_startup_avatar && !alt_avatar_bytes.empty()) {
            (void)storage_.save(
                application::account_storage_key(kLegacyDefaultAccountId, StartupCacheStore::kAvatarKey),
                alt_avatar_bytes);
        }
        const bool migrated_favorites = copy_optional_file(
            storage_, kFavoritesKey,
            application::account_storage_key(kLegacyDefaultAccountId, kFavoritesKey));

        SavedAccount acct;
        acct.id = kLegacyDefaultAccountId;
        acct.last_used_s = std::max<int64_t>(0, now_s);
        extract_profile_from_startup_json(startup_json, acct.gamertag, acct.display_name);

        AccountRoster migrated;
        migrated.active_id = acct.id;
        migrated.accounts.push_back(std::move(acct));
        if (!save(migrated)) {
            LOGW("storage", "Legacy account roster save failed; preserving legacy %s", kTokensKey);
            return {};
        }

        // Crash-safe cleanup: only after both scoped tokens.json and accounts.json are persisted.
        (void)storage_.remove(kTokensKey);
        if (migrated_startup) (void)storage_.remove(StartupCacheStore::kSnapshotKey);
        if (migrated_startup_avatar) (void)storage_.remove(StartupCacheStore::kAvatarKey);
        if (migrated_alt_avatar) (void)storage_.remove(kLegacyAvatarAltKey);
        if (migrated_favorites) (void)storage_.remove(kFavoritesKey);
        LOGI("storage", "Migrated legacy single-account data into accounts/%s/", kLegacyDefaultAccountId);
        return migrated;
    }

    // Recovery if accounts.json was corrupted after a prior migration already moved tokens.
    const std::string default_tokens_key =
        application::account_storage_key(kLegacyDefaultAccountId, kTokensKey);
    auto default_tokens = storage_.load(default_tokens_key);
    if (default_tokens && default_tokens->has_value() && !(*default_tokens)->empty()) {
        SavedAccount acct;
        acct.id = kLegacyDefaultAccountId;
        acct.last_used_s = std::max<int64_t>(0, now_s);
        auto startup = storage_.load(
            application::account_storage_key(kLegacyDefaultAccountId, StartupCacheStore::kSnapshotKey));
        if (startup && startup->has_value()) {
            extract_profile_from_startup_json(**startup, acct.gamertag, acct.display_name);
        }
        AccountRoster recovered;
        recovered.active_id = acct.id;
        recovered.accounts.push_back(std::move(acct));
        (void)save(recovered);
        LOGI("storage", "Recovered %s from existing accounts/%s/ session", kAccountRosterKey,
             kLegacyDefaultAccountId);
        return recovered;
    }

    return {};
}

void AccountRosterStore::purge_account_files(ports::StoragePort &root_storage,
                                             std::string_view account_id) {
    if (!application::is_valid_account_id(account_id)) return;
    static const char *const kPerAccountKeys[] = {
        kTokensKey,
        StartupCacheStore::kSnapshotKey,
        StartupCacheStore::kAvatarKey,
        kLegacyAvatarAltKey,
        kFavoritesKey,
    };
    for (const char *rel : kPerAccountKeys) {
        const std::string key = application::account_storage_key(account_id, rel);
        if (!key.empty()) (void)root_storage.remove(key);
    }
}

bool AccountRosterStore::copy_account_tokens(ports::StoragePort &root_storage, std::string_view src_id,
                                             std::string_view dst_id) {
    const std::string src = application::account_storage_key(src_id, kTokensKey);
    const std::string dst = application::account_storage_key(dst_id, kTokensKey);
    if (src.empty() || dst.empty()) return false;
    if (src == dst) return true;
    auto loaded = root_storage.load(src);
    if (!loaded || !loaded->has_value() || (*loaded)->empty()) return false;
    auto saved = root_storage.save(dst, **loaded);
    return static_cast<bool>(saved);
}

bool AccountRosterStore::commit_account_tokens(ports::StoragePort &root_storage, std::string_view src_id,
                                               std::string_view dst_id, bool purge_src_on_failure) {
    const bool copied = copy_account_tokens(root_storage, src_id, dst_id);
    if (src_id != dst_id && (copied || purge_src_on_failure)) {
        purge_account_files(root_storage, src_id);
    }
    return copied;
}

AccountRosterStore::ActiveProfileCommitResult AccountRosterStore::commit_active_account_profile(
    ports::StoragePort &root_storage, AccountRoster &roster, std::string_view current_slot_id,
    const std::string &gamertag, const std::string &display_name, int64_t now_s) {
    std::string cur_id = application::is_valid_account_id(current_slot_id)
                             ? std::string(current_slot_id)
                             : std::string(kLegacyDefaultAccountId);
    const std::string prev_id = cur_id;

    if (roster.accounts.empty()) {
        const std::string target_id = application::make_account_id_for_gamertag(gamertag, roster);
        if (target_id != prev_id && commit_account_tokens(root_storage, prev_id, target_id, false)) {
            cur_id = target_id;
        }
        application::upsert_account(roster, SavedAccount{cur_id, gamertag, display_name, now_s});
    } else {
        // Copy tokens BEFORE committing any gamertag-dedup merge to roster so a failed write
        // never leaves accounts.json pointing at a slot whose tokens were not updated.
        if (const auto *existing = application::find_account_by_gamertag(roster, gamertag);
            existing != nullptr && existing->id != prev_id) {
            const std::string canonical = existing->id;
            if (!commit_account_tokens(root_storage, prev_id, canonical, false)) {
                LOGW("storage", "Failed to migrate tokens from %s to %s; keeping current slot",
                     prev_id.c_str(), canonical.c_str());
                return {false, prev_id, false};
            }
            cur_id = canonical;
            application::remove_account(roster, prev_id);
        }
        application::upsert_account(roster, SavedAccount{cur_id, gamertag, display_name, now_s});
    }

    AccountRosterStore roster_store(root_storage);
    roster_store.save(roster);
    return {true, cur_id, cur_id != prev_id};
}

}  // namespace xs::storage
