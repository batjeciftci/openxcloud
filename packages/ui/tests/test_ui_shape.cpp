// Deterministic host tests for the pure rounded-rectangle coverage mask and fault-tolerant font loader.
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

#include "font_loader.hpp"
#include "rounded_rect_mask.hpp"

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

static void put_be16(std::string &buf, size_t off, uint16_t v) {
    buf[off] = static_cast<char>((v >> 8) & 0xFF);
    buf[off + 1] = static_cast<char>(v & 0xFF);
}

static void put_be32(std::string &buf, size_t off, uint32_t v) {
    buf[off] = static_cast<char>((v >> 24) & 0xFF);
    buf[off + 1] = static_cast<char>((v >> 16) & 0xFF);
    buf[off + 2] = static_cast<char>((v >> 8) & 0xFF);
    buf[off + 3] = static_cast<char>(v & 0xFF);
}

// Builds a minimal valid TrueType font binary accepted by stbtt_InitFont() so tests stay
// self-contained even in environments without system fonts.
static std::string make_minimal_ttf() {
    const char *tags[6] = {"cmap", "glyf", "head", "hhea", "hmtx", "loca"};
    constexpr size_t kNumTables = 6;
    constexpr size_t kHeaderSize = 12 + kNumTables * 16;  // 108 bytes
    constexpr size_t kCmapOff = kHeaderSize;              // 108, len 28
    constexpr size_t kHeadOff = kCmapOff + 28;            // 136, len 56
    constexpr size_t kHheaOff = kHeadOff + 56;            // 192, len 36
    constexpr size_t kHmtxOff = kHheaOff + 36;            // 228, len 8
    constexpr size_t kLocaOff = kHmtxOff + 8;             // 236, len 8
    constexpr size_t kGlyfOff = kLocaOff + 8;             // 244, len 16
    constexpr size_t kTotalSize = kGlyfOff + 16;          // 260 bytes

    std::string buf(kTotalSize, '\0');
    put_be32(buf, 0, 0x00010000u);  // sfnt version 1.0
    put_be16(buf, 4, kNumTables);

    const size_t offsets[kNumTables] = {kCmapOff, kGlyfOff, kHeadOff, kHheaOff, kHmtxOff, kLocaOff};
    const size_t lengths[kNumTables] = {28, 16, 56, 36, 8, 8};
    for (size_t i = 0; i < kNumTables; ++i) {
        const size_t rec = 12 + i * 16;
        std::memcpy(&buf[rec], tags[i], 4);
        put_be32(buf, rec + 8, static_cast<uint32_t>(offsets[i]));
        put_be32(buf, rec + 12, static_cast<uint32_t>(lengths[i]));
    }

    // Minimal cmap with 1 Unicode BMP encoding record pointing to a format 0 subtable at +12.
    put_be16(buf, kCmapOff + 0, 0);   // version
    put_be16(buf, kCmapOff + 2, 1);   // numTables
    put_be16(buf, kCmapOff + 4, 3);   // platformID = Microsoft
    put_be16(buf, kCmapOff + 6, 1);   // encodingID = Unicode BMP
    put_be32(buf, kCmapOff + 8, 12);  // offset from cmap start
    put_be16(buf, kCmapOff + 12, 0);  // format 0
    put_be16(buf, kCmapOff + 14, 16); // length

    // head: unitsPerEm = 1000 (offset 18), indexToLocFormat = 0 (offset 50).
    put_be16(buf, kHeadOff + 18, 1000);
    put_be16(buf, kHeadOff + 50, 0);

    // hhea: ascent = 800, descent = -200, numberOfHMetrics = 1.
    put_be16(buf, kHheaOff + 4, 800);
    put_be16(buf, kHheaOff + 6, static_cast<uint16_t>(-200));
    put_be16(buf, kHheaOff + 34, 1);

    // hmtx: advanceWidth = 500.
    put_be16(buf, kHmtxOff + 0, 500);
    return buf;
}

static bool write_bytes(const std::string &path, const std::string &bytes) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return f.good();
}

static std::string read_first_system_dejavu() {
    const char *candidates[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
    };
    for (const char *path : candidates) {
        std::ifstream f(path, std::ios::binary);
        if (f) {
            std::string bytes((std::istreambuf_iterator<char>(f)), {});
            if (bytes.size() >= 1024) return bytes;
        }
    }
    return {};
}

static void test_font_fallback_loader() {
    const std::string base = "/tmp/xc-font-test-" + std::to_string(getpid());
    const std::string bundled = base + "/bundled";
    const std::string sysdir = base + "/system";
    ::mkdir(base.c_str(), 0700);
    ::mkdir(bundled.c_str(), 0700);
    ::mkdir(sysdir.c_str(), 0700);

    std::string valid_ttf = read_first_system_dejavu();
    if (valid_ttf.empty()) valid_ttf = make_minimal_ttf();
    CHECK(write_bytes(bundled + "/DejaVuSans.ttf", valid_ttf));

    // Corrupt / truncated optional fonts in the secondary (system) directory.
    CHECK(write_bytes(sysdir + "/NotoSans-Light.ttf", ""));                     // 0 bytes
    CHECK(write_bytes(sysdir + "/DroidSans-Bold.ttf", "bad"));                  // < 12 bytes
    CHECK(write_bytes(sysdir + "/NotoSans-Bold.ttf", std::string("ttcf\0\1\0\0\0\0\0\1", 12)));  // truncated TTC
    std::string huge_tables(24, '\0');
    put_be32(huge_tables, 0, 0x00010000u);
    put_be16(huge_tables, 4, 200);  // claims 200 tables in 24 bytes (would OOB without guard)
    CHECK(write_bytes(sysdir + "/NotoSans-Medium.ttf", huge_tables));
    CHECK(write_bytes(sysdir + "/LiberationSans-Bold.ttf", std::string(64, 'X')));  // random garbage

    // Direct validation rejects every malformed file cleanly without throwing or OOB reads.
    stbtt_fontinfo info{};
    std::string data;
    std::string err;
    CHECK(!xs::ui::load_truetype_file(sysdir + "/NotoSans-Light.ttf", data, info, &err));
    CHECK(!xs::ui::load_truetype_file(sysdir + "/DroidSans-Bold.ttf", data, info, &err));
    CHECK(!xs::ui::load_truetype_file(sysdir + "/NotoSans-Bold.ttf", data, info, &err));
    CHECK(!xs::ui::load_truetype_file(sysdir + "/NotoSans-Medium.ttf", data, info, &err));
    CHECK(!xs::ui::load_truetype_file(sysdir + "/LiberationSans-Bold.ttf", data, info, &err));

    // Also verify minimal synthetic TTF is always accepted regardless of host system fonts.
    const std::string synth = make_minimal_ttf();
    CHECK(xs::ui::init_truetype_bytes(synth, info));

    const std::vector<std::string> dirs = {bundled, sysdir};

    // Regular resolves to valid bundled DejaVuSans.ttf.
    std::string regular_path;
    std::vector<std::string> skipped;
    CHECK(xs::ui::load_first_usable_font(
        dirs, {"LG_Display-Regular.ttf", "NotoSans-Regular.ttf", "DejaVuSans.ttf"},
        regular_path, data, info,
        [&](const std::string &p, const std::string &) { skipped.push_back(p); }));
    CHECK_EQ(regular_path, bundled + "/DejaVuSans.ttf");
    CHECK(skipped.empty());

    // Optional light and bold skip all corrupt system fonts safely and return false instead of throwing.
    std::string opt_path;
    CHECK(!xs::ui::load_first_usable_font(
        dirs, {"LG_Display-Light.ttf", "NotoSans-Light.ttf"},
        opt_path, data, info,
        [&](const std::string &p, const std::string &) { skipped.push_back(p); }));
    CHECK_EQ(skipped.size(), size_t{1});

    skipped.clear();
    CHECK(!xs::ui::load_first_usable_font(
        dirs, {"NotoSans-Bold.ttf", "NotoSans-Medium.ttf", "LiberationSans-Bold.ttf", "DroidSans-Bold.ttf"},
        opt_path, data, info,
        [&](const std::string &p, const std::string &) { skipped.push_back(p); }));
    CHECK_EQ(skipped.size(), size_t{4});

    // When a valid bold font follows corrupt candidates, the loader skips the bad ones and loads the good one.
    CHECK(write_bytes(sysdir + "/DejaVuSans-Bold.ttf", synth));
    skipped.clear();
    CHECK(xs::ui::load_first_usable_font(
        dirs, {"NotoSans-Bold.ttf", "DroidSans-Bold.ttf", "DejaVuSans-Bold.ttf"},
        opt_path, data, info,
        [&](const std::string &p, const std::string &) { skipped.push_back(p); }));
    CHECK_EQ(opt_path, sysdir + "/DejaVuSans-Bold.ttf");
    CHECK_EQ(skipped.size(), size_t{2});

    // Clean up temp files.
    ::unlink((bundled + "/DejaVuSans.ttf").c_str());
    ::unlink((sysdir + "/NotoSans-Light.ttf").c_str());
    ::unlink((sysdir + "/DroidSans-Bold.ttf").c_str());
    ::unlink((sysdir + "/NotoSans-Bold.ttf").c_str());
    ::unlink((sysdir + "/NotoSans-Medium.ttf").c_str());
    ::unlink((sysdir + "/LiberationSans-Bold.ttf").c_str());
    ::unlink((sysdir + "/DejaVuSans-Bold.ttf").c_str());
    ::rmdir(bundled.c_str());
    ::rmdir(sysdir.c_str());
    ::rmdir(base.c_str());
}

int main() {
    test_rounded_rect_mask();
    test_corner_slice_matches_full_mask();
    test_font_fallback_loader();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
