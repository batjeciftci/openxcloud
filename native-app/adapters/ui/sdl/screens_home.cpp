// screens_home
#include "adapters/ui/sdl/screens_internal.hpp"
#include "adapters/ui/sdl/design_system.hpp"
#include <algorithm>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// Home: full-bleed hero, "Jump back in" portrait cards, lower landscape tiles
// ---------------------------------------------------------------------------------------------
int hero_index(const Home &h) {
    const int n = static_cast<int>(h.titles.size());
    if (n > 0) {
        if (h.focus >= 1 && h.focus <= n) return h.focus - 1;
        if (h.focus == -4 && h.consoles.empty() && !h.featured.empty()) return -1;
        int idx = std::clamp(h.saved_jump_focus - 1, 0, n - 1);
        return idx;
    }
    return -1;
}

const TitleTile *hero_tile(const Home &h) {
    if (h.focus == -4 && h.consoles.empty() && !h.featured.empty())
        return &h.featured[static_cast<size_t>(std::clamp(h.lower_focus, 0,
                                                           static_cast<int>(h.featured.size()) - 1))];
    int idx = hero_index(h);
    if (idx >= 0 && idx < static_cast<int>(h.titles.size())) return &h.titles[static_cast<size_t>(idx)];
    return nullptr;
}

void home_status_icon(Ui &ui, int right_x, int bottom_y, bool cloud_playable) {
    const int s = scaled(22);
    const int x = right_x - s, y = bottom_y - s;
    ui.rounded(x, y, s, s, s / 2, Color{0, 0, 0, 118});
    ui.icon(cloud_playable ? Icon::Controller : Icon::Warning, x + s / 2, y + s / 2, scaled(12),
            Color{255, 255, 255, 228});
}

void home_jump_card(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                    Color base_bg, MotionState *motion, double time_s) {
    const bool fluid = motion && motion->is_fluid(time_s);
    const float fp = focused ? (fluid ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const Color ring = t.badges.cloud_playable ? kAccent : kText;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kHomeCardRadius, fp, ring, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;
    art_rounded(ui, t.art, cx, cy, cw, ch, r, base_bg, Icon::Cloud, motion, time_s);
    const int pad = scaled(12);
    const int badge_h = scaled(24);
    draw_tile_badge(ui, t.badges, cx + pad, cy + ch - pad - badge_h, badge_h);
    home_status_icon(ui, cx + cw - pad, cy + ch - pad, t.badges.cloud_playable);
    if (focused && t.badges.cloud_playable) play_chip(ui, cx + pad, cy + pad, scaled(34));
}

void console_tile(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, bool focused, bool hovered,
                  Color base_bg, MotionState *motion, double time_s) {
    const bool fluid = motion && motion->is_fluid(time_s);
    const float fp = focused ? (fluid ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kHomeCardRadius, fp, kAccent, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;
    const int art_h = std::max(scaled(40), ch - kLowerFooterH);
    ui.rounded(cx, cy, cw, ch, r, kSurface);
    ui.gradient(cx, cy, cw, art_h, Color{48, 52, 59, 255}, Color{27, 29, 34, 255}, false);
    const int icon_sz = w > kJumpCardW + scaled(40) ? scaled(148) : scaled(88);
    ui.icon(console_type_icon(c.type), cx + cw / 2, cy + art_h / 2, icon_sz, focused ? kText : kTextSoft);
    const int footer_y = cy + art_h;
    ui.fill(cx, footer_y, cw, ch - art_h, kSurfaceRaised);
    const PowerInfo pi = pretty_power(ui, c.status);
    status_dot(ui, pi.color, cx + cw - scaled(20), footer_y + scaled(24), scaled(4));
    fit_optional(ui, c.name, "Xbox console", cx + scaled(16), footer_y + scaled(10), scaled(19), scaled(14),
                 cw - scaled(48), kText, Weight::Bold);
    fit_text(ui, console_type_label(c.type), cx + scaled(16), footer_y + scaled(38), scaled(16), scaled(12),
             cw - scaled(32), muted_color(ui), Weight::Regular);
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (focused) play_chip(ui, cx + scaled(12), cy + scaled(12), scaled(34));
}

void featured_tile(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                   Color base_bg, MotionState *motion, double time_s) {
    const bool fluid = motion && motion->is_fluid(time_s);
    const float fp = focused ? (fluid ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const Color ring = t.badges.cloud_playable ? kAccent : kText;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kHomeCardRadius, fp, ring, fluid, hovered, base_bg);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;
    const int art_h = std::max(scaled(40), ch - kLowerFooterH);
    ui.rounded(cx, cy, cw, ch, r, kSurface);
    if (t.hero_art) {
        const float ha =
            fluid ? motion->art_fades.sample(reinterpret_cast<uintptr_t>(t.hero_art), time_s, motion->tier)
                  : 1.0f;
        const uint8_t alpha_u8 = static_cast<uint8_t>(std::lround(motion::clamp01(ha) * 255.0f));
        if (alpha_u8 < 255) ds::shimmer_tile(ui, cx, cy, cw, art_h, 0, time_s, fluid, base_bg);
        ui.image_cover_alpha(t.hero_art, cx, cy, cw, art_h, alpha_u8);
    } else {
        ds::shimmer_tile(ui, cx, cy, cw, art_h, 0, time_s, fluid, base_bg);
        if (t.art) {
            const int th = std::max(scaled(40), art_h - scaled(28));
            const int tw = std::min(th * 2 / 3, cw - scaled(40));
            const int ax = cx + (cw - tw) / 2, ay = cy + (art_h - th) / 2;
            const int fp_pad = scaled(6);
            ui.rounded(ax - fp_pad, ay - fp_pad, tw + 2 * fp_pad, th + 2 * fp_pad, kRadiusSm,
                       kSurfaceRaised);
            art_rounded(ui, t.art, ax, ay, tw, th, kRadiusXs, kSurfaceRaised, Icon::Cloud, motion, time_s);
        } else {
            ui.icon(Icon::Cloud, cx + cw / 2, cy + art_h / 2, std::min(cw, art_h) * 26 / 100, muted_color(ui));
        }
    }
    const int pad = scaled(12);
    const int badge_h = scaled(24);
    draw_tile_badge(ui, t.badges, cx + pad, cy + art_h - pad - badge_h, badge_h);
    home_status_icon(ui, cx + cw - pad, cy + art_h - pad, t.badges.cloud_playable);
    const int footer_y = cy + art_h;
    ui.fill(cx, footer_y, cw, ch - art_h, kSurfaceRaised);
    fit_optional(ui, t.name, "Cloud game", cx + scaled(16),
                 vcenter(ui, footer_y, ch - art_h, scaled(19), Weight::Bold), scaled(19), scaled(14),
                 cw - scaled(32), kText, Weight::Bold);
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (focused && t.badges.cloud_playable) play_chip(ui, cx + pad, cy + pad, scaled(34));
}

void empty_panel(Ui &ui, Icon icon, const char *title, const char *line, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    ds::sheet_panel(ui, x, y, w, h, kRadiusPanel, alpha(kSurface, 210), 0);
    const int cy = y + h / 2;
    ui.icon(icon, x + w / 2, cy - scaled(56), scaled(44), muted_color(ui));
    fit_text(ui, T(title), x + w / 2, cy - scaled(14), kTypeSection, scaled(20), w - scaled(100), kText,
             Weight::Bold, Align::Center);
    draw_wrapped(ui, T(line), x + w / 2, cy + scaled(30), scaled(19), std::min(w - scaled(140), scaled(820)),
                 scaled(4), muted_color(ui), Weight::Regular, Align::Center, 2);
}

void home_contents(Ui &ui, const Home &h, const Shell &sh, bool draw_hints,
                   MotionState *motion, double t) {
    (void)draw_hints;  // Reference Home is an uncluttered canvas; overlays keep their own hints.
    const int W = ui.width(), H = ui.height();
    const int M = kHomeMargin;
    const int cw = W - 2 * M;

    // Backdrop: full-bleed 16:9 hero with smooth alpha crossfade (full-opacity prev under fading cur).
    const TitleTile *hero = hero_tile(h);
    SDL_Texture *bg_art = hero ? hero->hero_art : nullptr;
    const int hero_fade_y = kJumpHeadingY + scaled(22);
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
        ui.gradient(0, scaled(140), W, hero_fade_y - scaled(140), alpha(kBase, 0), kBase, false);
        ui.fill(0, hero_fade_y, W, H - hero_fade_y, kBase);
    } else {
        ui.clear(kBase);
    }

    draw_header(ui, sh, 1);

    const int titles_n = static_cast<int>(h.titles.size());
    const bool has_consoles = !h.consoles.empty();
    const bool has_featured = !h.featured.empty();
    const int lower_n = has_consoles ? static_cast<int>(h.consoles.size())
                                     : (has_featured ? static_cast<int>(h.featured.size()) : 0);
    const int jump_focus_idx = (h.focus >= 1 && h.focus <= titles_n) ? h.focus - 1 : -1;
    const int saved_idx = std::clamp(std::max(1, h.saved_jump_focus) - 1, 0, std::max(0, titles_n - 1));
    const int page = (jump_focus_idx >= 0 ? jump_focus_idx : saved_idx) / kJumpPerPage;

    if (titles_n == 0 && lower_n == 0) {
        empty_panel(ui, Icon::Cloud, "Nothing here yet", "Cloud games and consoles will appear here.", M,
                    kJumpCardsY, cw, kJumpCardH);
        return;
    }

    // Jump back in: square art-only cards in the shared five-column grid with symmetric gutters.
    const int jhw = ui.text(T("Jump back in"), M, kJumpHeadingY, kTypeHeading, kText, Weight::Bold);
    if (jump_focus_idx >= 0 && jump_focus_idx < titles_n && h.now_epoch > 0) {
        const auto &ft = h.titles[static_cast<size_t>(jump_focus_idx)];
        const std::string rel = format_relative_played_ui(ft.last_played_epoch, h.now_epoch);
        if (!rel.empty()) {
            const std::string meta = (ft.name.empty() ? std::string() : ft.name + " \xC2\xB7 ") + rel;
            const int hy = vcenter(ui, kJumpHeadingY, ui.line_height(kTypeHeading, Weight::Bold),
                                   kTypeSmall, Weight::Regular);
            fit_text_raw(ui, meta, M + jhw + scaled(18), hy, kTypeSmall, scaled(13),
                         std::max(scaled(120), cw - jhw - scaled(24)), muted_color(ui), Weight::Regular);
        }
    }
    const int card_y = kJumpCardsY;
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
            home_jump_card(ui, h.titles[static_cast<size_t>(i)], x, card_y, kJumpCardW, kJumpCardH, false, hov,
                           kBase, motion, t);
        }
        if (focus_local >= 0) {
            const int i = start + focus_local;
            const int x = M + focus_local * (kJumpCardW + kJumpGap);
            ui.hover(hit::kTitleBase + i, x, card_y, kJumpCardW, kJumpCardH);
            home_jump_card(ui, h.titles[static_cast<size_t>(i)], x, card_y, kJumpCardW, kJumpCardH, true, false,
                           kBase, motion, t);
        }
    }

    if (lower_n <= 0) return;

    // Lower row: one double-width primary card plus up to three single cards in the same grid.
    ui.text(has_consoles ? T("Your consoles") : T("Play with Game Pass"), M, kLowerHeadingY, kTypeHeading, kText,
            Weight::Bold);
    const int tile_y = kLowerTilesY;
    const int lp = std::max(0, h.lower_focus) / kLowerPerPage;
    const int lstart = lp * kLowerPerPage;
    const int lend = std::min(lower_n, lstart + kLowerPerPage);
    int focus_local = -1;
    for (int i = lstart; i < lend; i++) {
        const int local = i - lstart;
        const int col = local == 0 ? 0 : local + 1;
        const int w = local == 0 ? (kJumpCardW * 2 + kJumpGap) : kJumpCardW;
        const int x = M + col * (kJumpCardW + kJumpGap);
        const bool focused = h.focus == -4 && h.lower_focus == i;
        if (focused) {
            focus_local = local;
            continue;
        }
        const bool hov = ui.hover(hit::kConsoleCardBase + i, x, tile_y, w, kLowerTileH);
        if (has_consoles)
            console_tile(ui, h.consoles[static_cast<size_t>(i)], x, tile_y, w, kLowerTileH, false, hov, kBase,
                         motion, t);
        else
            featured_tile(ui, h.featured[static_cast<size_t>(i)], x, tile_y, w, kLowerTileH, false, hov, kBase,
                          motion, t);
    }
    if (focus_local >= 0) {
        const int i = lstart + focus_local;
        const int col = focus_local == 0 ? 0 : focus_local + 1;
        const int w = focus_local == 0 ? (kJumpCardW * 2 + kJumpGap) : kJumpCardW;
        const int x = M + col * (kJumpCardW + kJumpGap);
        ui.hover(hit::kConsoleCardBase + i, x, tile_y, w, kLowerTileH);
        if (has_consoles)
            console_tile(ui, h.consoles[static_cast<size_t>(i)], x, tile_y, w, kLowerTileH, true, false, kBase,
                         motion, t);
        else
            featured_tile(ui, h.featured[static_cast<size_t>(i)], x, tile_y, w, kLowerTileH, true, false, kBase,
                          motion, t);
    }

    if (draw_hints) {
        const bool card_focused =
            !sh.header_focused && ((h.focus >= 1 && h.focus <= titles_n) ||
                                   (h.focus == -4 && !has_consoles && has_featured));
        if (card_focused) {
            const char *ok = sh.hint_pad ? "A" : "OK";
            const char *quick = sh.hint_pad ? "X" : "PLAY";
            const Hint hints[] = {{ok, "Details"}, {quick, "Quick play"}};
            footer_hints(ui, hints, 2, true);
        }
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

    const int lp = std::max(0, h.lower_focus) / kLowerPerPage;
    const int lstart = lp * kLowerPerPage;
    const int lend = std::min(lower_n, lstart + kLowerPerPage);
    if (has_consoles) {
        for (int i = lstart; i < lend; i++) hash_console_tile(k, h.consoles[static_cast<size_t>(i)]);
    } else if (has_featured) {
        for (int i = lstart; i < lend; i++) hash_title_tile(k, h.featured[static_cast<size_t>(i)]);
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
