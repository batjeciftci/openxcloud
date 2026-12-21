// Deterministic host tests for the pure rounded-rectangle coverage mask used by the SDL UI.
#include <cstdint>
#include <cstdio>
#include <vector>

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

static uint8_t alpha_at(const std::vector<uint32_t> &mask, int w, int x, int y) {
    return static_cast<uint8_t>(mask[static_cast<size_t>(y) * w + x] >> 24);
}

static void test_rounded_rect_mask() {
    const int w = 80, h = 40, r = 8;
    std::vector<uint32_t> mask(static_cast<size_t>(w) * h);
    xs::ui::fill_rounded_rect_mask(mask.data(), w, h, r);

    // Only the corner regions are affected; straight edges and the interior stay opaque white.
    CHECK_EQ(mask[static_cast<size_t>(h / 2) * w + w / 2], uint32_t(0xFFFFFFFFu));
    CHECK_EQ(alpha_at(mask, w, 0, h / 2), uint8_t(255));
    CHECK_EQ(alpha_at(mask, w, w / 2, 0), uint8_t(255));
    CHECK_EQ(alpha_at(mask, w, w - 1, h / 2), uint8_t(255));
    CHECK_EQ(alpha_at(mask, w, 0, 0), uint8_t(0));
    CHECK_EQ(alpha_at(mask, w, w - 1, 0), uint8_t(0));
    CHECK_EQ(alpha_at(mask, w, 0, h - 1), uint8_t(0));
    CHECK_EQ(alpha_at(mask, w, w - 1, h - 1), uint8_t(0));

    // All four corners are symmetric and include anti-aliased partial coverage.
    bool partial = false;
    for (int y = 0; y < r; y++) {
        for (int x = 0; x < r; x++) {
            const uint8_t tl = alpha_at(mask, w, x, y);
            CHECK_EQ(tl, alpha_at(mask, w, w - 1 - x, y));
            CHECK_EQ(tl, alpha_at(mask, w, x, h - 1 - y));
            CHECK_EQ(tl, alpha_at(mask, w, w - 1 - x, h - 1 - y));
            if (tl > 0 && tl < 255) partial = true;
        }
    }
    CHECK(partial);

    // Pills clamp the radius to half the short side instead of overflowing.
    std::vector<uint32_t> pill(60 * 20);
    xs::ui::fill_rounded_rect_mask(pill.data(), 60, 20, 999);
    CHECK_EQ(alpha_at(pill, 60, 0, 0), uint8_t(0));
    CHECK_EQ(alpha_at(pill, 60, 59, 19), uint8_t(0));
    CHECK_EQ(alpha_at(pill, 60, 30, 10), uint8_t(255));
    CHECK(alpha_at(pill, 60, 0, 10) >= 250);

    // Zero/negative radius is a plain opaque rectangle; null input is ignored.
    std::vector<uint32_t> square(5 * 3);
    xs::ui::fill_rounded_rect_mask(square.data(), 5, 3, 0);
    for (uint32_t px : square) CHECK_EQ(px, uint32_t(0xFFFFFFFFu));
    xs::ui::fill_rounded_rect_mask(nullptr, 5, 3, 2);
}

// 9-slice rendering must produce exactly the same coverage as the full-size mask: four mirrored
// corner boxes plus opaque edges and interior.
static void test_corner_slice_matches_full_mask() {
    const int widths[] = {1, 2, 3, 7, 20, 21, 60, 80, 193};
    const int heights[] = {1, 2, 3, 5, 20, 21, 40, 81, 127};
    const int radii[] = {0, 1, 2, 3, 5, 8, 12, 17, 999};
    for (int w : widths) {
        for (int h : heights) {
            for (int r : radii) {
                std::vector<uint32_t> full(static_cast<size_t>(w) * h);
                xs::ui::fill_rounded_rect_mask(full.data(), w, h, r);
                const double er = xs::ui::rounded_effective_radius(w, h, r);
                const int extent = xs::ui::rounded_corner_extent(w, h, r);
                std::vector<uint32_t> corner(static_cast<size_t>(extent) * extent);
                xs::ui::fill_rounded_corner_mask(corner.data(), extent, er);
                std::vector<uint32_t> rebuilt(static_cast<size_t>(w) * h, 0xFFFFFFFFu);
                for (int y = 0; y < extent; y++) {
                    for (int x = 0; x < extent; x++) {
                        const uint32_t px = corner[static_cast<size_t>(y) * extent + x];
                        rebuilt[static_cast<size_t>(y) * w + x] = px;
                        rebuilt[static_cast<size_t>(y) * w + (w - 1 - x)] = px;
                        rebuilt[static_cast<size_t>(h - 1 - y) * w + x] = px;
                        rebuilt[static_cast<size_t>(h - 1 - y) * w + (w - 1 - x)] = px;
                    }
                }
                CHECK(rebuilt == full);
            }
        }
    }
    // Non-integer effective radius from a pill clamp on odd heights.
    CHECK_EQ(xs::ui::rounded_effective_radius(60, 21, 999), 10.5);
    CHECK_EQ(xs::ui::rounded_corner_extent(60, 21, 999), 10);
    CHECK_EQ(xs::ui::rounded_corner_extent(60, 20, 999), 10);
    CHECK_EQ(xs::ui::rounded_corner_extent(4, 4, 0), 0);
}

int main() {
    test_rounded_rect_mask();
    test_corner_slice_matches_full_mask();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
