// Deterministic host tests for UI cache bounds, rounded mask keying/equivalence and artwork
// visibility gating.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <set>
#include <string>
#include <vector>

#include "art_visibility.hpp"
#include "boot_intro.hpp"
#include "bounded_lru.hpp"
#include "detail_layout.hpp"
#include "launch_guards.hpp"
#include "layer_cache_state.hpp"
#include "motion.hpp"
#include "rounded_rect_mask.hpp"
#include "viewport_policy.hpp"
#include "wrap_cache.hpp"
#include "application/boot_chime.hpp"
#include "application/frame_policy.hpp"
#include "application/library_grid_layout.hpp"
#include "application/time_format.hpp"

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                         \
    do {                                                                    \
        g_checks++;                                                         \
        if (!(cond)) {                                                      \
            g_fail++;                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

#define CHECK_EQ(a, b)                                                               \
    do {                                                                             \
        g_checks++;                                                                  \
        auto _a = (a);                                                               \
        auto _b = (b);                                                               \
        if (!(_a == _b)) {                                                           \
            g_fail++;                                                                \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);   \
        }                                                                            \
    } while (0)

static void test_bounded_lru() {
    using xs::ui::BoundedLru;
    {
        BoundedLru<std::string> lru(2, 1024);
        std::vector<std::string> evicted;
        CHECK(lru.put("a", 10, evicted));
        CHECK(lru.put("b", 10, evicted));
        CHECK_EQ(lru.size(), size_t(2));
        CHECK_EQ(lru.bytes(), size_t(20));
        CHECK(lru.touch("a"));  // a becomes MRU, b is LRU
        CHECK(lru.put("c", 10, evicted));
        CHECK_EQ(evicted.size(), size_t(1));
        CHECK_EQ(evicted[0], std::string("b"));
        CHECK(!lru.contains("b"));
        CHECK(lru.contains("a"));
        CHECK(lru.contains("c"));
        CHECK_EQ(lru.size(), size_t(2));
        CHECK_EQ(lru.bytes(), size_t(20));
    }
    {
        BoundedLru<std::string> lru(8, 25);
        std::vector<std::string> evicted;
        CHECK(lru.put("a", 10, evicted));
        CHECK(lru.put("b", 10, evicted));
        CHECK(lru.put("c", 10, evicted));
        CHECK_EQ(evicted.size(), size_t(1));
        CHECK_EQ(evicted[0], std::string("a"));
        CHECK_EQ(lru.bytes(), size_t(20));
        evicted.clear();
        CHECK(lru.touch("b"));
        CHECK(lru.put("d", 10, evicted));
        CHECK_EQ(evicted.size(), size_t(1));
        CHECK_EQ(evicted[0], std::string("c"));
        CHECK(lru.contains("b"));
        CHECK(lru.contains("d"));
        CHECK_EQ(lru.bytes(), size_t(20));
    }
    {
        BoundedLru<std::string> lru(4, 25);
        std::vector<std::string> evicted;
        CHECK(lru.put("a", 10, evicted));
        CHECK(!lru.put("huge", 26, evicted));
        CHECK_EQ(lru.size(), size_t(1));
        CHECK_EQ(lru.bytes(), size_t(10));
        CHECK_EQ(evicted.size(), size_t(0));
        CHECK(lru.erase("a"));
        CHECK_EQ(lru.size(), size_t(0));
        CHECK_EQ(lru.bytes(), size_t(0));
        evicted.clear();
        CHECK(lru.put("x", 5, evicted));
        lru.clear(&evicted);
        CHECK_EQ(evicted.size(), size_t(1));
        CHECK_EQ(evicted[0], std::string("x"));
        CHECK_EQ(lru.size(), size_t(0));
    }
}

static void test_rounded_mask_cache_rules() {
    using namespace xs::ui;
    CHECK(!rounded_mask_cache_eligible(0, 10));
    CHECK(!rounded_mask_cache_eligible(10, -1));
    CHECK(rounded_mask_cache_eligible(300, 300));
    CHECK(!rounded_mask_cache_eligible(400, 400));
    CHECK_EQ(rounded_mask_key(1, 2, 3), rounded_mask_key(1, 2, 3));
    CHECK(rounded_mask_key(1, 2, 3) != rounded_mask_key(2, 1, 3));
    CHECK(rounded_mask_key(1, 2, 3) != rounded_mask_key(1, 2, 4));
    CHECK(rounded_mask_key(512, 256, 128) != rounded_mask_key(256, 512, 128));

    const int widths[] = {1, 2, 3, 7, 20, 21, 60, 80, 193};
    const int heights[] = {1, 2, 3, 5, 20, 21, 40, 81, 127};
    const int radii[] = {0, 1, 2, 3, 5, 8, 12, 17, 999};
    for (int w : widths) {
        for (int h : heights) {
            for (int r : radii) {
                std::vector<uint32_t> reference(static_cast<size_t>(w) * h);
                std::vector<uint32_t> fast(static_cast<size_t>(w) * h);
                fill_rounded_rect_mask(reference.data(), w, h, r);
                fill_rounded_rect_mask_fast(fast.data(), w, h, r);
                CHECK(reference == fast);
            }
        }
    }
}

static void test_layer_cache_state() {
    using xs::ui::LayerCacheState;
    LayerCacheState state;
    CHECK(!state.resident());
    CHECK(!state.matches(7));
    CHECK(state.begin_capture(7));
    CHECK(state.capturing);
    CHECK(!state.matches(7));
    state.release();  // release is ignored while a capture target is active
    CHECK(state.capturing);
    CHECK(!state.resident());
    state.finish_capture();
    CHECK(!state.capturing);
    CHECK(state.resident());
    CHECK(state.matches(7));
    CHECK(!state.matches(8));
    state.release();
    CHECK(!state.resident());
    CHECK(!state.matches(7));
    CHECK(state.begin_capture(7));  // recreated lazily after release
    state.finish_capture();
    CHECK(state.matches(7));

    LayerCacheState busy;
    CHECK(busy.begin_capture(1));
    CHECK(!busy.begin_capture(2));
    busy.finish_capture();
    CHECK(busy.matches(1));
}

static void test_wrap_cache() {
    using xs::ui::WrappedLineCache;
    using xs::ui::WrappedLines;
    auto lines = [](std::initializer_list<const char *> items) {
        auto out = std::make_shared<std::vector<std::string>>();
        for (const char *s : items) out->push_back(s);
        return WrappedLines(out);
    };

    const WrappedLines l1 = lines({"aa"});
    const WrappedLines l2 = lines({"bb"});
    const WrappedLines l3 = lines({"cc"});
    const size_t b1 = WrappedLineCache::entry_bytes("k1", *l1);
    const size_t b2 = WrappedLineCache::entry_bytes("k2", *l2);
    const size_t b3 = WrappedLineCache::entry_bytes("k3", *l3);

    // Count-bound LRU evicts the least recently used key.
    {
        WrappedLineCache cache(2, 1024, 64);
        CHECK(cache.find("k1") == nullptr);
        CHECK(cache.insert("k1", l1, 2) == l1);
        CHECK(cache.insert("k2", l2, 2) == l2);
        CHECK(cache.find("k1") == l1);  // k1 becomes MRU; k2 is LRU
        CHECK(cache.insert("k3", l3, 2) == l3);
        CHECK(cache.find("k1") == l1);
        CHECK(cache.find("k2") == nullptr);
        CHECK(cache.find("k3") == l3);
        CHECK_EQ(cache.size(), size_t(2));
        CHECK_EQ(cache.bytes(), b1 + b3);
    }
    // Byte-bound eviction drops the oldest entries to admit a new one.
    {
        WrappedLineCache cache(8, b1 + b2, 64);
        CHECK(cache.insert("k1", l1, 2) == l1);
        CHECK(cache.insert("k2", l2, 2) == l2);
        CHECK_EQ(cache.bytes(), b1 + b2);
        CHECK(cache.insert("k3", l3, 2) == l3);
        CHECK(cache.find("k1") == nullptr);
        CHECK(cache.find("k2") == l2);
        CHECK(cache.find("k3") == l3);
        CHECK_EQ(cache.size(), size_t(2));
        CHECK_EQ(cache.bytes(), b2 + b3);
        CHECK(cache.bytes() <= cache.max_bytes());
    }
    // The retained key is counted once, and long keys consume their full key bytes so the
    // configured budget remains truthful.
    {
        const std::string short_key = "k";
        const std::string long_key(512, 'x');
        CHECK_EQ(WrappedLineCache::entry_bytes(long_key, *l1) - WrappedLineCache::entry_bytes(short_key, *l1),
                 long_key.capacity() - short_key.capacity());
        const size_t long_weight = WrappedLineCache::entry_bytes(long_key, *l1);
        CHECK(long_weight >= long_key.capacity());
        WrappedLineCache cache(8, long_weight + b2 / 2, 64);
        CHECK(cache.insert(long_key, l1, 2) == l1);
        CHECK_EQ(cache.bytes(), long_weight);
        CHECK(cache.find(long_key) == l1);
        CHECK(cache.insert("k2", l2, 2) == l2);  // over budget, evicts the long key
        CHECK(cache.find(long_key) == nullptr);
        CHECK(cache.find("k2") == l2);
        CHECK_EQ(cache.bytes(), b2);
    }
    // Oversized inputs are rejected without touching existing entries or byte accounting.
    {
        WrappedLineCache cache(4, b1 + 2, 8);
        CHECK(cache.insert("k1", l1, 2) == l1);
        CHECK(cache.insert("long", l2, 9) == nullptr);  // over input-text cap
        CHECK(cache.find("long") == nullptr);
        CHECK_EQ(cache.size(), size_t(1));
        CHECK_EQ(cache.bytes(), b1);
        const WrappedLines big = lines({"01234567890123456789"});
        CHECK(WrappedLineCache::entry_bytes("big", *big) > cache.max_bytes());
        CHECK(cache.insert("big", big, 20) == nullptr);  // over byte budget
        CHECK(cache.find("big") == nullptr);
        CHECK(cache.find("k1") == l1);
        CHECK_EQ(cache.bytes(), b1);
    }
}

static void test_art_visibility() {
    using namespace xs::tv::art;
    ViewState base;
    base.screen = 2;
    base.home_focus = 3;
    base.home_saved_jump_focus = 3;
    base.home_title_count = 12;
    base.home_featured_count = 5;
    base.home_console_count = 0;
    base.library_focus = 4;
    base.library_saved_focus = 4;
    base.library_title_count = 24;
    base.library_filters = 1;
    base.library_query = "sea";
    base.overlay = 1;
    base.has_last_played = true;
    base.last_played_product_id = "P0";
    base.ui_width = 1920;
    base.ui_height = 1080;
    const uint64_t fp = view_fingerprint(base);
    CHECK_EQ(fp, view_fingerprint(base));
    CHECK_EQ(fp & kLibraryDirtyFlag, uint64_t(0));

    auto changes = [&](auto mutate) {
        ViewState v = base;
        mutate(v);
        CHECK(view_fingerprint(v) != fp);
    };
    changes([](ViewState &v) { v.screen = 3; });
    changes([](ViewState &v) { v.home_focus = 4; });
    changes([](ViewState &v) { v.home_lower_focus = 1; });
    changes([](ViewState &v) { v.home_title_count = 11; });
    changes([](ViewState &v) { v.library_focus = 5; });
    changes([](ViewState &v) { v.library_scroll_row = 1; });
    changes([](ViewState &v) { v.library_scroll_px = 180; });
    changes([](ViewState &v) { v.library_keyboard_open = true; });
    changes([](ViewState &v) { v.library_filters = 2; });
    changes([](ViewState &v) { v.library_query = "sea "; });
    changes([](ViewState &v) { v.overlay = 2; });
    changes([](ViewState &v) { v.has_last_played = false; });
    changes([](ViewState &v) { v.last_played_product_id = "P1"; });
    changes([](ViewState &v) { v.ui_height = 720; });

    const std::set<std::string> visible = {"P1|t", "P2|h"};
    CHECK(decoded_upload_wanted("P1|t", false, visible, true));
    CHECK(!decoded_upload_wanted("P1|t", true, visible, true));
    CHECK(!decoded_upload_wanted("P9|t", false, visible, true));
    CHECK(!decoded_upload_wanted("P1|t", false, {}, true));
    CHECK(!decoded_upload_wanted("P1|t", false, visible, false));  // suspended during gameplay/PiP
    CHECK(art_decode_allowed(true, false));
    CHECK(!art_decode_allowed(false, false));
    CHECK(!art_decode_allowed(true, true));
    CHECK(!art_decode_allowed(false, true));

    CHECK(should_refilter_library(true, true));
    CHECK(!should_refilter_library(false, true));
    CHECK(!should_refilter_library(true, false));

    // Home collage tile count (5 Jump Back In + up to 4 collage slots = 9 max).
    CHECK_EQ(home_jump_tile_count(0), 0);
    CHECK_EQ(home_jump_tile_count(5), 5);
    CHECK_EQ(home_jump_tile_count(8), 8);

    // bind_library_art_pointers(): clears all out-of-range tiles to nullptr so evicted textures
    // can never dangle, while binding visible + peeking + next-row indices to live pointers.
    {
        struct FakeTile {
            std::string product_id;
            void *art = nullptr;
            void *hero_art = nullptr;
        };
        int fake_tex_a = 1, fake_tex_b = 2, fake_tex_c = 3;
        std::vector<FakeTile> tiles;
        for (int i = 0; i < 12; ++i) {
            tiles.push_back({"P" + std::to_string(i), &fake_tex_a, &fake_tex_b});
        }
        // Only indices [4, 8) (visible + peeking) and [8, 10) (next-row prefetch) remain live;
        // P0..P3 and P10..P11 are out of range and MUST be cleared to nullptr even if resident.
        // P6 simulates an evicted/missing texture (lookup returns nullptr).
        bind_library_art_pointers(tiles, 4, 8, 8, 10, [&](const std::string &pid) -> void * {
            if (pid == "P6") return nullptr;
            return &fake_tex_c;
        });
        for (int i = 0; i < 4; ++i) {
            CHECK(tiles[static_cast<size_t>(i)].art == nullptr);
            CHECK(tiles[static_cast<size_t>(i)].hero_art == nullptr);
        }
        for (int i = 4; i < 10; ++i) {
            if (i == 6) CHECK(tiles[static_cast<size_t>(i)].art == nullptr);
            else CHECK(tiles[static_cast<size_t>(i)].art == &fake_tex_c);
            CHECK(tiles[static_cast<size_t>(i)].hero_art == nullptr);
        }
        for (int i = 10; i < 12; ++i) {
            CHECK(tiles[static_cast<size_t>(i)].art == nullptr);
            CHECK(tiles[static_cast<size_t>(i)].hero_art == nullptr);
        }
    }
    CHECK_EQ(home_jump_tile_count(9), 9);
    CHECK_EQ(home_jump_tile_count(15), 9);

    // Home hero selection: focus 6 ("Recently played" collage) uses titles[0], and lower-shelf
    // featured cards take hero focus even when consoles occupy leading slots.
    {
        const auto h1 = home_hero_target(3, 1, 10, 2, 4, 0);
        CHECK(!h1.from_featured);
        CHECK_EQ(h1.index, 2);

        const auto h_collage = home_hero_target(6, 4, 10, 2, 4, 0);
        CHECK(!h_collage.from_featured);
        CHECK_EQ(h_collage.index, 0);

        const auto h_console = home_hero_target(-4, 4, 10, 2, 4, 1);
        CHECK(!h_console.from_featured);
        CHECK_EQ(h_console.index, 3);

        const auto h_feat = home_hero_target(-4, 4, 10, 2, 4, 2);
        CHECK(h_feat.from_featured);
        CHECK_EQ(h_feat.index, 0);

        const auto h_feat_last = home_hero_target(-4, 4, 10, 2, 4, 5);
        CHECK(h_feat_last.from_featured);
        CHECK_EQ(h_feat_last.index, 3);
    }

    // Home lower-shelf visible featured range matches 1920x1080 scroll geometry (margin=80,
    // card_w=724, gap=16) both with consoles present and when scrolled across featured cards.
    {
        const auto r1 = home_visible_featured_range(1, 0, 1, 6, 1920, 80, 724, 16);
        CHECK_EQ(r1.start, 0);
        CHECK_EQ(r1.end, 2);

        const auto r2 = home_visible_featured_range(1, 0, 2, 6, 1920, 80, 724, 16);
        CHECK_EQ(r2.start, 0);
        CHECK_EQ(r2.end, 1);

        const auto r3_rest = home_visible_featured_range(1, 0, 3, 6, 1920, 80, 724, 16);
        CHECK_EQ(r3_rest.start, 0);
        CHECK_EQ(r3_rest.end, 0);

        const auto r3_scroll = home_visible_featured_range(-4, 3, 3, 6, 1920, 80, 724, 16);
        CHECK_EQ(r3_scroll.start, 0);
        CHECK_EQ(r3_scroll.end, 3);

        const auto r_mid = home_visible_featured_range(-4, 4, 2, 6, 1920, 80, 724, 16);
        CHECK_EQ(r_mid.start, 1);
        CHECK_EQ(r_mid.end, 5);

        // 6 featured tiles, 0 consoles: left-aligned scroll matches drawn indices at focus 0, 1, 2.
        CHECK_EQ(home_lower_shelf_scroll_x(-4, 0, 6, 1920, 80, 724, 16), 0);
        const auto f6_0 = home_visible_featured_range(-4, 0, 0, 6, 1920, 80, 724, 16);
        CHECK_EQ(f6_0.start, 0);
        CHECK_EQ(f6_0.end, 3);

        CHECK_EQ(home_lower_shelf_scroll_x(-4, 1, 6, 1920, 80, 724, 16), 740);
        const auto f6_1 = home_visible_featured_range(-4, 1, 0, 6, 1920, 80, 724, 16);
        CHECK_EQ(f6_1.start, 0);
        CHECK_EQ(f6_1.end, 4);

        CHECK_EQ(home_lower_shelf_scroll_x(-4, 2, 6, 1920, 80, 724, 16), 1480);
        const auto f6_2 = home_visible_featured_range(-4, 2, 0, 6, 1920, 80, 724, 16);
        CHECK_EQ(f6_2.start, 1);
        CHECK_EQ(f6_2.end, 5);
    }
}

static void test_motion_engine() {
    using namespace xs::ui;
    using namespace xs::ui::motion;

    // Minimal tier settles immediately with zero active animation frames.
    {
        Tween<float> tw;
        tw.restart(0.0f, 1.0f, kDurSnappy, 10.0, MotionTier::Minimal);
        CHECK(!tw.active(10.0, MotionTier::Minimal));
        CHECK_EQ(tw.value(10.0, MotionTier::Minimal), 1.0f);

        MotionState ms;
        ms.set_tier(MotionTier::Minimal);
        ms.note_screen(1);
        ms.note_screen(2);
        ms.note_focus(1, 2.0);
        ms.note_focus(2, 2.1);
        ms.note_hero(100, 2.1);
        ms.note_hero(200, 2.2);
        ms.note_overlay(1, 2.3);
        CHECK(!ms.active(2.3));
        CHECK_EQ(ms.focus_progress(2.3), 1.0f);
        CHECK_EQ(ms.overlay_progress(2.3), 1.0f);
        CHECK_EQ(ms.hero_progress(2.3), 1.0f);
        CHECK_EQ(ms.prev_hero_key, uintptr_t(0));
        CHECK_EQ(ms.art_fades.sample(42, 2.3, MotionTier::Minimal), 1.0f);
        CHECK_EQ(ms.art_fades.size(), size_t(0));
    }

    // Fluid tier eases monotonically from start -> target and settles at start + duration.
    {
        Tween<float> tw;
        tw.restart(0.0f, 1.0f, kDurSnappy, 5.0, MotionTier::Fluid, Curve::OutCubic);
        CHECK(tw.active(5.0, MotionTier::Fluid));
        float prev = -1.0f;
        for (int i = 0; i <= 10; ++i) {
            const double t = 5.0 + kDurSnappy * (static_cast<double>(i) / 10.0);
            const float v = tw.value(t, MotionTier::Fluid);
            CHECK(v >= prev);
            prev = v;
        }
        CHECK(!tw.active(5.0 + kDurSnappy, MotionTier::Fluid));
        CHECK_EQ(tw.value(5.0 + kDurSnappy, MotionTier::Fluid), 1.0f);
        CHECK_EQ(tw.value(0.0, MotionTier::Fluid), 1.0f);  // deterministic settled snapshot
    }

    // Critically damped spring converges cleanly toward target.
    {
        SpringState sp{0.0f, 0.0f};
        for (int i = 0; i < 60; ++i) sp = spring_step(sp, 1.0f, 22.0f, 1.0f / 60.0f);
        CHECK(sp.value > 0.99f && sp.value <= 1.001f);
    }

    // MotionState tracks only rendered tweens; screen switches alone never spin 60fps redraws,
    // and clear_hero_fade() resets last_hero_key on eviction.
    {
        MotionState ms;
        ms.set_tier(MotionTier::Fluid);
        ms.note_screen(1);
        ms.note_screen(2);
        CHECK(!ms.active(1.0));  // no dead page_enter tween waking the loop

        ms.note_focus(1, 1.0);
        CHECK(!ms.active(1.0));  // initial focus settles immediately
        ms.note_focus(2, 1.1);
        CHECK(ms.active(1.15));
        CHECK(!ms.active(1.1 + kDurSnappy));

        ms.note_hero(111, 1.0);
        ms.note_hero(222, 1.5);
        CHECK_EQ(ms.prev_hero_key, uintptr_t(111));
        CHECK_EQ(ms.last_hero_key, uintptr_t(222));
        CHECK(ms.active(1.6));
        CHECK(!ms.consume_settled_edge(1.6));
        CHECK(!ms.active(1.5 + kDurHero));
        CHECK(ms.consume_settled_edge(1.5 + kDurHero));
        CHECK_EQ(ms.prev_hero_key, uintptr_t(0));
        CHECK(!ms.consume_settled_edge(1.5 + kDurHero + 0.1));

        // Evicting the active hero clears last_hero_key so re-loading it does not skip cleanly.
        ms.clear_hero_fade();
        CHECK_EQ(ms.last_hero_key, uintptr_t(0));
        CHECK_EQ(ms.prev_hero_key, uintptr_t(0));
        ms.note_hero(222, 2.0);
        CHECK_EQ(ms.last_hero_key, uintptr_t(222));
        CHECK(!ms.active(2.0));  // first hero after eviction snaps without stale prev
        ms.note_hero(333, 2.2);
        CHECK_EQ(ms.prev_hero_key, uintptr_t(222));
        CHECK(ms.active(2.25));

        ms.note_overlay(1, 3.0);
        CHECK(ms.active(3.05));
        CHECK(ms.overlay_progress(3.05) > 0.0f && ms.overlay_progress(3.05) < 1.0f);
        ms.reset_for_streaming();
        CHECK(!ms.active(3.05));
        CHECK_EQ(ms.overlay_progress(3.05), 1.0f);
        CHECK_EQ(ms.art_fades.size(), size_t(0));
    }

    // Shimmer geometry stays strictly clipped within [x, x + w] across timestamps and uses
    // constant gradient endpoints (no per-frame color/cache-key churn).
    {
        const int x = 100, w = 320;
        bool saw_visible = false;
        for (int i = 0; i <= 40; ++i) {
            const double t = 0.05 + static_cast<double>(i) * 0.05;
            const ShimmerHalves s = shimmer_halves(x, w, t);
            if (s.left.w > 0) {
                saw_visible = true;
                CHECK(s.left.x >= x);
                CHECK(s.left.x + s.left.w <= x + w);
            }
            if (s.right.w > 0) {
                saw_visible = true;
                CHECK(s.right.x >= x);
                CHECK(s.right.x + s.right.w <= x + w);
            }
            if (s.left.w > 0 && s.right.w > 0) CHECK_EQ(s.left.x + s.left.w, s.right.x);
        }
        CHECK(saw_visible);
        CHECK_EQ(shimmer_halves(x, w, 0.0).left.w, 0);
        CHECK_EQ(shimmer_halves(x, w, 0.0).right.w, 0);
        CHECK(kShimmerAlphaPeak > 0);
    }

    // ArtFadeRing stays strictly bounded at kCapacity (64) and fades cleanly over kDurCoverFade.
    {
        ArtFadeRing ring;
        for (uintptr_t i = 1; i <= ArtFadeRing::kCapacity + 20; ++i) {
            const float a = ring.sample(i, 10.0 + static_cast<double>(i) * 0.001, MotionTier::Fluid);
            CHECK_EQ(a, 0.0f);
            CHECK(ring.size() <= ArtFadeRing::kCapacity);
        }
        CHECK_EQ(ring.size(), ArtFadeRing::kCapacity);
        const uintptr_t newest = ArtFadeRing::kCapacity + 20;
        const double start_t = 10.0 + static_cast<double>(newest) * 0.001;
        CHECK(ring.active(start_t + kDurCoverFade * 0.5, MotionTier::Fluid));
        const float mid = ring.sample(newest, start_t + kDurCoverFade * 0.5, MotionTier::Fluid);
        CHECK(mid > 0.5f && mid < 1.0f);
        CHECK_EQ(ring.sample(newest, start_t + kDurCoverFade, MotionTier::Fluid), 1.0f);
        CHECK(!ring.active(start_t + kDurCoverFade + 0.001, MotionTier::Fluid));
        // Deterministic preview timestamp t == 0 always resolves to 1.0.
        CHECK_EQ(ring.sample(newest, 0.0, MotionTier::Fluid), 1.0f);
    }
}

static void test_detail_and_launch_guards() {
    using namespace xs::screens;
    using namespace xs::ui;

    // GameDetail focus policy and hit geometry (Play, Favorite, and Back when unavailable).
    CHECK_EQ(detail_layout::initial_focus(true), detail_focus::kPlay);
    CHECK_EQ(detail_layout::initial_focus(false), detail_focus::kBack);
    // Playable game: Left/Right moves between Play(0) and Favorite(1).
    CHECK_EQ(detail_layout::move_focus(detail_focus::kPlay, -1, true), detail_focus::kPlay);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kPlay, 1, true), detail_focus::kFavorite);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kFavorite, 1, true), detail_focus::kFavorite);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kFavorite, -1, true), detail_focus::kPlay);
    // Unavailable game: Left/Right moves across Play(0) <-> Favorite(1) <-> Back(2).
    CHECK_EQ(detail_layout::move_focus(detail_focus::kPlay, -1, false), detail_focus::kPlay);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kPlay, 1, false), detail_focus::kFavorite);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kFavorite, 1, false), detail_focus::kBack);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kBack, 1, false), detail_focus::kBack);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kBack, -1, false), detail_focus::kFavorite);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kFavorite, -1, false), detail_focus::kPlay);
    const auto btns = detail_layout::compute_buttons(80, 574, 458, 280, 220, 95, 16);
    CHECK(!btns.play.overlaps(btns.favorite));
    CHECK(!btns.favorite.overlaps(btns.back));
    CHECK(!btns.play.overlaps(btns.back));
    CHECK(btns.play.contains(100, 600));
    CHECK(!btns.play.contains(btns.favorite.x + 10, 600));
    CHECK(btns.favorite.contains(btns.favorite.x + 10, 600));
    CHECK(btns.back.contains(btns.back.x + 10, 600));
    CHECK(btns.back.x + btns.back.w <= 1419);  // clear of right-hand frosted rating card
    CHECK(btns.play.y + btns.play.h <= 1080);

    // Controller pre-flight modal and auto-resume transitions.
    ControllerPreflightState pf;
    CHECK(!pf.request_launch(true, ControllerPreflightState::TargetKind::Cloud));
    CHECK(!pf.open);
    CHECK(pf.request_launch(false, ControllerPreflightState::TargetKind::Cloud));
    CHECK(pf.open);
    CHECK_EQ(pf.focus, 0);
    pf.move_focus(1);
    CHECK_EQ(pf.focus, 1);
    pf.move_focus(-1);
    CHECK_EQ(pf.focus, 0);
    pf.move_focus(-1);
    CHECK_EQ(pf.focus, 2);  // Close (X) button focusable via Up
    pf.move_focus(1);
    CHECK_EQ(pf.focus, 0);
    // 2D axis separation: Right from 0 or 1 -> Close (2); Left from 2 -> Continue (0); edges clamp.
    pf.move_focus_2d(-1, 0);
    CHECK_EQ(pf.focus, 0);
    pf.move_focus_2d(1, 0);
    CHECK_EQ(pf.focus, 2);
    pf.move_focus_2d(0, -1);
    CHECK_EQ(pf.focus, 2);
    pf.move_focus_2d(-1, 0);
    CHECK_EQ(pf.focus, 0);
    pf.move_focus_2d(0, 1);
    CHECK_EQ(pf.focus, 1);
    pf.move_focus_2d(0, 1);
    CHECK_EQ(pf.focus, 1);
    pf.move_focus_2d(-1, 0);
    CHECK_EQ(pf.focus, 1);
    pf.move_focus_2d(1, 0);
    CHECK_EQ(pf.focus, 2);
    pf.move_focus_2d(0, 1);
    CHECK_EQ(pf.focus, 0);
    CHECK(!pf.on_pad_activity(false));
    CHECK(pf.open);
    CHECK(pf.on_pad_activity(true));
    CHECK(!pf.open);
    CHECK(!pf.on_pad_activity(true));  // fires only once

    pf.request_launch(false, ControllerPreflightState::TargetKind::Console);
    CHECK(pf.open);
    pf.close();
    CHECK(!pf.open);
    CHECK(pf.target_kind == ControllerPreflightState::TargetKind::None);

    // Mid-stream controller disconnect/reconnect/dismiss state transitions.
    StreamPadWatchState watch;
    watch.reset(false);
    CHECK(!watch.update(false));  // never had a pad: never nag
    CHECK(!watch.overlay_open);
    CHECK(!watch.update(true));   // pad connects mid-stream
    CHECK(watch.had_pad);
    CHECK(!watch.overlay_open);
    CHECK(watch.update(false));   // pad drops out: show overlay
    CHECK(watch.overlay_open);
    CHECK(!watch.update(false));  // stays open without spurious edge
    CHECK(watch.update(true));    // pad reconnects: auto-clear overlay
    CHECK(!watch.overlay_open);
    CHECK(watch.update(false));   // drops again: overlay re-opens
    CHECK(watch.overlay_open);
    CHECK(watch.dismiss());       // user clicks Continue anyway
    CHECK(!watch.overlay_open);
    CHECK(!watch.update(false));  // stays dismissed while still disconnected
    CHECK(!watch.update(true));   // reconnecting clears dismissed state
    CHECK(watch.update(false));   // next disconnect opens overlay again
    CHECK(watch.overlay_open);

    // Regression: BusyLaunchMeta survives stop_stream() when carried into run(), and clears on
    // non-launch run() calls or explicit clear().
    {
        BusyLaunchMeta meta;
        const BusyLaunchMeta cloud_launch{"PROD123", "Sea of Thieves", "", false, {}};
        meta.clear();  // simulates stop_stream() inside run()
        meta.apply_for_run(&cloud_launch);
        CHECK_EQ(meta.hero_product_id, std::string("PROD123"));
        CHECK_EQ(meta.display_name, std::string("Sea of Thieves"));
        CHECK(!meta.empty());

        meta.queue_detail = "Estimated wait: ~2 minutes";
        meta.clear();  // cancel / error / Home return
        CHECK(meta.empty());

        meta.apply_for_run(&cloud_launch);
        meta.apply_for_run(nullptr);  // non-launch run() must never retain stale hero art
        CHECK(meta.empty());

        // Remote Play metadata carries the console type and clears cleanly.
        BusyLaunchMeta remote_launch;
        remote_launch.display_name = "Living Room";
        remote_launch.is_remote_play = true;
        remote_launch.console_type = "XboxSeriesX";
        meta.apply_for_run(&remote_launch);
        CHECK(meta.is_remote_play);
        CHECK_EQ(meta.console_type, std::string("XboxSeriesX"));
        CHECK(!meta.empty());
        meta.clear();
        CHECK(!meta.is_remote_play);
        CHECK(meta.console_type.empty());
        CHECK(meta.empty());
    }

    // Launch stage progress: Cloud (5 steps), Queue, Remote Play (4 steps), Cancelling.
    {
        auto cloud1 = evaluate_launch_progress(false, "Finding a cloud console", "", "");
        CHECK_EQ(cloud1.step_count, 5);
        CHECK_EQ(cloud1.step_index, 1);
        CHECK(cloud1.progress > 0.15f && cloud1.progress < 0.17f);
        CHECK(!cloud1.is_queued);
        CHECK(!cloud1.is_cancelling);

        auto cloud2 = evaluate_launch_progress(false, "Waiting in queue\xE2\x80\xA6", "Estimated wait: ~2 min", "");
        CHECK_EQ(cloud2.step_count, 5);
        CHECK_EQ(cloud2.step_index, 2);
        CHECK(cloud2.progress > 0.27f && cloud2.progress < 0.29f);
        CHECK(cloud2.is_queued);

        // Session status "Waiting for a cloud server" (and its compound queue detail) is queued.
        auto cloud_queue_status = evaluate_launch_progress(false, "Waiting for a cloud server", "", "");
        CHECK_EQ(cloud_queue_status.step_count, 5);
        CHECK_EQ(cloud_queue_status.step_index, 2);
        CHECK(cloud_queue_status.progress > 0.27f && cloud_queue_status.progress < 0.29f);
        CHECK(cloud_queue_status.is_queued);
        auto cloud_queue_compound = evaluate_launch_progress(
            false, "Waiting for a cloud server \xC2\xB7 Estimated wait: ~2 min", "",
            "Estimated wait: ~2 min");
        CHECK_EQ(cloud_queue_compound.step_count, 5);
        CHECK_EQ(cloud_queue_compound.step_index, 2);
        CHECK(cloud_queue_compound.progress > 0.27f && cloud_queue_compound.progress < 0.29f);
        CHECK(cloud_queue_compound.is_queued);

        auto cloud3 = evaluate_launch_progress(false, "Starting cloud session", "Provisioning your cloud session", "");
        CHECK_EQ(cloud3.step_index, 3);
        CHECK(cloud3.progress > 0.47f && cloud3.progress < 0.49f);

        auto cloud4 = evaluate_launch_progress(false, "Connecting stream", "Connecting to session", "");
        CHECK_EQ(cloud4.step_index, 4);
        CHECK(cloud4.progress > 0.71f && cloud4.progress < 0.73f);

        auto cloud5 = evaluate_launch_progress(false, "Connecting stream", "Session ready", "");
        CHECK_EQ(cloud5.step_index, 5);
        CHECK(cloud5.progress > 0.89f && cloud5.progress < 0.91f);

        auto cancel_cloud =
            evaluate_launch_progress(false, "Cancelling\xE2\x80\xA6", "", "");
        CHECK(cancel_cloud.is_cancelling);
        CHECK(cancel_cloud.progress > 0.0f);

        auto remote1 = evaluate_launch_progress(true, "Waking console", "", "");
        CHECK_EQ(remote1.step_count, 4);
        CHECK_EQ(remote1.step_index, 1);
        CHECK(remote1.progress > 0.19f && remote1.progress < 0.21f);

        auto remote2 = evaluate_launch_progress(true, "Connecting stream", "Connecting to your Xbox", "");
        CHECK_EQ(remote2.step_index, 2);
        CHECK(remote2.progress > 0.44f && remote2.progress < 0.46f);

        auto remote3 = evaluate_launch_progress(true, "Connecting to session", "", "");
        CHECK_EQ(remote3.step_index, 3);
        CHECK(remote3.progress > 0.71f && remote3.progress < 0.73f);

        auto remote4 = evaluate_launch_progress(true, "Connecting stream", "Session ready", "");
        CHECK_EQ(remote4.step_index, 4);
        CHECK(remote4.progress > 0.91f && remote4.progress < 0.93f);

        auto cancel_remote = evaluate_launch_progress(true, "Cancelling\xE2\x80\xA6", "", "");
        CHECK(cancel_remote.is_cancelling);
        CHECK(cancel_remote.progress > 0.0f);

        // Monotonic LaunchProgressTracker across full Cloud launch (including pre-queue,
        // Starting cloud session, server queue retry, Provisioning, unmatched intermediate text,
        // Connecting stream, Negotiating, Session ready) must NEVER regress.
        LaunchProgressTracker tracker;
        const std::pair<const char *, const char *> cloud_seq[] = {
            {"Finding a cloud console", ""},
            {"Starting cloud session", ""},
            {"Waiting in queue\xE2\x80\xA6", "Estimated wait: ~2 min"},
            {"Starting cloud session", ""},
            {"Waiting for a cloud server", ""},
            {"Provisioning your cloud session", ""},
            {"Waiting for video", ""},
            {"Connecting stream", "Connecting to session"},
            {"Negotiating", ""},
            {"Connecting stream", "Session ready"},
            {"Cancelling\xE2\x80\xA6", ""},
        };
        float prev_p = 0.0f;
        double sim_t = 1.0;
        for (const auto &step : cloud_seq) {
            const auto raw = evaluate_launch_progress(false, step.first, step.second, "");
            for (int f = 0; f < 6; ++f) {
                sim_t += 0.1;
                const float cur_p = tracker.sample(raw, sim_t, true);
                CHECK(cur_p >= prev_p);
                prev_p = cur_p;
            }
        }
        CHECK(prev_p >= 0.85f);

        // Resetting starts a fresh launch session cleanly at stage 1.
        tracker.reset();
        const float fresh_p =
            tracker.sample(evaluate_launch_progress(false, "Finding a cloud console", "", ""), 20.0, true);
        CHECK(fresh_p > 0.15f && fresh_p < 0.17f);

        // Remote Play full sequence is also strictly monotonic.
        tracker.reset();
        const std::pair<const char *, const char *> remote_seq[] = {
            {"Waking console", ""},
            {"Connecting to your Xbox", ""},
            {"Unmatched intermediate", ""},
            {"Connecting to session", ""},
            {"Session ready", ""},
        };
        prev_p = 0.0f;
        for (const auto &step : remote_seq) {
            const auto raw = evaluate_launch_progress(true, step.first, step.second, "");
            for (int f = 0; f < 6; ++f) {
                sim_t += 0.1;
                const float cur_p = tracker.sample(raw, sim_t, true);
                CHECK(cur_p >= prev_p);
                prev_p = cur_p;
            }
        }
        CHECK(prev_p >= 0.88f);

        // Non-launch indeterminate Busy sweep moves strictly left-to-right (zero ping-pong).
        float prev_end = -1.0f;
        int wraps = 0;
        for (int i = 0; i < 60; ++i) {
            const auto seg = evaluate_indeterminate_sweep(static_cast<double>(i) * 0.05, true);
            CHECK(seg.start >= 0.0f && seg.end <= 1.0f && seg.start <= seg.end);
            if (prev_end >= 0.0f && seg.end < prev_end) {
                CHECK(prev_end > 0.95f && seg.start < 0.05f);  // clean wrap only at right edge
                wraps++;
            }
            prev_end = seg.end;
        }
        CHECK(wraps >= 1);
        const auto static_seg = evaluate_indeterminate_sweep(1.2, false);
        CHECK(static_seg.end > static_seg.start && static_seg.start >= 0.0f && static_seg.end <= 1.0f);

        // Both Fluid and Reduced (webOS 4 Auto) animate smoothly; only Minimal freezes at {0.28, 0.62}.
        const auto fluid_a = evaluate_indeterminate_sweep(0.2, MotionTier::Fluid);
        const auto fluid_b = evaluate_indeterminate_sweep(0.9, MotionTier::Fluid);
        CHECK(std::fabs(fluid_a.start - fluid_b.start) > 0.05f ||
              std::fabs(fluid_a.end - fluid_b.end) > 0.05f);

        const auto reduced_a = evaluate_indeterminate_sweep(0.2, MotionTier::Reduced);
        const auto reduced_b = evaluate_indeterminate_sweep(0.9, MotionTier::Reduced);
        CHECK(std::fabs(reduced_a.start - reduced_b.start) > 0.05f ||
              std::fabs(reduced_a.end - reduced_b.end) > 0.05f);

        const auto minimal_a = evaluate_indeterminate_sweep(0.2, MotionTier::Minimal);
        const auto minimal_b = evaluate_indeterminate_sweep(0.9, MotionTier::Minimal);
        CHECK(std::fabs(minimal_a.start - 0.28f) < 1e-5f && std::fabs(minimal_a.end - 0.62f) < 1e-5f);
        CHECK(std::fabs(minimal_b.start - 0.28f) < 1e-5f && std::fabs(minimal_b.end - 0.62f) < 1e-5f);

        // Launch progress bar travelling shimmer + breathing comet glow animate on Fluid & Reduced.
        const auto bar_fluid_a = evaluate_launch_bar_motion(0.2, MotionTier::Fluid);
        const auto bar_fluid_b = evaluate_launch_bar_motion(0.9, MotionTier::Fluid);
        CHECK(bar_fluid_a.shimmer_phase >= -0.25f && bar_fluid_b.shimmer_phase >= -0.25f);
        CHECK(std::fabs(bar_fluid_a.shimmer_phase - bar_fluid_b.shimmer_phase) > 0.05f);
        CHECK(bar_fluid_a.outer_glow_alpha != bar_fluid_b.outer_glow_alpha);
        CHECK(bar_fluid_a.inner_glow_alpha != bar_fluid_b.inner_glow_alpha);

        const auto bar_reduced_a = evaluate_launch_bar_motion(0.2, MotionTier::Reduced);
        const auto bar_reduced_b = evaluate_launch_bar_motion(0.9, MotionTier::Reduced);
        CHECK(bar_reduced_a.shimmer_phase >= -0.25f && bar_reduced_b.shimmer_phase >= -0.25f);
        CHECK(std::fabs(bar_reduced_a.shimmer_phase - bar_reduced_b.shimmer_phase) > 0.05f);
        CHECK(bar_reduced_a.outer_glow_alpha != bar_reduced_b.outer_glow_alpha);
        CHECK(bar_reduced_a.inner_glow_alpha != bar_reduced_b.inner_glow_alpha);

        // Preview frames (t <= 0) and Minimal tier remain static and deterministic.
        const auto bar_preview = evaluate_launch_bar_motion(0.0, MotionTier::Fluid);
        const auto bar_minimal_a = evaluate_launch_bar_motion(0.2, MotionTier::Minimal);
        const auto bar_minimal_b = evaluate_launch_bar_motion(0.9, MotionTier::Minimal);
        CHECK(bar_preview.shimmer_phase < -0.5f && bar_preview.outer_glow_alpha == 195 &&
              bar_preview.inner_glow_alpha == 240);
        CHECK(bar_minimal_a.shimmer_phase < -0.5f && bar_minimal_a.outer_glow_alpha == 195 &&
              bar_minimal_a.inner_glow_alpha == 240);
        CHECK(bar_minimal_b.shimmer_phase < -0.5f && bar_minimal_b.outer_glow_alpha == 195 &&
              bar_minimal_b.inner_glow_alpha == 240);

        // Minimal stays static on both launch and non-launch Busy paths, while Reduced & Fluid animate.
        const auto min_bar = evaluate_launch_bar_motion(0.7, MotionTier::Minimal);
        const auto min_sw = evaluate_indeterminate_sweep(0.7, MotionTier::Minimal);
        CHECK(min_bar.shimmer_phase < -0.5f && min_bar.outer_glow_alpha == 195);
        CHECK(std::fabs(min_sw.start - 0.28f) < 1e-5f && std::fabs(min_sw.end - 0.62f) < 1e-5f);

        // Guide / skeleton shimmer_phase honors Minimal (static 0.5) vs Reduced vs Fluid.
        CHECK(std::fabs(motion::shimmer_phase(0.2, MotionTier::Minimal) - 0.5f) < 1e-5f);
        CHECK(std::fabs(motion::shimmer_phase(0.9, MotionTier::Minimal) - 0.5f) < 1e-5f);
        CHECK(std::fabs(motion::shimmer_phase(0.2, MotionTier::Reduced) -
                        motion::shimmer_phase(0.9, MotionTier::Reduced)) > 0.05f);
        CHECK(std::fabs(motion::shimmer_phase(0.2, MotionTier::Fluid) -
                        motion::shimmer_phase(0.9, MotionTier::Fluid)) > 0.05f);
    }

    // Regression: pad-lost overlay never leaves drew_transparent_ false (no 0ms polling spin),
    // and reconnecting within the first 6s stream_hint window always forces a clearing frame.
    {
        // First frame after disconnect: draw overlay, keep drew_transparent_ true.
        const auto d1 = evaluate_pad_lost_draw(true, false, true, false, false, false);
        CHECK(d1.draw_overlay);
        CHECK(!d1.clearing);
        CHECK(d1.next_drew_pad_lost);
        CHECK(d1.next_drew_transparent);
        CHECK(!d1.next_drew_stream_hint);

        // Steady state while overlay is visible: no redraw, no transparent-clear spin, dormant wait.
        const auto d2 = evaluate_pad_lost_draw(true, d1.next_drew_pad_lost, d1.next_drew_stream_hint,
                                               false, false, false);
        CHECK(!d2.draw_overlay);
        CHECK(!d2.clearing);
        CHECK(d2.next_drew_pad_lost);
        CHECK(d2.next_drew_transparent);
        CHECK(!xs::application::stream_shell_needs_transparent_clear(false, false, d2.next_drew_transparent));
        xs::application::FrameWaitInputs wait;
        wait.streaming = true;
        wait.shell_active = false;
        wait.dirty = false;
        CHECK_EQ(xs::application::frame_wait_ms(wait), xs::application::kFrameWaitDormantMs);

        // Pointer hover change while pad-lost overlay is up triggers redraw for Continue anyway.
        const auto d_hov = evaluate_pad_lost_draw(true, true, false, false, false, true);
        CHECK(d_hov.draw_overlay);
        CHECK(d_hov.next_drew_transparent);

        // Reconnect inside the 6s hint window: forces clearing frame and resets drew_pad_lost_.
        const auto d3 = evaluate_pad_lost_draw(false, true, false, false, false, false);
        CHECK(!d3.draw_overlay);
        CHECK(d3.clearing);
        CHECK(!d3.next_drew_pad_lost);
        CHECK(d3.next_drew_transparent);
        CHECK(!d3.next_drew_stream_hint);

        // Even if drew_stream_hint was still true, reconnect forces clearing=true.
        const auto d4 = evaluate_pad_lost_draw(false, true, true, false, false, false);
        CHECK(d4.clearing);
        CHECK(!d4.next_drew_pad_lost);
        CHECK(!d4.next_drew_stream_hint);

        // Regression: stream_menu or idle_warning painting over controller_disconnected_overlay
        // resets drew_pad_lost so closing the occluding overlay repaints controller_disconnected
        // (and presents a post-close frame, preventing StreamMenuTouchBarrier deadlock).
        bool drew_transparent = true;
        bool drew_stream_hint = false;
        bool drew_pad_lost = d1.next_drew_pad_lost;
        int drew_idle = 0;
        int drawn_hud_mode = 1;
        int64_t last_hud_draw_ms = 12345;
        CHECK(drew_pad_lost);

        note_stream_overlay_occluded(drew_transparent, drew_stream_hint, drew_pad_lost, drew_idle,
                                     drawn_hud_mode, last_hud_draw_ms, 0);
        CHECK(!drew_pad_lost);
        CHECK(!drew_transparent);
        CHECK(!drew_stream_hint);
        CHECK_EQ(drew_idle, 0);
        CHECK_EQ(drawn_hud_mode, 0);
        CHECK_EQ(last_hud_draw_ms, int64_t(0));
        const auto after_menu =
            evaluate_pad_lost_draw(true, drew_pad_lost, drew_stream_hint, false, false, false);
        CHECK(after_menu.draw_overlay);
        CHECK(after_menu.next_drew_pad_lost);

        // Same invariant when idle_warning occludes controller_disconnected_overlay.
        drew_pad_lost = after_menu.next_drew_pad_lost;
        note_stream_overlay_occluded(drew_transparent, drew_stream_hint, drew_pad_lost, drew_idle,
                                     drawn_hud_mode, last_hud_draw_ms, 30);
        CHECK(!drew_pad_lost);
        CHECK_EQ(drew_idle, 30);
        const auto after_idle =
            evaluate_pad_lost_draw(true, drew_pad_lost, drew_stream_hint, false, false, false);
        CHECK(after_idle.draw_overlay);
        CHECK(after_idle.next_drew_pad_lost);
    }

    // Wave 1 review regression: clear_hero_fade() resets both, while preserving last_hero_key
    // when only prev_hero_key is cleared keeps next crossfade intact.
    MotionState ms;
    ms.set_tier(MotionTier::Fluid);
    ms.note_hero(10, 1.0);
    ms.note_hero(20, 1.2);
    CHECK_EQ(ms.prev_hero_key, uintptr_t(10));
    CHECK_EQ(ms.last_hero_key, uintptr_t(20));
    ms.prev_hero_key = 0;
    ms.hero_fade.snap(1.0f);
    CHECK_EQ(ms.last_hero_key, uintptr_t(20));
    ms.note_hero(30, 1.5);
    CHECK_EQ(ms.prev_hero_key, uintptr_t(20));
    CHECK(ms.active(1.6));
}

static void test_boot_intro_and_chime() {
    using namespace xs::ui;
    // Frame 0: Release starts white-only; Preview starts with ~12% Preview Blue wave base.
    const BootIntroFrame rel0 = evaluate_boot_intro(0.0, false, true);
    CHECK(!rel0.finished);
    CHECK_EQ(rel0.fill_progress, 0.0f);
    CHECK_EQ(rel0.lime_fill_frac, 0.0f);
    CHECK_EQ(rel0.mark_offset_y, 0.0f);
    CHECK_EQ(rel0.wordmark_alpha, 0.0f);
    CHECK_EQ(rel0.preview_pill_alpha, 0.0f);

    const BootIntroFrame prev0 = evaluate_boot_intro(0.0, true, true);
    CHECK(!prev0.finished);
    CHECK_EQ(prev0.crest_fill_frac, kBootPreviewBaseCrestFrac);
    CHECK(prev0.crest_fill_frac > kBootMarkBottomFrac);
    CHECK(prev0.crest_fill_frac < kBootMarkTopFrac);
    CHECK_EQ(prev0.lime_fill_frac, 0.0f);
    CHECK_EQ(prev0.preview_pill_alpha, 0.0f);

    // BootIntroGate one-shot arm, Frame-0 hold, post-audio start sync, timeout, and no re-arm.
    {
        BootIntroGate gate;
        CHECK(!gate.played && !gate.active && !gate.started);
        CHECK(gate.arm(true));
        CHECK(gate.played && gate.active && !gate.started);
        CHECK_EQ(gate.elapsed(10.0), 0.0);
        CHECK(!gate.can_skip(10.0));
        CHECK(!gate.can_skip(11.0));
        // Holding Frame 0 waiting for async chime prep.
        gate.note_wait_start(10.0);
        CHECK(!gate.wait_timed_out(10.5));
        CHECK(gate.wait_timed_out(11.0));
        // Fresh timestamp after chime queued anchors the 3.40s animation clock.
        CHECK(gate.release_frame0(10.25));
        CHECK(!gate.release_frame0(11.0));  // idempotent
        CHECK_EQ(gate.elapsed(10.25), 0.0);
        CHECK(!gate.can_skip(10.25));
        CHECK(!gate.can_skip(10.64));
        CHECK(gate.can_skip(10.65));
        CHECK(gate.can_skip(11.45));
        CHECK(!gate.expired(13.60));
        CHECK(gate.expired(13.65));
        CHECK(gate.finish());
        CHECK(!gate.active && gate.played);
        CHECK(!gate.can_skip(12.0));
        // Auth rejection / Sign out calling load_home() again must NEVER re-arm BootIntro.
        CHECK(!gate.arm(true));
        CHECK(!gate.active);
        // Minimal/explicit false flag marks played without activating BootIntro.
        BootIntroGate disabled_gate;
        CHECK(!disabled_gate.arm(false));
        CHECK(disabled_gate.played && !disabled_gate.active);
        CHECK(!disabled_gate.arm(true));
        // Default arm() always arms BootIntro once.
        BootIntroGate default_gate;
        CHECK(default_gate.arm());
        CHECK(default_gate.played && default_gate.active);
        CHECK(!default_gate.arm());

        // Transient launch HIDDEN->SHOWN bounce before Frame 0 must not kill BootIntro.
        CHECK(!default_gate.should_finish_on_background(1.00));
        default_gate.note_background(1.00);
        CHECK(!default_gate.consume_long_background(1.05));
        CHECK(default_gate.active);

        // Long background (>= grace) before Frame 0 finishes on foreground return.
        default_gate.note_background(2.00);
        CHECK(default_gate.consume_long_background(2.45));
        CHECK(default_gate.finish());

        // Once started and past the skip grace window, background finishes immediately.
        BootIntroGate active_gate;
        CHECK(active_gate.arm(true));
        CHECK(active_gate.release_frame0(5.00));
        CHECK(!active_gate.should_finish_on_background(5.20));
        CHECK(active_gate.should_finish_on_background(5.45));
    }

    // Mid-fill: Preview crest leads Signal Lime fill line.
    const BootIntroFrame prev_mid = evaluate_boot_intro(0.80, true, true);
    CHECK(prev_mid.fill_progress > 0.35f && prev_mid.fill_progress < 0.65f);
    CHECK(prev_mid.crest_fill_frac > prev_mid.lime_fill_frac + 0.05f);

    // Settled reveal: mark glided up -60px, wordmark and preview pill fully visible.
    const BootIntroFrame prev_end = evaluate_boot_intro(2.50, true, true);
    CHECK(!prev_end.finished);
    CHECK_EQ(prev_end.fill_progress, 1.0f);
    CHECK_EQ(prev_end.lime_fill_frac, kBootMarkTopFrac);
    CHECK_EQ(prev_end.crest_fill_frac, kBootMarkTopFrac);
    CHECK_EQ(prev_end.mark_offset_y, -60.0f);
    CHECK_EQ(prev_end.wordmark_alpha, 1.0f);
    CHECK_EQ(prev_end.preview_pill_alpha, 1.0f);
    CHECK_EQ(prev_end.fade_out, 0.0f);

    const BootIntroFrame rel_end = evaluate_boot_intro(2.50, false, true);
    CHECK_EQ(rel_end.preview_pill_alpha, 0.0f);

    // Fade-out window and completion / Minimal tier instant completion.
    const BootIntroFrame fading = evaluate_boot_intro(3.28, false, true);
    CHECK(fading.fade_out > 0.0f && fading.fade_out < 1.0f);
    CHECK(evaluate_boot_intro(3.40, false, true).finished);
    CHECK(evaluate_boot_intro(0.0, true, false).finished);

    // Final C procedural startup chime: exact frame count, peak -4.5..-2.5 dBFS, non-silent
    // groove & sparkle windows, balanced stereo energy, and click-free start/end edges.
    const std::vector<int16_t> pcm = xs::application::synthesize_boot_chime_pcm();
    CHECK_EQ(pcm.size(), xs::application::kBootChimeFrames * xs::application::kBootChimeChannels);

    int peak = 0;
    double l_sq = 0.0;
    double r_sq = 0.0;
    double groove_sq = 0.0;
    double sparkle_sq = 0.0;
    int prev_l = 0;
    int prev_r = 0;
    int max_step = 0;
    for (size_t i = 0; i < xs::application::kBootChimeFrames; ++i) {
        const int l = pcm[i * 2];
        const int r = pcm[i * 2 + 1];
        peak = std::max(peak, std::max(std::abs(l), std::abs(r)));
        l_sq += static_cast<double>(l) * l;
        r_sq += static_cast<double>(r) * r;
        if (i > 0) {
            max_step = std::max(max_step, std::max(std::abs(l - prev_l), std::abs(r - prev_r)));
        }
        prev_l = l;
        prev_r = r;
        if (i < 48) {  // first 1 ms
            CHECK(std::abs(l) < 64 && std::abs(r) < 64);
        }
        if (i >= xs::application::kBootChimeFrames - 960) {  // last 20 ms
            CHECK(std::abs(l) < 64 && std::abs(r) < 64);
        }
        const double t = static_cast<double>(i) / static_cast<double>(xs::application::kBootChimeSampleRate);
        if (t >= 0.04 && t < 1.80) groove_sq += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
        if (t >= 1.80 && t < 2.80) sparkle_sq += 0.5 * (static_cast<double>(l) * l + static_cast<double>(r) * r);
    }
    const double peak_dbfs = 20.0 * std::log10(static_cast<double>(peak) / 32767.0);
    CHECK(peak_dbfs >= -4.5 && peak_dbfs <= -2.5);
    CHECK(peak < 32767);
    const double rms_l = std::sqrt(l_sq / static_cast<double>(xs::application::kBootChimeFrames));
    const double rms_r = std::sqrt(r_sq / static_cast<double>(xs::application::kBootChimeFrames));
    CHECK(rms_l > 1500.0 && rms_r > 1500.0);
    const double stereo_ratio = std::min(rms_l, rms_r) / std::max(rms_l, rms_r);
    CHECK(stereo_ratio > 0.75);
    CHECK(max_step < 4000);
    CHECK(std::sqrt(groove_sq / (1.76 * 48000.0)) > 800.0);
    CHECK(std::sqrt(sparkle_sq / (1.00 * 48000.0)) > 200.0);

    // Cooperative cancellation aborts synthesis cleanly with empty PCM.
    int cancel_checks = 0;
    const std::vector<int16_t> cancelled = xs::application::synthesize_boot_chime_pcm([&] {
        return ++cancel_checks >= 2;
    });
    CHECK(cancelled.empty());

    // Direct mid-loop cancellation checks for render_cloud_pad and render_sparkle.
    {
        std::vector<float> pad_l(xs::application::kBootChimeFrames, 0.0f);
        std::vector<float> pad_r(xs::application::kBootChimeFrames, 0.0f);
        int pad_checks = 0;
        xs::application::boot_chime_detail::render_cloud_pad(
            pad_l, pad_r, 0.0, 1.80, 0.08, 0.76, 0.11, [&] { return ++pad_checks >= 5; });
        CHECK_EQ(pad_checks, 5);
        // Samples beyond 4 * 1024 must remain untouched when cancelled on check #5.
        CHECK_EQ(pad_l[5000], 0.0f);
        CHECK_EQ(pad_r[5000], 0.0f);

        std::vector<float> sp_l(xs::application::kBootChimeFrames, 0.0f);
        std::vector<float> sp_r(xs::application::kBootChimeFrames, 0.0f);
        int sp_checks = 0;
        xs::application::boot_chime_detail::render_sparkle(
            sp_l, sp_r, 0.0, 1.45, 82.0, 0.16, -0.28, 0.70, [&] { return ++sp_checks >= 4; });
        CHECK_EQ(sp_checks, 4);
        CHECK_EQ(sp_l[4096], 0.0f);
        CHECK_EQ(sp_r[4096], 0.0f);
    }

    // Drain grace clamping for zero, small, typical, huge and invalid SDL buffer specs.
    CHECK_EQ(xs::application::compute_boot_chime_drain_grace_ms(0, 48000, 2, 2),
             xs::application::kBootChimeDefaultDrainGraceMs);
    CHECK_EQ(xs::application::compute_boot_chime_drain_grace_ms(4096, 48000, 2, 2),
             xs::application::kBootChimeMinDrainGraceMs);
    CHECK_EQ(xs::application::compute_boot_chime_drain_grace_ms(32768, 48000, 2, 2), 321u);
    CHECK_EQ(xs::application::compute_boot_chime_drain_grace_ms(192000, 48000, 2, 2),
             xs::application::kBootChimeMaxDrainGraceMs);
    CHECK_EQ(xs::application::compute_boot_chime_drain_grace_ms(4096, 0, 2, 2),
             xs::application::kBootChimeDefaultDrainGraceMs);
    CHECK_EQ(xs::application::compute_boot_chime_drain_grace_ms(4096, 48000, 0, 2),
             xs::application::kBootChimeDefaultDrainGraceMs);
    CHECK_EQ(xs::application::compute_boot_chime_drain_grace_ms(4096, 48000, 2, 0),
             xs::application::kBootChimeDefaultDrainGraceMs);
}

static void test_time_format_and_badge_hash() {
    using namespace xs::application;
    constexpr int64_t kNow = 1735170000;

    CHECK(format_relative_played(0, kNow).kind == RelativePlayedKind::None);
    CHECK(format_relative_played(-5, kNow).kind == RelativePlayedKind::None);
    CHECK(format_relative_played(kNow + 10, kNow).kind == RelativePlayedKind::None);
    CHECK(format_relative_played(kNow, 0).kind == RelativePlayedKind::None);

    CHECK(format_relative_played(kNow - 30, kNow).kind == RelativePlayedKind::JustNow);
    auto m = format_relative_played(kNow - 180, kNow);
    CHECK(m.kind == RelativePlayedKind::MinutesAgo);
    CHECK_EQ(m.value, 3);
    auto h = format_relative_played(kNow - 7200, kNow);
    CHECK(h.kind == RelativePlayedKind::HoursAgo);
    CHECK_EQ(h.value, 2);
    auto d = format_relative_played(kNow - 3 * kSecondsPerDay, kNow);
    CHECK(d.kind == RelativePlayedKind::DaysAgo);
    CHECK_EQ(d.value, 3);
    auto w = format_relative_played(kNow - 15 * kSecondsPerDay, kNow);
    CHECK(w.kind == RelativePlayedKind::WeeksAgo);
    CHECK_EQ(w.value, 2);
    auto sat = format_relative_played(1, std::numeric_limits<int64_t>::max());
    CHECK(sat.kind == RelativePlayedKind::WeeksAgo);
    CHECK_EQ(sat.value, std::numeric_limits<int>::max());

    CHECK(classify_recency_bucket(0, kNow) == RecencyBucket::None);
    CHECK(classify_recency_bucket(kNow + 1, kNow) == RecencyBucket::None);
    CHECK(classify_recency_bucket(kNow - 3600, kNow) == RecencyBucket::Today);
    CHECK(classify_recency_bucket(kNow - 30 * 3600, kNow) == RecencyBucket::Yesterday);
    CHECK(classify_recency_bucket(kNow - 2 * kSecondsPerDay, kNow) == RecencyBucket::PastWeek);
    CHECK(classify_recency_bucket(kNow - 14 * kSecondsPerDay, kNow) == RecencyBucket::PastMonth);
    CHECK(classify_recency_bucket(kNow - 45 * kSecondsPerDay, kNow) == RecencyBucket::Older);

    CHECK_EQ(format_playtime_minutes(0), std::string(""));
    CHECK_EQ(format_playtime_minutes(-10), std::string(""));
    CHECK_EQ(format_playtime_minutes(45), std::string("45m"));
    CHECK_EQ(format_playtime_minutes(120), std::string("2h"));
    CHECK_EQ(format_playtime_minutes(750), std::string("12h 30m"));

    CHECK_EQ(format_remaining_seconds(0), std::string(""));
    CHECK_EQ(format_remaining_seconds(-5), std::string(""));
    CHECK_EQ(format_remaining_seconds(30), std::string("< 1m left"));
    CHECK_EQ(format_remaining_seconds(2640), std::string("44m left"));
    CHECK_EQ(format_remaining_seconds(3600), std::string("1h left"));
    CHECK_EQ(format_remaining_seconds(4500), std::string("1h 15m left"));

    // Mirrors screens::badge_hash_bits order: ea_play (32) and ubisoft_plus (64) must remain distinct.
    struct MinimalBadges {
        bool game_pass = false, free_to_play = false, owned = false, early_access = false,
             cloud_playable = false, ea_play = false, ubisoft_plus = false;
    };
    auto bits = [](const MinimalBadges &b) -> uint32_t {
        return (b.game_pass ? 1u : 0u) | (b.free_to_play ? 2u : 0u) | (b.owned ? 4u : 0u) |
               (b.early_access ? 8u : 0u) | (b.cloud_playable ? 16u : 0u) | (b.ea_play ? 32u : 0u) |
               (b.ubisoft_plus ? 64u : 0u);
    };
    MinimalBadges base{};
    base.cloud_playable = true;
    MinimalBadges ea = base;
    ea.ea_play = true;
    MinimalBadges ubi = base;
    ubi.ubisoft_plus = true;
    CHECK(bits(ea) != bits(base));
    CHECK(bits(ubi) != bits(base));
    CHECK(bits(ea) != bits(ubi));
}

static void test_mobile_viewport_chrome_touch_and_momentum() {
    using namespace xs::ui;
    using xs::ports::FormFactor;
    using xs::ports::PlatformCapabilities;

    // 1. Logical viewport: TV unchanged 1920x1080; ultrawide phones & automotive (1920x720 = 2.67:1)
    //    fill cleanly up to 3.0x aspect without letterboxing; extreme >3.0x clamps to 3.0x.
    const auto tv = compute_logical_viewport(FormFactor::Tv, 3840, 2160);
    CHECK_EQ(tv.width, 1920);
    CHECK_EQ(tv.height, 1080);
    CHECK(!tv.portrait);
    CHECK(!tv.compact);

    const auto auto_wide = compute_logical_viewport(FormFactor::Phone, 1920, 720);
    CHECK_EQ(auto_wide.width, 1920);
    CHECK_EQ(auto_wide.height, 720);
    CHECK(!auto_wide.portrait);
    CHECK(auto_wide.compact);

    const auto ultra_land = compute_logical_viewport(FormFactor::Phone, 3600, 1080);
    CHECK_EQ(ultra_land.width, 2160);  // 720 * 3.0
    CHECK_EQ(ultra_land.height, 720);
    CHECK_EQ(ultra_land.width & 1, 0);

    const auto ultra_port = compute_logical_viewport(FormFactor::Phone, 1080, 3600);
    CHECK_EQ(ultra_port.width, 720);
    CHECK_EQ(ultra_port.height, 2160);
    CHECK(ultra_port.portrait);

    // 2. Refined native mobile chrome metrics; TV chrome stays 100% identical.
    const auto cm_tv = compute_shell_chrome_metrics(LayoutMode::Tv, 1920, {});
    CHECK_EQ(cm_tv.margin_x, 80);
    CHECK_EQ(cm_tv.top_bar_y, 32);
    CHECK_EQ(cm_tv.top_btn_h, 65);
    CHECK_EQ(cm_tv.header_bottom, 129);
    CHECK_EQ(cm_tv.bottom_bar_h, 0);

    const auto cm_pp = compute_shell_chrome_metrics(LayoutMode::PhonePortrait, 720, {56, 0, 42, 0});
    CHECK_EQ(cm_pp.margin_x, 20);
    CHECK_EQ(cm_pp.top_bar_y, 66);
    CHECK_EQ(cm_pp.top_btn_h, 56);
    CHECK_EQ(cm_pp.header_bottom, 132);
    CHECK_EQ(cm_pp.bottom_bar_h, 72);

    const auto cm_pl = compute_shell_chrome_metrics(LayoutMode::PhoneLandscape, 1600, {0, 56, 28, 56});
    CHECK_EQ(cm_pl.margin_x, 24);
    CHECK_EQ(cm_pl.top_bar_y, 8);
    CHECK_EQ(cm_pl.top_btn_h, 52);
    CHECK_EQ(cm_pl.header_bottom, 68);
    CHECK_EQ(cm_pl.bottom_bar_h, 0);

    // 3. Touch-first interaction mode & focus ring gating.
    PlatformCapabilities tv_caps;
    tv_caps.form_factor = FormFactor::Tv;
    tv_caps.has_touchscreen = true;
    CHECK(!initial_touch_input_mode(tv_caps));
    CHECK(!resolve_touch_input_mode(FormFactor::Tv, true));
    CHECK(should_show_focus_ring(FormFactor::Tv, true, true));
    CHECK(!should_show_focus_ring(FormFactor::Tv, false, false));

    PlatformCapabilities phone_caps;
    phone_caps.form_factor = FormFactor::Phone;
    phone_caps.has_touchscreen = true;
    CHECK(initial_touch_input_mode(phone_caps));
    CHECK(resolve_touch_input_mode(FormFactor::Phone, true));
    CHECK(!should_show_focus_ring(FormFactor::Phone, true, true));   // hidden in touch mode
    CHECK(should_show_focus_ring(FormFactor::Phone, false, true));   // restored on gamepad/D-pad

    PlatformCapabilities non_touch_handheld;
    non_touch_handheld.form_factor = FormFactor::Tablet;
    non_touch_handheld.has_touchscreen = false;
    CHECK(!initial_touch_input_mode(non_touch_handheld));

    // Android system back (SDL_SCANCODE_AC_BACK / SDLK_AC_BACK) keeps touch_mode active;
    // directional/confirm keys restore 10-foot focus rings immediately.
    CHECK(!key_exits_touch_mode(270, 0x4000010E, 270, 0x4000010E));
    CHECK(!key_exits_touch_mode(270, 0, 270, 0x4000010E));
    CHECK(!key_exits_touch_mode(0, 0x4000010E, 270, 0x4000010E));
    CHECK(key_exits_touch_mode(82, 0x40000052, 270, 0x4000010E));
    CHECK(key_exits_touch_mode(40, 13, 270, 0x4000010E));

    // 4. ScrollMomentum physics: smooth exponential decay, max velocity clamp, stop at threshold,
    //    strict launch on explicit ScrollEnd (never auto-coasts while finger is held still),
    //    direction reversal, and immediate cancel on touch-down/background/bounds.
    ScrollMomentum mom;
    CHECK(!mom.active());
    CHECK(!mom.needs_tick());

    // Fast upward flick (negative dy = scroll down) only activates on explicit start_coast().
    mom.note_drag(-40.0f, 1.000);
    mom.note_drag(-48.0f, 1.016);  // ~-3000 px/s
    CHECK(!mom.needs_tick());
    CHECK(!mom.active());
    CHECK(mom.start_coast(1.020));
    CHECK(mom.active());
    CHECK(mom.needs_tick());
    CHECK(std::fabs(mom.velocity_px_s) <= ScrollMomentum::kMaxVelocity);

    int scroll_px = 100;
    const int max_scroll = 2000;
    float prev_abs_v = std::fabs(mom.velocity_px_s);
    int steps = 0;
    while (mom.active() && steps < 300) {
        const float dy = mom.step_dt(0.016);
        scroll_px = apply_touch_scroll_delta(scroll_px, dy, max_scroll, LayoutMode::PhonePortrait);
        if (mom.active()) {
            const float cur_abs_v = std::fabs(mom.velocity_px_s);
            CHECK(cur_abs_v < prev_abs_v);
            prev_abs_v = cur_abs_v;
        }
        ++steps;
    }
    CHECK(!mom.active());
    CHECK(!mom.needs_tick());
    CHECK(steps > 10 && steps < 200);
    CHECK(scroll_px > 400);

    // Slow careful drag does not launch coasting.
    mom.note_drag(-1.0f, 2.000);
    mom.note_drag(-1.0f, 2.050);  // -20 px/s < kMinLaunchVelocity
    CHECK(!mom.start_coast(2.060));
    CHECK(!mom.active());
    CHECK(!mom.needs_tick());

    // Holding a finger still after a fast drag must NEVER auto-coast mid-drag.
    mom.note_drag(-30.0f, 3.000);
    mom.note_drag(-32.0f, 3.016);
    CHECK_EQ(mom.step(3.050), 0.0f);
    CHECK_EQ(mom.step(3.100), 0.0f);
    CHECK(!mom.active());
    CHECK(!mom.needs_tick());
    // Lifting after a long pause (> kIdleResetSec) must not launch stale velocity.
    CHECK(!mom.start_coast(3.250));
    CHECK(!mom.active());

    // Lifting promptly (ScrollEnd) launches coasting, and cancel() stops immediately.
    mom.note_drag(-30.0f, 3.500);
    mom.note_drag(-32.0f, 3.516);
    CHECK(mom.start_coast(3.524));
    CHECK(mom.active());
    CHECK(mom.needs_tick());
    CHECK(mom.step(3.540) < 0.0f);
    mom.cancel();
    CHECK(!mom.active());
    CHECK(!mom.needs_tick());
    CHECK_EQ(mom.step_dt(0.016), 0.0f);

    // Boundary clamp stops cleanly when apply_touch_scroll_delta saturates.
    mom.note_drag(-60.0f, 4.000);
    mom.note_drag(-60.0f, 4.016);
    CHECK(mom.start_coast(4.020));
    int pos = 1990;
    const float bdy = mom.step_dt(0.016);
    const int next1 = apply_touch_scroll_delta(pos, bdy, max_scroll, LayoutMode::PhonePortrait);
    CHECK_EQ(next1, max_scroll);
    const float bdy2 = mom.step_dt(0.016);
    const int next2 = apply_touch_scroll_delta(next1, bdy2, max_scroll, LayoutMode::PhonePortrait);
    CHECK_EQ(next2, next1);  // boundary reached -> caller cancels
    mom.cancel();
    CHECK(!mom.active());
}

static void test_ui_scale_viewport_layouts_and_tile_badge_clamping() {
    using namespace xs::ui;
    using namespace xs::application;
    using xs::ports::FormFactor;

    // 1. Auto (0) and 100% return exact byte-for-byte parity across TV, Phone, Tablet.
    for (int pct : {0, 100}) {
        const auto tv_4k = compute_logical_viewport(FormFactor::Tv, 3840, 2160, pct);
        CHECK_EQ(tv_4k.width, 1920);
        CHECK_EQ(tv_4k.height, 1080);
        CHECK(!tv_4k.portrait);
        CHECK(!tv_4k.compact);

        const auto tv_720 = compute_logical_viewport(FormFactor::Tv, 1280, 720, pct);
        CHECK_EQ(tv_720.width, 1920);
        CHECK_EQ(tv_720.height, 1080);

        const auto gcloud = compute_logical_viewport(FormFactor::Tablet, 1920, 1080, pct);
        CHECK_EQ(gcloud.width, 1920);
        CHECK_EQ(gcloud.height, 1080);
        CHECK(!gcloud.portrait);
        CHECK(!gcloud.compact);

        const auto phone_port = compute_logical_viewport(FormFactor::Phone, 1080, 2400, pct);
        CHECK_EQ(phone_port.width, 720);
        CHECK_EQ(phone_port.height, 1600);
        CHECK(phone_port.portrait);
        CHECK(phone_port.compact);
    }

    // 2. Explicit 85% / 115% / 130% scaling on G Cloud (1920x1080 Tablet), PhonePortrait (1080x2400),
    //    and TV (1920x1080 & 3840x2160): always even dimensions, monotonic sizing, clamped to [85, 130].
    {
        const auto g85 = compute_logical_viewport(FormFactor::Tablet, 1920, 1080, 85);
        const auto g115 = compute_logical_viewport(FormFactor::Tablet, 1920, 1080, 115);
        const auto g130 = compute_logical_viewport(FormFactor::Tablet, 1920, 1080, 130);
        CHECK_EQ(g85.width, 2258);
        CHECK_EQ(g85.height, 1270);
        CHECK_EQ(g115.width, 1672);
        CHECK_EQ(g115.height, 940);
        CHECK_EQ(g130.width, 1476);
        CHECK_EQ(g130.height, 830);
        for (const auto &vp : {g85, g115, g130}) {
            CHECK_EQ(vp.width & 1, 0);
            CHECK_EQ(vp.height & 1, 0);
            CHECK(!vp.portrait);
            CHECK(!vp.compact);
        }
        // Out-of-range scale values clamp to [85, 130].
        const auto g_low = compute_logical_viewport(FormFactor::Tablet, 1920, 1080, 50);
        const auto g_high = compute_logical_viewport(FormFactor::Tablet, 1920, 1080, 200);
        CHECK_EQ(g_low.width, g85.width);
        CHECK_EQ(g_low.height, g85.height);
        CHECK_EQ(g_high.width, g130.width);
        CHECK_EQ(g_high.height, g130.height);

        // PhonePortrait 1080x2400 keeps portrait orientation, compact=true, even dimensions.
        const auto p85 = compute_logical_viewport(FormFactor::Phone, 1080, 2400, 85);
        const auto p115 = compute_logical_viewport(FormFactor::Phone, 1080, 2400, 115);
        const auto p130 = compute_logical_viewport(FormFactor::Phone, 1080, 2400, 130);
        CHECK(p85.portrait && p85.compact);
        CHECK(p115.portrait && p115.compact);
        CHECK(p130.portrait && p130.compact);
        CHECK(p85.width > 720 && p115.width < 720 && p130.width < p115.width);
        CHECK(p85.height > 1600 && p115.height < 1600 && p130.height < p115.height);
        for (const auto &vp : {p85, p115, p130}) {
            CHECK_EQ(vp.width & 1, 0);
            CHECK_EQ(vp.height & 1, 0);
        }

        // TV scales cleanly to 16:9 logical dimensions at 85%/115%/130%.
        for (int pct : {85, 115, 130}) {
            const auto tv_1080 = compute_logical_viewport(FormFactor::Tv, 1920, 1080, pct);
            const auto tv_4k = compute_logical_viewport(FormFactor::Tv, 3840, 2160, pct);
            CHECK_EQ(tv_1080.width, tv_4k.width);
            CHECK_EQ(tv_1080.height, tv_4k.height);
            CHECK_EQ(tv_1080.width & 1, 0);
            CHECK_EQ(tv_1080.height & 1, 0);
            CHECK(!tv_1080.portrait);
            CHECK(!tv_1080.compact);
        }
    }

    // 3. Safe insets rescaling preserves exact values at 100% and scales proportionally at 85%/115%/130%.
    {
        const SafeInsets base{60, 48, 36, 48};
        CHECK(rescale_safe_insets(base, 720, 1600, 720, 1600) == base);
        const SafeInsets scaled_130 = rescale_safe_insets(base, 720, 1600, 554, 1232);
        CHECK(scaled_130.top > 0 && scaled_130.top < base.top);
        CHECK(scaled_130.bottom > 0 && scaled_130.bottom < base.bottom);
        CHECK(scaled_130.left > 0 && scaled_130.left < base.left);
        CHECK(scaled_130.right == scaled_130.left);
    }

    // 4. TV / TabletLandscape Home & GameDetail vertical layouts stay 100% exact at 1080p
    //    and have zero bottom/header clipping across 85%, 100%, 115%, 130%.
    {
        // Exact 1080p parity.
        const auto h1080_top = compute_home_tv_vertical_layout(1080, 280, 407, false);
        CHECK_EQ(h1080_top.jump_heading_y, 432);
        CHECK_EQ(h1080_top.jump_cards_y, 496);
        CHECK_EQ(h1080_top.lower_tiles_y, 812);
        CHECK_EQ(h1080_top.scroll_y, 0);
        const auto h1080_low = compute_home_tv_vertical_layout(1080, 280, 407, true);
        CHECK_EQ(h1080_low.scroll_y, 200);

        const auto d1080 = compute_detail_tv_vertical_layout(1080);
        CHECK_EQ(d1080.title_bottom_y, 444);
        CHECK_EQ(d1080.publisher_y, 456);
        CHECK_EQ(d1080.meta_y, 508);
        CHECK_EQ(d1080.buttons_y, 574);
        CHECK_EQ(d1080.rating_card_y, 478);
        CHECK_EQ(d1080.lower_y, 734);
        CHECK_EQ(d1080.max_title_fs, 96);

        // Zero clipping across all 4 UI scale percentages on 1920x1080 TV & G Cloud.
        for (int pct : {85, 100, 115, 130}) {
            const auto vp = compute_logical_viewport(FormFactor::Tv, 1920, 1080, pct);
            const int cw = std::min(vp.width - 160, 1760);
            const int jump_w = (cw >= 1760) ? 280 : std::max(140, (cw - 5 * 16) / 6);
            const int lower_w = (cw >= 1760) ? 724 : std::max(320, (cw - 16) / 2);
            const int lower_h = (cw >= 1760) ? 407 : (lower_w * 9 / 16);

            const auto hv_top = compute_home_tv_vertical_layout(vp.height, jump_w, lower_h, false);
            CHECK(hv_top.jump_heading_y >= 129);  // clear of top header
            CHECK(hv_top.jump_cards_y + jump_w < hv_top.lower_tiles_y);
            const auto hv_low = compute_home_tv_vertical_layout(vp.height, jump_w, lower_h, true);
            const int focused_lower_bottom = (hv_low.lower_tiles_y - hv_low.scroll_y) + lower_h;
            CHECK(focused_lower_bottom <= vp.height);  // focused lower tile never clipped off bottom

            const auto dv = compute_detail_tv_vertical_layout(vp.height);
            CHECK(dv.title_bottom_y > 150);
            CHECK(dv.publisher_y > dv.title_bottom_y);
            CHECK(dv.buttons_y + dv.buttons_h < dv.lower_y);
            CHECK(dv.rating_card_y + dv.rating_card_h < dv.lower_y);
            // At least one full row of capability pills (lower_y + 56 + 48) fits inside viewport.
            CHECK(dv.lower_y + 56 + 48 <= vp.height - 24);
        }
    }

    // 5. Narrow-tile clamping keeps "Requires purchase" (even long localized text) clear of top-right star.
    for (int tile_w : {150, 206, 280}) {
        const auto fav = tile_favorite_badge_rect(100, 200, tile_w);
        const auto status_with_fav = tile_status_badge_rect(100, 200, tile_w, 260, 26, true);
        const auto status_no_fav = tile_status_badge_rect(100, 200, tile_w, 260, 26, false);
        CHECK(!status_with_fav.overlaps(fav));
        CHECK(status_with_fav.x + status_with_fav.w + 8 <= fav.x);
        CHECK(status_with_fav.w > 0);
        CHECK(status_no_fav.x + status_no_fav.w <= 100 + tile_w - 12);
    }

    // 6. P0: Hardware video fullscreen & PiP mapping onto 100% base video canvas across all scales.
    {
        struct DeviceCase {
            FormFactor ff;
            int out_w;
            int out_h;
            int expect_base_w;
            int expect_base_h;
        };
        const DeviceCase cases[] = {
            {FormFactor::Tv, 1920, 1080, 1920, 1080},
            {FormFactor::Tv, 3840, 2160, 1920, 1080},
            {FormFactor::Tablet, 1920, 1080, 1920, 1080},
            {FormFactor::Phone, 1080, 2400, 720, 1600},
            {FormFactor::Phone, 2400, 1080, 1600, 720},
        };
        for (const auto &dc : cases) {
            const auto fs = compute_video_fullscreen_rect(dc.ff, dc.out_w, dc.out_h);
            CHECK_EQ(fs.x, 0);
            CHECK_EQ(fs.y, 0);
            CHECK_EQ(fs.w, dc.expect_base_w);
            CHECK_EQ(fs.h, dc.expect_base_h);

            for (int pct : {85, 100, 115, 130}) {
                const auto vp = compute_logical_viewport(dc.ff, dc.out_w, dc.out_h, pct);
                const LayoutMode mode = compute_layout_mode(dc.ff, vp.width, vp.height);
                const auto dock = compute_pip_dock_geom(mode, vp.width, vp.height, {});
                const auto mapped = map_ui_rect_to_video_canvas(
                    dock.video_x, dock.video_y, dock.video_w, dock.video_h,
                    vp.width, vp.height, fs.w, fs.h);
                CHECK(mapped.x >= 0 && mapped.y >= 0);
                CHECK(mapped.w > 0 && mapped.h > 0);
                CHECK(mapped.x + mapped.w <= fs.w);
                CHECK(mapped.y + mapped.h <= fs.h);
                if (pct == 100) {
                    CHECK_EQ(mapped.x, dock.video_x);
                    CHECK_EQ(mapped.y, dock.video_y);
                    CHECK_EQ(mapped.w, dock.video_w);
                    CHECK_EQ(mapped.h, dock.video_h);
                } else {
                    // Relative screen fraction preserved within 2px rounding tolerance.
                    const double ui_cx = static_cast<double>(dock.video_x + dock.video_w / 2) / vp.width;
                    const double map_cx = static_cast<double>(mapped.x + mapped.w / 2) / fs.w;
                    CHECK(std::fabs(ui_cx - map_cx) < 0.01);
                }
            }
        }
        // TV skips redundant fullscreen resync on spurious SDL resize, but resyncs when UI scale changes.
        CHECK(resolve_viewport_video_resync(FormFactor::Tv, true, false, false, false, false) ==
              ViewportVideoResyncMode::None);
        CHECK(resolve_viewport_video_resync(FormFactor::Tv, true, false, false, false, true) ==
              ViewportVideoResyncMode::Fullscreen);
        CHECK(resolve_viewport_video_resync(FormFactor::Tv, true, true, true, false, true) ==
              ViewportVideoResyncMode::PipRect);
    }

    // 7. P1-1: GameDetail 2-line hero title steps down cleanly across 85%/100%/115%/130% and text_scale 0..2.
    {
        const double text_mults[] = {1.0, 1.14, 1.28};
        for (int pct : {85, 100, 115, 130}) {
            const auto vp = compute_logical_viewport(FormFactor::Tv, 1920, 1080, pct);
            const auto dv = compute_detail_tv_vertical_layout(vp.height);
            const int min_y = vp.height < 1080 ? 140 : 150;
            for (double tm : text_mults) {
                const auto fit = compute_detail_tv_title_fit(
                    vp.height, dv, [&](int cand_fs, int &out_lines, int &out_lh) {
                        out_lines = 2;  // worst-case 2-line hero title
                        out_lh = static_cast<int>(std::ceil(static_cast<double>(cand_fs) * 1.20 * tm));
                    });
                CHECK(fit.title_y >= min_y);
                CHECK(fit.title_y + fit.block_h <= dv.title_bottom_y);
                CHECK(fit.title_y + fit.block_h < dv.publisher_y);
            }
        }
    }

    // 8. P1-2: TV Search OSK + preview poster row fit cleanly inside H at 100% and 130% (H=830).
    {
        const auto osk1080 = compute_tv_search_osk_layout(1080);
        CHECK(!osk1080.compact_h);
        CHECK_EQ(osk1080.osk_y, 214);
        CHECK_EQ(osk1080.section_y, 560);
        CHECK_EQ(osk1080.header_h, 56);

        const auto vp130 = compute_logical_viewport(FormFactor::Tv, 1920, 1080, 130);
        const auto osk130 = compute_tv_search_osk_layout(vp130.height);
        CHECK(osk130.compact_h);
        CHECK(osk130.osk_y + osk130.osk_h < osk130.section_y);
        const int poster_w = (std::min(vp130.width - 160, 1760) - 5 * 16) / 6;
        const int avail_preview_h = std::max(140, vp130.height - 20 - (osk130.section_y + osk130.header_h));
        const int poster_h = std::min(poster_w * 3 / 2, avail_preview_h);
        const int preview_bot = tv_search_viewport_bottom(
            vp130.height, 0, 48, true, osk130.section_y, osk130.header_h, poster_h);
        CHECK(preview_bot <= vp130.height);
        CHECK(poster_h >= 200);
    }

    // 9. P1-4: stream_menu, Guide, and Profile overlays never overlap docks or hide focused rows
    //    at TV 130% (1476x830) and PhoneLandscape 130% (1232x554, with & without safe insets).
    {
        const int panel_heights[] = {1048, 798, 522, 474};
        for (int ph : panel_heights) {
            const int py = 16;
            // stream_menu: Cloud (7 rows) and Remote Play (8 rows).
            for (int row_count : {7, 8}) {
                for (int foc = 0; foc < row_count; ++foc) {
                    const auto sm = compute_stream_menu_rows_layout(py, ph, row_count, foc);
                    if (ph == 798) {
                        CHECK(sm.compact_h);
                        CHECK(!sm.scrollable);
                    }
                    const int row_top = sm.rows_y0 + foc * (sm.row_h + sm.row_gap) - sm.scroll_y;
                    const int row_bot = row_top + sm.row_h;
                    CHECK(row_top >= sm.rows_y0);
                    CHECK(row_bot <= sm.footer_top);
                }
            }
            // Guide overlay: with & without Last Played, every slot reachable & visible.
            for (bool has_lp : {false, true}) {
                const int total_slots = (has_lp ? 2 : 1) + 5;
                for (int slot = 0; slot < total_slots; ++slot) {
                    const auto gl = compute_guide_rows_layout(py, ph, has_lp, slot);
                    int y = gl.list_top_y - gl.scroll_y;
                    int slot_h = gl.profile_h;
                    for (int s = 0; s < slot; ++s) {
                        const int h = (s == 0) ? gl.profile_h
                                               : ((has_lp && s == 1) ? gl.last_played_h : gl.nav_h);
                        y += h + gl.row_gap;
                    }
                    slot_h = (slot == 0) ? gl.profile_h
                                         : ((has_lp && slot == 1) ? gl.last_played_h : gl.nav_h);
                    CHECK(y >= gl.list_top_y);
                    CHECK(y + slot_h <= gl.bottom_div_y);
                }
            }
            // Profile overlay: 0 and 3 switch accounts + Add account + 5 actions.
            for (int vis_accts : {0, 3}) {
                const bool can_add = true;
                const int total_rows = vis_accts + (can_add ? 1 : 0) + 5;
                for (int vidx = 0; vidx < total_rows; ++vidx) {
                    const auto pl = compute_profile_rows_layout(py, ph, vis_accts, can_add, vidx);
                    int cur_y = pl.list_top - pl.scroll_y;
                    int idx = 0;
                    int target_y = -1;
                    if (vis_accts > 0) {
                        cur_y += pl.switch_header_h;
                        for (int i = 0; i < vis_accts; ++i, ++idx) {
                            if (idx == vidx) target_y = cur_y;
                            cur_y += pl.row_h + pl.row_gap;
                        }
                    }
                    if (can_add) {
                        if (idx == vidx) target_y = cur_y;
                        cur_y += pl.row_h + pl.row_gap;
                        ++idx;
                    }
                    if (vis_accts > 0 || can_add) cur_y += pl.divider_step;
                    for (int i = 0; i < 5; ++i, ++idx) {
                        if (idx == vidx) target_y = cur_y;
                        cur_y += pl.row_h + (i + 1 < 5 ? pl.row_gap : 0);
                    }
                    CHECK(target_y >= pl.list_top);
                    CHECK(target_y + pl.row_h <= pl.list_bottom);
                }
            }
        }
    }

    // 10. P2-1 & P2-2: PhoneLandscape 130% Home lower shelf stays visible with safe insets;
    //     TV Home horizontal metrics scale cleanly at 85%/100%/115%/130%.
    {
        const auto pl130 = compute_logical_viewport(FormFactor::Phone, 2400, 1080, 130);
        CHECK_EQ(pl130.width, 1232);
        CHECK_EQ(pl130.height, 554);
        const SafeInsets notched{24, 48, 24, 48};
        const auto cm = compute_shell_chrome_metrics(LayoutMode::PhoneLandscape, pl130.width, notched);
        const int heading_lh = 29;
        const int cards_y = cm.header_bottom + 10 + heading_lh + 10;
        const int bottom_lim = pl130.height - notched.bottom - 14;
        const auto phh = compute_phone_landscape_home_heights(pl130.height, cards_y, bottom_lim, heading_lh);
        CHECK(phh.lower_visible);
        CHECK(phh.jump_card_h >= 100);
        CHECK(phh.lower_card_h >= 80);
        const int lower_bot =
            cards_y + phh.jump_card_h + phh.lower_gap + heading_lh + phh.lower_heading_gap + phh.lower_card_h;
        CHECK(lower_bot <= bottom_lim);

        const auto hm100 = compute_home_tv_horizontal_metrics(1920, {});
        CHECK_EQ(hm100.margin_x, 80);
        CHECK_EQ(hm100.lower_w, 724);
        const auto hm85 = compute_home_tv_horizontal_metrics(2258, {});
        CHECK(hm85.margin_x > 80);
        CHECK_EQ(hm85.lower_w, 724);
        const auto hm130 = compute_home_tv_horizontal_metrics(1476, {});
        CHECK_EQ(hm130.margin_x, 80);
        CHECK_EQ(hm130.lower_w, 650);
    }
}

int main() {
    test_bounded_lru();
    test_rounded_mask_cache_rules();
    test_layer_cache_state();
    test_wrap_cache();
    test_art_visibility();
    test_motion_engine();
    test_detail_and_launch_guards();
    test_boot_intro_and_chime();
    test_time_format_and_badge_hash();
    test_mobile_viewport_chrome_touch_and_momentum();
    test_ui_scale_viewport_layouts_and_tile_badge_clamping();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
