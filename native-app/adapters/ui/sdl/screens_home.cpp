// 1:1 Xbox TV (XDS) OLED Home screen: full-bleed hero backdrop fading into #000000, clean
// 6-column 280x280 "Jump back in" square grid (x=80..1840), and wide 724x407 16:9 landscape
// lower shelf with smooth vertical focus reveal.
#include "adapters/ui/sdl/design_system.hpp"
#include "adapters/ui/sdl/i18n.hpp"
#include "adapters/ui/sdl/screens_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

int hero_index(const Home &h) {
    const int n = static_cast<int>(h.titles.size());
    if (n > 0) {
        const int game_slots = n > 5 ? 5 : n;
        if (h.focus >= 1 && h.focus <= game_slots) return h.focus - 1;
        if (h.focus == 6 && n > 5) return 0;
        if (h.focus == -4) {
            const int cn = static_cast<int>(h.consoles.size());
            if (h.lower_focus >= cn && h.lower_focus < cn + static_cast<int>(h.featured.size())) return -1;
        }
        return std::clamp(h.saved_jump_focus - 1, 0, game_slots - 1);
    }
    return -1;
}

const TitleTile *hero_tile(const Home &h) {
    if (h.focus == -4) {
        const int cn = static_cast<int>(h.consoles.size());
        const int fi = h.lower_focus - cn;
        if (fi >= 0 && fi < static_cast<int>(h.featured.size())) return &h.featured[static_cast<size_t>(fi)];
    }
    const int idx = hero_index(h);
    if (idx >= 0 && idx < static_cast<int>(h.titles.size())) return &h.titles[static_cast<size_t>(idx)];
    return nullptr;
}

// Square 280x280 XDS cover-art card (radius 16px) with bottom-left entitlement tag, bottom-right
// relative play time pill, and crisp 3px #FFFFFF outer focus ring. Art-free fallback keeps the
// dark card surface, wrapped title and relative subtitle readable.
void home_jump_card(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                    Color base_bg, MotionState *motion, double time_s) {
    home_jump_card_meta(ui, t, x, y, w, h, focused, hovered, base_bg, 0, motion, time_s);
}

void home_jump_card_meta(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                         Color base_bg, int64_t now_epoch, MotionState *motion, double time_s) {
    const bool fluid = motion && motion->is_fluid(time_s);
    const float fp = focused ? (fluid ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kRadiusCard, fp, kFocusRing, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    ui.rounded(cx, cy, cw, ch, r, kCard);
    art_rounded(ui, t.art, cx, cy, cw, ch, r, base_bg, Icon::Cloud, motion, time_s);

    const std::string rel = now_epoch > 0 ? format_relative_played_ui(t.last_played_epoch, now_epoch)
                                          : std::string();
    const std::string played_line = rel.empty() ? std::string() : i18n::tr_replace(T("Played {time}"), "{time}", rel);
    const int pad = 16;
    const bool has_badge =
        t.badges.game_pass || t.badges.ea_play || t.badges.ubisoft_plus || !t.badges.cloud_playable;
    if (t.art) {
        // Exact play.xbox.com Jump back in card: subtle bottom gradient (60% -> 85%) with clean
        // bottom-left subscription sticker at rest; title + "Played X ago" fades in on focus.
        const int grad_top = cy + ch * (focused ? 40 : 60) / 100;
        const int grad_h = cy + ch - grad_top;
        ui.gradient(cx, grad_top, cw, grad_h, Color{0, 0, 0, 0}, alpha(kStage, focused ? 216 : 166), false);
        if (focused) {
            const std::string name = t.name.empty() ? std::string(T("Cloud game")) : t.name;
            const int text_w = cw - 2 * pad;
            const bool show_sub = !played_line.empty();
            const int sub_h = show_sub ? ui.line_height(kTypeBody, Weight::Regular) : 0;
            auto lines = wrap_lines(ui, name, kTypeTitle, text_w, Weight::Bold);
            const int shown_lines = std::min<int>(2, lines ? static_cast<int>(lines->size()) : 1);
            const int title_lh = ui.line_height(kTypeTitle, Weight::Bold);
            const int title_block_h = shown_lines * title_lh + std::max(0, shown_lines - 1) * 2;
            const int bottom_y = cy + ch - pad;
            const int title_y = bottom_y - (show_sub ? (sub_h + 2) : 0) - title_block_h;
            draw_wrapped(ui, name, cx + pad, title_y, kTypeTitle, text_w, 2, kText, Weight::Bold, Align::Left, 2);
            if (show_sub) {
                fit_text_raw(ui, played_line, cx + pad, bottom_y - sub_h, kTypeBody, 16, text_w,
                             muted_color(ui), Weight::Regular);
            }
        } else if (has_badge) {
            const int tag_h = 26;
            const int tag_y = cy + ch - pad - tag_h;
            draw_tile_badge(ui, t.badges, cx + pad, tag_y, tag_h, false);
        }
    } else {
        // Placeholder fallback: dark card surface with readable title and subscription badge.
        const int scrim_h = ch * 58 / 100;
        ui.gradient(cx, cy + ch - scrim_h, cw, scrim_h, Color{0, 0, 0, 0}, Color{0, 0, 0, 224}, false);
        const int tag_h = scaled(26);
        const int tag_y = cy + ch - pad - tag_h;
        if (has_badge && !focused) draw_tile_badge(ui, t.badges, cx + pad, tag_y, tag_h, false);
        const std::string name = t.name.empty() ? std::string(T("Cloud game")) : t.name;
        const int text_w = cw - 2 * pad;
        const bool show_sub = focused && !played_line.empty();
        const int sub_h = show_sub ? ui.line_height(kTypeMeta, Weight::Regular) : 0;
        auto lines = wrap_lines(ui, name, kTypeTitle, text_w, Weight::Bold);
        const int shown_lines = std::min<int>(2, lines ? static_cast<int>(lines->size()) : 1);
        const int title_lh = ui.line_height(kTypeTitle, Weight::Bold);
        const int title_block_h = shown_lines * title_lh + std::max(0, shown_lines - 1) * 2;
        const int bottom_y = (has_badge && !focused) ? (tag_y - scaled(8)) : (cy + ch - pad);
        const int title_y = bottom_y - (show_sub ? (sub_h + 2) : 0) - title_block_h;
        draw_wrapped(ui, name, cx + pad, title_y, kTypeTitle, text_w, 2, kText, Weight::Bold, Align::Left, 2);
        if (show_sub) {
            fit_text_raw(ui, played_line, cx + pad, bottom_y - sub_h, kTypeMeta, 14, text_w,
                         muted_color(ui), Weight::Regular);
        }
    }

    // Re-mask rounded corners after scrim, then draw crisp 3px #FFFFFF outer focus outline.
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (focused) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

namespace {
// Exact play.xbox.com 6th "Recently played" collage tile: [1560, 496, 280, 280], r=12,
// inner #17191B container with 6px padding and 2x2 131x131 (r=8, gap=6) mini thumbnails.
void home_recently_played_tile(Ui &ui, const std::vector<TitleTile> &titles, int x, int y, int w, int h,
                               bool focused, bool hovered, Color base_bg, MotionState *motion,
                               double time_s) {
    const bool fluid = motion && motion->is_fluid(time_s);
    const float fp = focused ? (fluid ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kRadiusWide, fp, kFocusRing, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    constexpr Color kCollageBg{23, 25, 27, 255};  // rgb(23, 25, 27)
    ui.rounded(cx, cy, cw, ch, r, kCollageBg);
    const int pad = 6;
    const int gap = 6;
    const int cell_w = (cw - 2 * pad - gap) / 2;
    const int cell_h = (ch - 2 * pad - gap) / 2;
    const int n = static_cast<int>(titles.size());
    for (int slot = 0; slot < 4; slot++) {
        const int idx = (5 + slot < n) ? (5 + slot) : (slot < n ? slot : -1);
        const int tx = cx + pad + (slot % 2) * (cell_w + gap);
        const int ty = cy + pad + (slot / 2) * (cell_h + gap);
        SDL_Texture *tex = idx >= 0 ? titles[static_cast<size_t>(idx)].art : nullptr;
        art_rounded(ui, tex, tx, ty, cell_w, cell_h, 8, kCollageBg, Icon::Cloud, motion, time_s);
    }
    const int grad_top = cy + ch * (focused ? 40 : 56) / 100;
    ui.gradient(cx, grad_top, cw, cy + ch - grad_top, Color{0, 0, 0, 0},
                alpha(kStage, focused ? 228 : 196), false);
    const int lbl_pad = 16;
    const int lh = ui.line_height(kTypeTitle, Weight::Bold);
    fit_text_raw(ui, T("Recently played"), cx + lbl_pad, cy + ch - lbl_pad - lh, kTypeTitle, 18,
                 cw - 2 * lbl_pad, kText, Weight::Bold);
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (focused) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

void wide_console_tile(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, bool focused, bool hovered,
                       Color base_bg, MotionState *motion, double time_s) {
    const bool fluid = motion && motion->is_fluid(time_s);
    const float fp = focused ? (fluid ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kLowerCardRadius, fp, kFocusRing, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    console_card_backdrop(ui, c, cx, cy, cw, ch, r, 148,
                          focused ? kText : Color{255, 255, 255, 205});
    ui.gradient(cx, cy + ch * 32 / 100, cw, ch - ch * 32 / 100, Color{0, 0, 0, 0}, Color{0, 0, 0, 204},
                false);

    const PowerInfo pi = pretty_power(ui, c.status);
    fit_optional(ui, c.name, "Xbox console", cx + 31, cy + ch - 111, kTypeSection, 22, cw - 62, kText,
                 Weight::Bold);
    fit_text(ui, std::string(pi.label) + std::string("  \xC2\xB7  ") + console_type_label(c.type), cx + 31,
             cy + ch - 71, kTypeBody, 18, cw - 62, muted_color(ui), Weight::Regular);
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (focused) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

void wide_featured_tile(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                        Color base_bg, MotionState *motion, double time_s) {
    const bool fluid = motion && motion->is_fluid(time_s);
    const float fp = focused ? (fluid ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kLowerCardRadius, fp, kFocusRing, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    ui.rounded(cx, cy, cw, ch, r, kCard);
    SDL_Texture *art = t.hero_art ? t.hero_art : t.art;
    if (art) {
        const float ha =
            fluid ? motion->art_fades.sample(reinterpret_cast<uintptr_t>(art), time_s, motion->tier) : 1.0f;
        const uint8_t alpha_u8 = static_cast<uint8_t>(std::lround(motion::clamp01(ha) * 255.0f));
        if (alpha_u8 < 255) ds::shimmer_tile(ui, cx, cy, cw, ch, r, time_s, fluid, base_bg);
        ui.image_cover_alpha(art, cx, cy, cw, ch, alpha_u8);
    } else {
        ds::shimmer_tile(ui, cx, cy, cw, ch, r, time_s, fluid, base_bg);
        ui.icon(Icon::Cloud, cx + cw / 2, cy + ch / 2, 96, muted_color(ui));
    }
    // Exact play.xbox.com wide card bottom fade: 0 -> 0.4 -> 0.8 (pad=31px, 32px H3 + 26px 65%).
    const int mid_y = cy + ch / 2;
    ui.gradient(cx, cy + ch / 4, cw, mid_y - (cy + ch / 4), Color{0, 0, 0, 0}, Color{0, 0, 0, 102}, false);
    ui.gradient(cx, mid_y, cw, cy + ch - mid_y, Color{0, 0, 0, 102}, Color{0, 0, 0, 204}, false);
    fit_optional(ui, t.name, "Cloud game", cx + 31, cy + ch - 111, kTypeSection, 22, cw - 62, kText,
                 Weight::Bold);
    const std::string sub = !t.publisher.empty() ? t.publisher : std::string(T("Cloud Gaming"));
    fit_text_raw(ui, sub, cx + 31, cy + ch - 71, kTypeBody, 18, cw - 62, muted_color(ui), Weight::Regular);
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (focused) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}
}  // namespace

void empty_panel(Ui &ui, Icon icon, const char *title, const char *line, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    ds::sheet_panel(ui, x, y, w, h, kRadiusCard, kCard, 0);
    const int cy = y + h / 2;
    ui.icon(icon, x + w / 2, cy - 52, 44, muted_color(ui));
    fit_text(ui, T(title), x + w / 2, cy - 10, kTypeSection, 22, w - 80, kText, Weight::Bold, Align::Center);
    draw_wrapped(ui, T(line), x + w / 2, cy + 34, kTypeMeta, std::min(w - 120, 820), 4, muted_color(ui),
                 Weight::Regular, Align::Center, 2);
}

void home_contents(Ui &ui, const Home &h, const Shell &sh, bool draw_hints,
                   MotionState *motion, double t) {
    const int W = ui.width(), H = ui.height();
    const int M = kHomeMargin;
    const int cw = W - 2 * M;

    // Dramatic full-bleed hero backdrop fading cleanly into pure #000000 OLED.
    const TitleTile *hero = hero_tile(h);
    SDL_Texture *bg_art = hero ? hero->hero_art : nullptr;
    const float hb = motion::clamp01(h.hero_blend);
    const bool allow_crossfade = motion != nullptr && motion->is_fluid(t);
    const bool crossfading =
        allow_crossfade && h.prev_hero_art && bg_art && h.prev_hero_art != bg_art && hb < 0.999f;
    if (bg_art) {
        if (crossfading) {
            ui.image_cover(h.prev_hero_art, 0, 0, W, H);
            const uint8_t cur_a = static_cast<uint8_t>(std::lround(hb * 255.0f));
            if (cur_a > 0) ui.image_cover_alpha(bg_art, 0, 0, W, H, cur_a);
        } else {
            ui.image_cover(bg_art, 0, 0, W, H);
        }
        // Clean vertical OLED melt above "Jump back in" (edge-to-edge unobstructed hero art).
        ui.gradient(0, 240, W, 190, alpha(kStage, 0), kStage, false);
        ui.fill(0, 430, W, H - 430, kStage);
    } else {
        ui.clear(kStage);
    }

    const int titles_n = static_cast<int>(h.titles.size());
    const int consoles_n = static_cast<int>(h.consoles.size());
    const int featured_n = static_cast<int>(h.featured.size());
    const int lower_n = consoles_n + featured_n;
    const bool has_recent_tile = titles_n > 5;
    const int shown_games = has_recent_tile ? 5 : titles_n;
    const int jump_slots = has_recent_tile ? 6 : titles_n;
    const int jump_focus_idx = (h.focus >= 1 && h.focus <= jump_slots) ? h.focus - 1 : -1;

    // Smooth vertical shelf offset when Row 2 is focused so 724x407 cards sit unclipped in view.
    const bool lower_focused = h.focus == -4 && lower_n > 0;
    const int row1_shift = lower_focused ? 320 : 0;
    const int row2_y = lower_focused ? 568 : kLowerTilesY;

    if (titles_n == 0 && lower_n == 0) {
        draw_header(ui, sh, 1);
        empty_panel(ui, Icon::Cloud, "Nothing here yet", "Cloud games and consoles will appear here.", M,
                    kJumpCardsY, cw, kJumpCardH);
        return;
    }

    // Row 1: "Jump back in" (heading x=80, y=432, up to 5 square 280x280 r=16 tiles + 6th
    // "Recently played" 2x2 collage tile at [1560, 496, 280, 280, r=12] when titles > 5).
    const int row1_head_y = kJumpHeadingY - row1_shift;
    const int card_y = kJumpCardsY - row1_shift;
    if (!lower_focused) {
        ui.text(T("Jump back in"), M, row1_head_y, kTypeSection, kText, Weight::Bold);
    }
    if (titles_n == 0) {
        empty_panel(ui, Icon::Cloud, "No recently played games", "Play a cloud game and it will appear here.", M,
                    card_y, cw, kJumpCardH);
    } else {
        int focus_slot = -1;
        for (int col = 0; col < shown_games; col++) {
            const int x = M + col * (kJumpCardW + kJumpGap);
            const bool focused = h.focus >= 1 && jump_focus_idx == col;
            if (focused) {
                focus_slot = col;
                continue;
            }
            const bool hov = ui.hover(hit::kTitleBase + col, x, card_y, kJumpCardW, kJumpCardH);
            home_jump_card_meta(ui, h.titles[static_cast<size_t>(col)], x, card_y, kJumpCardW, kJumpCardH,
                                false, hov, kStage, h.now_epoch, motion, t);
        }
        if (has_recent_tile) {
            const int x = M + 5 * (kJumpCardW + kJumpGap);
            const bool focused = h.focus >= 1 && jump_focus_idx == 5;
            if (focused) {
                focus_slot = 5;
            } else {
                const bool hov = ui.hover(hit::kHomeRecentlyPlayed, x, card_y, kJumpCardW, kJumpCardH);
                home_recently_played_tile(ui, h.titles, x, card_y, kJumpCardW, kJumpCardH, false, hov,
                                          kStage, motion, t);
            }
        }
        if (focus_slot >= 0) {
            const int x = M + focus_slot * (kJumpCardW + kJumpGap);
            if (focus_slot == 5 && has_recent_tile) {
                ui.hover(hit::kHomeRecentlyPlayed, x, card_y, kJumpCardW, kJumpCardH);
                home_recently_played_tile(ui, h.titles, x, card_y, kJumpCardW, kJumpCardH, true, false,
                                          kStage, motion, t);
            } else {
                ui.hover(hit::kTitleBase + focus_slot, x, card_y, kJumpCardW, kJumpCardH);
                home_jump_card_meta(ui, h.titles[static_cast<size_t>(focus_slot)], x, card_y, kJumpCardW,
                                    kJumpCardH, true, false, kStage, h.now_epoch, motion, t);
            }
        }
    }

    // Smoothly dim scrolled Row 1 behind the header with zero horizontal seam.
    if (lower_focused) {
        ui.gradient(0, 0, W, 500, alpha(kStage, 235), alpha(kStage, 0), false);
    }

    // Row 2: Wide 16:9 landscape shelf (724x407, gap=16, x=80, 820, 1560 at rest; card 2 peeks).
    if (lower_n > 0) {
        const int tile_y = row2_y;
        const int pitch = kLowerCardW + kLowerGap;
        const int viewport_w = W - 2 * M;
        const int total_w = lower_n * kLowerCardW + (lower_n - 1) * kLowerGap;
        const int max_scroll = std::max(0, total_w - viewport_w);
        int scroll_x = 0;
        if (h.focus == -4) {
            const int fi = std::clamp(h.lower_focus, 0, lower_n - 1);
            const int card_right = fi * pitch + kLowerCardW;
            if (card_right > viewport_w) scroll_x = card_right - viewport_w;
            scroll_x = std::clamp(scroll_x, 0, max_scroll);
        }
        auto hover_clipped = [&](int id, int x) {
            const int x0 = std::max(0, x);
            const int x1 = std::min(W, x + kLowerCardW);
            if (x1 <= x0) return false;
            return ui.hover(id, x0, tile_y, x1 - x0, kLowerCardH);
        };
        auto draw_lower_item = [&](int i, int x, bool focused, bool hov) {
            if (i < consoles_n) {
                wide_console_tile(ui, h.consoles[static_cast<size_t>(i)], x, tile_y, kLowerCardW,
                                  kLowerCardH, focused, hov, kStage, motion, t);
            } else {
                wide_featured_tile(ui, h.featured[static_cast<size_t>(i - consoles_n)], x, tile_y,
                                   kLowerCardW, kLowerCardH, focused, hov, kStage, motion, t);
            }
        };
        int focus_idx_draw = -1;
        for (int i = 0; i < lower_n; i++) {
            const int x = M + i * pitch - scroll_x;
            if (x + kLowerCardW <= 0 || x >= W) continue;
            const bool focused = h.focus == -4 && h.lower_focus == i;
            if (focused) {
                focus_idx_draw = i;
                continue;
            }
            const bool hov = hover_clipped(hit::kConsoleCardBase + i, x);
            draw_lower_item(i, x, false, hov);
        }
        if (focus_idx_draw >= 0) {
            const int x = M + focus_idx_draw * pitch - scroll_x;
            hover_clipped(hit::kConsoleCardBase + focus_idx_draw, x);
            draw_lower_item(focus_idx_draw, x, true, false);
        }
    }

    draw_header(ui, sh, 1);
    (void)draw_hints;
}

uint64_t home_backdrop_key(Ui &ui, const Home &h, const Shell &sh) {
    uint64_t k = backdrop_base_key(ui);
    hash_shell_header(k, sh);

    const int titles_n = static_cast<int>(h.titles.size());
    const int consoles_n = static_cast<int>(h.consoles.size());
    const int featured_n = static_cast<int>(h.featured.size());
    const int lower_n = consoles_n + featured_n;
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(h.focus)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(h.saved_jump_focus)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(h.lower_focus)));
    hash_mix(k, static_cast<uint64_t>(titles_n));
    hash_mix(k, static_cast<uint64_t>(lower_n));
    hash_mix(k, static_cast<uint64_t>(h.now_epoch / 60));
    if (const TitleTile *hero = hero_tile(h)) {
        hash_text(k, hero->product_id);
        hash_mix(k, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hero->hero_art)));
    }
    const int end = std::min(titles_n, 9);
    for (int i = 0; i < end; i++) hash_title_tile(k, h.titles[static_cast<size_t>(i)]);

    const int pitch = kLowerCardW + kLowerGap;
    const int viewport_w = ui.width() - 2 * kHomeMargin;
    const int total_w = lower_n > 0 ? lower_n * kLowerCardW + (lower_n - 1) * kLowerGap : 0;
    const int max_scroll = std::max(0, total_w - viewport_w);
    int scroll_x = 0;
    if (h.focus == -4 && lower_n > 0) {
        const int fi = std::clamp(h.lower_focus, 0, lower_n - 1);
        const int card_right = fi * pitch + kLowerCardW;
        if (card_right > viewport_w) scroll_x = card_right - viewport_w;
        scroll_x = std::clamp(scroll_x, 0, max_scroll);
    }
    hash_mix(k, static_cast<uint64_t>(scroll_x));
    for (int i = 0; i < lower_n; i++) {
        const int x = kHomeMargin + i * pitch - scroll_x;
        if (x + kLowerCardW <= 0 || x >= ui.width()) continue;
        if (i < consoles_n) hash_console_tile(k, h.consoles[static_cast<size_t>(i)]);
        else hash_title_tile(k, h.featured[static_cast<size_t>(i - consoles_n)]);
    }
    return k;
}

void home(Ui &ui, const Home &h, const Shell &sh, bool pip, MotionState *motion, double t) {
    (void)pip;
    const bool modal = sh.overlay != Overlay::None || sh.confirm != kConfirmNone;
    if (!modal) {
        ui.release_cached_layer();
        home_contents(ui, h, sh, !sh.suppress_hints, motion, t);
        return;
    }
    ui.set_hover_enabled(false);
    const uint64_t key = home_backdrop_key(ui, h, sh);
    const bool hero_crossfading = h.prev_hero_art && h.hero_blend < 0.999f;
    bool drawn = !hero_crossfading && ui.draw_cached_layer(key);
    if (!drawn) {
        if (!hero_crossfading && ui.begin_cached_layer(key)) {
            home_contents(ui, h, sh, false, nullptr, 0.0);
            ui.end_cached_layer();
            drawn = ui.draw_cached_layer(key);
        }
        if (!drawn) home_contents(ui, h, sh, false, nullptr, 0.0);
    }
    ui.set_hover_enabled(true);
    const float op = (motion && sh.confirm == kConfirmNone) ? motion->overlay_progress(t) : 1.0f;
    draw_shell_overlay(ui, sh, t, op);
}

}  // namespace xs::screens