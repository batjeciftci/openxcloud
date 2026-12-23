// Deterministic host tests for UI cache bounds, rounded mask keying/equivalence and artwork
// visibility gating.
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <set>
#include <string>
#include <vector>

#include "adapters/ui/sdl/art_visibility.hpp"
#include "adapters/ui/sdl/bounded_lru.hpp"
#include "adapters/ui/sdl/layer_cache_state.hpp"
#include "adapters/ui/sdl/rounded_rect_mask.hpp"
#include "adapters/ui/sdl/wrap_cache.hpp"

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
    using namespace xs::webos::art;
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
}

int main() {
    test_bounded_lru();
    test_rounded_mask_cache_rules();
    test_layer_cache_state();
    test_wrap_cache();
    test_art_visibility();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
