// Unified 1:1 Xbox TV (XDS) OLED design system primitives (zero extra persistent textures).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "adapters/ui/sdl/motion.hpp"
#include "adapters/ui/sdl/tokens.hpp"
#include "adapters/ui/sdl/ui.hpp"

namespace xs::ui::ds {

// Pitch-black OLED skeleton tile with subtle moving shimmer band when fluid.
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

// Exact XDS focus outline: soft outer white glow halo + crisp 3px solid #FFFFFF ring (4px HC)
// with outer radius r + ring (20px on 16px cards, pill on pills) matching .foc-item-density-low.
inline void focus_ring(Ui &ui, int x, int y, int w, int h, int radius, float progress = 1.0f,
                       Color color = tok::kFocusRing) {
    const float p = motion::clamp01(progress);
    if (p <= 0.001f || w <= 0 || h <= 0) return;
    const int ring = tok::focus_ring_width(ui);
    const bool pill = radius >= tok::kRadiusPill / 2;
    const int outer_r = pill ? tok::kRadiusPill : (radius + ring);
    const uint8_t a = static_cast<uint8_t>(std::lround(255.0f * p));
    const uint8_t glow1 = static_cast<uint8_t>(std::lround(46.0f * p));
    const uint8_t glow2 = static_cast<uint8_t>(std::lround(20.0f * p));
    if (glow2 > 0) {
        const int g2 = ring + 4;
        ui.rounded_outline(x - g2, y - g2, w + 2 * g2, h + 2 * g2,
                           pill ? tok::kRadiusPill : (radius + g2), 2, tok::alpha(color, glow2));
    }
    if (glow1 > 0) {
        const int g1 = ring + 2;
        ui.rounded_outline(x - g1, y - g1, w + 2 * g1, h + 2 * g1,
                           pill ? tok::kRadiusPill : (radius + g1), 2, tok::alpha(color, glow1));
    }
    ui.rounded_outline(x - ring, y - ring, w + 2 * ring, h + 2 * ring, outer_r, ring,
                       tok::alpha(color, a));
}

// XDS glass button surface: rgba(64,69,77,0.55) with 1px rgba(107,117,132,0.25) border.
inline void glass_surface(Ui &ui, int x, int y, int w, int h, int radius, bool focused = false,
                          bool hovered = false, Color fill_override = {0, 0, 0, 0}) {
    if (w <= 0 || h <= 0) return;
    const Color fill = fill_override.a > 0
                           ? fill_override
                           : (focused ? tok::kGlassButtonFocus
                                      : (hovered ? tok::kGlassButtonHover : tok::kGlassButton));
    ui.rounded(x, y, w, h, radius, fill);
    ui.rounded_outline(x, y, w, h, radius, 1, tok::kGlassButtonBorder);
    if (focused) focus_ring(ui, x, y, w, h, radius, 1.0f, tok::kFocusRing);
}

// XDS focus treatment: gentle shadow/scale lift; caller invokes focus_ring() after drawing card art
// so the crisp 3px #FFFFFF outer outline sits cleanly around rounded corners with zero bleed.
inline FocusBox focus_frame(Ui &ui, int x, int y, int w, int h, int radius, float focus_progress,
                            Color accent, bool fluid, bool hovered = false,
                            Color gap_bg = tok::kBase, bool has_art_mask = true) {
    (void)accent;
    (void)gap_bg;
    (void)has_art_mask;
    const float p = motion::clamp01(focus_progress);
    const bool active = p > 0.001f;
    const float scale = active ? (1.0f + (fluid ? 0.02f : 0.015f) * p) : (hovered ? 1.01f : 1.0f);
    const int cw = static_cast<int>(std::lround(w * scale));
    const int ch = static_cast<int>(std::lround(h * scale));
    const int cx = x - (cw - w) / 2;
    const int cy = y - (ch - h) / 2;
    if (active) {
        const int shadow_a = static_cast<int>(std::lround(150.0f * p));
        ui.glow(cx + cw / 2, cy + ch / 2 + 8, cw * 62 / 100, ch * 62 / 100,
                tok::alpha(tok::kShade, shadow_a));
    }
    return {cx, cy, cw, ch, radius};
}

// Unified fading OLED backdrop scrim for Guide, Profile, Settings, and modals.
inline void sheet_scrim(Ui &ui, float progress, int target_alpha) {
    const int a = std::clamp(static_cast<int>(std::lround(motion::clamp01(progress) * target_alpha)), 0, 255);
    if (a > 0) ui.fill(0, 0, ui.width(), ui.height(), tok::alpha(tok::kStage, a));
}

// Unified OLED elevated sheet (#14161A) with shadow and crisp 1px rgba(255,255,255,0.08) border.
inline void sheet_panel(Ui &ui, int x, int y, int w, int h, int radius, Color fill_color,
                        int shadow_strength = 170, Color border = tok::kOverlayBorder) {
    if (w <= 0 || h <= 0) return;
    if (shadow_strength > 0)
        ui.glow(x + w / 2, y + h / 2 + 8, w / 2 + 44, h / 2 + 44,
                tok::alpha(tok::kShade, shadow_strength));
    ui.rounded(x, y, w, h, radius, fill_color);
    const Color resolved_border =
        (ui.high_contrast() && border.r == tok::kHairline.r && border.g == tok::kHairline.g &&
         border.b == tok::kHairline.b && border.a == tok::kHairline.a)
            ? tok::kHairlineHighContrast
            : border;
    ui.rounded_outline(x, y, w, h, radius, 1, resolved_border);
}

// Unified pill chip (badges, status indicators, metadata tags).
inline int pill_badge(Ui &ui, const std::string &label, int x, int y, int h, Color bg, Color fg,
                      int font_size = tok::kTypeBadge, int pad_x = 12,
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
                       Color focus_bg = tok::kGlassButtonFocus, Color hover_bg = tok::kGlassButtonHover) {
    if (focused) {
        ui.rounded(x, y, w, h, radius, focus_bg);
        focus_ring(ui, x, y, w, h, radius, 1.0f, tok::kFocusRing);
    } else if (hovered) {
        ui.rounded(x, y, w, h, radius, hover_bg);
    }
}

}  // namespace xs::ui::ds