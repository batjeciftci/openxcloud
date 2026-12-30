// Unified 1:1 Xbox TV (XDS) design system primitives (zero extra persistent dependencies).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "motion.hpp"
#include "tokens.hpp"
#include "ui.hpp"

namespace xs::ui::ds {

// XDS dark loading skeleton tile with smooth diagonal shimmer band (#FFFFFF1A -> #FFFFFF3A).
inline void shimmer_tile(Ui &ui, int x, int y, int w, int h, int radius, double t, MotionTier tier,
                         Color mask_bg = tok::kBase, float phase_offset = 0.0f) {
    if (w <= 0 || h <= 0) return;
    ui.rounded(x, y, w, h, radius, tok::kCard);
    const float phase =
        (tier == MotionTier::Minimal || t <= 0.0) ? 0.5f : (motion::shimmer_phase(t, tier) + phase_offset);
    ui.shimmer_rect(x, y, w, h, radius, phase, mask_bg);
}

inline void shimmer_tile(Ui &ui, int x, int y, int w, int h, int radius, double t, bool fluid,
                         Color mask_bg = tok::kBase) {
    shimmer_tile(ui, x, y, w, h, radius, t, fluid ? MotionTier::Fluid : MotionTier::Minimal, mask_bg);
}

// Cover-art renderer with XDS shimmer placeholder and smooth alpha fade-in (restores alpha 255).
inline void cover_image(Ui &ui, SDL_Texture *tex, int x, int y, int w, int h, int radius,
                        float alpha_01, double t, MotionTier tier, Color mask_bg = tok::kBase,
                        Icon fallback = Icon::Cloud) {
    if (w <= 0 || h <= 0) return;
    if (!tex) {
        shimmer_tile(ui, x, y, w, h, radius, t, tier, mask_bg);
        ui.icon(fallback, x + w / 2, y + h / 2, std::min(w, h) * 24 / 100, Color{150, 160, 174, 150});
        return;
    }
    const float clamped = motion::clamp01(alpha_01);
    const uint8_t a = static_cast<uint8_t>(std::lround(clamped * 255.0f));
    if (a < 255) shimmer_tile(ui, x, y, w, h, radius, t, tier, mask_bg);
    ui.image_cover_alpha(tex, x, y, w, h, a);
    if (radius > 0) ui.mask_corners(x, y, w, h, radius, mask_bg);
}

inline void cover_image(Ui &ui, SDL_Texture *tex, int x, int y, int w, int h, int radius,
                        float alpha_01, double t, bool fluid, Color mask_bg = tok::kBase,
                        Icon fallback = Icon::Cloud) {
    cover_image(ui, tex, x, y, w, h, radius, alpha_01, t,
                fluid ? MotionTier::Fluid : MotionTier::Minimal, mask_bg, fallback);
}

struct FocusBox {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int radius = 0;
};

// Returns true when 10-foot directional focus visuals should render (always true on TV when
// focused; suppressed on portable devices while touch-first mode is active).
inline bool show_focus_ring(const Ui &ui, bool focused) {
    return should_show_focus_ring(ui.form_factor(), ui.touch_mode(), focused);
}

// Exact XDS focus outline: 4px crisp solid #FFFFFF ring offset outside the control with soft
// 12px outer white Gaussian halo (box-shadow: 0 0 12px #fff) and subtle 4px inner glow.
inline void focus_ring(Ui &ui, int x, int y, int w, int h, int radius, float progress = 1.0f,
                       Color color = tok::kFocusRing) {
    if (ui.touch_mode()) return;
    const float p = motion::clamp01(progress);
    if (p <= 0.001f || w <= 0 || h <= 0) return;
    ui.focus_ring_halo(x, y, w, h, radius, p, color);
}

// XDS glass button surface: rgba(64,69,77,0.55) with 1px rgba(107,117,132,0.20) border.
inline void glass_surface(Ui &ui, int x, int y, int w, int h, int radius, bool focused = false,
                          bool hovered = false, Color fill_override = {0, 0, 0, 0}) {
    if (w <= 0 || h <= 0) return;
    const bool show_foc = show_focus_ring(ui, focused);
    const Color fill = fill_override.a > 0
                           ? fill_override
                           : (show_foc ? tok::kGlassButtonHover
                                       : (hovered ? tok::kGlassButtonHover : tok::kGlassButton));
    ui.rounded(x, y, w, h, radius, fill);
    ui.rounded_outline(x, y, w, h, radius, 1,
                       show_foc ? tok::kGlassBorderBright : tok::kGlassButtonBorder);
    if (show_foc) focus_ring(ui, x, y, w, h, radius, 1.0f, tok::kFocusRing);
}

// Measured play.xbox.com tile scale on focus: 280 -> 288px (4px outward expansion per side) in Full tier.
inline FocusBox focus_frame(Ui &ui, int x, int y, int w, int h, int radius, float focus_progress,
                            Color accent, bool fluid, bool hovered = false,
                            Color gap_bg = tok::kBase, bool has_art_mask = true) {
    (void)accent;
    (void)gap_bg;
    (void)has_art_mask;
    const float p = ui.touch_mode() ? 0.0f : motion::clamp01(focus_progress);
    const bool active = p > 0.001f;
    const int expand_x = (active && fluid) ? static_cast<int>(std::lround(4.0f * p))
                                           : (hovered ? 2 : 0);
    const int expand_y = (w > 0 && h > 0 && w > h + 80)
                             ? static_cast<int>(std::lround(expand_x * static_cast<float>(h) / static_cast<float>(w)))
                             : expand_x;
    return {x - expand_x, y - expand_y, w + expand_x * 2, h + expand_y * 2, radius};
}

// Unified fading XDS backdrop scrim for Guide, Profile, Settings, and modals.
inline void sheet_scrim(Ui &ui, float progress, int target_alpha) {
    const int a = std::clamp(static_cast<int>(std::lround(motion::clamp01(progress) * target_alpha)), 0, 255);
    if (a > 0) ui.fill(0, 0, ui.width(), ui.height(), tok::alpha(tok::kStage, a));
}

// Unified XDS elevated sheet (#1B1D20FA) with crisp 1px glass border.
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
                       Color focus_bg = tok::kGlassButtonHover, Color rest_bg = tok::kCard) {
    const bool show_foc = show_focus_ring(ui, focused);
    const Color bg = show_foc ? focus_bg : (hovered ? tok::kSurfaceRaised : rest_bg);
    ui.rounded(x, y, w, h, radius, bg);
    if (show_foc) focus_ring(ui, x, y, w, h, radius, 1.0f, tok::kFocusRing);
}

}  // namespace xs::ui::ds
