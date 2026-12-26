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

#include "adapters/ui/sdl/art_visibility.hpp"
#include "adapters/ui/sdl/boot_intro.hpp"
#include "adapters/ui/sdl/bounded_lru.hpp"
#include "adapters/ui/sdl/detail_layout.hpp"
#include "adapters/ui/sdl/launch_guards.hpp"
#include "adapters/ui/sdl/layer_cache_state.hpp"
#include "adapters/ui/sdl/motion.hpp"
#include "adapters/ui/sdl/rounded_rect_mask.hpp"
#include "adapters/ui/sdl/wrap_cache.hpp"
#include "core/application/boot_chime.hpp"
#include "core/application/frame_policy.hpp"
#include "core/application/time_format.hpp"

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
        CHECK_EQ(r3_scroll.end, 2);

        const auto r_mid = home_visible_featured_range(-4, 4, 2, 6, 1920, 80, 724, 16);
        CHECK_EQ(r_mid.start, 0);
        CHECK_EQ(r_mid.end, 4);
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

    // GameDetail focus policy and hit geometry.
    CHECK_EQ(detail_layout::initial_focus(true), detail_focus::kPlay);
    CHECK_EQ(detail_layout::initial_focus(false), detail_focus::kBack);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kPlay, -1), detail_focus::kPlay);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kPlay, 1), detail_focus::kBack);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kBack, 1), detail_focus::kBack);
    CHECK_EQ(detail_layout::move_focus(detail_focus::kBack, -1), detail_focus::kPlay);
    const auto btns = detail_layout::compute_buttons(74, 520, 240, 180, 72, 20);
    CHECK(!btns.play.overlaps(btns.back));
    CHECK(btns.play.contains(100, 550));
    CHECK(!btns.play.contains(btns.back.x + 10, 550));
    CHECK(btns.back.contains(btns.back.x + 10, 550));
    CHECK(btns.back.x + btns.back.w <= 1920);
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
    // groove & sparkle windows, and click-free start/end edges.
    const std::vector<int16_t> pcm = xs::application::synthesize_boot_chime_pcm();
    CHECK_EQ(pcm.size(), xs::application::kBootChimeFrames * xs::application::kBootChimeChannels);

    int peak = 0;
    double groove_sq = 0.0;
    double sparkle_sq = 0.0;
    for (size_t i = 0; i < xs::application::kBootChimeFrames; ++i) {
        const int l = pcm[i * 2];
        const int r = pcm[i * 2 + 1];
        peak = std::max(peak, std::max(std::abs(l), std::abs(r)));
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
    CHECK(std::sqrt(groove_sq / (1.76 * 48000.0)) > 800.0);
    CHECK(std::sqrt(sparkle_sq / (1.00 * 48000.0)) > 200.0);

    // Cooperative cancellation aborts synthesis cleanly with empty PCM.
    int cancel_checks = 0;
    const std::vector<int16_t> cancelled = xs::application::synthesize_boot_chime_pcm([&] {
        return ++cancel_checks >= 2;
    });
    CHECK(cancelled.empty());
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
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
