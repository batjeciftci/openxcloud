// Host tests for warm-start snapshot caching/validation, startup decisions and lazy artwork loading.
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "fake_ports.hpp"
#include "startup_cache_store.hpp"
#include "artwork.hpp"
#include "application/startup_cache.hpp"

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

template <typename Predicate>
bool wait_until(Predicate predicate, int timeout_ms = 3000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!predicate()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

application::StartupSnapshot sample_snapshot() {
    application::StartupSnapshot snapshot;
    snapshot.profile.gamertag = "Player#1234";
    snapshot.profile.display_name = "Alex Example";
    snapshot.profile.real_name = "Alex";
    snapshot.profile.picture_url = "https://example.test/avatar.png";
    Game recent;
    recent.id = "HALO";
    recent.product_id = "PROD-HALO";
    recent.name = "Halo Infinite";
    recent.artwork = "art";
    recent.entitlement.owned = true;
    recent.entitlement.game_pass = true;
    recent.entitlement.free_to_play = true;
    recent.entitlement.early_access = true;
    recent.cloud_playable = true;
    recent.recent = true;
    recent.recent_rank = 0;
    recent.meta_loaded = true;
    recent.programs = {"GPULTIMATE", "XGP"};
    recent.last_played_epoch = 1735170000;
    recent.entitlement.ea_play = true;
    recent.entitlement.ubisoft_plus = true;
    recent.publisher = "Xbox Game Studios";
    recent.description = "Set sail across a shared-world pirate adventure.";
    recent.genre = "Action & Adventure";
    recent.age_rating = "PEGI 12";
    recent.supported_language_count = 14;
    recent.capabilities.optimized_nextgen = true;
    recent.capabilities.smart_delivery = true;
    recent.capabilities.achievements = true;
    recent.capabilities.cloud_saves = true;
    recent.capabilities.mouse_keyboard = true;
    recent.capabilities.touch_controls = true;
    Game other;
    other.id = "FORZA";
    other.product_id = "PROD-FORZA";
    other.name = "Forza Horizon 5";
    other.cloud_playable = true;
    snapshot.titles = {recent, other};
    snapshot.consoles = {{"console-1", "Living Room", "XboxSeriesX", ConsoleStatus::Online},
                         {"console-2", "Bedroom", "XboxOneS", ConsoleStatus::Standby}};
    return snapshot;
}

void test_startup_decisions() {
    using namespace application;
    StartupSnapshot snapshot = sample_snapshot();
    CHECK(startup_snapshot_usable(snapshot));

    StartupSnapshot old = snapshot;
    old.version = kStartupSnapshotVersion - 1;
    CHECK(!startup_snapshot_usable(old));

    StartupSnapshot no_profile = snapshot;
    no_profile.profile = {};
    CHECK(!startup_snapshot_usable(no_profile));

    StartupSnapshot consoles_only = snapshot;
    consoles_only.titles.clear();
    CHECK(startup_snapshot_usable(consoles_only));

    StartupSnapshot empty = snapshot;
    empty.titles.clear();
    empty.consoles.clear();
    CHECK(!startup_snapshot_usable(empty));

    StartupSnapshot bad_title = snapshot;
    bad_title.titles[0].id.clear();
    CHECK(!startup_snapshot_usable(bad_title));

    // No session never publishes cached account data, even with a valid snapshot.
    CHECK(startup_mode(false, true) == StartupMode::SignIn);
    CHECK(startup_mode(false, false) == StartupMode::SignIn);
    CHECK(startup_mode(true, true) == StartupMode::Warm);
    CHECK(startup_mode(true, false) == StartupMode::Cold);
    CHECK_EQ(std::string(startup_mode_name(StartupMode::Warm)), std::string("warm"));

    CHECK(startup_refresh_action(StartupRefreshOutcome::Success, true) == StartupRefreshAction::PublishFresh);
    CHECK(startup_refresh_action(StartupRefreshOutcome::AuthRejected, true) ==
          StartupRefreshAction::ClearCacheAndSignIn);
    CHECK(startup_refresh_action(StartupRefreshOutcome::AuthRejected, false) ==
          StartupRefreshAction::ClearCacheAndSignIn);
    CHECK(startup_refresh_action(StartupRefreshOutcome::TransientError, true) ==
          StartupRefreshAction::KeepCachedWithRetry);
    CHECK(startup_refresh_action(StartupRefreshOutcome::TransientError, false) ==
          StartupRefreshAction::ShowError);
}

void test_store_roundtrip_versioning_privacy() {
    using namespace storage;
    fake::StoragePort storage;
    StartupCacheStore store(storage);
    application::StartupSnapshot snapshot = sample_snapshot();
    CHECK(!store.load_snapshot().has_value());
    CHECK(!store.load_avatar().has_value());
    CHECK(store.save_snapshot(snapshot));
    CHECK(store.save_avatar("avatar-bytes"));

    auto loaded = store.load_snapshot();
    CHECK(loaded.has_value());
    if (loaded) {
        CHECK(application::startup_snapshot_usable(*loaded));
        CHECK_EQ(loaded->version, application::kStartupSnapshotVersion);
        CHECK_EQ(loaded->profile.gamertag, snapshot.profile.gamertag);
        CHECK_EQ(loaded->profile.display_name, snapshot.profile.display_name);
        CHECK_EQ(loaded->profile.real_name, snapshot.profile.real_name);
        CHECK_EQ(loaded->profile.picture_url, snapshot.profile.picture_url);
        CHECK_EQ(loaded->titles.size(), 2u);
        if (loaded->titles.size() == 2u) {
            CHECK_EQ(loaded->titles[0].id, std::string("HALO"));
            CHECK_EQ(loaded->titles[0].product_id, std::string("PROD-HALO"));
            CHECK_EQ(loaded->titles[0].name, std::string("Halo Infinite"));
            CHECK_EQ(loaded->titles[0].artwork, std::string("art"));
            CHECK(loaded->titles[0].entitlement.owned);
            CHECK(loaded->titles[0].entitlement.game_pass);
            CHECK(loaded->titles[0].entitlement.free_to_play);
            CHECK(loaded->titles[0].entitlement.early_access);
            CHECK(loaded->titles[0].cloud_playable);
            CHECK(loaded->titles[0].recent);
            CHECK_EQ(loaded->titles[0].recent_rank, 0);
            CHECK(loaded->titles[0].meta_loaded);
            CHECK_EQ(loaded->titles[0].programs.size(), 2u);
            CHECK_EQ(loaded->titles[0].last_played_epoch, int64_t{1735170000});
            CHECK(loaded->titles[0].entitlement.ea_play);
            CHECK(loaded->titles[0].entitlement.ubisoft_plus);
            CHECK_EQ(loaded->titles[0].publisher, std::string("Xbox Game Studios"));
            CHECK_EQ(loaded->titles[0].description,
                     std::string("Set sail across a shared-world pirate adventure."));
            CHECK_EQ(loaded->titles[0].genre, std::string("Action & Adventure"));
            CHECK_EQ(loaded->titles[0].age_rating, std::string("PEGI 12"));
            CHECK_EQ(loaded->titles[0].supported_language_count, 14);
            CHECK(loaded->titles[0].capabilities.optimized_nextgen);
            CHECK(loaded->titles[0].capabilities.smart_delivery);
            CHECK(loaded->titles[0].capabilities.achievements);
            CHECK(loaded->titles[0].capabilities.cloud_saves);
            CHECK(loaded->titles[0].capabilities.mouse_keyboard);
            CHECK(loaded->titles[0].capabilities.touch_controls);
            CHECK_EQ(loaded->titles[1].id, std::string("FORZA"));
            CHECK_EQ(loaded->titles[1].last_played_epoch, int64_t{0});
            CHECK_EQ(loaded->titles[1].publisher, std::string());
            CHECK(!loaded->titles[1].capabilities.optimized_nextgen);
        }
        CHECK_EQ(loaded->consoles.size(), 2u);
        if (loaded->consoles.size() == 2u) {
            CHECK_EQ(loaded->consoles[0].id, std::string("console-1"));
            CHECK_EQ(loaded->consoles[0].name, std::string("Living Room"));
            CHECK_EQ(loaded->consoles[0].type, std::string("XboxSeriesX"));
            CHECK(loaded->consoles[0].status == ConsoleStatus::Online);
            CHECK(loaded->consoles[1].status == ConsoleStatus::Standby);
        }
    }
    auto avatar = store.load_avatar();
    CHECK(avatar.has_value());
    if (avatar) CHECK_EQ(*avatar, std::string("avatar-bytes"));

    // Non-secret cache: no token fields are ever serialized.
    const std::string &raw = storage.files[StartupCacheStore::kSnapshotKey];
    CHECK(raw.find("refresh_token") == std::string::npos);
    CHECK(raw.find("gsToken") == std::string::npos);
    CHECK(raw.find("access_token") == std::string::npos);
    CHECK(raw.find("token") == std::string::npos);

    // Bounded title cache keeps the most recent entries when a large catalog is saved.
    application::StartupSnapshot many = snapshot;
    many.titles.clear();
    for (int i = 0; i < 1600; i++) {
        Game game;
        game.id = "T" + std::to_string(i);
        game.name = game.id;
        game.recent = i == 1599;
        many.titles.push_back(std::move(game));
    }
    CHECK(store.save_snapshot(many));
    auto capped = store.load_snapshot();
    CHECK(capped.has_value());
    if (capped) {
        CHECK_EQ(capped->titles.size(), 1500u);
        CHECK_EQ(capped->titles[0].id, std::string("T1599"));
        CHECK(capped->titles[0].recent);
    }
    CHECK(store.save_snapshot(snapshot));

    // Old cache versions are ignored and fall back to the cold path.
    std::string old_version = raw;
    const std::string current = "\"version\":1";
    const size_t pos = old_version.find(current);
    CHECK(pos != std::string::npos);
    if (pos != std::string::npos) old_version.replace(pos, current.size(), "\"version\":2");
    storage.files[StartupCacheStore::kSnapshotKey] = old_version;
    CHECK(!store.load_snapshot().has_value());

    storage.files[StartupCacheStore::kSnapshotKey] = "{corrupt";
    CHECK(!store.load_snapshot().has_value());
    storage.files[StartupCacheStore::kSnapshotKey] = "[]";
    CHECK(!store.load_snapshot().has_value());

    // Legacy v1 snapshots without optional metadata keys load cleanly with zero defaults.
    const std::string legacy =
        R"({"version":1,"profile":{"gamertag":"Legacy#1","display_name":"Legacy"},"titles":[)"
        R"({"id":"OLD","product_id":"P-OLD","name":"Old Title","artwork":"art","owned":true,)"
        R"("game_pass":false,"free_to_play":false,"early_access":false,"cloud_playable":true,)"
        R"("recent":true,"recent_rank":0,"meta_loaded":true,"programs":["GPULTIMATE"]}],)"
        R"("consoles":[{"id":"c-old","name":"Living Room","type":"XboxSeriesX","status":0}]})";
    storage.files[StartupCacheStore::kSnapshotKey] = legacy;
    auto legacy_loaded = store.load_snapshot();
    CHECK(legacy_loaded.has_value());
    if (legacy_loaded) {
        CHECK_EQ(legacy_loaded->version, application::kStartupSnapshotVersion);
        CHECK_EQ(legacy_loaded->titles.size(), 1u);
        if (legacy_loaded->titles.size() == 1u) {
            const Game &old = legacy_loaded->titles[0];
            CHECK_EQ(old.id, std::string("OLD"));
            CHECK_EQ(old.name, std::string("Old Title"));
            CHECK_EQ(old.last_played_epoch, int64_t{0});
            CHECK(old.entitlement.owned);
            CHECK(!old.entitlement.ea_play);
            CHECK(!old.entitlement.ubisoft_plus);
            CHECK(old.publisher.empty());
            CHECK(old.description.empty());
            CHECK(old.genre.empty());
            CHECK(old.age_rating.empty());
            CHECK_EQ(old.supported_language_count, 0);
            CHECK(!old.capabilities.optimized_nextgen);
            CHECK(!old.capabilities.smart_delivery);
            CHECK(!old.capabilities.achievements);
            CHECK(!old.capabilities.cloud_saves);
            CHECK(!old.capabilities.mouse_keyboard);
            CHECK(!old.capabilities.touch_controls);
        }
        CHECK_EQ(legacy_loaded->consoles.size(), 1u);
    }
    storage.files[StartupCacheStore::kSnapshotKey] = raw;

    // Oversized avatar is rejected instead of growing the private cache without bound.
    const std::string oversized(600u * 1024u, 'a');
    CHECK(!store.save_avatar(oversized));
    storage.files[StartupCacheStore::kAvatarKey] = oversized;
    CHECK(!store.load_avatar().has_value());

    // Sign-out/rejected-auth clear removes both cached snapshot and avatar.
    CHECK(store.save_snapshot(snapshot));
    CHECK(store.save_avatar("avatar-bytes"));
    store.clear();
    CHECK(storage.files.count(StartupCacheStore::kSnapshotKey) == 0);
    CHECK(storage.files.count(StartupCacheStore::kAvatarKey) == 0);
    CHECK(!store.load_snapshot().has_value());
    CHECK(!store.load_avatar().has_value());
}

class RecordingArtworkPort : public ports::ArtworkPort {
public:
    mutable std::mutex mutex;
    std::vector<ProductId> requested;
    std::thread::id fetch_thread;
    std::atomic<int> image_calls{0};

    Result<std::vector<ports::ArtworkMeta>> fetch_meta(const std::vector<ProductId> &ids) override {
        {
            std::lock_guard<std::mutex> lock(mutex);
            fetch_thread = std::this_thread::get_id();
            for (const auto &id : ids) requested.push_back(id);
        }
        std::vector<ports::ArtworkMeta> out;
        for (const auto &id : ids) {
            ports::ArtworkMeta meta;
            meta.id = id;
            meta.name = "Name " + id;
            meta.tile_url = "https://tile.example/" + id;
            meta.hero_url = "https://hero.example/" + id;
            out.push_back(std::move(meta));
        }
        return out;
    }

    Result<ports::ImageBytes> fetch_image(const std::string &, const std::string &) override {
        image_calls++;
        return ports::ImageBytes{"image", true};
    }
};

std::set<std::string> drain_meta_updates(ArtService &service) {
    std::set<std::string> ids;
    for (const auto &update : service.take_meta_updates()) ids.insert(update.product_id);
    return ids;
}

class SuspendingArtworkPort : public ports::ArtworkPort {
public:
    mutable std::mutex mutex;
    std::condition_variable cv;
    bool block_meta = false;
    int meta_calls = 0;
    int active_meta = 0;
    int image_calls = 0;
    bool block_image = false;
    bool image_entered = false;
    bool release_image = false;
    bool cancel_observed = false;
    CancelCheck cancel;

    void set_cancel_check(CancelCheck cancelled) override {
        std::lock_guard<std::mutex> lock(mutex);
        cancel = std::move(cancelled);
    }

    Result<std::vector<ports::ArtworkMeta>> fetch_meta(const std::vector<ProductId> &ids) override {
        {
            std::unique_lock<std::mutex> lock(mutex);
            meta_calls++;
            active_meta++;
            cv.notify_all();
            if (block_meta) {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                while (block_meta && std::chrono::steady_clock::now() < deadline) {
                    if (cancel && cancel()) {
                        cancel_observed = true;
                        block_meta = false;
                        break;
                    }
                    cv.wait_for(lock, std::chrono::milliseconds(1));
                }
            }
            active_meta--;
            cv.notify_all();
        }
        std::vector<ports::ArtworkMeta> out;
        for (const auto &id : ids) {
            ports::ArtworkMeta meta;
            meta.id = id;
            meta.name = "Name " + id;
            meta.tile_url = "https://tile.example/" + id;
            meta.hero_url = "https://hero.example/" + id;
            out.push_back(std::move(meta));
        }
        return out;
    }

    Result<ports::ImageBytes> fetch_image(const std::string &, const std::string &) override {
        std::unique_lock<std::mutex> lock(mutex);
        image_calls++;
        image_entered = true;
        cv.notify_all();
        if (block_image) {
            // Bounded so a lost wakeup fails the test instead of hanging stop()'s join.
            const bool released = cv.wait_for(lock, std::chrono::seconds(5), [this] {
                return release_image || (cancel && cancel());
            });
            if (!released) return Result<ports::ImageBytes>::failure(DomainError{"test", "image_wait_timeout"});
        }
        return ports::ImageBytes{"image", true};
    }

};

void test_lazy_art_service() {
    char dir_template[] = "/tmp/xc-startup-art-XXXXXX";
    char *dir = mkdtemp(dir_template);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string base(dir);
    const std::string cache_path = base + "/titles.json";
    {
        std::ofstream f(cache_path, std::ios::binary | std::ios::trunc);
        f << "{\"CACHED\":{\"n\":\"Cached Name\",\"t\":\"https://tile.example/cached\",\"h\":\"\"}}";
    }

    const std::thread::id main_thread = std::this_thread::get_id();
    RecordingArtworkPort port;
    {
        ArtService service(port, cache_path);
        // Constructor must not parse the cache synchronously on the main composition thread.
        CHECK(!service.has_meta("CACHED"));
        service.start();
        CHECK(wait_until([&] { return service.has_meta("CACHED"); }));
        CHECK(port.requested.empty());  // disk metadata is reused, not re-fetched
        const auto cached_updates = drain_meta_updates(service);
        CHECK(cached_updates.count("CACHED") == 1);

        // Only requested visible ids are fetched, on the worker thread, without duplicates.
        std::vector<std::string> first = {"A", "B"};
        service.request_meta(first);
        service.request_meta(first);
        std::set<std::string> got;
        CHECK(wait_until([&] {
            for (const auto &id : drain_meta_updates(service)) got.insert(id);
            return got.count("A") == 1 && got.count("B") == 1;
        }));
        CHECK(service.has_meta("CACHED"));
        CHECK(!service.has_meta("UNREQUESTED"));
        {
            std::lock_guard<std::mutex> lock(port.mutex);
            CHECK_EQ(port.requested.size(), 2u);
            CHECK(port.fetch_thread != main_thread);
            for (const auto &id : port.requested) CHECK(id == "A" || id == "B");
        }
        service.request_meta({"A", "B"});  // already attempted: no duplicate fetch
        service.request_meta({"C"});
        CHECK(wait_until([&] {
            for (const auto &id : drain_meta_updates(service)) got.insert(id);
            return got.count("C") == 1;
        }));
        {
            std::lock_guard<std::mutex> lock(port.mutex);
            CHECK_EQ(port.requested.size(), 3u);
        }
        service.stop();
    }

    // Dirty metadata is flushed by the worker and reused on the next warm load.
    RecordingArtworkPort next_port;
    {
        ArtService service(next_port, cache_path);
        CHECK(!service.has_meta("A"));
        service.start();
        CHECK(wait_until([&] { return service.has_meta("A"); }));
        CHECK(next_port.requested.empty());
        service.stop();
    }

    // Corrupt cache is ignored and falls back to network metadata.
    {
        std::ofstream f(cache_path, std::ios::binary | std::ios::trunc);
        f << "{not-json";
    }
    {
        RecordingArtworkPort corrupt_port;
        ArtService service(corrupt_port, cache_path);
        service.start();
        std::set<std::string> got;
        service.request_meta({"D"});
        CHECK(wait_until([&] {
            for (const auto &id : drain_meta_updates(service)) got.insert(id);
            return got.count("D") == 1;
        }));
        {
            std::lock_guard<std::mutex> lock(corrupt_port.mutex);
            CHECK_EQ(corrupt_port.requested.size(), 1u);
            if (!corrupt_port.requested.empty()) CHECK_EQ(corrupt_port.requested[0], std::string("D"));
        }
        service.stop();
    }

    unlink(cache_path.c_str());
    unlink((cache_path + ".tmp").c_str());
    rmdir(base.c_str());
}

void test_art_service_suspend_resume() {
    char dir_template[] = "/tmp/xc-suspend-art-XXXXXX";
    char *dir = mkdtemp(dir_template);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string base(dir);
    const std::string cache_path = base + "/titles.json";
    {
        std::ofstream f(cache_path, std::ios::binary | std::ios::trunc);
        f << "{\"CACHED\":{\"n\":\"Cached Name\",\"t\":\"https://tile.example/cached\",\"h\":\"\"}}";
    }

    SuspendingArtworkPort port;
    ArtService service(port, cache_path);
    service.start();
    CHECK(wait_until([&] { return service.has_meta("CACHED"); }));
    drain_meta_updates(service);

    std::vector<std::string> ids;
    for (int i = 0; i < 40; i++) ids.push_back("M" + std::to_string(i));
    {
        std::lock_guard<std::mutex> lock(port.mutex);
        port.block_meta = true;
    }
    // 3 workers saturate on 12-id batches (36 ids); 4 ids remain queued for later workers.
    service.request_meta(ids);
    {
        std::unique_lock<std::mutex> lock(port.mutex);
        CHECK(port.cv.wait_for(lock, std::chrono::seconds(2), [&] { return port.active_meta >= 3; }));
    }
    service.request_image("K1", "https://img.example/1");

    service.suspend();
    CHECK(service.suspended());
    // Requests issued while suspended are dropped instead of queuing network work.
    service.request_meta({"E"});
    service.request_image("K2", "https://img.example/2");
    {
        std::unique_lock<std::mutex> lock(port.mutex);
        CHECK(port.cv.wait_for(lock, std::chrono::seconds(2), [&] { return port.active_meta == 0; }));
    }
    // Stop joins the workers so we can assert no in-flight result was cached/published.
    service.stop();
    CHECK(port.cancel_observed);
    CHECK(!service.has_meta("M0"));
    CHECK(!service.has_meta("M39"));
    CHECK(!service.has_meta("E"));
    CHECK(service.take_meta_updates().empty());
    CHECK(service.take_image_results().empty());
    CHECK_EQ(port.image_calls, 0);
    {
        std::ifstream f(cache_path, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        CHECK(ss.str().find("\"M0\"") == std::string::npos);
    }

    // Resume/restart clears the suspend gate and restores requestability of dropped keys.
    service.start();
    service.resume();
    CHECK(!service.suspended());
    service.request_meta(ids);
    std::set<std::string> got;
    CHECK(wait_until([&] {
        for (const auto &id : drain_meta_updates(service)) got.insert(id);
        return got.size() == ids.size();
    }));
    CHECK_EQ(got.count("E"), size_t{0});
    service.request_image("K3", "https://img.example/3");
    bool image_ok = false;
    bool stale_k2 = false;
    CHECK(wait_until([&] {
        for (const auto &result : service.take_image_results()) {
            if (result.key == "K2") stale_k2 = true;
            if (result.key == "K3" && result.ok) image_ok = true;
        }
        return image_ok;
    }));
    CHECK(!stale_k2);
    CHECK_EQ(port.image_calls, 1);
    // Suspended stop must not flush dirty metadata to disk.
    service.suspend();
    service.stop();
    {
        std::ifstream f(cache_path, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        CHECK(ss.str().find("\"M0\"") == std::string::npos);
    }

    unlink(cache_path.c_str());
    unlink((cache_path + ".tmp").c_str());
    rmdir(base.c_str());
}

void test_art_service_stop_cancels_inflight() {
    char dir_template[] = "/tmp/xc-stop-art-XXXXXX";
    char *dir = mkdtemp(dir_template);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string base(dir);
    const std::string cache_path = base + "/titles.json";
    {
        std::ofstream f(cache_path, std::ios::binary | std::ios::trunc);
        f << "{\"CACHED\":{\"n\":\"Cached Name\",\"t\":\"https://tile.example/cached\",\"h\":\"\"}}";
    }
    SuspendingArtworkPort port;
    {
        std::lock_guard<std::mutex> lock(port.mutex);
        port.block_meta = true;
    }
    ArtService service(port, cache_path);
    service.start();
    CHECK(wait_until([&] { return service.has_meta("CACHED"); }));
    drain_meta_updates(service);
    service.request_meta({"STOP"});
    {
        std::unique_lock<std::mutex> lock(port.mutex);
        CHECK(port.cv.wait_for(lock, std::chrono::seconds(2), [&] { return port.active_meta >= 1; }));
    }
    service.stop();  // cancels in-flight HTTP and joins workers
    CHECK(port.cancel_observed);
    CHECK(!service.has_meta("STOP"));
    CHECK(service.take_meta_updates().empty());
    service.stop();  // idempotent
    unlink(cache_path.c_str());
    unlink((cache_path + ".tmp").c_str());
    rmdir(base.c_str());
}

void test_art_service_suspend_drops_inflight_image() {
    char dir_template[] = "/tmp/xc-suspend-img-XXXXXX";
    char *dir = mkdtemp(dir_template);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string base(dir);
    const std::string cache_path = base + "/titles.json";
    SuspendingArtworkPort port;
    {
        std::lock_guard<std::mutex> lock(port.mutex);
        port.block_image = true;
    }
    ArtService service(port, cache_path);
    service.start();
    service.request_image("RACE", "https://img.example/race");
    {
        std::unique_lock<std::mutex> lock(port.mutex);
        CHECK(port.cv.wait_for(lock, std::chrono::seconds(2), [&] { return port.image_entered; }));
    }
    service.suspend();
    CHECK(service.suspended());
    // Release the downloaded bytes after suspend; the worker must drop them without writing.
    {
        std::lock_guard<std::mutex> lock(port.mutex);
        port.block_image = false;
        port.release_image = true;
    }
    port.cv.notify_all();
    service.stop();
    CHECK(service.take_image_results().empty());
    struct stat st {};
    CHECK(stat((base + "/art-cache").c_str(), &st) != 0);
    unlink(cache_path.c_str());
    unlink((cache_path + ".tmp").c_str());
    rmdir(base.c_str());
}

class FailingMetaArtworkPort : public ports::ArtworkPort {
public:
    mutable std::mutex mutex;
    std::condition_variable cv;
    bool block = false;
    bool entered = false;
    bool return_error = true;

    Result<std::vector<ports::ArtworkMeta>> fetch_meta(const std::vector<ProductId> &) override {
        std::unique_lock<std::mutex> lock(mutex);
        entered = true;
        cv.notify_all();
        if (!cv.wait_for(lock, std::chrono::seconds(5), [this] { return !block; }))
            return Result<std::vector<ports::ArtworkMeta>>::failure(DomainError{"test", "meta_wait_timeout"});
        if (return_error)
            return Result<std::vector<ports::ArtworkMeta>>::failure(DomainError{"network", "meta_failed"});
        return std::vector<ports::ArtworkMeta>{};
    }

    Result<ports::ImageBytes> fetch_image(const std::string &, const std::string &) override {
        return Result<ports::ImageBytes>::failure(DomainError{"network", "img_failed"});
    }
};

void test_art_service_meta_failure_settles() {
    char dir_template[] = "/tmp/xc-fail-meta-XXXXXX";
    char *dir = mkdtemp(dir_template);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string base(dir);
    const std::string cache_path = base + "/titles.json";

    auto verify_case = [&](const std::string &pid, bool return_error) {
        FailingMetaArtworkPort port;
        port.block = true;
        port.return_error = return_error;
        ArtService service(port, cache_path);
        service.start();

        bool meta_loaded = false;
        const std::string name;
        const std::string desc;
        auto is_detail_loading = [&] {
            return !meta_loaded && name.empty() && desc.empty() && !pid.empty() &&
                   service.is_meta_pending(pid);
        };

        // Before request, nameless title is not stuck in loading.
        CHECK(!service.is_meta_pending(pid));
        CHECK(!is_detail_loading());

        // While fetch is in flight, loading skeleton is active.
        service.request_meta({pid});
        CHECK(service.is_meta_pending(pid));
        CHECK(is_detail_loading());
        {
            std::unique_lock<std::mutex> lock(port.mutex);
            CHECK(port.cv.wait_for(lock, std::chrono::seconds(2), [&] { return port.entered; }));
            port.block = false;
        }
        port.cv.notify_all();

        // Once metadata fetch fails or returns empty, pending clears and a settled update is emitted.
        std::set<std::string> settled;
        CHECK(wait_until([&] {
            for (const auto &u : service.take_meta_updates()) {
                settled.insert(u.product_id);
                if (u.product_id == pid) {
                    CHECK(u.meta.name.empty());
                    meta_loaded = true;
                }
            }
            return settled.count(pid) == 1 && !service.is_meta_pending(pid);
        }));
        CHECK(!service.has_meta(pid));
        CHECK(service.did_attempt_meta(pid));
        CHECK(!is_detail_loading());

        // Reopening GameDetail for the same failed nameless title must never re-enter stuck loading.
        meta_loaded = false;
        service.request_meta({pid});
        CHECK(!service.is_meta_pending(pid));
        CHECK(!is_detail_loading());

        service.stop();
    };

    verify_case("NAMELESS_ERR", true);
    verify_case("NAMELESS_EMPTY", false);

    unlink(cache_path.c_str());
    unlink((cache_path + ".tmp").c_str());
    rmdir(base.c_str());
}

void test_art_service_stop_no_lost_wakeup() {
    char dir_template[] = "/tmp/xc-stop-race-XXXXXX";
    char *dir = mkdtemp(dir_template);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string base(dir);
    const std::string cache_path = base + "/titles.json";

    // Bounded watchdog so a lost wakeup in stop() fails fast instead of hanging CI.
    std::mutex done_mutex;
    std::condition_variable done_cv;
    bool done = false;
    std::thread watchdog([&] {
        std::unique_lock<std::mutex> lock(done_mutex);
        if (!done_cv.wait_for(lock, std::chrono::seconds(10), [&] { return done; })) {
            fprintf(stderr, "FAIL %s:%d: ArtService stop/resume stress test timed out\n", __FILE__, __LINE__);
            fflush(stderr);
            _exit(1);
        }
    });

    RecordingArtworkPort port;
    for (int i = 0; i < 200; i++) {
        ArtService service(port, cache_path);
        service.start();
        if ((i % 3) != 0) {
            const std::string id = "S" + std::to_string(i);
            service.request_meta({id});
            service.request_image(id, "https://img.example/" + id);
        }
        service.suspend();
        if ((i % 5) == 0) {
            service.resume();
            if ((i % 10) == 0) service.suspend();
        }
        service.stop();
    }

    {
        std::lock_guard<std::mutex> lock(done_mutex);
        done = true;
    }
    done_cv.notify_all();
    watchdog.join();

    unlink(cache_path.c_str());
    unlink((cache_path + ".tmp").c_str());
    rmdir(base.c_str());
}

}  // namespace

int main() {
    test_startup_decisions();
    test_store_roundtrip_versioning_privacy();
    test_lazy_art_service();
    test_art_service_suspend_resume();
    test_art_service_stop_cancels_inflight();
    test_art_service_suspend_drops_inflight_image();
    test_art_service_meta_failure_settles();
    test_art_service_stop_no_lost_wakeup();
    if (g_fail) {
        fprintf(stderr, "%d checks, %d failures\n", g_checks, g_fail);
        return 1;
    }
    printf("%d checks, 0 failures\n", g_checks);
    return 0;
}
