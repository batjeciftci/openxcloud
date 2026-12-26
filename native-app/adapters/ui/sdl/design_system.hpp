// Unified OLED design system primitives shared across TV screens (zero extra persistent textures).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "adapters/ui/sdl/motion.hpp"
#include "adapters/ui/sdl/tokens.hpp"
#include "adapters/ui/sdl/ui.hpp"

namespace xs::ui::ds {

// Pitch-black OLED skeleton tile (#101317 with subtle #1A1F26 moving shimmer band when fluid).
// Uses two constant gradient color pairs so the gradient texture cache never churns per frame.
inline void shimmer_tile(Ui &ui, int x, int y, int w, int h, int radius, double t, bool fluid,
                         Color mask_bg = tok::kBase) {
    if (w <= 0 || h <= 0) return;
    if (!fluid || t <= 0.0) {
        ui.rounded(x, y, w, h, radius, tok::kShimmerStatic);
        return;
    }
    ui.rounded(x, y, w, h, radius, tok::kShimmerBase);
    const motion::ShimmerHalves spans = motion::shimmer_halves(x, w, t);
    if (spans.left.w > 0 || spans.right.w > 0) {
        constexpr Color kEdge{tok::kShimmerBand.r, tok::kShimmerBand.g, tok::kShimmerBand.b, 0};
        constexpr Color kPeak{tok::kShimmerBand.r, tok::kShimmerBand.g, tok::kShimmerBand.b,
                              motion::kShimmerAlphaPeak};
        if (spans.left.w > 0) ui.gradient(spans.left.x, y, spans.left.w, h, kEdge, kPeak, true);
        if (spans.right.w > 0) ui.gradient(spans.right.x, y, spans.right.w, h, kPeak, kEdge, true);
        if (radius > 0) ui.mask_corners(x, y, w, h, radius, mask_bg);
    }
}

// Cover-art renderer with OLED shimmer placeholder and smooth alpha fade-in (restores alpha 255).
inline void cover_image(Ui &ui, SDL_Texture *tex, int x, int y, int w, int h, int radius,
                        float alpha_01, double t, bool fluid, Color mask_bg = tok::kBase,
                        Icon fallback = Icon::Cloud) {
    if (w <= 0 || h <= 0) return;
    if (!tex) {
        shimmer_tile(ui, x, y, w, h, radius, t, fluid, mask_bg);
        ui.icon(fallback, x + w / 2, y + h / 2, std::min(w, h) * 24 / 100, Color{150, 160, 174, 150});
        return;
    }
    const float clamped = motion::clamp01(alpha_01);
    const uint8_t a = static_cast<uint8_t>(std::lround(clamped * 255.0f));
    if (a < 255) shimmer_tile(ui, x, y, w, h, radius, t, fluid, mask_bg);
    ui.image_cover_alpha(tex, x, y, w, h, a);
    if (radius > 0) ui.mask_corners(x, y, w, h, radius, mask_bg);
}

struct FocusBox {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int radius = 0;
};

// Xbox-style OLED focus treatment: subtle scale lift, dark drop shadow, clean breathing gap and
// high-contrast 3px outer focus ring. Zero bleed at rounded corners regardless of radius.
inline FocusBox focus_frame(Ui &ui, int x, int y, int w, int h, int radius, float focus_progress,
                            Color accent, bool fluid, bool hovered = false,
                            Color gap_bg = tok::kBase, bool has_art_mask = true) {
    const float p = motion::clamp01(focus_progress);
    const bool active = p > 0.001f;
    const float scale = active ? (1.0f + (fluid ? 0.028f : 0.022f) * p) : (hovered ? 1.015f : 1.0f);
    const int cw = static_cast<int>(std::lround(w * scale));
    const int ch = static_cast<int>(std::lround(h * scale));
    const int lift = active ? static_cast<int>(std::lround(tok::scaled(2) * p))
                            : (hovered ? tok::scaled(1) : 0);
    const int cx = x - (cw - w) / 2;
    const int cy = y - (ch - h) / 2 - lift;
    const int cr = radius + (active ? 1 : 0);
    if (active) {
        const int shadow_a = static_cast<int>(std::lround(145.0f * p));
        ui.glow(cx + cw / 2, cy + ch / 2 + tok::scaled(7), cw * 68 / 100, ch * 68 / 100,
                tok::alpha(tok::kShade, shadow_a));
        // Breathing gap guarantees inner mask_corners() stays strictly inside the gap rounded rect.
        const int min_gap = has_art_mask ? static_cast<int>(std::ceil(static_cast<float>(cr) * 0.42f)) : 0;
        const int gap = std::max(tok::scaled(3), min_gap);
        const bool hc = ui.high_contrast();
        const int ring = hc ? std::max(3, tok::scaled(3)) : tok::scaled(3);
        const Color ring_color = hc ? tok::kText : accent;
        const uint8_t ring_a = static_cast<uint8_t>(std::lround(255.0f * p));
        ui.rounded(cx - gap - ring, cy - gap - ring, cw + 2 * (gap + ring), ch + 2 * (gap + ring),
                   cr + gap + ring, tok::alpha(ring_color, ring_a));
        ui.rounded(cx - gap, cy - gap, cw + 2 * gap, ch + 2 * gap, cr + gap, gap_bg);
    }
    return {cx, cy, cw, ch, cr};
}

// Unified fading OLED backdrop scrim for Guide, Profile, Settings, and modals.
inline void sheet_scrim(Ui &ui, float progress, int target_alpha) {
    const int a = std::clamp(static_cast<int>(std::lround(motion::clamp01(progress) * target_alpha)), 0, 255);
    if (a > 0) ui.fill(0, 0, ui.width(), ui.height(), tok::alpha(tok::kStage, a));
}

// Unified OLED elevated sheet with shadow and crisp 1px #2A3139 hairline border (#4E5A68 in high contrast).
inline void sheet_panel(Ui &ui, int x, int y, int w, int h, int radius, Color fill_color,
                        int shadow_strength = 170, Color border = tok::kHairline) {
    if (w <= 0 || h <= 0) return;
    if (shadow_strength > 0)
        ui.glow(x + w / 2, y + h / 2 + tok::scaled(8), w / 2 + tok::scaled(44), h / 2 + tok::scaled(44),
                tok::alpha(tok::kShade, shadow_strength));
    const Color resolved_border =
        (ui.high_contrast() && border.r == tok::kHairline.r && border.g == tok::kHairline.g &&
         border.b == tok::kHairline.b)
            ? tok::kHairlineHighContrast
            : border;
    ui.rounded(x - 1, y - 1, w + 2, h + 2, radius + 1, resolved_border);
    ui.rounded(x, y, w, h, radius, fill_color);
}

// Unified pill chip (badges, status indicators, metadata tags).
inline int pill_badge(Ui &ui, const std::string &label, int x, int y, int h, Color bg, Color fg,
                      int font_size = tok::kTypeBadge, int pad_x = tok::scaled(12),
                      Weight weight = Weight::Bold) {
    if (label.empty() || h <= 0) return 0;
    const int tw = ui.measure(label, font_size, weight);
    const int w = std::max(h, tw + 2 * pad_x);
    ui.rounded(x, y, w, h, h / 2, bg);
    const int lh = ui.line_height(font_size, weight);
    ui.text(label, x + w / 2, y + (h - lh) / 2, font_size, fg, weight, Align::Center);
    return w;
}

// Unified focusable action row background used by Guide, Profile, and stream menu lists.
inline void action_row(Ui &ui, int x, int y, int w, int h, int radius, bool focused, bool hovered,
                       Color focus_bg = tok::kPill, Color hover_bg = tok::kPillHover) {
    if (focused) ui.rounded(x, y, w, h, radius, focus_bg);
    else if (hovered) ui.rounded(x, y, w, h, radius, hover_bg);
}

}  // namespace xs::ui::ds
