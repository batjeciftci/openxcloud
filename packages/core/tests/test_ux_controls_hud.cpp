// Deterministic pure C++17 host tests for Wave 1C core policies:
// 60-second StreamHudHistory ring + recovery metrics, Library Touch/MouseKeyboard/Genre filters,
// Rumble scaling, Trigger sensitivity curve, Display mode & WindowPort contracts.
#include <cstdio>
#include <string>
#include <unordered_set>
#include <vector>

#include "application/catalog_use_case.hpp"
#include "application/controller_input.hpp"
#include "application/settings.hpp"
#include "application/spatial_navigation.hpp"
#include "application/stream_hud.hpp"
#include "domain/input.hpp"
#include "ports/platform_port.hpp"
#include "ports/window_port.hpp"

using namespace xs;
using namespace xs::application;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_fail++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

#define CHECK_EQ(a, b)                                                                        \
    do {                                                                                      \
        g_checks++;                                                                           \
        auto _a = (a);                                                                        \
        auto _b = (b);                                                                        \
        if (!(_a == _b)) {                                                                    \
            g_fail++;                                                                         \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);            \
        }                                                                                     \
    } while (0)

static void test_stream_hud_history_ring_wrap_and_reset() {
    StreamHudHistory hist;
    CHECK(hist.empty());
    CHECK_EQ(hist.size(), size_t(0));
    CHECK(!hist.has_last_sample());

    // First sample at t=1000ms is accepted immediately.
    CHECK(hist.push_if_due(1000, {25, 34, 150}));
    CHECK_EQ(hist.size(), size_t(1));
    CHECK(hist.has_last_sample());
    CHECK_EQ(hist.last_sample_ms(), int64_t(1000));

    // Sub-1Hz and non-monotonic timestamps are rejected so 60fps single-surface frames never flood.
    CHECK(!hist.push_if_due(1016, {30, 40, 140}));
    CHECK(!hist.push_if_due(1999, {30, 40, 140}));
    CHECK(!hist.push_if_due(500, {30, 40, 140}));
    CHECK_EQ(hist.size(), size_t(1));

    // Exactly 1000ms later is accepted.
    CHECK(hist.push_if_due(2000, {28, 36, 155}));
    CHECK_EQ(hist.size(), size_t(2));
    CHECK_EQ(hist.at(0).rtt_ms, 25);
    CHECK_EQ(hist.at(1).rtt_ms, 28);

    // Push past 60-sample capacity and verify chronological wrap-around (oldest evicted).
    for (int i = 2; i < 75; ++i) {
        CHECK(hist.push_if_due(1000 + static_cast<int64_t>(i) * 1000,
                               {i, i * 2, i * 3}));
    }
    CHECK_EQ(hist.size(), StreamHudHistory::kCapacity);
    CHECK_EQ(hist.at(0).rtt_ms, 15);
    CHECK_EQ(hist.at(0).decode_tenths_ms, 30);
    CHECK_EQ(hist.at(0).bitrate_tenths_mbps, 45);
    CHECK_EQ(hist.at(StreamHudHistory::kCapacity - 1).rtt_ms, 74);
    // Out-of-range chronological access returns invalid sentinel sample.
    CHECK_EQ(hist.at(StreamHudHistory::kCapacity).rtt_ms, -1);

    // Graph scale and bar height math stay strictly bounded within [0, plot_h].
    CHECK_EQ(hud_graph_scale_max(hist, HudGraphSeries::Rtt, 100), 100);
    CHECK_EQ(hud_graph_scale_max(hist, HudGraphSeries::Decode, 100), 148);
    CHECK_EQ(hud_graph_bar_height(-1, 100, 30), 0);
    CHECK_EQ(hud_graph_bar_height(0, 100, 30), 1);
    CHECK_EQ(hud_graph_bar_height(50, 100, 30), 15);
    CHECK_EQ(hud_graph_bar_height(500, 100, 30), 30);

    // reset() clears all state so stream start/stop/reconnect begins fresh immediately.
    hist.reset();
    CHECK(hist.empty());
    CHECK_EQ(hist.size(), size_t(0));
    CHECK(!hist.has_last_sample());
    CHECK(hist.push_if_due(500, {12, 18, 120}));
    CHECK_EQ(hist.size(), size_t(1));
    CHECK_EQ(hist.at(0).rtt_ms, 12);

    // make_stream_hud_sample handles valid and missing fields cleanly.
    StreamStats st;
    st.rtt_valid = false;
    st.video_feed.last_us = -1;
    const StreamHudSample invalid_s = make_stream_hud_sample(st, 0.0, -1.0);
    CHECK_EQ(invalid_s.rtt_ms, -1);
    CHECK_EQ(invalid_s.decode_tenths_ms, -1);
    CHECK_EQ(invalid_s.bitrate_tenths_mbps, -1);

    st.rtt_valid = true;
    st.rtt_ms = 42;
    st.video_feed.last_us = 3460;  // rounds to 3.5 ms -> 35 tenths
    const StreamHudSample valid_s = make_stream_hud_sample(st, 10.0, 15240.0);  // 15.2 Mbps -> 152 tenths
    CHECK_EQ(valid_s.rtt_ms, 42);
    CHECK_EQ(valid_s.decode_tenths_ms, 35);
    CHECK_EQ(valid_s.bitrate_tenths_mbps, 152);
}

static void test_stream_hud_recovery_summary() {
    StreamStats stats;
    stats.delivered_resolution_valid = true;
    stats.delivered_height = 1080;
    stats.rtt_valid = true;
    stats.rtt_ms = 20;
    stats.recovery.packets = 12000;
    stats.recovery.recovered = 18;
    stats.recovery.lost = 3;
    stats.recovery.nacks = 24;
    stats.recovery.plis = 2;

    // Compact mode must never populate recovery row.
    const StreamHudView compact = format_stream_hud(stats, 10.0, 60.0, 1, 14000.0);
    CHECK(compact.recovery.empty());
    CHECK(!compact.recovery_counts.valid);

    // Detailed mode populates REC / LOST / NACK / PLI with severity and compact formatting.
    const StreamHudView detailed = format_stream_hud(stats, 10.0, 60.0, 2, 14000.0);
    CHECK(detailed.recovery_counts.valid);
    CHECK_EQ(detailed.recovery_counts.recovered, uint64_t(18));
    CHECK_EQ(detailed.recovery_counts.lost, uint64_t(3));
    CHECK_EQ(detailed.recovery_counts.nacks, uint64_t(24));
    CHECK_EQ(detailed.recovery_counts.plis, uint64_t(2));
    CHECK_EQ(detailed.recovery.size(), size_t(4));
    CHECK_EQ(detailed.recovery[0].label, std::string("REC"));
    CHECK_EQ(detailed.recovery[0].value, std::string("18"));
    CHECK(detailed.recovery[0].severity == HudSeverity::Healthy);
    CHECK_EQ(detailed.recovery[1].label, std::string("LOST"));
    CHECK_EQ(detailed.recovery[1].value, std::string("3"));
    CHECK(detailed.recovery[1].severity == HudSeverity::Warning);
    CHECK_EQ(detailed.recovery[2].label, std::string("NACK"));
    CHECK_EQ(detailed.recovery[2].value, std::string("24"));
    CHECK(detailed.recovery[2].severity == HudSeverity::Warning);
    CHECK_EQ(detailed.recovery[3].label, std::string("PLI"));
    CHECK_EQ(detailed.recovery[3].value, std::string("2"));
    CHECK(detailed.recovery[3].severity == HudSeverity::Warning);

    // High loss triggers Critical severity and compact k suffix >= 10000.
    stats.recovery.recovered = 12450;
    stats.recovery.lost = 12;
    const StreamHudView heavy = format_stream_hud(stats, 10.0, 60.0, 2, 14000.0);
    CHECK_EQ(heavy.recovery[0].value, std::string("12k"));
    CHECK(heavy.recovery[1].severity == HudSeverity::Critical);
}

static void test_library_extra_filters_and_genre_reload() {
    auto make_game = [](const char *id, const char *name, const char *genre,
                        bool touch, bool kbm, bool gp) {
        Game g;
        g.id = id;
        g.name = name;
        g.genre = genre;
        g.cloud_playable = true;
        g.entitlement.game_pass = gp;
        g.capabilities.touch_controls = touch;
        g.capabilities.mouse_keyboard = kbm;
        return g;
    };

    std::vector<Game> catalog = {
        make_game("G1", "Halo Infinite", "Shooter", false, true, true),
        make_game("G2", "Minecraft Dungeons", "Action", true, false, true),
        make_game("G3", "Age of Empires IV", "Strategy", false, true, true),
        make_game("G4", "Slay the Spire", "  strategy ", true, true, false),
        make_game("G5", "Untitled Indie", "", false, false, true),
    };

    // Facet counts include touch_controls and mouse_keyboard accurately.
    const auto counts = filter_facet_counts(catalog);
    CHECK_EQ(counts.touch_controls, 2);
    CHECK_EQ(counts.mouse_keyboard, 3);

    // Distinct non-empty genres sorted case-insensitively with dedup.
    const auto genres = collect_catalog_genres(catalog);
    CHECK_EQ(genres.size(), size_t(3));
    CHECK_EQ(genres[0], std::string("Action"));
    CHECK_EQ(genres[1], std::string("Shooter"));
    CHECK_EQ(genres[2], std::string("Strategy"));

    // Cycling genres walks "" -> Action -> Shooter -> Strategy -> "".
    std::string cur;
    cur = next_catalog_genre(cur, genres);
    CHECK_EQ(cur, std::string("Action"));
    cur = next_catalog_genre(cur, genres);
    CHECK_EQ(cur, std::string("Shooter"));
    cur = next_catalog_genre(cur, genres);
    CHECK_EQ(cur, std::string("Strategy"));
    cur = next_catalog_genre(cur, genres);
    CHECK(cur.empty());
    CHECK(next_catalog_genre("Action", {}).empty());

    // Combined filters: Touch + Mouse & Keyboard + Genre "Strategy" -> only Slay the Spire.
    CatalogQuery q;
    q.filters = catalog_filter::kTouchControls | catalog_filter::kMouseKeyboard;
    q.genre = "strategy";
    const auto filtered = filter_games(catalog, q);
    CHECK_EQ(filtered.size(), size_t(1));
    CHECK_EQ(filtered[0].id, std::string("G4"));

    // Touch + Game Pass -> only Minecraft Dungeons.
    CatalogQuery q2;
    q2.filters = catalog_filter::kTouchControls | catalog_filter::kGamePass;
    const auto f2 = filter_games(catalog, q2);
    CHECK_EQ(f2.size(), size_t(1));
    CHECK_EQ(f2[0].id, std::string("G2"));

    // Reloading catalog without the selected genre resets gracefully to "" ("All genres").
    const std::vector<Game> reloaded = {catalog[0], catalog[1]};  // Shooter + Action only
    const auto reloaded_genres = collect_catalog_genres(reloaded);
    CHECK_EQ(sanitize_genre_selection("Strategy", reloaded_genres), std::string(""));
    CHECK_EQ(sanitize_genre_selection("action", reloaded_genres), std::string("Action"));
}

static void test_rumble_scaling_and_trigger_sensitivity() {
    RumbleState r;
    r.left_motor = 100;
    r.right_motor = 50;
    r.left_trigger = 25;
    r.right_trigger = 0;
    r.duration_ms = 250;
    r.delay_ms = 10;
    r.repeat = 2;

    const RumbleState off = scale_rumble(r, 0);
    CHECK_EQ(off.left_motor, uint8_t(0));
    CHECK_EQ(off.right_motor, uint8_t(0));
    CHECK_EQ(off.left_trigger, uint8_t(0));
    CHECK_EQ(off.right_trigger, uint8_t(0));
    CHECK_EQ(off.duration_ms, uint16_t(250));

    const RumbleState low = scale_rumble(r, 40);
    CHECK_EQ(low.left_motor, uint8_t(40));
    CHECK_EQ(low.right_motor, uint8_t(20));
    CHECK_EQ(low.left_trigger, uint8_t(10));
    CHECK_EQ(low.right_trigger, uint8_t(0));  // idle motor stays strictly 0
    CHECK_EQ(low.repeat, uint8_t(2));

    const RumbleState med = scale_rumble(r, 70);
    CHECK_EQ(med.left_motor, uint8_t(70));
    CHECK_EQ(med.right_motor, uint8_t(35));
    CHECK_EQ(med.left_trigger, uint8_t(18));

    const RumbleState full = scale_rumble(r, 100);
    CHECK_EQ(full.left_motor, uint8_t(100));
    CHECK_EQ(full.right_motor, uint8_t(50));
    CHECK_EQ(full.left_trigger, uint8_t(25));
    CHECK_EQ(full.right_trigger, uint8_t(0));

    // Tiny non-zero motor stays >= 1 under Low scaling.
    CHECK_EQ(scale_rumble_channel(1, 40), uint8_t(1));

    // Standard trigger sensitivity is bit-exact identity.
    GamepadState raw;
    raw.lt = 1000;
    raw.rt = 9442;
    const GamepadState std_out = apply_trigger_sensitivity(raw, 0);
    CHECK_EQ(std_out.lt, uint16_t(1000));
    CHECK_EQ(std_out.rt, uint16_t(9442));

    // Hair trigger suppresses resting noise <= kHairTriggerNoise, ramps monotonically, saturates at kHairTriggerFull.
    const GamepadState hair_low = apply_trigger_sensitivity(raw, 1);
    CHECK_EQ(hair_low.lt, uint16_t(0));
    CHECK(hair_low.rt > 30000 && hair_low.rt < 36000);  // ~50% through hair window

    GamepadState full_pull;
    full_pull.lt = kHairTriggerFull;
    full_pull.rt = 40000;
    const GamepadState hair_full = apply_trigger_sensitivity(full_pull, 1);
    CHECK_EQ(hair_full.lt, PadAxis::kTriggerMax);
    CHECK_EQ(hair_full.rt, PadAxis::kTriggerMax);

    uint16_t prev = 0;
    for (uint32_t v = 0; v <= 65535; v += 511) {
        const uint16_t cur = apply_trigger_curve(static_cast<uint16_t>(v), 1);
        CHECK(cur >= prev);
        prev = cur;
    }

    // PlatformCapabilities & WindowPort default contracts for display mode.
    const ports::PlatformCapabilities caps;
    CHECK(!caps.supports_display_mode);

    struct MinimalWindow : ports::WindowPort {
        Result<void> open(const ports::WindowConfig &) override { return Result<void>{}; }
        void close() override {}
        void set_gamepad_exclusive(bool) override {}
        void pump_events() override {}
    };
    MinimalWindow mw;
    CHECK(!mw.set_fullscreen(false));
    CHECK(mw.is_fullscreen());
}

int main() {
    test_stream_hud_history_ring_wrap_and_reset();
    test_stream_hud_recovery_summary();
    test_library_extra_filters_and_genre_reload();
    test_rumble_scaling_and_trigger_sensitivity();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
