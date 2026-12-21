// Deterministic host tests for UI cache bounds, rounded mask keying/equivalence and artwork
// visibility gating.
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "adapters/ui/sdl/art_visibility.hpp"
#include "adapters/ui/sdl/bounded_lru.hpp"
#include "adapters/ui/sdl/rounded_rect_mask.hpp"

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
    CHECK(decoded_upload_wanted("P1|t", false, visible));
    CHECK(!decoded_upload_wanted("P1|t", true, visible));
    CHECK(!decoded_upload_wanted("P9|t", false, visible));
    CHECK(!decoded_upload_wanted("P1|t", false, {}));

    CHECK(should_refilter_library(true, true));
    CHECK(!should_refilter_library(false, true));
    CHECK(!should_refilter_library(true, false));
}

int main() {
    test_bounded_lru();
    test_rounded_mask_cache_rules();
    test_art_visibility();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
