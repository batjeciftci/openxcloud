// 1:1 Xbox TV (XDS) Home screen: #060709 base surface, atmospheric dithered radial ambient wash,
// "Jump back in" 5x 280x280 square tiles + 6th 2x2 "Recently played" collage tile, focused
// bottom-scrim reveal (title + "Played X ago"), scrolled lower 724x407 wide spotlight shelf,
// and dark shimmer loading skeletons.
#include "art_visibility.hpp"
#include "design_system.hpp"
#include "i18n.hpp"
#include "screens_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

namespace {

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

// Exact xbox-tv-ui-port 6th "Recently played" collage tile: [1560, 496, 280, 280], r=12,
// #1E2023 card with 6px outer pad, 6px gutter, 4x 131x131 (r=8) mini square thumbnails.
void home_recently_played_tile(Ui &ui, const std::vector<TitleTile> &titles, int x, int y, int w, int h,
                               bool focused, bool hovered, Color base_bg, MotionState *motion,
                               double time_s) {
    const bool show_foc = ds::show_focus_ring(ui, focused);
    const bool fluid = motion && motion->allows_displacement(time_s);
    const float fp = show_foc ? (motion ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kRadiusWide, fp, kFocusRing, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    ui.rounded(cx, cy, cw, ch, r, kCard);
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
        ui.rounded(tx, ty, cell_w, cell_h, kRadiusSubTile, kSurfaceRaised);
        if (tex) art_rounded(ui, tex, tx, ty, cell_w, cell_h, kRadiusSubTile, kCard, Icon::Cloud, motion, time_s);
    }

    const LayoutMode mode = ui.layout_mode();
    const bool is_phone = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::PhoneLandscape);
    // Exact xbox-tv-ui-port: clean 2x2 collage at rest on TV, reveals "Recently played" scrim + label on focus.
    // On mobile touch mode, always show a subtle bottom label so the tile is self-explanatory.
    if (show_foc && fp > 0.02f) {
        const uint8_t mid_a = static_cast<uint8_t>(std::lround(140.0f * fp));
        const uint8_t end_a = static_cast<uint8_t>(std::lround(224.0f * fp));
        ui.vertical_scrim(cx, cy, cw, ch, 0.45f, 0.78f, 1.0f, 0, mid_a, end_a);
        const int slide_y = fluid ? static_cast<int>(std::lround((1.0f - fp) * 5.0f)) : 0;
        const int lbl_fs = is_phone ? 20 : kTypeTitle;
        fit_text_raw(ui, T("Recently played"), cx + 16, cy + ch - (is_phone ? 38 : 48) + slide_y, lbl_fs,
                     15, cw - 32, alpha(kText, static_cast<int>(std::lround(255.0f * fp))), Weight::Bold);
    } else if (is_phone) {
        ui.vertical_scrim(cx, cy, cw, ch, 0.48f, 0.80f, 1.0f, 0, 148, 224);
        fit_text_raw(ui, T("Recently played"), cx + 14, cy + ch - 36, 19, 14, cw - 28, kText, Weight::Bold);
    }

    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (is_phone) ui.rounded_outline(cx, cy, cw, ch, r, 1, Color{255, 255, 255, 24});
    if (show_foc) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

void wide_console_tile(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, bool focused, bool hovered,
                       Color base_bg, MotionState *motion, double time_s) {
    const bool show_foc = ds::show_focus_ring(ui, focused);
    const bool fluid = motion && motion->allows_displacement(time_s);
    const float fp = show_foc ? (motion ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kLowerCardRadius, fp, kFocusRing, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    const bool compact = (ch < 380);
    const int icon_sz = compact ? std::max(64, ch * 42 / 100) : 140;
    console_card_backdrop(ui, c, cx, cy, cw, ch, r, icon_sz,
                          c.status == ConsoleStatus::Unavailable ? kTextDim : kText);
    ui.vertical_scrim(cx, cy, cw, ch, 0.34f, 0.68f, 1.0f, 0, 102, 204);

    const PowerInfo pi = pretty_power(ui, c.status);
    const int pad_x = compact ? 18 : 31;
    const int title_fs = compact ? 22 : kTypeSection;
    const int sub_fs = compact ? 17 : kTypeBody;
    const int title_y = compact ? (cy + ch - 68) : (cy + 296);
    const int sub_y = compact ? (cy + ch - 36) : (cy + 338);
    fit_optional(ui, c.name, "Xbox console", cx + pad_x, title_y, title_fs, 16, cw - 2 * pad_x, kText,
                 Weight::Bold);
    fit_text_raw(ui, std::string(pi.label) + "  \xC2\xB7  " + console_type_label(c.type), cx + pad_x,
                 sub_y, sub_fs, 13, cw - 2 * pad_x, muted_color(ui), Weight::Regular);
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (compact) ui.rounded_outline(cx, cy, cw, ch, r, 1, Color{255, 255, 255, 24});
    if (show_foc) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

void wide_featured_tile(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                        Color base_bg, MotionState *motion, double time_s) {
    const bool show_foc = ds::show_focus_ring(ui, focused);
    const bool fluid = motion && motion->allows_displacement(time_s);
    const float fp = show_foc ? (motion ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kLowerCardRadius, fp, kFocusRing, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    ui.rounded(cx, cy, cw, ch, r, kCard);
    SDL_Texture *art = t.hero_art ? t.hero_art : t.art;
    if (art) {
        const float ha =
            (motion && motion->allows_fade(time_s))
                ? motion->art_fades.sample(reinterpret_cast<uintptr_t>(art), time_s, motion->tier)
                : 1.0f;
        const uint8_t alpha_u8 = static_cast<uint8_t>(std::lround(motion::clamp01(ha) * 255.0f));
        if (alpha_u8 < 255) ds::shimmer_tile(ui, cx, cy, cw, ch, r, time_s, fluid, base_bg);
        ui.image_cover_alpha(art, cx, cy, cw, ch, alpha_u8);
    } else {
        ds::shimmer_tile(ui, cx, cy, cw, ch, r, time_s, fluid, base_bg);
        ui.icon(Icon::Cloud, cx + cw / 2, cy + ch / 2, 96, muted_color(ui));
    }

    // Spotlight scrim + badge + title + subtitle (anchored to ch when compact < 380).
    const bool compact = (ch < 380);
    const int pad_x = compact ? 18 : 31;
    const int title_fs = compact ? 22 : kTypeSection;
    const int sub_fs = compact ? 17 : kTypeBody;
    const int badge_y = compact ? (cy + ch - 102) : (cy + 266);
    const int title_y = compact ? (cy + ch - 68) : (cy + 296);
    const int sub_y = compact ? (cy + ch - 36) : (cy + 338);
    ui.vertical_scrim(cx, cy, cw, ch, 0.34f, 0.68f, 1.0f, 0, 102, 204);
    const bool has_badge = t.badges.game_pass || t.badges.ea_play || t.badges.ubisoft_plus;
    if (has_badge) draw_tile_badge(ui, t.badges, cx + pad_x, badge_y, 26, false);
    fit_optional(ui, t.name, "Cloud game", cx + pad_x, title_y, title_fs, 16, cw - 2 * pad_x, kText,
                 Weight::Bold);
    const std::string sub = !t.publisher.empty() ? t.publisher : std::string(T("Cloud Gaming"));
    fit_text_raw(ui, sub, cx + pad_x, sub_y, sub_fs, 13, cw - 2 * pad_x, muted_color(ui), Weight::Regular);
    if (t.favorite) draw_favorite_badge(ui, cx, cy, cw);
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (compact) ui.rounded_outline(cx, cy, cw, ch, r, 1, Color{255, 255, 255, 24});
    if (show_foc) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

}  // namespace

// Exact xbox-tv-ui-port 280x280 XDS cover-art tile (radius 16px, expands 280 -> 288px on focus).
void home_jump_card(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                    Color base_bg, MotionState *motion, double time_s) {
    home_jump_card_meta(ui, t, x, y, w, h, focused, hovered, base_bg, 0, motion, time_s);
}

void home_jump_card_meta(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                         Color base_bg, int64_t now_epoch, MotionState *motion, double time_s) {
    const LayoutMode mode = ui.layout_mode();
    const bool is_phone = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::PhoneLandscape);
    const bool show_foc = ds::show_focus_ring(ui, focused);
    const bool fluid = motion && motion->allows_displacement(time_s);
    const float fp = show_foc ? (motion ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kRadiusTile, fp, kFocusRing, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    ui.rounded(cx, cy, cw, ch, r, kCard);
    art_rounded(ui, t.art, cx, cy, cw, ch, r, base_bg, Icon::Cloud, motion, time_s);

    // Resting subtle bottom scrim (0.56 -> 0.85 -> 1.0, alpha 0 -> 166 -> 178)
    ui.vertical_scrim(cx, cy, cw, ch, is_phone ? 0.46f : 0.56f, is_phone ? 0.82f : 0.85f, 1.0f, 0,
                      is_phone ? 150 : 166, is_phone ? 222 : 178);

    const std::string rel = now_epoch > 0 ? format_relative_played_ui(t.last_played_epoch, now_epoch)
                                          : std::string();
    const std::string played_line =
        rel.empty() ? std::string() : i18n::tr_replace(T("Played {time}"), "{time}", rel);
    const int pad = is_phone ? 14 : 16;
    const int title_fs = is_phone ? 20 : kTypeTitle;
    const int sub_fs = is_phone ? 15 : kTypeBody;
    const bool has_badge = t.badges.game_pass || t.badges.ea_play || t.badges.ubisoft_plus ||
                           t.badges.owned || !t.badges.cloud_playable;

    // Focused state (or art-free / phone resting state): crisp title + optional recency
    if (show_foc && fp > 0.02f) {
        const uint8_t scrim_mid = static_cast<uint8_t>(std::lround(170.0f * fp));
        const uint8_t scrim_end = static_cast<uint8_t>(std::lround(232.0f * fp));
        ui.vertical_scrim(cx, cy, cw, ch, 0.28f, 0.72f, 1.0f, 0, scrim_mid, scrim_end);

        const int slide_y = fluid ? static_cast<int>(std::lround((1.0f - fp) * 6.0f)) : 0;
        const std::string name = t.name.empty() ? std::string(T("Cloud game")) : t.name;
        const int text_w = cw - 2 * pad;
        const bool show_sub = !played_line.empty();
        auto lines = wrap_lines(ui, name, title_fs, text_w, Weight::Bold);
        const int shown_lines = std::min<int>(2, lines ? static_cast<int>(lines->size()) : 1);
        const int title_lh = ui.line_height(title_fs, Weight::Bold);
        const int sub_lh = ui.line_height(sub_fs, Weight::Regular);
        const int recency_y = cy + ch - pad - sub_lh + slide_y;
        const int title_block_h = shown_lines * title_lh + std::max(0, shown_lines - 1) * 2;
        const int title_y = (show_sub ? (recency_y - 2) : (cy + ch - pad + slide_y)) - title_block_h;
        draw_wrapped(ui, name, cx + pad, title_y, title_fs, text_w, 2,
                     alpha(kText, static_cast<int>(std::lround(255.0f * fp))), Weight::Bold, Align::Left, 2);
        if (show_sub) {
            fit_text_raw(ui, played_line, cx + pad, recency_y, sub_fs, 13, text_w,
                         alpha(muted_color(ui), static_cast<int>(std::lround(166.0f * fp))),
                         Weight::Regular);
        }
    } else if (!t.art || is_phone) {
        const std::string name = t.name.empty() ? std::string(T("Cloud game")) : t.name;
        const int text_w = cw - 2 * pad;
        const bool show_sub = is_phone && !played_line.empty();
        auto lines = wrap_lines(ui, name, title_fs, text_w, Weight::Bold);
        const int shown_lines = std::min<int>(2, lines ? static_cast<int>(lines->size()) : 1);
        const int title_lh = ui.line_height(title_fs, Weight::Bold);
        const int sub_lh = show_sub ? ui.line_height(sub_fs, Weight::Regular) : 0;
        const int recency_y = cy + ch - pad - sub_lh;
        const int title_block_h = shown_lines * title_lh + std::max(0, shown_lines - 1) * 2;
        const int title_y = (show_sub ? (recency_y - 2) : (cy + ch - pad)) - title_block_h;
        draw_wrapped(ui, name, cx + pad, title_y, title_fs, text_w, 2, kText, Weight::Bold, Align::Left, 2);
        if (show_sub) {
            fit_text_raw(ui, played_line, cx + pad, recency_y, sub_fs, 12, text_w,
                         muted_color(ui), Weight::Regular);
        }
    }

    // Top-left status badge stays clear of the bottom focused title bar and top-right favorite star.
    if (has_badge) {
        const auto br = application::tile_status_badge_rect(cx, cy, cw, cw, 26, t.favorite);
        draw_tile_badge(ui, t.badges, br.x, br.y, br.h, true, br.w);
    }
    if (t.favorite) draw_favorite_badge(ui, cx, cy, cw);
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (is_phone) ui.rounded_outline(cx, cy, cw, ch, r, 1, Color{255, 255, 255, 24});
    if (show_foc) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

void empty_panel(Ui &ui, Icon icon, const char *title, const char *line, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    ds::sheet_panel(ui, x, y, w, h, kRadiusCard, kCard, 0, kHairline);
    const int cy = y + h / 2;
    ui.icon(icon, x + w / 2, cy - 52, 44, muted_color(ui));
    fit_text(ui, T(title), x + w / 2, cy - 10, kTypeSection, 22, w - 80, kText, Weight::Bold, Align::Center);
    draw_wrapped(ui, T(line), x + w / 2, cy + 34, kTypeMeta, std::min(w - 120, 820), 4, muted_color(ui),
                 Weight::Regular, Align::Center, 2);
}

void home_contents(Ui &ui, const Home &h, const Shell &sh, bool draw_hints,
                   MotionState *motion, double t) {
    (void)draw_hints;
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();

    // 1. Measured #060709 XDS base surface
    ui.clear(kStage);

    const int titles_n = static_cast<int>(h.titles.size());
    const int consoles_n = static_cast<int>(h.consoles.size());
    const int featured_n = static_cast<int>(h.featured.size());
    const int lower_n = consoles_n + featured_n;

    const HomeLayoutDescriptor hl = home_layout_for_mode(mode);
    if (hl.responsive) {
        const ShellChromeMetrics cm = shell_chrome_metrics(ui);
        const int M = cm.margin_x + safe.left;
        const int cw = std::max(320, W - M - cm.margin_x - safe.right);
        const int bottom_lim = content_bottom_y(ui) - 14;
        const bool is_phone_port = (mode == LayoutMode::PhonePortrait);
        const bool is_phone_land = (mode == LayoutMode::PhoneLandscape);
        const int jump_cols = hl.jump_cols;
        const int gap = is_phone_port ? 14 : (is_phone_land ? 14 : 20);
        const int card_w = (cw - (jump_cols - 1) * gap) / jump_cols;
        const int card_h = is_phone_port ? std::min(228, card_w * 68 / 100)
                                         : (is_phone_land ? 220 : (card_w * 7 / 8));
        const int max_jump_slots = hl.max_jump_slots;
        const int heading_fs = is_phone_port ? 26 : (is_phone_land ? 24 : kTypeSection);

        ui.radial_wash(-32, 0, W + 64, H + 36,
                       kHomeAmbientCenterX, kHomeAmbientCenterY,
                       kHomeAmbientRadiusX, kHomeAmbientRadiusY,
                       kHomeAmbientDefault);

        const int head_y = cm.header_bottom + (is_phone_land ? 10 : (is_phone_port ? 14 : 24));
        const int cards_y = head_y + ui.line_height(heading_fs, Weight::Bold) + (is_phone_land ? 10 : 12);

        if (h.loading) {
            const float shimmer = motion::shimmer_phase(t, motion ? motion->tier : MotionTier::Fluid);
            ui.shimmer_rect(M, head_y, 200, heading_fs, 8, shimmer, kStage);
            for (int i = 0; i < max_jump_slots; ++i) {
                const int r = i / jump_cols, c = i % jump_cols;
                const int tx = M + c * (card_w + gap), ty = cards_y + r * (card_h + gap);
                if (ty + card_h > bottom_lim) break;
                ui.rounded(tx, ty, card_w, card_h, kRadiusTile, kCard);
                ui.shimmer_rect(tx, ty, card_w, card_h, kRadiusTile, shimmer - i * 0.06f, kStage);
            }
            draw_header(ui, sh, 1);
            return;
        }

        if (titles_n == 0 && lower_n == 0) {
            draw_header(ui, sh, 1);
            empty_panel(ui, Icon::Cloud, "Nothing here yet", "Cloud games and consoles will appear here.",
                        M, cards_y, cw, card_h);
            return;
        }

        ui.text(T("Jump back in"), M, head_y, heading_fs, kText, Weight::Bold);
        const bool has_recent_tile = hl.has_recent_tile(titles_n);
        const int shown_games = hl.jump_game_slots(titles_n);
        const int jump_slots = hl.jump_slot_count(titles_n);
        const int jump_focus_idx = (h.focus >= 1 && h.focus <= jump_slots) ? h.focus - 1 : -1;
        int jump_bottom = cards_y;

        if (titles_n == 0) {
            empty_panel(ui, Icon::Cloud, "No recently played games",
                        "Play a cloud game and it will appear here.", M, cards_y, cw, card_h);
            jump_bottom = cards_y + card_h;
        } else {
            int focus_slot = -1;
            for (int slot = 0; slot < jump_slots; ++slot) {
                const int r = slot / jump_cols, c = slot % jump_cols;
                const int tx = M + c * (card_w + gap), ty = cards_y + r * (card_h + gap);
                jump_bottom = std::max(jump_bottom, ty + card_h);
                if (h.focus >= 1 && jump_focus_idx == slot) {
                    focus_slot = slot;
                    continue;
                }
                if (has_recent_tile && slot == max_jump_slots - 1) {
                    const bool hov = ui.hover(hit::kHomeRecentlyPlayed, tx, ty, card_w, card_h);
                    home_recently_played_tile(ui, h.titles, tx, ty, card_w, card_h, false, hov,
                                              kStage, motion, t);
                } else if (slot < shown_games) {
                    const bool hov = ui.hover(hit::kTitleBase + slot, tx, ty, card_w, card_h);
                    home_jump_card_meta(ui, h.titles[static_cast<size_t>(slot)], tx, ty, card_w, card_h,
                                        false, hov, kStage, h.now_epoch, motion, t);
                }
            }
            if (focus_slot >= 0) {
                const int r = focus_slot / jump_cols, c = focus_slot % jump_cols;
                const int tx = M + c * (card_w + gap), ty = cards_y + r * (card_h + gap);
                if (has_recent_tile && focus_slot == max_jump_slots - 1) {
                    ui.hover(hit::kHomeRecentlyPlayed, tx, ty, card_w, card_h);
                    home_recently_played_tile(ui, h.titles, tx, ty, card_w, card_h, true, false,
                                              kStage, motion, t);
                } else {
                    ui.hover(hit::kTitleBase + focus_slot, tx, ty, card_w, card_h);
                    home_jump_card_meta(ui, h.titles[static_cast<size_t>(focus_slot)], tx, ty, card_w,
                                        card_h, true, false, kStage, h.now_epoch, motion, t);
                }
            }
        }

        // Lower shelf ("Your consoles" or featured cloud spotlight) cleanly bounded above bottom bar.
        const int lower_head_y = jump_bottom + (is_phone_land ? 18 : (is_phone_port ? 24 : 32));
        const int lower_y = lower_head_y + ui.line_height(heading_fs, Weight::Bold) + 12;
        if (lower_n > 0 && lower_y + 100 <= bottom_lim) {
            ui.text(T(consoles_n > 0 ? "Your consoles" : "Featured"), M, lower_head_y,
                    heading_fs, kText, Weight::Bold);
            const int avail_lower_h = bottom_lim - lower_y;
            const int lower_cols = hl.lower_cols;
            const int lw = (cw - (lower_cols - 1) * gap) / lower_cols;
            const int lh = is_phone_port ? std::min(122, avail_lower_h)
                                         : (is_phone_land ? std::min(220, avail_lower_h)
                                                          : std::min(300, avail_lower_h));
            const int shown_lower = hl.clamped_lower_count(lower_n);
            for (int i = 0; i < shown_lower; ++i) {
                const int r = i / lower_cols, c = i % lower_cols;
                const int lx = M + c * (lw + gap), ly = lower_y + r * (lh + gap);
                if (ly + lh > bottom_lim) break;
                const bool focused = h.focus == -4 && h.lower_focus == i;
                const bool show_foc = ds::show_focus_ring(ui, focused);
                const bool hov = ui.hover(hit::kConsoleCardBase + i, lx, ly, lw, lh);
                if (i < consoles_n) {
                    const auto &con = h.consoles[static_cast<size_t>(i)];
                    if (is_phone_port) {
                        ui.rounded(lx, ly, lw, lh, kRadiusCard, show_foc || hov ? kSurfaceRaised : kCard);
                        ui.rounded_outline(lx, ly, lw, lh, kRadiusCard, 1, Color{255, 255, 255, 24});
                        const int box_s = 68;
                        const int box_x = lx + 18;
                        const int box_y = ly + (lh - box_s) / 2;
                        const Color box_bg = (con.status == ConsoleStatus::Unavailable)
                                                 ? kSurfaceRaised
                                                 : Color{0, 135, 70, 44};
                        ui.rounded(box_x, box_y, box_s, box_s, 14, box_bg);
                        ui.icon(console_type_icon(con.type), box_x + box_s / 2, box_y + box_s / 2, 40,
                                (con.status == ConsoleStatus::Unavailable) ? kTextDim : kText);
                        const PowerInfo pi = pretty_power(ui, con.status);
                        const int tx = box_x + box_s + 16;
                        const int tw = lw - (tx - lx) - 44;
                        fit_optional(ui, con.name, "Xbox console", tx, ly + 28, 22, 16, tw, kText,
                                     Weight::Bold);
                        const Color dot_c = (con.status == ConsoleStatus::Online)
                                                ? kAccentHighlight
                                                : ((con.status == ConsoleStatus::Standby) ? kAccentBright
                                                                                          : kDividerSubtle);
                        const int sub_y = ly + 64;
                        const int sub_lh = ui.line_height(17, Weight::Regular);
                        ui.rounded(tx, sub_y + (sub_lh - 8) / 2, 8, 8, 4, dot_c);
                        fit_text_raw(ui, std::string(pi.label) + "  \xC2\xB7  " + console_type_label(con.type),
                                     tx + 14, sub_y, 17, 13, tw - 14, muted_color(ui), Weight::Regular);
                        ui.icon(Icon::ChevronRight, lx + lw - 24, ly + lh / 2, 20, muted_color(ui));
                        if (show_foc) ds::focus_ring(ui, lx, ly, lw, lh, kRadiusCard, 1.0f, kFocusRing);
                    } else {
                        wide_console_tile(ui, con, lx, ly, lw, lh, focused, hov, kStage, motion, t);
                    }
                } else {
                    wide_featured_tile(ui, h.featured[static_cast<size_t>(i - consoles_n)], lx, ly, lw, lh,
                                       focused, hov, kStage, motion, t);
                }
            }
        }
        draw_header(ui, sh, 1);
        return;
    }

    const int M_l = kHomeMargin + safe.left;
    const int M_r = kHomeMargin + safe.right;
    const int avail_w = std::max(320, W - M_l - M_r);
    const int row_base_w = kHomeColumns * kJumpCardW + (kHomeColumns - 1) * kJumpGap;  // 1760
    const int M = (avail_w > row_base_w) ? (M_l + (avail_w - row_base_w) / 2) : M_l;
    const int cw = std::min(avail_w, row_base_w);
    const int jump_w = (cw >= row_base_w) ? kJumpCardW
                                          : std::max(140, (cw - (kHomeColumns - 1) * kJumpGap) / kHomeColumns);
    const int jump_h = jump_w;
    const int lower_w = (cw >= row_base_w) ? kLowerCardW : std::max(320, (cw - kLowerGap) / 2);
    const int lower_h = (cw >= row_base_w) ? kLowerCardH : (lower_w * 9 / 16);

    const bool lower_focused = !h.loading && h.focus == -4 && lower_n > 0;
    const HomeTvVerticalLayout vlay = compute_home_tv_vertical_layout(H, jump_h, lower_h, lower_focused);
    const int scroll_y = vlay.scroll_y;

    // 2. Measured play.xbox.com atmospheric dithered radial ambient hero wash
    ui.radial_wash(-32, -scroll_y * 35 / 100, W + 64, H + 36,
                   kHomeAmbientCenterX, kHomeAmbientCenterY,
                   kHomeAmbientRadiusX, kHomeAmbientRadiusY,
                   kHomeAmbientDefault);

    // 3. Dark shimmer loading skeleton state
    if (h.loading) {
        const float shimmer = motion::shimmer_phase(t, motion ? motion->tier : MotionTier::Fluid);
        ui.shimmer_rect(M, vlay.jump_heading_y + 6, 244, 30, 8, shimmer, kStage);
        for (int i = 0; i < 6; i++) {
            const int tx = M + i * (jump_w + kJumpGap);
            const int r = (i == 5) ? kRadiusWide : kRadiusTile;
            ui.rounded(tx, vlay.jump_cards_y, jump_w, jump_h, r, kCard);
            ui.shimmer_rect(tx, vlay.jump_cards_y, jump_w, jump_h, r,
                            shimmer - static_cast<float>(i) * 0.06f, kStage);
        }
        for (int i = 0; i < 3; i++) {
            const int sx = M + i * (lower_w + kLowerGap);
            ui.rounded(sx, vlay.lower_tiles_y, lower_w, lower_h, kLowerCardRadius, kCard);
            ui.shimmer_rect(sx, vlay.lower_tiles_y, lower_w, lower_h, kLowerCardRadius,
                            shimmer - static_cast<float>(i) * 0.08f, kStage);
        }
        draw_header(ui, sh, 1);
        return;
    }

    if (titles_n == 0 && lower_n == 0) {
        draw_header(ui, sh, 1);
        empty_panel(ui, Icon::Cloud, "Nothing here yet", "Cloud games and consoles will appear here.", M,
                    vlay.jump_cards_y, cw, jump_h);
        return;
    }

    const bool has_recent_tile = titles_n > 5;
    const int shown_games = has_recent_tile ? 5 : titles_n;
    const int jump_slots = has_recent_tile ? 6 : titles_n;
    const int jump_focus_idx = (h.focus >= 1 && h.focus <= jump_slots) ? h.focus - 1 : -1;

    // 4. Row 1: "Jump back in" [M, jump_heading_y - scroll_y] + 5x square tiles + 6th 2x2 collage tile
    const int heading_y = vlay.jump_heading_y - scroll_y;
    const int card_y = vlay.jump_cards_y - scroll_y;
    if (heading_y + 40 > kHeaderHeight - 20) {
        ui.text(T("Jump back in"), M, heading_y, kTypeSection, kText, Weight::Bold);
    }

    if (titles_n == 0) {
        empty_panel(ui, Icon::Cloud, "No recently played games", "Play a cloud game and it will appear here.", M,
                    card_y, cw, jump_h);
    } else {
        int focus_slot = -1;
        for (int col = 0; col < shown_games; col++) {
            const int x = M + col * (jump_w + kJumpGap);
            const bool focused = h.focus >= 1 && jump_focus_idx == col;
            if (focused) {
                focus_slot = col;
                continue;
            }
            const bool hov = ui.hover(hit::kTitleBase + col, x, card_y, jump_w, jump_h);
            home_jump_card_meta(ui, h.titles[static_cast<size_t>(col)], x, card_y, jump_w, jump_h,
                                false, hov, kStage, h.now_epoch, motion, t);
        }
        if (has_recent_tile) {
            const int x = M + 5 * (jump_w + kJumpGap);
            const bool focused = h.focus >= 1 && jump_focus_idx == 5;
            if (focused) {
                focus_slot = 5;
            } else {
                const bool hov = ui.hover(hit::kHomeRecentlyPlayed, x, card_y, jump_w, jump_h);
                home_recently_played_tile(ui, h.titles, x, card_y, jump_w, jump_h, false, hov,
                                          kStage, motion, t);
            }
        }

        // Draw Row 2 unfocused items before Row 1 focused halo, or draw Row 2 after so focused item is always on top
        if (lower_n > 0 && !lower_focused) {
            const int tile_y = vlay.lower_tiles_y - scroll_y;
            const int pitch = lower_w + kLowerGap;
            for (int i = 0; i < lower_n; i++) {
                const int x = M + i * pitch;
                if (x >= W) break;
                const int x0 = std::max(0, x);
                const int x1 = std::min(W, x + lower_w);
                const bool hov = (x1 > x0) && ui.hover(hit::kConsoleCardBase + i, x0, tile_y, x1 - x0, lower_h);
                if (i < consoles_n) {
                    wide_console_tile(ui, h.consoles[static_cast<size_t>(i)], x, tile_y, lower_w,
                                      lower_h, false, hov, kStage, motion, t);
                } else {
                    wide_featured_tile(ui, h.featured[static_cast<size_t>(i - consoles_n)], x, tile_y,
                                       lower_w, lower_h, false, hov, kStage, motion, t);
                }
            }
        }

        // Draw focused Row 1 tile + soft white halo ON TOP of neighbors
        if (focus_slot >= 0) {
            const int x = M + focus_slot * (jump_w + kJumpGap);
            if (focus_slot == 5 && has_recent_tile) {
                ui.hover(hit::kHomeRecentlyPlayed, x, card_y, jump_w, jump_h);
                home_recently_played_tile(ui, h.titles, x, card_y, jump_w, jump_h, true, false,
                                          kStage, motion, t);
            } else {
                ui.hover(hit::kTitleBase + focus_slot, x, card_y, jump_w, jump_h);
                home_jump_card_meta(ui, h.titles[static_cast<size_t>(focus_slot)], x, card_y, jump_w,
                                    jump_h, true, false, kStage, h.now_epoch, motion, t);
            }
        }
    }

    // 5. Row 2 when focused (scrolled up by 200px to y=612 at 1080p, adapted cleanly at scaled heights)
    if (lower_n > 0 && (lower_focused || titles_n == 0)) {
        const int tile_y = vlay.lower_tiles_y - scroll_y;
        const int pitch = lower_w + kLowerGap;
        const int scroll_x = tv::art::home_lower_shelf_scroll_x(
            h.focus, h.lower_focus, lower_n, W, M, lower_w, kLowerGap);
        auto hover_clipped = [&](int id, int x) {
            const int x0 = std::max(0, x);
            const int x1 = std::min(W, x + lower_w);
            if (x1 <= x0) return false;
            return ui.hover(id, x0, tile_y, x1 - x0, lower_h);
        };
        auto draw_lower_item = [&](int i, int x, bool focused, bool hov) {
            if (i < consoles_n) {
                wide_console_tile(ui, h.consoles[static_cast<size_t>(i)], x, tile_y, lower_w,
                                  lower_h, focused, hov, kStage, motion, t);
            } else {
                wide_featured_tile(ui, h.featured[static_cast<size_t>(i - consoles_n)], x, tile_y,
                                   lower_w, lower_h, focused, hov, kStage, motion, t);
            }
        };
        int focus_idx_draw = -1;
        for (int i = 0; i < lower_n; i++) {
            const int x = M + i * pitch - scroll_x;
            if (x + lower_w <= 0 || x >= W) continue;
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

    // 6. Subtle top backdrop fade behind Header when scrolled so scrolled tiles tuck cleanly underneath
    if (scroll_y > 8) {
        ui.vertical_scrim(0, 0, W, kHeaderGradientH, 0.0f, 0.65f, 1.0f, 220, 140, 0);
    }

    // 7. Persistent Top Shell Header [0, 0, 1920, 129]
    draw_header(ui, sh, 1);
    (void)H;
}

uint64_t home_backdrop_key(Ui &ui, const Home &h, const Shell &sh) {
    uint64_t k = backdrop_base_key(ui);
    hash_shell_header(k, sh);

    const int titles_n = static_cast<int>(h.titles.size());
    const int consoles_n = static_cast<int>(h.consoles.size());
    const int featured_n = static_cast<int>(h.featured.size());
    const int lower_n = consoles_n + featured_n;
    hash_mix(k, h.loading ? 1u : 0u);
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
    const HomeLayoutDescriptor hl = home_layout_for_mode(ui.layout_mode());
    if (hl.responsive) {
        const int end = std::min(titles_n, hl.jump_collage_limit(titles_n));
        for (int i = 0; i < end; i++) hash_title_tile(k, h.titles[static_cast<size_t>(i)]);
        const int shown_lower = hl.clamped_lower_count(lower_n);
        for (int i = 0; i < shown_lower; i++) {
            if (i < consoles_n) hash_console_tile(k, h.consoles[static_cast<size_t>(i)]);
            else hash_title_tile(k, h.featured[static_cast<size_t>(i - consoles_n)]);
        }
    } else {
        const int end = std::min(titles_n, 9);
        for (int i = 0; i < end; i++) hash_title_tile(k, h.titles[static_cast<size_t>(i)]);

        const int pitch = kLowerCardW + kLowerGap;
        const int scroll_x = tv::art::home_lower_shelf_scroll_x(
            h.focus, h.lower_focus, lower_n, ui.width(), kHomeMargin, kLowerCardW, kLowerGap);
        hash_mix(k, static_cast<uint64_t>(scroll_x));
        for (int i = 0; i < lower_n; i++) {
            const int x = kHomeMargin + i * pitch - scroll_x;
            if (x + kLowerCardW <= 0 || x >= ui.width()) continue;
            if (i < consoles_n) hash_console_tile(k, h.consoles[static_cast<size_t>(i)]);
            else hash_title_tile(k, h.featured[static_cast<size_t>(i - consoles_n)]);
        }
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
    draw_shell_overlay(ui, sh, t, op, motion ? motion->tier : MotionTier::Fluid);
}

}  // namespace xs::screens
