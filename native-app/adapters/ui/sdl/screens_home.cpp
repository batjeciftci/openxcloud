// 1:1 Xbox TV (XDS) OLED Home screen: full-bleed hero backdrop fading into #000000, clean
// 6-column 280x280 "Jump back in" square grid (x=80..1840), and wide 724x407 16:9 landscape
// lower shelf with smooth vertical focus reveal.
#include "adapters/ui/sdl/design_system.hpp"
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
        if (h.focus >= 1 && h.focus <= n) return h.focus - 1;
        if (h.focus == -4 && h.consoles.empty() && !h.featured.empty()) return -1;
        return std::clamp(h.saved_jump_focus - 1, 0, n - 1);
    }
    return -1;
}

const TitleTile *hero_tile(const Home &h) {
    if (h.focus == -4 && h.consoles.empty() && !h.featured.empty())
        return &h.featured[static_cast<size_t>(std::clamp(h.lower_focus, 0,
                                                           static_cast<int>(h.featured.size()) - 1))];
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
    const int pad = 16;
    const bool has_badge =
        t.badges.game_pass || t.badges.ea_play || t.badges.ubisoft_plus || !t.badges.cloud_playable;
    if (t.art) {
        // Edge-to-edge box art: no scrim or white title over the game's own cover logo.
        const int edge = scaled(12);
        const int tag_h = scaled(24);
        const int tag_y = cy + ch - edge - tag_h;
        int badge_right = 0;
        if (has_badge) {
            const int bx = cx + edge;
            badge_right = bx + draw_tile_badge(ui, t.badges, bx, tag_y, tag_h, true);
        }
        if (!rel.empty()) {
            const int pad_x = scaled(9);
            const int right = cx + cw - edge;
            const int max_w = right - (has_badge ? badge_right + scaled(8) : cx + edge);
            if (max_w >= scaled(44)) {
                const int pw = std::min(ui.measure_raw(rel, kTypeBadge, Weight::Bold) + 2 * pad_x, max_w);
                const int px = right - pw;
                ui.rounded(px, tag_y, pw, tag_h, tag_h / 2, alpha(kStage, 210));
                fit_text_raw(ui, rel, px + pw / 2, vcenter(ui, tag_y, tag_h, kTypeBadge, Weight::Bold),
                             kTypeBadge, scaled(11), pw - 2 * pad_x, kTextSoft, Weight::Bold, Align::Center);
            }
        }
    } else {
        // Placeholder fallback: dark card surface with readable title and consistent dark bottom-left badge.
        const int scrim_h = ch * 58 / 100;
        ui.gradient(cx, cy + ch - scrim_h, cw, scrim_h, Color{0, 0, 0, 0}, Color{0, 0, 0, 224}, false);
        const int edge = scaled(12);
        const int tag_h = scaled(24);
        const int tag_y = cy + ch - edge - tag_h;
        const bool has_footer_row = has_badge || !rel.empty();
        int badge_right = 0;
        if (has_badge) {
            const int bx = cx + edge;
            badge_right = bx + draw_tile_badge(ui, t.badges, bx, tag_y, tag_h, true);
        }
        if (!rel.empty()) {
            const int pad_x = scaled(9);
            const int right = cx + cw - edge;
            const int max_w = right - (has_badge ? badge_right + scaled(8) : cx + edge);
            if (max_w >= scaled(44)) {
                const int pw = std::min(ui.measure_raw(rel, kTypeBadge, Weight::Bold) + 2 * pad_x, max_w);
                const int px = right - pw;
                ui.rounded(px, tag_y, pw, tag_h, tag_h / 2, alpha(kStage, 210));
                fit_text_raw(ui, rel, px + pw / 2, vcenter(ui, tag_y, tag_h, kTypeBadge, Weight::Bold),
                             kTypeBadge, scaled(11), pw - 2 * pad_x, kTextSoft, Weight::Bold, Align::Center);
            }
        }
        const std::string name = t.name.empty() ? std::string(T("Cloud game")) : t.name;
        const int text_w = cw - 2 * pad;
        auto lines = wrap_lines(ui, name, kTypeTitle, text_w, Weight::Bold);
        const int shown_lines = std::min<int>(2, lines ? static_cast<int>(lines->size()) : 1);
        const int title_lh = ui.line_height(kTypeTitle, Weight::Bold);
        const int title_block_h = shown_lines * title_lh + std::max(0, shown_lines - 1) * 2;
        const int bottom_y = has_footer_row ? (tag_y - scaled(8)) : (cy + ch - pad);
        const int title_y = bottom_y - title_block_h;
        draw_wrapped(ui, name, cx + pad, title_y, kTypeTitle, text_w, 2, kText, Weight::Bold, Align::Left, 2);
    }

    // Re-mask rounded corners after scrim, then draw crisp 3px #FFFFFF outer focus outline.
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (focused) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

namespace {
void wide_console_tile(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, bool focused, bool hovered,
                       Color base_bg, MotionState *motion, double time_s) {
    const bool fluid = motion && motion->is_fluid(time_s);
    const float fp = focused ? (fluid ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kLowerCardRadius, fp, kFocusRing, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    console_card_backdrop(ui, c, cx, cy, cw, ch, r, 164,
                          focused ? kText : Color{255, 255, 255, 205});
    ui.gradient(cx, cy + ch * 36 / 100, cw, ch - ch * 36 / 100, Color{0, 0, 0, 0}, Color{0, 0, 0, 215},
                false);

    const PowerInfo pi = pretty_power(ui, c.status);
    const int pill_h = 30;
    const int pill_w = 28 + ui.measure(pi.label, kTypeMeta, Weight::Bold) + 18;
    ui.rounded(cx + 28, cy + 24, pill_w, pill_h, kRadiusPill, Color{0, 0, 0, 165});
    status_dot(ui, pi.color, cx + 28 + 16, cy + 24 + pill_h / 2, 5);
    ui.text(pi.label, cx + 28 + 30, vcenter(ui, cy + 24, pill_h, kTypeMeta, Weight::Bold), kTypeMeta,
            pi.color, Weight::Bold);

    fit_optional(ui, c.name, "Xbox console", cx + 28, cy + ch - 96, kTypeSection, 22, cw - 56, kText,
                 Weight::Bold);
    fit_text(ui, console_type_label(c.type) + std::string("  \xC2\xB7  ") + T("Remote play"), cx + 28,
             cy + ch - 52, kTypeMeta, 16, cw - 56, muted_color(ui), Weight::Regular);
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
    ui.gradient(cx, cy + ch / 3, cw, ch - ch / 3, Color{0, 0, 0, 0}, Color{0, 0, 0, 230}, false);
    draw_tile_badge(ui, t.badges, cx + 28, cy + 24, 26);
    fit_optional(ui, t.name, "Cloud game", cx + 28, cy + ch - 96, kTypeSection, 22, cw - 56, kText,
                 Weight::Bold);
    const std::string sub = !t.publisher.empty() ? t.publisher : std::string(T("Cloud Gaming"));
    fit_text_raw(ui, sub, cx + 28, cy + ch - 52, kTypeMeta, 16, cw - 56, muted_color(ui), Weight::Regular);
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
        // Left + bottom dramatic scrims melting seamlessly into pure OLED #000000.
        ui.gradient(0, 0, W * 58 / 100, H, alpha(kStage, 150), alpha(kStage, 0), true);
        ui.gradient(0, 260, W, 160, alpha(kStage, 0), kStage, false);
        ui.fill(0, 420, W, H - 420, kStage);
    } else {
        ui.clear(kStage);
    }

    const int titles_n = static_cast<int>(h.titles.size());
    const bool has_consoles = !h.consoles.empty();
    const bool has_featured = !h.featured.empty();
    const int lower_n = has_consoles ? static_cast<int>(h.consoles.size())
                                     : (has_featured ? static_cast<int>(h.featured.size()) : 0);
    const int jump_focus_idx = (h.focus >= 1 && h.focus <= titles_n) ? h.focus - 1 : -1;
    const int saved_idx = std::clamp(std::max(1, h.saved_jump_focus) - 1, 0, std::max(0, titles_n - 1));
    const int page = (jump_focus_idx >= 0 ? jump_focus_idx : saved_idx) / kJumpPerPage;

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

    // Row 1: "Jump back in" (heading x=80, y=432, 6 square 280x280 cards at y=496, gap=16).
    const int row1_head_y = kJumpHeadingY - row1_shift;
    const int card_y = kJumpCardsY - row1_shift;
    if (!lower_focused) {
        ui.text(T("Jump back in"), M, row1_head_y, kTypeSection, kText, Weight::Bold);
    }
    if (titles_n == 0) {
        empty_panel(ui, Icon::Cloud, "No recently played games", "Play a cloud game and it will appear here.", M,
                    card_y, cw, kJumpCardH);
    } else {
        const int start = page * kJumpPerPage;
        const int end = std::min(titles_n, start + kJumpPerPage);
        int focus_local = -1;
        for (int i = start; i < end; i++) {
            const int col = i - start;
            const int x = M + col * (kJumpCardW + kJumpGap);
            const bool focused = h.focus >= 1 && jump_focus_idx == i;
            if (focused) {
                focus_local = col;
                continue;
            }
            const bool hov = ui.hover(hit::kTitleBase + i, x, card_y, kJumpCardW, kJumpCardH);
            home_jump_card_meta(ui, h.titles[static_cast<size_t>(i)], x, card_y, kJumpCardW, kJumpCardH,
                                false, hov, kStage, h.now_epoch, motion, t);
        }
        if (focus_local >= 0) {
            const int i = start + focus_local;
            const int x = M + focus_local * (kJumpCardW + kJumpGap);
            ui.hover(hit::kTitleBase + i, x, card_y, kJumpCardW, kJumpCardH);
            home_jump_card_meta(ui, h.titles[static_cast<size_t>(i)], x, card_y, kJumpCardW, kJumpCardH,
                                true, false, kStage, h.now_epoch, motion, t);
        }
    }

    // Smoothly dim scrolled Row 1 behind the header with zero horizontal seam.
    if (lower_focused) {
        ui.gradient(0, 0, W, 500, alpha(kStage, 235), alpha(kStage, 0), false);
    }

    // Row 2: Wide 16:9 landscape shelf (724x407, gap=16, x=80, 820, 1560 at rest; card 2 peeks).
    if (lower_n > 0) {
        const int tile_y = row2_y;
        if (lower_focused) {
            ui.text(has_consoles ? T("Your consoles") : T("Play with Game Pass"), M, tile_y - 52,
                    kTypeSection, kText, Weight::Bold);
        }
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
            if (has_consoles)
                wide_console_tile(ui, h.consoles[static_cast<size_t>(i)], x, tile_y, kLowerCardW,
                                  kLowerCardH, false, hov, kStage, motion, t);
            else
                wide_featured_tile(ui, h.featured[static_cast<size_t>(i)], x, tile_y, kLowerCardW,
                                   kLowerCardH, false, hov, kStage, motion, t);
        }
        if (focus_idx_draw >= 0) {
            const int x = M + focus_idx_draw * pitch - scroll_x;
            hover_clipped(hit::kConsoleCardBase + focus_idx_draw, x);
            if (has_consoles)
                wide_console_tile(ui, h.consoles[static_cast<size_t>(focus_idx_draw)], x, tile_y, kLowerCardW,
                                  kLowerCardH, true, false, kStage, motion, t);
            else
                wide_featured_tile(ui, h.featured[static_cast<size_t>(focus_idx_draw)], x, tile_y, kLowerCardW,
                                   kLowerCardH, true, false, kStage, motion, t);
        }
    }

    draw_header(ui, sh, 1);

    if (draw_hints && lower_focused) {
        const char *ok = sh.hint_pad ? "A" : "OK";
        const Hint hints[] = {{ok, has_consoles ? "Play" : "Details"}, {"UP", "Jump back in"}};
        footer_hints(ui, hints, 2, true);
    } else if (draw_hints && titles_n > 0 && h.focus >= 1) {
        const char *ok = sh.hint_pad ? "A" : "OK";
        const char *play = sh.hint_pad ? "X" : "PLAY";
        const Hint hints[] = {{ok, "Details"}, {play, "Play"}};
        footer_hints(ui, hints, 2, true);
    }
}

uint64_t home_backdrop_key(Ui &ui, const Home &h, const Shell &sh) {
    uint64_t k = backdrop_base_key(ui);
    hash_shell_header(k, sh);

    const int titles_n = static_cast<int>(h.titles.size());
    const bool has_consoles = !h.consoles.empty();
    const bool has_featured = !h.featured.empty();
    const int lower_n = has_consoles ? static_cast<int>(h.consoles.size())
                                     : (has_featured ? static_cast<int>(h.featured.size()) : 0);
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
    const int jump_focus_idx = (h.focus >= 1 && h.focus <= titles_n) ? h.focus - 1 : -1;
    const int saved_idx = std::clamp(std::max(1, h.saved_jump_focus) - 1, 0, std::max(0, titles_n - 1));
    const int page = (jump_focus_idx >= 0 ? jump_focus_idx : saved_idx) / kJumpPerPage;
    const int start = page * kJumpPerPage;
    const int end = std::min(titles_n, start + kJumpPerPage);
    for (int i = start; i < end; i++) hash_title_tile(k, h.titles[static_cast<size_t>(i)]);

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
        if (has_consoles) hash_console_tile(k, h.consoles[static_cast<size_t>(i)]);
        else if (has_featured) hash_title_tile(k, h.featured[static_cast<size_t>(i)]);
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