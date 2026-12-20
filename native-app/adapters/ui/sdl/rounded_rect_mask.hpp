// Pure anti-aliased rounded-rectangle coverage mask generation (no SDL).
// A mask is opaque everywhere except the four corner boxes, so only those pixels need SDF math.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace xs::ui {

inline void fill_rounded_rect_mask(uint32_t *px, int pw, int ph, int pr) {
    if (!px || pw <= 0 || ph <= 0) return;
    const size_t count = static_cast<size_t>(pw) * static_cast<size_t>(ph);
    std::fill(px, px + count, 0xFFFFFFFFu);
    const double r = std::min({static_cast<double>(pr), pw / 2.0, ph / 2.0});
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
