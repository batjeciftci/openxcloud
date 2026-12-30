// Pure anti-aliased rounded-rectangle coverage mask generation (no SDL).
// Only the four corner boxes can be partially transparent; edges and interior are opaque.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace xs::ui {

// Single-texture rounded mask cache bounds and key packing (hash inputs in output pixels).
constexpr size_t kRoundedMaskMaxSingleBytes = 512u * 1024u;

inline bool rounded_mask_cache_eligible(int pw, int ph) {
    if (pw <= 0 || ph <= 0) return false;
    return static_cast<size_t>(pw) * static_cast<size_t>(ph) * 4u <= kRoundedMaskMaxSingleBytes;
}

inline uint64_t rounded_mask_key(int pw, int ph, int radius2) {
    return (static_cast<uint64_t>(pw) << 42) | (static_cast<uint64_t>(ph) << 21) |
           static_cast<uint64_t>(radius2);
}

inline double rounded_effective_radius(int pw, int ph, int pr) {
    return std::min({static_cast<double>(pr), pw / 2.0, ph / 2.0});
}

// Size of a corner box that can contain pixels with coverage below 255.
inline int rounded_corner_extent(int pw, int ph, int pr) {
    if (pw <= 0 || ph <= 0) return 0;
    const double r = rounded_effective_radius(pw, ph, pr);
    if (r <= 0.0) return 0;
    const int extent = static_cast<int>(std::ceil(r - 0.5));
    return std::clamp(extent, 0, std::min(pw, ph) / 2);
}

// Top-left corner coverage mask (white RGB with coverage as alpha) of `extent` x `extent`
// pixels for an effective radius `r` in output pixels. Other corners mirror this mask.
inline void fill_rounded_corner_mask(uint32_t *px, int extent, double r) {
    if (!px || extent <= 0) return;
    for (int y = 0; y < extent; ++y) {
        const double qy = std::max(r - (y + 0.5), 0.0);
        for (int x = 0; x < extent; ++x) {
            const double qx = std::max(r - (x + 0.5), 0.0);
            const double d = std::hypot(qx, qy) - r;
            const double cov = std::clamp(0.5 - d, 0.0, 1.0);
            px[static_cast<size_t>(y) * extent + x] =
                (static_cast<uint32_t>(std::lround(cov * 255.0)) << 24) | 0xFFFFFFu;
        }
    }
}

// Top-left corner stroke coverage mask (outer rounded rect minus inner rounded rect of stroke
// `thickness` px) for hollow rounded borders and exact-radius focus rings.
inline void fill_rounded_corner_ring_mask(uint32_t *px, int extent, double r, double thickness) {
    if (!px || extent <= 0 || thickness <= 0.0) return;
    for (int y = 0; y < extent; ++y) {
        const double qy = r - (y + 0.5);
        for (int x = 0; x < extent; ++x) {
            const double qx = r - (x + 0.5);
            const double ox = std::max(qx, 0.0);
            const double oy = std::max(qy, 0.0);
            const double d_out = std::hypot(ox, oy) + std::min(std::max(qx, qy), 0.0) - r;
            const double cov_out = std::clamp(0.5 - d_out, 0.0, 1.0);
            const double cov_in = std::clamp(0.5 - (d_out + thickness), 0.0, 1.0);
            const double cov = std::clamp(cov_out - cov_in, 0.0, 1.0);
            px[static_cast<size_t>(y) * extent + x] =
                (static_cast<uint32_t>(std::lround(cov * 255.0)) << 24) | 0xFFFFFFu;
        }
    }
}

// Fast full-size mask built from the cached corner coverage: identical pixels to the reference.
inline void fill_rounded_rect_mask_fast(uint32_t *px, int pw, int ph, int pr) {
    if (!px || pw <= 0 || ph <= 0) return;
    const size_t count = static_cast<size_t>(pw) * static_cast<size_t>(ph);
    std::fill(px, px + count, 0xFFFFFFFFu);
    const int extent = rounded_corner_extent(pw, ph, pr);
    if (extent <= 0) return;
    std::vector<uint32_t> corner(static_cast<size_t>(extent) * extent);
    fill_rounded_corner_mask(corner.data(), extent, rounded_effective_radius(pw, ph, pr));
    for (int y = 0; y < extent; ++y) {
        for (int x = 0; x < extent; ++x) {
            const uint32_t v = corner[static_cast<size_t>(y) * extent + x];
            px[static_cast<size_t>(y) * pw + x] = v;
            px[static_cast<size_t>(y) * pw + (pw - 1 - x)] = v;
            px[static_cast<size_t>(ph - 1 - y) * pw + x] = v;
            px[static_cast<size_t>(ph - 1 - y) * pw + (pw - 1 - x)] = v;
        }
    }
}

// Full-size reference coverage mask, kept for host equivalence tests and geometry verification.
inline void fill_rounded_rect_mask(uint32_t *px, int pw, int ph, int pr) {
    if (!px || pw <= 0 || ph <= 0) return;
    const size_t count = static_cast<size_t>(pw) * static_cast<size_t>(ph);
    std::fill(px, px + count, 0xFFFFFFFFu);
    const double r = rounded_effective_radius(pw, ph, pr);
    if (r <= 0.0) return;
    const int bound = std::min({pw, ph, static_cast<int>(std::ceil(r)) + 1});
    const double cx = pw / 2.0, cy = ph / 2.0;
    const double hw = pw / 2.0, hh = ph / 2.0;
    auto coverage = [&](int x, int y) {
        const double fx = x + 0.5, fy = y + 0.5;
        const double qx = std::abs(fx - cx) - (hw - r);
        const double qy = std::abs(fy - cy) - (hh - r);
        const double ox = std::max(qx, 0.0), oy = std::max(qy, 0.0);
        const double d = std::hypot(ox, oy) + std::min(std::max(qx, qy), 0.0) - r;
        const double cov = std::clamp(0.5 - d, 0.0, 1.0);
        return (static_cast<uint32_t>(std::lround(cov * 255.0)) << 24) | 0xFFFFFFu;
    };
    for (int y = 0; y < ph; ++y) {
        if (y >= bound && y < ph - bound) continue;
        const int left_end = std::min(pw, bound);
        for (int x = 0; x < left_end; ++x) px[static_cast<size_t>(y) * pw + x] = coverage(x, y);
        for (int x = std::max(left_end, pw - bound); x < pw; ++x)
            px[static_cast<size_t>(y) * pw + x] = coverage(x, y);
    }
}

}  // namespace xs::ui
