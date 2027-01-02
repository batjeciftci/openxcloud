// Host unit tests for multi-account household roster domain/policy, atomic accounts.json
// persistence, crash-safe legacy migration, ScopedStoragePort + FileStorage isolation,
// and Profile overlay navigation / pointer hit-test parity.
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "fake_ports.hpp"
#include "account_roster_store.hpp"
#include "favorites_store.hpp"
#include "file_storage.hpp"
#include "scoped_storage.hpp"
#include "settings_store.hpp"
#include "startup_cache_store.hpp"
#include "application/account_roster_policy.hpp"

using namespace xs;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        g_checks++;                                                              \
        auto _a = (a);                                                           \
        auto _b = (b);                                                           \
        if (!(_a == _b)) {                                                       \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                        \
    } while (0)

namespace {

// Failing-save StoragePort wrapper to test crash-safe legacy migration rollback behavior.
class FailKeyStorage : public ports::StoragePort {
public:
    FailKeyStorage(ports::StoragePort &inner, std::string fail_key)
        : inner_(inner), fail_key_(std::move(fail_key)) {}

    Result<std::optional<std::string>> load(const std::string &key) override { return inner_.load(key); }
    Result<void> save(const std::string &key, const std::string &value) override {
        if (key == fail_key_) return Result<void>::failure({"storage.write_failed", "storage.write_failed"});
        return inner_.save(key, value);
    }
    Result<void> remove(const std::string &key) override { return inner_.remove(key); }
    std::string cache_path(const std::string &key) override { return inner_.cache_path(key); }

private:
    ports::StoragePort &inner_;
    std::string fail_key_;
};

// Mirror of the Profile hit mapping from screens.hpp (without requiring SDL headers in this pure host test).
constexpr int kProfileRowBase = 330;
constexpr int kProfileAddAccount = 335;
constexpr int kProfileSwitchAccountBase = 460;

int profile_hit_for_item_mirror(const application::ProfileRowItem &item) {
    switch (item.kind) {
        case application::ProfileRowKind::SwitchAccount:
            return item.account_index >= 0 && item.account_index < static_cast<int>(kMaxSavedAccounts)
                       ? kProfileSwitchAccountBase + item.account_index
                       : 0;
        case application::ProfileRowKind::AddAccount: return kProfileAddAccount;
        case application::ProfileRowKind::Consoles: return kProfileRowBase + 0;
        case application::ProfileRowKind::Controllers: return kProfileRowBase + 1;
        case application::ProfileRowKind::Settings: return kProfileRowBase + 2;
        case application::ProfileRowKind::Search: return kProfileRowBase + 3;
        case application::ProfileRowKind::SignOut: return kProfileRowBase + 4;
    }
    return 0;
}

std::optional<application::ProfileRowItem> profile_item_for_hit_mirror(int hit_id, size_t other_count,
                                                                       bool can_add) {
    if (hit_id >= kProfileSwitchAccountBase &&
        hit_id < kProfileSwitchAccountBase + static_cast<int>(other_count)) {
        return application::ProfileRowItem{application::ProfileRowKind::SwitchAccount,
                                           hit_id - kProfileSwitchAccountBase};
    }
    if (hit_id == kProfileAddAccount && can_add) {
        return application::ProfileRowItem{application::ProfileRowKind::AddAccount, -1};
    }
    if (hit_id == kProfileRowBase + 0)
        return application::ProfileRowItem{application::ProfileRowKind::Consoles, -1};
    if (hit_id == kProfileRowBase + 1)
        return application::ProfileRowItem{application::ProfileRowKind::Controllers, -1};
    if (hit_id == kProfileRowBase + 2)
        return application::ProfileRowItem{application::ProfileRowKind::Settings, -1};
    if (hit_id == kProfileRowBase + 3)
        return application::ProfileRowItem{application::ProfileRowKind::Search, -1};
    if (hit_id == kProfileRowBase + 4)
        return application::ProfileRowItem{application::ProfileRowKind::SignOut, -1};
    return std::nullopt;
}

}  // namespace

static void test_account_id_validation_and_storage_keys() {
    CHECK(application::is_valid_account_id("a"));
    CHECK(application::is_valid_account_id("default"));
    CHECK(application::is_valid_account_id("Player_1-test"));
    CHECK(application::is_valid_account_id(std::string(32, 'a')));

    // Reject empty, >32 chars, path traversal, separators, spaces, non-ASCII.
    CHECK(!application::is_valid_account_id(""));
    CHECK(!application::is_valid_account_id(std::string(33, 'a')));
    CHECK(!application::is_valid_account_id("."));
    CHECK(!application::is_valid_account_id(".."));
    CHECK(!application::is_valid_account_id("../etc"));
    CHECK(!application::is_valid_account_id("a/b"));
    CHECK(!application::is_valid_account_id("a\\b"));
    CHECK(!application::is_valid_account_id("a b"));
    CHECK(!application::is_valid_account_id("a.b"));
    CHECK(!application::is_valid_account_id(std::string("ok\0bad", 6)));
    CHECK(!application::is_valid_account_id("caf\xC3\xA9"));

    // Relative storage key validation & account_storage_key composition.
    CHECK_EQ(application::account_storage_key("alice", "tokens.json"),
             std::string("accounts/alice/tokens.json"));
    CHECK_EQ(application::account_storage_key("alice", "cache/startup.json"),
             std::string("accounts/alice/cache/startup.json"));
    CHECK(application::account_storage_key("../alice", "tokens.json").empty());
    CHECK(application::account_storage_key("alice", "../tokens.json").empty());
    CHECK(application::account_storage_key("alice", "/etc/passwd").empty());
    CHECK(application::account_storage_key("alice", "cache/../tokens.json").empty());
    CHECK(application::account_storage_key("alice", "cache//startup.json").empty());
    CHECK(application::account_storage_key("alice", "cache\\startup.json").empty());
    CHECK(application::account_storage_key("alice", "").empty());
}

static void test_slug_generation_and_roster_policy() {
    AccountRoster roster;

    // Deterministic slug generation.
    CHECK_EQ(application::make_account_id_for_gamertag("Alex River#42", roster),
             std::string("alex-river-42"));
    CHECK_EQ(application::make_account_id_for_gamertag("!!!", roster), std::string("account-1"));
    CHECK_EQ(application::make_account_id_for_gamertag("", roster), std::string("account-1"));

    // Upsert new account and collision suffixes.
    const std::string id1 =
        application::upsert_account(roster, SavedAccount{"alex", "Alex", "Alex One", 100});
    CHECK_EQ(id1, std::string("alex"));
    CHECK_EQ(roster.active_id, std::string("alex"));
    CHECK_EQ(roster.accounts.size(), 1u);

    CHECK_EQ(application::make_account_id_for_gamertag("Alex", roster), std::string("alex-2"));
    CHECK_EQ(application::make_account_id_for_gamertag("ALEX", roster), std::string("alex-2"));

    // Upsert deduplicates by case-insensitive gamertag (even when passed a different temp ID).
    const std::string dedup_id =
        application::upsert_account(roster, SavedAccount{"pending-99", "aLeX", "Alex Updated", 250});
    CHECK_EQ(dedup_id, std::string("alex"));
    CHECK_EQ(roster.accounts.size(), 1u);
    CHECK_EQ(roster.accounts[0].gamertag, std::string("aLeX"));
    CHECK_EQ(roster.accounts[0].display_name, std::string("Alex Updated"));
    CHECK_EQ(roster.accounts[0].last_used_s, 250);
    CHECK_EQ(roster.active_id, std::string("alex"));

    // Fill up to kMaxSavedAccounts (8) and verify 9th distinct account is rejected.
    for (size_t i = 2; i <= kMaxSavedAccounts; ++i) {
        const std::string id = "user-" + std::to_string(i);
        const std::string gt = "Gamer" + std::to_string(i);
        const std::string res = application::upsert_account(
            roster, SavedAccount{id, gt, "Name " + std::to_string(i), static_cast<int64_t>(i * 100)});
        CHECK_EQ(res, id);
    }
    CHECK_EQ(roster.accounts.size(), kMaxSavedAccounts);
    CHECK(application::upsert_account(roster, SavedAccount{"user-9", "Gamer9", "Nine", 900}).empty());
    CHECK_EQ(roster.accounts.size(), kMaxSavedAccounts);

    // Updating an existing account at cap still succeeds.
    CHECK_EQ(application::upsert_account(roster, SavedAccount{"user-3", "Gamer3", "Updated 3", 950}),
             std::string("user-3"));
    CHECK_EQ(roster.active_id, std::string("user-3"));

    // other_accounts_sorted excludes active_id and orders by descending last_used_s.
    const auto others = application::other_accounts_sorted(roster);
    CHECK_EQ(others.size(), kMaxSavedAccounts - 1);
    CHECK_EQ(others.front().id, std::string("user-8"));
    for (const auto &a : others) CHECK(a.id != roster.active_id);

    // Removing active account promotes most-recently-used remaining account (user-8, last_used_s=800).
    CHECK(application::remove_account(roster, "user-3"));
    CHECK_EQ(roster.active_id, std::string("user-8"));

    // Removing non-active account keeps active_id unchanged.
    CHECK(application::remove_account(roster, "user-2"));
    CHECK_EQ(roster.active_id, std::string("user-8"));
    CHECK(!application::remove_account(roster, "nonexistent"));

    // Removing all remaining accounts clears active_id.
    while (!roster.accounts.empty()) {
        const std::string id = roster.accounts.front().id;
        CHECK(application::remove_account(roster, id));
    }
    CHECK(roster.active_id.empty());
}

static void test_legacy_migration_and_crash_safety() {
    fake::StoragePort root;
    root.save("settings.json", R"({"resolution":2})");
    root.save("tokens.json", R"({"msa":{"refresh_token":"legacy-secret-refresh"}})");
    root.save("cache/startup.json",
              R"({"version":1,"profile":{"gamertag":"LegacyTag","display_name":"Legacy Name"},"titles":[],"consoles":[]})");
    root.save("cache/startup-avatar.bin", "PNG_AVATAR_BYTES");
    root.save("cache/avatar.bin", "ALT_AVATAR_BYTES");
    root.save("favorites.json", R"({"version":1,"favorites":["HALO","FORZA"]})");

    // Crash safety: if saving accounts.json fails, legacy tokens.json MUST NOT be removed!
    {
        FailKeyStorage failing(root, storage::kAccountRosterKey);
        storage::AccountRosterStore store(failing);
        AccountRoster failed = store.load_or_migrate(500);
        CHECK(failed.accounts.empty());
        auto still_there = root.load("tokens.json");
        CHECK(still_there && still_there->has_value());
    }

    // Now succeed cleanly.
    storage::AccountRosterStore store(root);
    AccountRoster migrated = store.load_or_migrate(1234);
    CHECK_EQ(migrated.active_id, std::string("default"));
    CHECK_EQ(migrated.accounts.size(), 1u);
    CHECK_EQ(migrated.accounts[0].id, std::string("default"));
    CHECK_EQ(migrated.accounts[0].gamertag, std::string("LegacyTag"));
    CHECK_EQ(migrated.accounts[0].display_name, std::string("Legacy Name"));
    CHECK_EQ(migrated.accounts[0].last_used_s, 1234);

    // accounts.json MUST NOT contain any token or secret strings!
    auto roster_text = root.load(storage::kAccountRosterKey);
    CHECK(roster_text && roster_text->has_value());
    CHECK((*roster_text)->find("legacy-secret-refresh") == std::string::npos);
    CHECK((*roster_text)->find("refresh_token") == std::string::npos);

    // Scoped files exist under accounts/default/.
    auto moved_tok = root.load("accounts/default/tokens.json");
    CHECK(moved_tok && moved_tok->has_value());
    CHECK((*moved_tok)->find("legacy-secret-refresh") != std::string::npos);
    auto moved_startup = root.load("accounts/default/cache/startup.json");
    CHECK(moved_startup && moved_startup->has_value());
    auto moved_avatar = root.load("accounts/default/cache/startup-avatar.bin");
    CHECK(moved_avatar && moved_avatar->has_value() && **moved_avatar == "PNG_AVATAR_BYTES");
    auto moved_favs = root.load("accounts/default/favorites.json");
    CHECK(moved_favs && moved_favs->has_value());

    // Legacy top-level account files removed; device-wide settings.json untouched!
    auto old_tok = root.load("tokens.json");
    CHECK(old_tok && !old_tok->has_value());
    auto old_fav = root.load("favorites.json");
    CHECK(old_fav && !old_fav->has_value());
    auto settings = root.load("settings.json");
    CHECK(settings && settings->has_value() && **settings == R"({"resolution":2})");

    // Subsequent load_or_migrate reads accounts.json directly.
    AccountRoster again = store.load_or_migrate(9999);
    CHECK_EQ(again.active_id, std::string("default"));
    CHECK_EQ(again.accounts[0].last_used_s, 1234);
}

static void test_two_account_isolation_and_purge() {
    fake::StoragePort root;
    root.save("settings.json", R"({"max_kbps":15000})");

    storage::ScopedStoragePort scoped(root, "alice");
    CHECK(scoped.save("tokens.json", R"({"msa":{"refresh_token":"alice-token"}})").ok());
    {
        storage::FavoritesStore favs(scoped);
        CHECK(favs.save({"GAME_ALICE_1", "GAME_ALICE_2"}));
        storage::StartupCacheStore cache(scoped);
        application::StartupSnapshot snap;
        snap.profile.gamertag = "AliceTag";
        CHECK(cache.save_snapshot(snap));
        CHECK(cache.save_avatar("ALICE_PNG"));
    }

    // Switch scope to Bob and verify total isolation.
    scoped.set_account_id("bob");
    CHECK(scoped.save("tokens.json", R"({"msa":{"refresh_token":"bob-token"}})").ok());
    {
        storage::FavoritesStore favs(scoped);
        CHECK(favs.load().empty());
        CHECK(favs.save({"GAME_BOB_1"}));
        storage::StartupCacheStore cache(scoped);
        CHECK(!cache.load_snapshot().has_value());
        application::StartupSnapshot snap;
        snap.profile.gamertag = "BobTag";
        CHECK(cache.save_snapshot(snap));
    }

    // Verify Alice's isolated files remain intact.
    scoped.set_account_id("alice");
    {
        auto tok = scoped.load("tokens.json");
        CHECK(tok && tok->has_value() && (*tok)->find("alice-token") != std::string::npos);
        storage::FavoritesStore favs(scoped);
        auto alice_favs = favs.load();
        CHECK_EQ(alice_favs.size(), 2u);
        CHECK_EQ(alice_favs[0], std::string("GAME_ALICE_1"));
        storage::StartupCacheStore cache(scoped);
        auto snap = cache.load_snapshot();
        CHECK(snap && snap->profile.gamertag == "AliceTag");
    }

    // Purge Alice: removes all of Alice's files without touching Bob or device settings.json.
    storage::AccountRosterStore::purge_account_files(root, "alice");
    {
        scoped.set_account_id("alice");
        auto tok = scoped.load("tokens.json");
        CHECK(tok && !tok->has_value());
        storage::FavoritesStore favs(scoped);
        CHECK(favs.load().empty());
        storage::StartupCacheStore cache(scoped);
        CHECK(!cache.load_snapshot().has_value());
        CHECK(!cache.load_avatar().has_value());
    }
    {
        scoped.set_account_id("bob");
        auto tok = scoped.load("tokens.json");
        CHECK(tok && tok->has_value() && (*tok)->find("bob-token") != std::string::npos);
        storage::FavoritesStore favs(scoped);
        CHECK_EQ(favs.load().size(), 1u);
        storage::StartupCacheStore cache(scoped);
        auto snap = cache.load_snapshot();
        CHECK(snap && snap->profile.gamertag == "BobTag");
    }
    auto settings = root.load("settings.json");
    CHECK(settings && settings->has_value() && **settings == R"({"max_kbps":15000})");
}

static void test_corrupt_roster_and_traversal_rejection() {
    bool valid = true;
    CHECK(storage::parse_account_roster_text("", &valid).accounts.empty());
    CHECK(!valid);
    CHECK(storage::parse_account_roster_text("{corrupt", &valid).accounts.empty());
    CHECK(!valid);
    CHECK(storage::parse_account_roster_text("[]", &valid).accounts.empty());
    CHECK(!valid);
    CHECK(storage::parse_account_roster_text(R"({"version":99,"accounts":[]})", &valid).accounts.empty());
    CHECK(!valid);

    // Traversal IDs in accounts.json are silently stripped; valid entries survive.
    const std::string mixed = R"({
        "version": 1,
        "active_id": "../evil",
        "accounts": [
            {"id": "../evil", "gamertag": "Evil", "last_used_s": 999},
            {"id": "/etc/passwd", "gamertag": "Root", "last_used_s": 888},
            {"id": "valid-1", "gamertag": "GoodOne", "display_name": "Good", "last_used_s": 100},
            {"id": "valid-2", "gamertag": "GoodTwo", "display_name": "Better", "last_used_s": 200}
        ]
    })";
    AccountRoster parsed = storage::parse_account_roster_text(mixed, &valid);
    CHECK(valid);
    CHECK_EQ(parsed.accounts.size(), 2u);
    CHECK_EQ(parsed.active_id, std::string("valid-2"));  // promoted most-recent valid account
}

static void test_real_file_storage_nested_and_permissions() {
    char tmpl[] = "/tmp/xc-multi-account-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;

    storage::FileStorage fs(dir);
    // Reject traversal / absolute paths.
    CHECK(!fs.save("../escape.json", "x").ok());
    CHECK(!fs.save("/tmp/escape.json", "x").ok());
    CHECK(!fs.save("accounts/../escape.json", "x").ok());
    CHECK(!fs.load("../escape.json").ok());
    CHECK(!fs.remove("../escape.json").ok());

    // Nested per-account writes create parent directories and keep 0600 permissions.
    storage::ScopedStoragePort scoped(fs, "household-1");
    CHECK(scoped.save("tokens.json", R"({"msa":{"refresh_token":"tok"}})").ok());
    CHECK(scoped.save("cache/startup.json", R"({"version":1})").ok());

    const std::string tok_path = std::string(dir) + "/accounts/household-1/tokens.json";
    struct stat st {};
    CHECK_EQ(stat(tok_path.c_str(), &st), 0);
    CHECK_EQ(static_cast<unsigned int>(st.st_mode & 0777), 0600u);

    auto read_back = scoped.load("tokens.json");
    CHECK(read_back && read_back->has_value() && (*read_back)->find("tok") != std::string::npos);

    // Cleanup temp directory tree.
    storage::AccountRosterStore::purge_account_files(fs, "household-1");
    rmdir((std::string(dir) + "/accounts/household-1/cache").c_str());
    rmdir((std::string(dir) + "/accounts/household-1").c_str());
    rmdir((std::string(dir) + "/accounts").c_str());
    rmdir(dir);
}

static void test_file_storage_fail_closed_reads() {
    char tmpl[] = "/tmp/xc-file-storage-failclosed-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;

    const std::string root(dir);
    storage::FileStorage fs(root);

    // 1. Missing file returns empty optional (not an error).
    {
        auto missing = fs.load("does_not_exist.json");
        CHECK(missing.ok());
        CHECK(!missing->has_value());
    }

    // 2. Symlink to a valid regular file is refused fail-closed via O_NOFOLLOW.
    CHECK(fs.save("real.json", R"({"ok":true})").ok());
    const std::string real_path = root + "/real.json";
    const std::string link_path = root + "/link.json";
    CHECK_EQ(symlink(real_path.c_str(), link_path.c_str()), 0);
    {
        auto res = fs.load("link.json");
        CHECK(!res.ok());
        CHECK_EQ(res.error().code, std::string("storage.not_regular"));
    }

    // 3. Non-regular files (directory and FIFO) are refused fail-closed without blocking.
    const std::string subdir_path = root + "/subdir";
    CHECK_EQ(mkdir(subdir_path.c_str(), 0700), 0);
    {
        auto res = fs.load("subdir");
        CHECK(!res.ok());
        CHECK_EQ(res.error().code, std::string("storage.not_regular"));
    }
    const std::string fifo_path = root + "/pipe.fifo";
    CHECK_EQ(mkfifo(fifo_path.c_str(), 0600), 0);
    {
        auto res = fs.load("pipe.fifo");
        CHECK(!res.ok());
        CHECK_EQ(res.error().code, std::string("storage.not_regular"));
    }

    // 4. Oversize files are refused fail-closed (both custom bound and kMaxStorageFileBytes).
    {
        const std::string medium(2048, 'a');
        CHECK(fs.save("medium.bin", medium).ok());
        auto too_big_custom = fs.load_bounded("medium.bin", 1024);
        CHECK(!too_big_custom.ok());
        CHECK_EQ(too_big_custom.error().code, std::string("storage.too_large"));

        auto exact_custom = fs.load_bounded("medium.bin", 2048);
        CHECK(exact_custom.ok());
        CHECK(exact_custom->has_value());
        CHECK_EQ((*exact_custom)->size(), 2048u);
    }
    {
        // Create a sparse file of kMaxStorageFileBytes + 1 bytes to test the global 8 MiB cap fast.
        const std::string huge_path = root + "/huge.bin";
        FILE *f = fopen(huge_path.c_str(), "wb");
        CHECK(f != nullptr);
        if (f) {
            CHECK_EQ(fseek(f, static_cast<long>(storage::FileStorage::kMaxStorageFileBytes), SEEK_SET), 0);
            CHECK_EQ(fputc('x', f), static_cast<int>('x'));
            fclose(f);
        }
        auto too_big_default = fs.load("huge.bin");
        CHECK(!too_big_default.ok());
        CHECK_EQ(too_big_default.error().code, std::string("storage.too_large"));
        unlink(huge_path.c_str());
    }

    // 5. Atomic writes refuse symlinks fail-closed (both temp symlink and target symlink) while
    //    cleanly replacing stale regular .tmp leftovers.
    {
        const std::string victim_path = root + "/victim.json";
        CHECK(fs.save("victim.json", "ORIGINAL").ok());

        const std::string tmp_link = root + "/target.json.tmp";
        CHECK_EQ(symlink(victim_path.c_str(), tmp_link.c_str()), 0);
        CHECK(!fs.save("target.json", "POISONED").ok());
        auto victim = fs.load("victim.json");
        CHECK(victim && victim->has_value() && **victim == "ORIGINAL");
        unlink(tmp_link.c_str());

        const std::string target_link = root + "/target_link.json";
        CHECK_EQ(symlink(victim_path.c_str(), target_link.c_str()), 0);
        CHECK(!fs.save("target_link.json", "POISONED").ok());
        victim = fs.load("victim.json");
        CHECK(victim && victim->has_value() && **victim == "ORIGINAL");
        unlink(target_link.c_str());

        // Stale regular .tmp leftover is unlinked and replaced cleanly.
        const std::string stale_tmp = root + "/clean.json.tmp";
        FILE *sf = fopen(stale_tmp.c_str(), "wb");
        CHECK(sf != nullptr);
        if (sf) {
            fputs("STALE", sf);
            fclose(sf);
        }
        CHECK(fs.save("clean.json", R"({"clean":true})").ok());
        auto clean = fs.load("clean.json");
        CHECK(clean && clean->has_value() && **clean == R"({"clean":true})");
        unlink((root + "/clean.json").c_str());
        unlink(victim_path.c_str());
    }

    unlink(fifo_path.c_str());
    rmdir(subdir_path.c_str());
    unlink(link_path.c_str());
    unlink(real_path.c_str());
    unlink((root + "/medium.bin").c_str());
    rmdir(dir);
}

static void test_profile_overlay_navigation_and_pointer_parity() {
    // 1. Single account + Add account: 6 rows.
    {
        const auto rows = application::build_profile_rows(0, true);
        CHECK_EQ(rows.size(), 6u);
        CHECK(rows[0].kind == application::ProfileRowKind::AddAccount);
        CHECK(rows[1].kind == application::ProfileRowKind::Consoles);
        CHECK(rows[5].kind == application::ProfileRowKind::SignOut);
    }

    // 2. Multi-account with scrolling (6 other accounts, 4 visible): D-pad clamps and scrolls.
    {
        int focus = 0;
        int scroll = 0;
        const size_t other_n = 6;
        const auto rows = application::build_profile_rows(other_n, true);
        CHECK_EQ(rows.size(), other_n + 6);

        // Moving down through the 6 switchable accounts advances scroll cleanly.
        for (int step = 0; step < 5; ++step) {
            CHECK(application::step_profile_navigation(focus, scroll, other_n, true, UiAction::Down) ==
                  application::ProfileNavOutcome::None);
        }
        CHECK_EQ(focus, 5);
        CHECK_EQ(scroll, 2);  // window [2, 6)

        // Stepping Up to row 0 pulls scroll back to 0.
        for (int step = 0; step < 5; ++step) {
            CHECK(application::step_profile_navigation(focus, scroll, other_n, true, UiAction::Up) ==
                  application::ProfileNavOutcome::None);
        }
        CHECK_EQ(focus, 0);
        CHECK_EQ(scroll, 0);

        // Up at 0 clamps.
        CHECK(application::step_profile_navigation(focus, scroll, other_n, true, UiAction::Up) ==
              application::ProfileNavOutcome::None);
        CHECK_EQ(focus, 0);

        // Confirm activates; Left/Back/Exit closes.
        CHECK(application::step_profile_navigation(focus, scroll, other_n, true, UiAction::Confirm) ==
              application::ProfileNavOutcome::Activate);
        CHECK(application::step_profile_navigation(focus, scroll, other_n, true, UiAction::Left) ==
              application::ProfileNavOutcome::CloseProfile);
        CHECK(application::step_profile_navigation(focus, scroll, other_n, true, UiAction::Back) ==
              application::ProfileNavOutcome::CloseProfile);
        CHECK(application::step_profile_navigation(focus, scroll, other_n, true, UiAction::Exit) ==
              application::ProfileNavOutcome::CloseProfile);

        // Pointer hit-test parity: every row maps to a distinct hit ID that round-trips identically.
        std::set<int> seen_hits;
        for (const auto &row : rows) {
            const int hit_id = profile_hit_for_item_mirror(row);
            CHECK(hit_id > 0);
            CHECK(seen_hits.insert(hit_id).second);
            const auto back = profile_item_for_hit_mirror(hit_id, other_n, true);
            CHECK(back.has_value());
            CHECK(back->kind == row.kind);
            CHECK_EQ(back->account_index, row.account_index);
        }
    }

    // 3. Cap reached (can_add = false): AddAccount omitted and its hit ID ignored.
    {
        const auto rows = application::build_profile_rows(7, false);
        CHECK_EQ(rows.size(), 12u);
        CHECK_EQ(application::find_profile_row_index(rows, application::ProfileRowKind::AddAccount), -1);
        CHECK(!profile_item_for_hit_mirror(kProfileAddAccount, 7, false).has_value());
    }
}

static void test_commit_account_tokens_staging_purge_and_rollback() {
    // 1. Add-account retry path (purge_src_on_failure=true): when committing staging tokens to
    //    target fails, stale staging tokens MUST be purged so a retry starts clean.
    {
        fake::StoragePort root;
        root.save("accounts/pending/tokens.json", R"({"msa":{"refresh_token":"stale-staging-tok"}})");
        FailKeyStorage failing(root, "accounts/alice/tokens.json");

        CHECK(!storage::AccountRosterStore::commit_account_tokens(failing, "pending", "alice", true));

        // Stale staging token was purged; target was never written.
        auto staging = root.load("accounts/pending/tokens.json");
        CHECK(staging && !staging->has_value());
        auto target = root.load("accounts/alice/tokens.json");
        CHECK(target && !target->has_value());
    }

    // 2. Copy-before-commit rollback path (purge_src_on_failure=false): when migrating an active
    //    account's tokens to a canonical slot fails, source tokens MUST remain intact and the
    //    caller must not mutate roster_.
    {
        fake::StoragePort root;
        root.save("accounts/default/tokens.json", R"({"msa":{"refresh_token":"active-tok"}})");
        root.save("accounts/alice/tokens.json", R"({"msa":{"refresh_token":"old-alice-tok"}})");
        FailKeyStorage failing(root, "accounts/alice/tokens.json");

        CHECK(!storage::AccountRosterStore::commit_account_tokens(failing, "default", "alice", false));

        // Active source tokens remain intact; existing canonical tokens untouched.
        auto src = root.load("accounts/default/tokens.json");
        CHECK(src && src->has_value() && (*src)->find("active-tok") != std::string::npos);
        auto dst = root.load("accounts/alice/tokens.json");
        CHECK(dst && dst->has_value() && (*dst)->find("old-alice-tok") != std::string::npos);
    }

    // 3. Success path: copies tokens to destination and purges staging source.
    {
        fake::StoragePort root;
        root.save("accounts/pending/tokens.json", R"({"msa":{"refresh_token":"fresh-tok"}})");
        CHECK(storage::AccountRosterStore::commit_account_tokens(root, "pending", "bob", true));

        auto src = root.load("accounts/pending/tokens.json");
        CHECK(src && !src->has_value());
        auto dst = root.load("accounts/bob/tokens.json");
        CHECK(dst && dst->has_value() && (*dst)->find("fresh-tok") != std::string::npos);
    }
}

static void test_commit_active_account_profile_dedup_no_zombie_slot() {
    // 1. Bug 2 regression guard: signing in on slot `alice` with Bob's gamertag migrates tokens
    //    into `bob`, purges `accounts/alice/*`, and removes `alice` from roster and accounts.json
    //    so zero zombie `alice` slot remains under Switch account.
    {
        fake::StoragePort root;
        AccountRoster roster;
        roster.active_id = "alice";
        roster.accounts = {
            SavedAccount{"alice", "AliceTag", "Alice", 100},
            SavedAccount{"bob", "BobTag", "Bob", 200},
        };
        CHECK(storage::AccountRosterStore(root).save(roster));
        CHECK(root.save("accounts/alice/tokens.json", R"({"msa":{"refresh_token":"bob-fresh-tok"}})").ok());
        CHECK(root.save("accounts/bob/tokens.json", R"({"msa":{"refresh_token":"bob-old-tok"}})").ok());
        CHECK(root.save("accounts/bob/favorites.json", R"({"version":1,"favorites":["HALO"]})").ok());

        const auto res = storage::AccountRosterStore::commit_active_account_profile(
            root, roster, "alice", "bobtag", "Bob Updated", 500);
        CHECK(res.committed);
        CHECK(res.slot_changed);
        CHECK_EQ(res.final_id, std::string("bob"));
        CHECK_EQ(roster.active_id, std::string("bob"));
        CHECK_EQ(roster.accounts.size(), 1u);
        CHECK(application::find_account_by_id(roster, "alice") == nullptr);
        CHECK(application::find_account_by_id(roster, "bob") != nullptr);

        // Reload accounts.json from storage to verify persisted roster has zero zombie slot.
        bool valid = false;
        const AccountRoster reloaded = storage::AccountRosterStore(root).load(&valid);
        CHECK(valid);
        CHECK_EQ(reloaded.accounts.size(), 1u);
        CHECK_EQ(reloaded.active_id, std::string("bob"));
        CHECK(application::find_account_by_id(reloaded, "alice") == nullptr);

        // Old slot files purged; Bob's migrated tokens and favorites preserved cleanly.
        auto alice_tok = root.load("accounts/alice/tokens.json");
        CHECK(alice_tok && !alice_tok->has_value());
        auto bob_tok = root.load("accounts/bob/tokens.json");
        CHECK(bob_tok && bob_tok->has_value() && (*bob_tok)->find("bob-fresh-tok") != std::string::npos);
        auto bob_favs = root.load("accounts/bob/favorites.json");
        CHECK(bob_favs && bob_favs->has_value() && (*bob_favs)->find("HALO") != std::string::npos);
    }

    // 2. Rollback guard: if migrating tokens from `alice` to `bob` fails, keep `alice` intact.
    {
        fake::StoragePort root;
        AccountRoster roster;
        roster.active_id = "alice";
        roster.accounts = {
            SavedAccount{"alice", "AliceTag", "Alice", 100},
            SavedAccount{"bob", "BobTag", "Bob", 200},
        };
        CHECK(root.save("accounts/alice/tokens.json", R"({"msa":{"refresh_token":"bob-fresh-tok"}})").ok());
        CHECK(root.save("accounts/bob/tokens.json", R"({"msa":{"refresh_token":"bob-old-tok"}})").ok());
        FailKeyStorage failing(root, "accounts/bob/tokens.json");

        const auto res = storage::AccountRosterStore::commit_active_account_profile(
            failing, roster, "alice", "BobTag", "Bob", 500);
        CHECK(!res.committed);
        CHECK(!res.slot_changed);
        CHECK_EQ(roster.accounts.size(), 2u);
        CHECK_EQ(roster.active_id, std::string("alice"));
        auto alice_tok = root.load("accounts/alice/tokens.json");
        CHECK(alice_tok && alice_tok->has_value());
    }

    // 3. Initial sign-in on empty roster migrates legacy `default` slot to gamertag slug.
    {
        fake::StoragePort root;
        AccountRoster roster;
        CHECK(root.save("accounts/default/tokens.json", R"({"msa":{"refresh_token":"first-tok"}})").ok());

        const auto res = storage::AccountRosterStore::commit_active_account_profile(
            root, roster, "default", "AliceTag", "Alice", 300);
        CHECK(res.committed);
        CHECK(res.slot_changed);
        CHECK_EQ(res.final_id, std::string("alicetag"));
        CHECK_EQ(roster.accounts.size(), 1u);
        CHECK_EQ(roster.active_id, std::string("alicetag"));
        auto old_tok = root.load("accounts/default/tokens.json");
        CHECK(old_tok && !old_tok->has_value());
        auto new_tok = root.load("accounts/alicetag/tokens.json");
        CHECK(new_tok && new_tok->has_value() && (*new_tok)->find("first-tok") != std::string::npos);
    }
}

static void test_scoped_storage_rejects_invalid_account_id() {
    fake::StoragePort root;
    storage::ScopedStoragePort scoped(root, "alice");
    CHECK_EQ(scoped.account_id(), std::string("alice"));
    CHECK(!scoped.set_account_id(""));
    CHECK(!scoped.set_account_id("../evil"));
    CHECK(!scoped.set_account_id("a/b"));
    CHECK(!scoped.set_account_id("with space"));
    CHECK_EQ(scoped.account_id(), std::string("alice"));
    CHECK(scoped.set_account_id("bob"));
    CHECK_EQ(scoped.account_id(), std::string("bob"));
}

static void test_file_storage_concurrent_writes_and_error_classification() {
    char tmpl[] = "/tmp/xc-file-storage-conc-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string root(dir);
    storage::FileStorage fs(root);

    // 1. Concurrent multi-thread writes to the same key never fail with EEXIST/ENOENT or corrupt JSON.
    {
        constexpr int kThreads = 8;
        constexpr int kIters = 40;
        std::atomic<int> failures{0};
        std::vector<std::thread> workers;
        workers.reserve(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            workers.emplace_back([&, t] {
                for (int i = 0; i < kIters; ++i) {
                    const std::string payload =
                        "{\"thread\":" + std::to_string(t) + ",\"iter\":" + std::to_string(i) + "}";
                    if (!fs.save("accounts/alice/tokens.json", payload).ok()) {
                        failures.fetch_add(1, std::memory_order_relaxed);
                    }
                    auto loaded = fs.load("accounts/alice/tokens.json");
                    if (loaded.ok() && loaded->has_value()) {
                        const std::string &v = **loaded;
                        if (v.size() < 2 || v.front() != '{' || v.back() != '}') {
                            failures.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                }
            });
        }
        for (auto &w : workers) w.join();
        CHECK_EQ(failures.load(), 0);
        auto final_val = fs.load("accounts/alice/tokens.json");
        CHECK(final_val.ok() && final_val->has_value());
    }

    // 2. Structured allowlisted error codes without filesystem path leaks.
    {
        auto invalid = fs.save("../escape.json", "x");
        CHECK(!invalid.ok());
        CHECK_EQ(invalid.error().code, std::string("storage.invalid_key"));
        CHECK(invalid.error().message_key.find(root) == std::string::npos);

        // Symlink target -> storage.write_failed.symlink
        CHECK(fs.save("real_target.json", "OK").ok());
        const std::string link_path = root + "/sym_target.json";
        CHECK_EQ(symlink((root + "/real_target.json").c_str(), link_path.c_str()), 0);
        auto sym_res = fs.save("sym_target.json", "BAD");
        CHECK(!sym_res.ok());
        CHECK_EQ(sym_res.error().code, std::string("storage.write_failed.symlink"));
        CHECK(sym_res.error().message_key.find(root) == std::string::npos);
        unlink(link_path.c_str());

        // Read-only directory -> storage.write_failed.eacces (when running non-root).
        if (geteuid() != 0) {
            const std::string ro_dir = root + "/readonly";
            CHECK_EQ(mkdir(ro_dir.c_str(), 0700), 0);
            CHECK_EQ(chmod(ro_dir.c_str(), 0500), 0);
            auto ro_res = fs.save("readonly/tokens.json", "x");
            CHECK(!ro_res.ok());
            CHECK_EQ(ro_res.error().code, std::string("storage.write_failed.eacces"));
            CHECK(ro_res.error().message_key.find(root) == std::string::npos);
            CHECK_EQ(chmod(ro_dir.c_str(), 0700), 0);
            rmdir(ro_dir.c_str());
        }
    }

    unlink((root + "/real_target.json").c_str());
    unlink((root + "/accounts/alice/tokens.json").c_str());
    rmdir((root + "/accounts/alice").c_str());
    rmdir((root + "/accounts").c_str());
    rmdir(dir);
}

int main() {
    test_account_id_validation_and_storage_keys();
    test_slug_generation_and_roster_policy();
    test_legacy_migration_and_crash_safety();
    test_two_account_isolation_and_purge();
    test_corrupt_roster_and_traversal_rejection();
    test_real_file_storage_nested_and_permissions();
    test_file_storage_fail_closed_reads();
    test_profile_overlay_navigation_and_pointer_parity();
    test_commit_account_tokens_staging_purge_and_rollback();
    test_commit_active_account_profile_dedup_no_zombie_slot();
    test_scoped_storage_rejects_invalid_account_id();
    test_file_storage_concurrent_writes_and_error_classification();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
