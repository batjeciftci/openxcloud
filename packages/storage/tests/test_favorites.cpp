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

static void test_settings_display_mode_roundtrip() {
    CHECK_EQ(SettingsState::kDisplayModeCount, 2);
    for (int idx = 0; idx < SettingsState::kDisplayModeCount; ++idx) {
        SettingsState s;
        s.display_mode = idx;
        const std::string saved = storage::save_settings_text(s);
        const std::string expected_kv =
            std::string("\"display_mode\": \"") + SettingsState::kDisplayModeCodes[idx] + "\"";
        CHECK(saved.find(expected_kv) != std::string::npos);
        SettingsState loaded;
        loaded.display_mode = idx ^ 1;
        storage::load_settings_text(saved, loaded);
        CHECK_EQ(loaded.display_mode, idx);
    }

    // Missing field defaults cleanly to Windowed (0).
    SettingsState missing;
    missing.display_mode = 1;
    storage::load_settings_text("{\"max_kbps\": 15000}", missing);
    CHECK_EQ(missing.display_mode, 0);

    // Boolean, numeric, and invalid variants handled cleanly.
    SettingsState b;
    storage::load_settings_text("{\"display_mode\": true}", b);
    CHECK_EQ(b.display_mode, 1);
    storage::load_settings_text("{\"display_mode\": false}", b);
    CHECK_EQ(b.display_mode, 0);
    storage::load_settings_text("{\"display_mode\": 1}", b);
    CHECK_EQ(b.display_mode, 1);
    storage::load_settings_text("{\"display_mode\": \"bogus\"}", b);
    CHECK_EQ(b.display_mode, 0);
}

static void test_settings_rumble_and_trigger_migration() {
    // Rumble 4-level round-trip ("off", "low", "medium", "full") + legacy boolean controller_rumble mirror.
    CHECK_EQ(SettingsState::kRumbleCount, 4);
    for (int idx = 0; idx < SettingsState::kRumbleCount; ++idx) {
        SettingsState s;
        s.set_rumble_level(idx);
        const std::string saved = storage::save_settings_text(s);
        const std::string expected_kv =
            std::string("\"rumble_intensity\": \"") + SettingsState::kRumbleCodes[idx] + "\"";
        CHECK(saved.find(expected_kv) != std::string::npos);
        const std::string expected_bool =
            idx == 0 ? "\"controller_rumble\": false" : "\"controller_rumble\": true";
        CHECK(saved.find(expected_bool) != std::string::npos);
        SettingsState loaded;
        loaded.set_rumble_level((idx + 1) % SettingsState::kRumbleCount);
        storage::load_settings_text(saved, loaded);
        CHECK_EQ(loaded.effective_rumble_level(), idx);
        CHECK_EQ(loaded.rumble, idx > 0 ? 1 : 0);
        CHECK_EQ(loaded.effective_rumble_pct(), SettingsState::kRumblePct[idx]);
    }

    // 100% backwards compatibility with legacy boolean controller_rumble & rumble alias.
    SettingsState legacy;
    storage::load_settings_text("{\"controller_rumble\": false}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 0);
    CHECK_EQ(legacy.rumble, 0);
    storage::load_settings_text("{\"controller_rumble\": true}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 3);
    CHECK_EQ(legacy.rumble, 1);
    storage::load_settings_text("{\"rumble\": false}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 0);
    storage::load_settings_text("{\"rumble\": true}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 3);
    storage::load_settings_text("{\"rumble\": \"low\"}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 1);
    storage::load_settings_text("{\"rumble\": \"medium\"}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 2);
    storage::load_settings_text("{\"rumble\": \"full\"}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 3);
    storage::load_settings_text("{\"controller_rumble\": 1}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 1);
    storage::load_settings_text("{\"controller_rumble\": 2}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 2);
    storage::load_settings_text("{\"controller_rumble\": 99}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 3);
    storage::load_settings_text("{\"rumble\": \"70%\"}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 2);
    // Missing field defaults to Full (3) and rumble=1.
    legacy.set_rumble_level(0);
    storage::load_settings_text("{\"max_kbps\": 10000}", legacy);
    CHECK_EQ(legacy.effective_rumble_level(), 3);
    CHECK_EQ(legacy.rumble, 1);

    // Trigger sensitivity round-trip ("standard", "hair") and variants.
    CHECK_EQ(SettingsState::kTriggerSensitivityCount, 2);
    for (int idx = 0; idx < SettingsState::kTriggerSensitivityCount; ++idx) {
        SettingsState s;
        s.trigger_sensitivity = idx;
        const std::string saved = storage::save_settings_text(s);
        const std::string expected_kv =
            std::string("\"trigger_sensitivity\": \"") +
            SettingsState::kTriggerSensitivityCodes[idx] + "\"";
        CHECK(saved.find(expected_kv) != std::string::npos);
        SettingsState loaded;
        loaded.trigger_sensitivity = idx ^ 1;
        storage::load_settings_text(saved, loaded);
        CHECK_EQ(loaded.trigger_sensitivity, idx);
    }
    SettingsState trig;
    storage::load_settings_text("{\"trigger_sensitivity\": \"hair_trigger\"}", trig);
    CHECK_EQ(trig.trigger_sensitivity, 1);
    storage::load_settings_text("{\"trigger_sensitivity\": \"standard\"}", trig);
    CHECK_EQ(trig.trigger_sensitivity, 0);
    storage::load_settings_text("{\"trigger_sensitivity\": true}", trig);
    CHECK_EQ(trig.trigger_sensitivity, 1);
    storage::load_settings_text("{\"max_kbps\": 10000}", trig);
    CHECK_EQ(trig.trigger_sensitivity, 0);
}

static void test_settings_video_upscaling_and_sharpness_roundtrip() {
    CHECK_EQ(SettingsState::kVideoUpscalingCount, 3);
    CHECK_EQ(SettingsState::kVideoSharpnessCount, 5);

    // Defaults: Off (0) and 50% (index 2).
    {
        SettingsState def;
        CHECK_EQ(def.video_upscaling, 0);
        CHECK_EQ(def.video_sharpness, 2);
        CHECK_EQ(def.effective_video_upscaling(), 0);
        CHECK_EQ(def.effective_video_sharpness_pct(), 50);
    }

    // Round-trip all 3 upscaling modes and all 5 sharpness levels.
    for (int mode = 0; mode < SettingsState::kVideoUpscalingCount; ++mode) {
        SettingsState s;
        s.video_upscaling = mode;
        const std::string saved = storage::save_settings_text(s);
        const std::string expected_kv =
            std::string("\"video_upscaling\": \"") + SettingsState::kVideoUpscalingCodes[mode] + "\"";
        CHECK(saved.find(expected_kv) != std::string::npos);
        SettingsState loaded;
        loaded.video_upscaling = (mode + 1) % SettingsState::kVideoUpscalingCount;
        storage::load_settings_text(saved, loaded);
        CHECK_EQ(loaded.video_upscaling, mode);
        CHECK_EQ(loaded.effective_video_upscaling(), mode);
    }

    for (int idx = 0; idx < SettingsState::kVideoSharpnessCount; ++idx) {
        SettingsState s;
        s.video_sharpness = idx;
        const std::string saved = storage::save_settings_text(s);
        const std::string expected_kv =
            std::string("\"video_sharpness\": \"") + SettingsState::kVideoSharpnessCodes[idx] + "\"";
        CHECK(saved.find(expected_kv) != std::string::npos);
        SettingsState loaded;
        loaded.video_sharpness = (idx + 1) % SettingsState::kVideoSharpnessCount;
        storage::load_settings_text(saved, loaded);
        CHECK_EQ(loaded.video_sharpness, idx);
        CHECK_EQ(loaded.effective_video_sharpness_pct(), SettingsState::kVideoSharpnessPct[idx]);
    }

    // Missing fields fall back to defaults (Off=0, Sharpness=50% index 2).
    {
        SettingsState missing;
        missing.video_upscaling = 2;
        missing.video_sharpness = 4;
        storage::load_settings_text("{\"max_kbps\": 15000}", missing);
        CHECK_EQ(missing.video_upscaling, 0);
        CHECK_EQ(missing.video_sharpness, 2);
        CHECK_EQ(missing.effective_video_sharpness_pct(), 50);
    }

    // Case-insensitive strings, % suffix, and valid integer values parse cleanly.
    {
        SettingsState ok;
        storage::load_settings_text(
            "{\"video_upscaling\": \"FSR1\", \"video_sharpness\": \"75%\"}", ok);
        CHECK_EQ(ok.video_upscaling, 2);
        CHECK_EQ(ok.video_sharpness, 3);
        CHECK_EQ(ok.effective_video_sharpness_pct(), 75);

        storage::load_settings_text(
            "{\"video_upscaling\": \"RCAS\", \"video_sharpness\": 100}", ok);
        CHECK_EQ(ok.video_upscaling, 1);
        CHECK_EQ(ok.video_sharpness, 4);
        CHECK_EQ(ok.effective_video_sharpness_pct(), 100);

        storage::load_settings_text("{\"video_upscaling\": 2, \"video_sharpness\": 0}", ok);
        CHECK_EQ(ok.video_upscaling, 2);
        CHECK_EQ(ok.video_sharpness, 0);
        CHECK_EQ(ok.effective_video_sharpness_pct(), 0);
    }

    // Invalid types, floats, booleans, null, and out-of-range values fall back safely to defaults.
    for (const char *bad : {
             "{\"video_upscaling\": \"dlss\", \"video_sharpness\": \"99%\"}",
             "{\"video_upscaling\": -1, \"video_sharpness\": -25}",
             "{\"video_upscaling\": 99, \"video_sharpness\": 999}",
             "{\"video_upscaling\": 1.5, \"video_sharpness\": 50.0}",
             "{\"video_upscaling\": true, \"video_sharpness\": true}",
             "{\"video_upscaling\": null, \"video_sharpness\": null}",
             "{\"video_upscaling\": [], \"video_sharpness\": {}}",
             "{\"video_upscaling\": \"off\", \"video_sharpness\": 1}",
             "{\"video_upscaling\": \"off\", \"video_sharpness\": 2}",
             "{\"video_upscaling\": \"off\", \"video_sharpness\": 3}",
             "{\"video_upscaling\": \"off\", \"video_sharpness\": 4}",
         }) {
        SettingsState fb;
        fb.video_upscaling = 2;
        fb.video_sharpness = 4;
        storage::load_settings_text(bad, fb);
        CHECK_EQ(fb.video_upscaling, 0);
        CHECK_EQ(fb.video_sharpness, 2);
    }
}

int main() {
    test_favorites_store_roundtrip_and_bounds();
    test_favorites_store_corrupt_and_unsupported_recovery();
    test_settings_library_sort_roundtrip();
    test_settings_ui_scale_roundtrip();
    test_settings_display_mode_roundtrip();
    test_settings_rumble_and_trigger_migration();
    test_settings_video_upscaling_and_sharpness_roundtrip();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
