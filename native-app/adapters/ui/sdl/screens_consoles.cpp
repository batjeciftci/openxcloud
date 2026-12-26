// 1:1 Xbox TV (XDS) OLED Remote Play screen: 80px margins, 48px Bold heading at y=172
// ("Play your console remotely"), exact 280x391 (radius 12px, #1E2023) portrait console cards
// at y=292 (gap=16) with 280x280 artwork top, plus "Connect a console" card and 3-step onboarding.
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
    // Clean XDS console art surface matching play.xbox.com (no radial spotlight glow gimmicks).
    const Color top_tint = c.status == ConsoleStatus::Online ? Color{30, 36, 33, 255}
                                                             : Color{36, 38, 42, 255};
    ui.rounded(x, y, w, h, r, kCard);
    ui.gradient(x, y, w, h, top_tint, Color{26, 27, 30, 255}, false);
    ui.icon(console_type_icon(c.type), x + w / 2, y + h / 2, icon_size, icon_color);
}

void console_card(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, bool focused, bool hovered,
                  Color base_bg, MotionState *motion, double time_s) {
    const bool fluid = motion && motion->is_fluid(time_s);
    const float fp = focused ? (fluid ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kRadiusWide, fp, kFocusRing, fluid, hovered, base_bg, false);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    // Exact play.xbox.com/en-us/remoteplay 280x391 card: 280x280 top artwork panel + clean text below.
    const int art_h = std::min(cw, ch - 111);
    console_card_backdrop(ui, c, cx, cy, cw, art_h, r, 118,
                          focused ? kText : Color{255, 255, 255, 224});
    ui.fill(cx, cy + art_h - r, cw, ch - (art_h - r), kCard);

    const int tx = cx + 31;
    const int tw = cw - 62;
    fit_optional(ui, c.name, "Xbox console", tx, cy + art_h + 16, kTypeTitle, 18, tw, kText, Weight::Bold);
    const char *status_copy = c.status == ConsoleStatus::Online
                                  ? T("Online")
                                  : (c.status == ConsoleStatus::Standby ? T("Available: Connected Standby")
                                                                        : T("Offline"));
    draw_wrapped(ui, status_copy, tx, cy + art_h + 48, kTypeMeta, tw, 2, muted_color(ui), Weight::Regular,
                 Align::Left, 2);

    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (focused) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

void consoles_contents(Ui &ui, const ConsolesState &c, const Shell &sh, bool draw_hints,
                       MotionState *motion, double t) {
    (void)draw_hints;
    const int W = ui.width();
    const int M = kMargin, right = W - M, cw = right - M;
    stage_bg(ui);

    // Exact play.xbox.com/en-us/remoteplay heading: [80, 172], 48px Bold, no extra subtitle or counter.
    ui.text(T("Play your console remotely"), M, 172, 48, kText, Weight::Bold);

    const int n = static_cast<int>(c.consoles.size());
    if (n == 0) {
        const int card_h = 520;
        const int card_y = kConsolesTop;
        const int card_w = std::min(cw, 1140);
        const int card_x = M + (cw - card_w) / 2;
        ds::sheet_panel(ui, card_x, card_y, card_w, card_h, kRadiusDialog, kOverlay, 120, kOverlayBorder);
        const int cx = card_x + 48;
        const int content_w = card_w - 96;
        int cy = card_y + 40;
        ui.icon(Icon::Console, cx + 22, cy + 22, 40, kText);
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
            ui.rounded(bx, by, badge_s, badge_s, badge_s / 2, Color{255, 255, 255, 24});
            ui.text_raw(std::to_string(i + 1), bx + badge_s / 2,
                        vcenter(ui, by, badge_s, kTypeMeta, Weight::Bold), kTypeMeta, kText,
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
        ui.rounded(rbx, rby, bw, bh, kRadiusIcon, focused || hov ? kAccentCtaHover : kAccentCta);
        if (focused) ds::focus_ring(ui, rbx, rby, bw, bh, kRadiusIcon, 1.0f, kFocusRing);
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
        // Exact play.xbox.com "Connect a console" card beside the console list (D-pad focusable).
        const int shown = end - start;
        if (shown < kConsolesPerPage) {
            const int ax = M + shown * (card_w + kConsolesGap);
            const bool focused_add = !sh.header_focused && c.focus == application::kConsolesFocusRefresh;
            const bool hov_add = ui.hover(hit::kConsolesRefresh, ax, top, card_w, card_h);
            const bool fluid = motion && motion->is_fluid(t);
            const float fp = focused_add ? (fluid ? motion->focus_progress(t) : 1.0f) : 0.0f;
            const ds::FocusBox fb = ds::focus_frame(ui, ax, top, card_w, card_h, kRadiusWide, fp,
                                                    kFocusRing, fluid, hov_add, kStage, false);
            ui.rounded(fb.x, fb.y, fb.w, fb.h, fb.radius,
                       (focused_add || hov_add) ? kSurfaceRaised : kCard);
            const int art_h = std::min(fb.w, fb.h - 111);
            ui.gradient(fb.x, fb.y, fb.w, art_h, Color{34, 36, 40, 255}, Color{26, 27, 30, 255}, false);
            ui.icon(Icon::Console, fb.x + fb.w / 2, fb.y + art_h / 2, 92,
                    focused_add ? kText : Color{255, 255, 255, 180});
            const int tx = fb.x + 31;
            const int tw = fb.w - 62;
            fit_text_raw(ui, T("Connect a console"), tx, fb.y + art_h + 14, kTypeTitle, 18, tw, kText,
                         Weight::Bold);
            draw_wrapped(ui, T("Enable remote features on your console to connect"), tx,
                         fb.y + art_h + 46, kTypeCaption, tw, 2, muted_color(ui), Weight::Regular,
                         Align::Left, 3);
            ui.mask_corners(fb.x, fb.y, fb.w, fb.h, fb.radius, kStage);
            if (focused_add) ds::focus_ring(ui, fb.x, fb.y, fb.w, fb.h, fb.radius, fp, kFocusRing);
        }
    }

    draw_header(ui, sh, 2);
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