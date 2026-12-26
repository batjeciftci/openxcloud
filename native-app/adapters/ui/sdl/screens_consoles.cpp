// screens_consoles
#include "adapters/ui/sdl/screens_internal.hpp"
#include "adapters/ui/sdl/design_system.hpp"
#include "core/application/shell_focus.hpp"
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// Consoles: wide Remote Play cards
// ---------------------------------------------------------------------------------------------
void console_card(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, bool focused, bool hovered,
                  Color base_bg, MotionState *motion, double time_s) {
    const bool fluid = motion && motion->is_fluid(time_s);
    const float fp = focused ? (fluid ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kRadiusPanel, fp, kAccent, fluid, hovered, base_bg, false);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;
    ui.rounded(cx, cy, cw, ch, r, focused ? kPill : kSurface);
    ui.gradient(cx, cy, cw, ch, Color{255, 255, 255, 10}, alpha(kShade, 0), false);
    if (!focused) ui.mask_corners(cx, cy, cw, ch, r, base_bg);

    const int art_h = scaled(186);
    const int pad = scaled(20);
    const int ax = cx + pad, ay = cy + pad, aw = cw - 2 * pad;
    ui.rounded(ax, ay, aw, art_h, kRadiusTile, alpha(kBaseDeep, 235));
    ui.glow(ax + aw / 2, ay + art_h / 2, aw * 30 / 100, art_h * 46 / 100, Color{255, 255, 255, 16});
    ui.icon(console_type_icon(c.type), ax + aw / 2, ay + art_h / 2, scaled(92), focused ? kText : kTextSoft);

    const PowerInfo pi = pretty_power(ui, c.status);
    const int pill_h = scaled(32), pill_pad = scaled(14), pill_dot = scaled(8), pill_gap = scaled(8);
    const int pill_fs = kTypeCaption;
    const int pill_w = 2 * pill_pad + pill_dot + pill_gap + ui.measure(pi.label, pill_fs, Weight::Regular);
    const int pill_x = ax + scaled(14), pill_y = ay + scaled(14);
    ui.rounded(pill_x, pill_y, pill_w, pill_h, pill_h / 2, alpha(kBase, 210));
    ui.rounded(pill_x + pill_pad, pill_y + (pill_h - pill_dot) / 2, pill_dot, pill_dot, pill_dot / 2, pi.color);
    ui.text(pi.label, pill_x + pill_pad + pill_dot + pill_gap, vcenter(ui, pill_y, pill_h, pill_fs, Weight::Regular),
            pill_fs, pi.color, Weight::Regular);

    const int tx = cx + scaled(24);
    fit_optional(ui, c.name, "Xbox console", tx, ay + art_h + scaled(16), scaled(28), scaled(19),
                 cw - scaled(48), kText, Weight::Bold);
    fit_text(ui, console_type_label(c.type), tx, ay + art_h + scaled(54), scaled(18), scaled(14), cw - scaled(48),
             muted_color(ui), Weight::Regular);

    const int bh = scaled(48), bw = scaled(132), bx = cx + cw - scaled(24) - bw, by = cy + ch - scaled(22) - bh;
    const int label_fs = scaled(16);
    fit_text(ui, T("Remote play"), tx, vcenter(ui, by, bh, label_fs), label_fs, scaled(12),
             std::max(scaled(60), bx - scaled(16) - tx), muted_color(ui), Weight::Regular);
    ui.rounded(bx, by, bw, bh, bh / 2, focused ? kAccent : kButton);
    const char *play = T("Play");
    const int play_fs = scaled(19);
    const int plw = ui.measure(play, play_fs, Weight::Bold);
    const int icon = scaled(14), gap = scaled(6);
    const int start = bx + (bw - (icon + gap + plw)) / 2;
    ui.icon(Icon::Play, start + icon / 2, by + bh / 2, icon, focused ? kAccentInk : kText);
    ui.text(play, start + icon + gap, vcenter(ui, by, bh, play_fs, Weight::Regular), play_fs,
            focused ? kAccentInk : kText, focused ? Weight::Bold : Weight::Regular);
}

void consoles_contents(Ui &ui, const ConsolesState &c, const Shell &sh, bool draw_hints,
                       MotionState *motion, double t) {
    const int W = ui.width();
    const int M = kMargin, right = W - M, cw = right - M;
    stage_bg(ui);
    draw_header(ui, sh, 2);

    ui.text(T("Consoles"), M, kPageTitleY, kTypeTitle, kText, Weight::Bold);
    ui.text(T("Play from your Xbox console on this TV."), M, kPageSubtitleY, scaled(20), muted_color(ui),
            Weight::Regular);
    {
        char meta[64];
        snprintf(meta, sizeof meta, "%d %s", static_cast<int>(c.consoles.size()), T("Consoles"));
        ui.text(meta, right,
                vcenter(ui, kPageTitleY, ui.line_height(kTypeTitle, Weight::Bold), kTypeSmall, Weight::Regular),
                kTypeSmall, muted_color(ui), Weight::Regular, Align::Right);
    }

    const int n = static_cast<int>(c.consoles.size());
    if (n == 0) {
        const int card_h = scaled(470);
        const int card_y = kConsolesTop;
        const int card_w = std::min(cw, scaled_even(1080));
        const int card_x = M + (cw - card_w) / 2;
        ds::sheet_panel(ui, card_x, card_y, card_w, card_h, kRadiusSheet, kSurface, 120);
        const int cx = card_x + scaled(44);
        const int content_w = card_w - scaled(88);
        int cy = card_y + scaled(34);
        ui.icon(Icon::Console, cx + scaled(22), cy + scaled(22), scaled(40), kAccent);
        ui.text(T("Set up Remote Play"), cx + scaled(58), cy + scaled(2), kTypeHeading, kText, Weight::Bold);
        cy += scaled(68);
        const char *steps[3] = {
            "On your Xbox, open Settings > Devices & connections > Remote features.",
            "Turn on Enable remote features and set Power options to Sleep.",
            "Press Refresh below to find your console.",
        };
        for (int i = 0; i < 3; i++) {
            const int step_h = scaled(66);
            ui.rounded(cx - 1, cy - 1, content_w + 2, step_h + 2, kRadiusMd + 1, border_color(ui));
            ui.rounded(cx, cy, content_w, step_h, kRadiusMd, kOverlayBar);
            const int badge_s = scaled(34);
            const int bx = cx + scaled(16);
            const int by = cy + (step_h - badge_s) / 2;
            ui.rounded(bx, by, badge_s, badge_s, badge_s / 2, kAccent);
            ui.text_raw(std::to_string(i + 1), bx + badge_s / 2,
                        vcenter(ui, by, badge_s, scaled(18), Weight::Bold), scaled(18), kAccentInk,
                        Weight::Bold, Align::Center);
            fit_text(ui, T(steps[i]), bx + badge_s + scaled(16),
                     vcenter(ui, cy, step_h, kTypeBody, Weight::Regular), kTypeBody, scaled(14),
                     content_w - badge_s - scaled(48), kTextSoft, Weight::Regular);
            cy += step_h + scaled(12);
        }
        const int bw = scaled(220), bh = scaled(54);
        const int rbx = card_x + (card_w - bw) / 2;
        const int rby = card_y + card_h - scaled(32) - bh;
        const bool hov = ui.hover(hit::kConsolesRefresh, rbx, rby, bw, bh);
        const bool focused = !sh.header_focused && c.focus == application::kConsolesFocusRefresh;
        ui.rounded(rbx, rby, bw, bh, kRadiusPill, focused ? kAccent : (hov ? kButtonHover : kButton));
        const Color fg = focused ? kAccentInk : kText;
        const std::string lbl = T("Refresh");
        const int icon_s = scaled(18), gap = scaled(8);
        const int lw = ui.measure_raw(lbl, kTypeCard, Weight::Bold);
        const int sx = rbx + (bw - (icon_s + gap + lw)) / 2;
        ui.icon(Icon::Reset, sx + icon_s / 2, rby + bh / 2, icon_s, fg);
        ui.text_raw(lbl, sx + icon_s + gap, vcenter(ui, rby, bh, kTypeCard, Weight::Bold), kTypeCard, fg,
                    Weight::Bold);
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
            console_card(ui, c.consoles[static_cast<size_t>(i)], x, top, card_w, card_h, false, hov, kBase,
                         motion, t);
        }
        if (focus_local >= 0) {
            const int i = start + focus_local;
            const int x = M + focus_local * (card_w + kConsolesGap);
            ui.hover(hit::kConsoleCardBase + i, x, top, card_w, card_h);
            console_card(ui, c.consoles[static_cast<size_t>(i)], x, top, card_w, card_h, true, false, kBase,
                         motion, t);
        }
    }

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
