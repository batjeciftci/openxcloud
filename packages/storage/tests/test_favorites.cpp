// Host unit tests for atomic favorites persistence and library_sort settings serialization.
#include <cstdio>
#include <string>
#include <vector>

#include "fake_ports.hpp"
#include "favorites_store.hpp"
#include "settings_store.hpp"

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

static void test_favorites_store_roundtrip_and_bounds() {
    fake::StoragePort storage;
    storage::FavoritesStore store(storage);

    // Missing file returns empty cleanly.
    CHECK(store.load().empty());

    // Round-trip preserves order, deduplicates, and ignores empty entries.
    std::vector<GameId> input = {"HALO", "", "FORZA", "HALO", "SEA", "FORZA"};
    CHECK(store.save(input));
    auto loaded = store.load();
    CHECK_EQ(loaded.size(), 3u);
    CHECK_EQ(loaded[0], std::string("HALO"));
    CHECK_EQ(loaded[1], std::string("FORZA"));
    CHECK_EQ(loaded[2], std::string("SEA"));

    // Toggle helper adds, removes, and respects max cap.
    std::vector<GameId> order;
    CHECK(storage::toggle_favorite_id(order, "A", 3));
    CHECK(storage::toggle_favorite_id(order, "B", 3));
    CHECK(storage::toggle_favorite_id(order, "C", 3));
    CHECK_EQ(order.size(), 3u);
    // Removing middle element preserves order of remaining entries.
    CHECK(!storage::toggle_favorite_id(order, "B", 3));
    CHECK_EQ(order.size(), 2u);
    CHECK_EQ(order[0], std::string("A"));
    CHECK_EQ(order[1], std::string("C"));
    // Adding beyond max_count evicts oldest entry.
    CHECK(storage::toggle_favorite_id(order, "D", 3));
    CHECK(storage::toggle_favorite_id(order, "E", 3));
    CHECK_EQ(order.size(), 3u);
    CHECK_EQ(order[0], std::string("C"));
    CHECK_EQ(order[1], std::string("D"));
    CHECK_EQ(order[2], std::string("E"));
    // Empty ID is ignored.
    CHECK(!storage::toggle_favorite_id(order, "", 3));
    CHECK_EQ(order.size(), 3u);

    // Bounded max favorites (kMaxFavorites = 200).
    std::vector<GameId> many;
    for (size_t i = 0; i < storage::kMaxFavorites + 50; ++i) {
        many.push_back("GAME_" + std::to_string(i));
    }
    CHECK(store.save(many));
    auto capped = store.load();
    CHECK_EQ(capped.size(), storage::kMaxFavorites);
    CHECK_EQ(capped.front(), std::string("GAME_0"));
    CHECK_EQ(capped.back(), std::string("GAME_" + std::to_string(storage::kMaxFavorites - 1)));
}

static void test_favorites_store_corrupt_and_unsupported_recovery() {
    fake::StoragePort storage;
    storage::FavoritesStore store(storage);

    // Empty file.
    storage.save(storage::kFavoritesKey, "");
    CHECK(store.load().empty());

    // Malformed JSON.
    storage.save(storage::kFavoritesKey, "{not valid json");
    CHECK(store.load().empty());

    // Wrong root type.
    storage.save(storage::kFavoritesKey, "[\"A\", \"B\"]");
    CHECK(store.load().empty());

    // Unsupported version.
    storage.save(storage::kFavoritesKey, "{\"version\": 99, \"favorites\": [\"A\"]}");
    CHECK(store.load().empty());

    // Missing favorites array.
    storage.save(storage::kFavoritesKey, "{\"version\": 1, \"favorites\": \"bad\"}");
    CHECK(store.load().empty());

    // Mixed valid/non-string items tolerate non-string entries without crashing.
    bool valid = false;
    auto parsed = storage::parse_favorites_text(
        "{\"version\": 1, \"favorites\": [\"G1\", 42, null, \"\", \"G2\", \"G1\"]}", &valid);
    CHECK(valid);
    CHECK_EQ(parsed.size(), 2u);
    CHECK_EQ(parsed[0], std::string("G1"));
    CHECK_EQ(parsed[1], std::string("G2"));

    // Oversized payload is rejected safely.
    std::string huge(70u * 1024u, 'x');
    valid = true;
    auto huge_parsed = storage::parse_favorites_text(huge, &valid);
    CHECK(!valid);
    CHECK(huge_parsed.empty());
}

static void test_settings_library_sort_roundtrip() {
    for (int mode = 0; mode < SettingsState::kLibrarySortCount; ++mode) {
        SettingsState s;
        s.library_sort = mode;
        const std::string saved = storage::save_settings_text(s);
        SettingsState loaded;
        storage::load_settings_text(saved, loaded);
        CHECK_EQ(loaded.library_sort, mode);
    }

    // Backward-compatible: missing field defaults to 0.
    SettingsState missing;
    missing.library_sort = 2;
    storage::load_settings_text("{\"max_kbps\": 10000}", missing);
    CHECK_EQ(missing.library_sort, 0);

    // Invalid string falls back to 0; integer values clamp cleanly.
    SettingsState invalid;
    storage::load_settings_text("{\"library_sort\": \"bogus\"}", invalid);
    CHECK_EQ(invalid.library_sort, 0);

    SettingsState numeric;
    storage::load_settings_text("{\"library_sort\": 3}", numeric);
    CHECK_EQ(numeric.library_sort, 3);

    SettingsState clamped;
    storage::load_settings_text("{\"library_sort\": 99}", clamped);
    CHECK_EQ(clamped.library_sort, SettingsState::kLibrarySortCount - 1);
}

static void test_settings_ui_scale_roundtrip() {
    // All 5 clean UI scale options round-trip via stable string codes.
    CHECK_EQ(SettingsState::kUiScaleCount, 5);
    for (int idx = 0; idx < SettingsState::kUiScaleCount; ++idx) {
        SettingsState s;
        s.ui_scale = idx;
        const std::string saved = storage::save_settings_text(s);
        const std::string expected_kv =
            std::string("\"ui_scale\": \"") + SettingsState::kUiScaleCodes[idx] + "\"";
        CHECK(saved.find(expected_kv) != std::string::npos);
        SettingsState loaded;
        loaded.ui_scale = (idx + 1) % SettingsState::kUiScaleCount;
        storage::load_settings_text(saved, loaded);
        CHECK_EQ(loaded.ui_scale, idx);
        CHECK_EQ(loaded.effective_ui_scale_pct(), SettingsState::kUiScalePct[idx]);
    }

    // Backwards-compatible default: missing field -> Auto (0).
    {
        SettingsState missing;
        missing.ui_scale = 3;
        storage::load_settings_text("{\"max_kbps\": 15000}", missing);
        CHECK_EQ(missing.ui_scale, 0);
        CHECK_EQ(missing.effective_ui_scale_pct(), 0);
    }

    // Accepts optional % suffix and percentage integers; unknown/invalid falls back to Auto (0).
    {
        SettingsState pct_str;
        storage::load_settings_text("{\"ui_scale\": \"115%\"}", pct_str);
        CHECK_EQ(pct_str.ui_scale, 3);

        SettingsState pct_int;
        storage::load_settings_text("{\"ui_scale\": 130}", pct_int);
        CHECK_EQ(pct_int.ui_scale, 4);

        for (const char *bad : {"{\"ui_scale\": \"200\"}", "{\"ui_scale\": \"huge\"}",
                                "{\"ui_scale\": \"1\"}", "{\"ui_scale\": \"4\"}",
                                "{\"ui_scale\": 1}", "{\"ui_scale\": 2}",
                                "{\"ui_scale\": 3}", "{\"ui_scale\": 4}",
                                "{\"ui_scale\": 115.5}", "{\"ui_scale\": 85.0}",
                                "{\"ui_scale\": -5}", "{\"ui_scale\": 999}",
                                "{\"ui_scale\": true}", "{\"ui_scale\": null}"}) {
            SettingsState fb;
            fb.ui_scale = 3;
            storage::load_settings_text(bad, fb);
            CHECK_EQ(fb.ui_scale, 0);
        }
    }
}

int main() {
    test_favorites_store_roundtrip_and_bounds();
    test_favorites_store_corrupt_and_unsupported_recovery();
    test_settings_library_sort_roundtrip();
    test_settings_ui_scale_roundtrip();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
