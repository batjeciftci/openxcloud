// 1:1 Xbox TV (XDS) OLED Remote Play (Consoles) screen: 80px margins, 32px Bold heading,
// 3-column 576x416 (radius 16px, #1E2023) console cards, and clean 3-step onboarding with
// #008746 h=64 r=16 Refresh CTA and 3px #FFFFFF outer focus ring.
#include "adapters/ui/sdl/design_system.hpp"
#include "adapters/ui/sdl/screens_internal.hpp"
#include "core/application/shell_focus.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

void console_card_backdrop(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, int r,
                           int icon_size, Color icon_color) {
    Color tint{26, 30, 36, 255};
    Color glow_color{255, 255, 255, 22};
    if (c.status == ConsoleStatus::Online) {
        tint = Color{16, 48, 30, 255};
        glow_color = Color{0, 135, 70, 78};
    } else if (c.status == ConsoleStatus::Standby) {
        tint = Color{42, 34, 20, 255};
        glow_color = Color{255, 185, 0, 48};
    }
    ui.rounded(x, y, w, h, r, Color{20, 22, 26, 255});
    ui.gradient(x, y, w, h, tint, Color{20, 22, 26, 255}, false);
    ui.glow(x + w / 2, y + h * 44 / 100, w * 44 / 100, h * 44 / 100, glow_color);
    ui.icon(console_type_icon(c.type), x + w / 2, y + h * 44 / 100, icon_size, icon_color);
}

void console_card(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, bool focused, bool hovered,
                  Color base_bg, MotionState *motion, double time_s) {
    const bool fluid = motion && motion->is_fluid(time_s);
    const float fp = focused ? (fluid ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kRadiusCard, fp, kFocusRing, fluid, hovered, base_bg, false);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    const int art_h = 264;
    console_card_backdrop(ui, c, cx, cy, cw, ch, r, 132,
                          focused ? kText : Color{255, 255, 255, 210});
    ui.gradient(cx, cy + ch * 52 / 100, cw, ch - ch * 52 / 100, Color{0, 0, 0, 0}, Color{0, 0, 0, 190},
                false);

    const PowerInfo pi = pretty_power(ui, c.status);
    const int pill_h = 32, pill_pad = 14, pill_dot = 8, pill_gap = 8;
    const int pill_w = 2 * pill_pad + pill_dot + pill_gap + ui.measure(pi.label, kTypeMeta, Weight::Bold);
    ui.rounded(cx + 20, cy + 20, pill_w, pill_h, kRadiusPill, alpha(kStage, 180));
    status_dot(ui, pi.color, cx + 20 + pill_pad + pill_dot / 2, cy + 20 + pill_h / 2, pill_dot / 2);
    ui.text(pi.label, cx + 20 + pill_pad + pill_dot + pill_gap,
            vcenter(ui, cy + 20, pill_h, kTypeMeta, Weight::Bold), kTypeMeta, pi.color, Weight::Bold);

    const int tx = cx + 24;
    fit_optional(ui, c.name, "Xbox console", tx, cy + art_h + 18, kTypeSection, 22, cw - 48, kText,
                 Weight::Bold);
    const int bh = 56, bw = 152, bx = cx + cw - 24 - bw, by = cy + ch - 20 - bh;
    const int subtitle_max_w = std::max(scaled(80), bx - tx - 16);
    const std::string model = console_type_label(c.type) + std::string("  \xC2\xB7  ") + T("Remote play");
    fit_text(ui, model, tx, cy + art_h + 60, kTypeMeta, 14, subtitle_max_w, muted_color(ui),
             Weight::Regular);
    ui.rounded(bx, by, bw, bh, kRadiusCard, focused ? kAccentCtaHover : kAccentCta);
    const char *play = T("Play");
    const int plw = ui.measure(play, kTypeTitle, Weight::Bold);
    const int icon = 18, gap = 8;
    const int start = bx + (bw - (icon + gap + plw)) / 2;
    ui.icon(Icon::Play, start + icon / 2, by + bh / 2, icon, kAccentCtaInk);
    ui.text(play, start + icon + gap, vcenter(ui, by, bh, kTypeTitle, Weight::Bold), kTypeTitle,
            kAccentCtaInk, Weight::Bold);

    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (focused) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

void consoles_contents(Ui &ui, const ConsolesState &c, const Shell &sh, bool draw_hints,
                       MotionState *motion, double t) {
    const int W = ui.width();
    const int M = kMargin, right = W - M, cw = right - M;
    stage_bg(ui);

    ui.text(T("Consoles"), M, kPageTitleY, kTypeSection, kText, Weight::Bold);
    ui.text(T("Play from your Xbox console on this TV."), M, kPageSubtitleY, kTypeMeta, muted_color(ui),
            Weight::Regular);
    {
        char meta[64];
        snprintf(meta, sizeof meta, "%d %s", static_cast<int>(c.consoles.size()),
                 T(c.consoles.size() == 1 ? "Console" : "Consoles"));
        ui.text(meta, right, vcenter(ui, kPageTitleY, ui.line_height(kTypeSection, Weight::Bold), kTypeMeta),
                kTypeMeta, muted_color(ui), Weight::Regular, Align::Right);
    }

    const int n = static_cast<int>(c.consoles.size());
    if (n == 0) {
        const int card_h = 520;
        const int card_y = kConsolesTop;
        const int card_w = std::min(cw, 1140);
        const int card_x = M + (cw - card_w) / 2;
        ds::sheet_panel(ui, card_x, card_y, card_w, card_h, kRadiusCard, kOverlay, 120, kOverlayBorder);
        const int cx = card_x + 48;
        const int content_w = card_w - 96;
        int cy = card_y + 40;
        ui.icon(Icon::Console, cx + 22, cy + 22, 40, kBrandLime);
        ui.text(T("Set up Remote Play"), cx + 60, cy + 2, kTypeSection, kText, Weight::Bold);
        cy += 76;
        const char *steps[3] = {
            "On your Xbox, open Settings > Devices & connections > Remote features.",
            "Turn on Enable remote features and set Power options to Sleep.",
            "Press Refresh below to find your console.",
        };
        for (int i = 0; i < 3; i++) {
            const int step_h = 72;
            ui.rounded(cx, cy, content_w, step_h, kRadiusCard, kCard);
            ui.rounded_outline(cx, cy, content_w, step_h, kRadiusCard, 1, kOverlayBorder);
            const int badge_s = 36;
            const int bx = cx + 18;
            const int by = cy + (step_h - badge_s) / 2;
            ui.rounded(bx, by, badge_s, badge_s, badge_s / 2, kBrandLime);
            ui.text_raw(std::to_string(i + 1), bx + badge_s / 2,
                        vcenter(ui, by, badge_s, kTypeMeta, Weight::Bold), kTypeMeta, kAccentInk,
                        Weight::Bold, Align::Center);
            fit_text(ui, T(steps[i]), bx + badge_s + 18,
                     vcenter(ui, cy, step_h, kTypeBody, Weight::Regular), kTypeBody, 16,
                     content_w - badge_s - 56, kTextSoft, Weight::Regular);
            cy += step_h + 14;
        }
        const int bw = 280, bh = 64;
        const int rbx = card_x + (card_w - bw) / 2;
        const int rby = card_y + card_h - 36 - bh;
        const bool hov = ui.hover(hit::kConsolesRefresh, rbx, rby, bw, bh);
        const bool focused = !sh.header_focused && c.focus == application::kConsolesFocusRefresh;
        ui.rounded(rbx, rby, bw, bh, kRadiusCard, focused || hov ? kAccentCtaHover : kAccentCta);
        if (focused) ds::focus_ring(ui, rbx, rby, bw, bh, kRadiusCard, 1.0f, kFocusRing);
        const std::string lbl = T("Refresh");
        const int icon_s = 22, gap = 10;
        const int lw = ui.measure_raw(lbl, kTypeTitle, Weight::Bold);
        const int sx = rbx + (bw - (icon_s + gap + lw)) / 2;
        ui.icon(Icon::Reset, sx + icon_s / 2, rby + bh / 2, icon_s, kAccentCtaInk);
        ui.text_raw(lbl, sx + icon_s + gap, vcenter(ui, rby, bh, kTypeTitle, Weight::Bold), kTypeTitle,
                    kAccentCtaInk, Weight::Bold);
    } else {
        const int card_w = kConsolesCardW;
        const int card_h = kConsolesCardH;
        const int top = kConsolesTop;
        const int focus_idx = c.focus >= 0 ? c.focus : -1;
        const int saved = std::clamp(std::max(0, c.saved_focus), 0, n - 1);
        const int page = (focus_idx >= 0 ? focus_idx : saved) / kConsolesPerPage;
        const int start = page * kConsolesPerPage;
        const int end = std::min(n, start + kConsolesPerPage);
        int focus_local = -1;
        for (int i = start; i < end; i++) {
            const int col = i - start;
            const int x = M + col * (card_w + kConsolesGap);
            const bool focused = focus_idx == i;
            if (focused) {
                focus_local = col;
                continue;
            }
            const bool hov = ui.hover(hit::kConsoleCardBase + i, x, top, card_w, card_h);
            console_card(ui, c.consoles[static_cast<size_t>(i)], x, top, card_w, card_h, false, hov, kStage,
                         motion, t);
        }
        if (focus_local >= 0) {
            const int i = start + focus_local;
            const int x = M + focus_local * (card_w + kConsolesGap);
            ui.hover(hit::kConsoleCardBase + i, x, top, card_w, card_h);
            console_card(ui, c.consoles[static_cast<size_t>(i)], x, top, card_w, card_h, true, false, kStage,
                         motion, t);
        }
    }

    draw_header(ui, sh, 2);

    if (draw_hints) {
        Hint hints[5];
        int hn = 0;
        const char *ok = sh.hint_pad ? "A" : "OK";
        const char *back = sh.hint_pad ? "B" : "BACK";
        const char *tab_key = sh.hint_pad ? "LB / RB" : "CH+ / CH-";
        if (sh.header_focused) {
            hints[hn++] = {ok, "Select"};
            hints[hn++] = {"LEFT / RIGHT", "Switch"};
            hints[hn++] = {"DOWN", n > 0 ? "Consoles" : "Refresh"};
            hints[hn++] = {back, "Back"};
        } else if (n == 0) {
            hints[hn++] = {ok, "Refresh"};
            hints[hn++] = {"UP", "Header"};
            hints[hn++] = {back, "Back"};
        } else {
            hints[hn++] = {ok, "Play"};
            hints[hn++] = {"LEFT / RIGHT", "Console"};
            hints[hn++] = {"UP", "Header"};
            hints[hn++] = {tab_key, "Tabs"};
            hints[hn++] = {back, "Back"};
        }
        footer_hints(ui, hints, hn);
    }
}

uint64_t consoles_backdrop_key(Ui &ui, const ConsolesState &c, const Shell &sh) {
    uint64_t k = backdrop_base_key(ui);
    hash_shell_header(k, sh);
    const int n = static_cast<int>(c.consoles.size());
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(c.focus)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(c.saved_focus)));
    hash_mix(k, static_cast<uint64_t>(n));
    const int focus_idx = c.focus >= 0 ? c.focus : -1;
    const int saved = std::clamp(std::max(0, c.saved_focus), 0, std::max(0, n - 1));
    const int page = (focus_idx >= 0 ? focus_idx : saved) / kConsolesPerPage;
    const int start = page * kConsolesPerPage;
    const int end = std::min(n, start + kConsolesPerPage);
    for (int i = start; i < end; i++) hash_console_tile(k, c.consoles[static_cast<size_t>(i)]);
    return k;
}

void consoles(Ui &ui, const ConsolesState &c, const Shell &sh, bool pip, MotionState *motion, double t) {
    (void)pip;
    const bool modal = sh.overlay != Overlay::None || sh.confirm != kConfirmNone;
    if (!modal) {
        ui.release_cached_layer();
        consoles_contents(ui, c, sh, true, motion, t);
        return;
    }
    ui.set_hover_enabled(false);
    const uint64_t key = consoles_backdrop_key(ui, c, sh);
    bool drawn = ui.draw_cached_layer(key);
    if (!drawn) {
        if (ui.begin_cached_layer(key)) {
            consoles_contents(ui, c, sh, false, nullptr, 0.0);
            ui.end_cached_layer();
            drawn = ui.draw_cached_layer(key);
        }
        if (!drawn) consoles_contents(ui, c, sh, false, nullptr, 0.0);
    }
    ui.set_hover_enabled(true);
    const float op = (motion && sh.confirm == kConfirmNone) ? motion->overlay_progress(t) : 1.0f;
    draw_shell_overlay(ui, sh, t, op);
}

}  // namespace xs::screens