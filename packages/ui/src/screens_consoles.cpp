// 1:1 Xbox TV (XDS) Remote Play screen: #060709 base surface + subtle green radial wash,
// [80, 172] 48px "Play your console remotely", 280x391 (r=12, #1E2023) console cards with locked
// base_y+296 title baselines, clean-room Series X / Series S / Xbox One silhouettes + green status
// dot, D-pad focusable "Connect a console" card, 3-step empty onboarding card, and shimmer skeleton.
#include "design_system.hpp"
#include "screens_internal.hpp"
#include "application/shell_focus.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

void console_card_backdrop(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, int r,
                           int icon_size, Color icon_color) {
    ui.rounded(x, y, w, h, r, kCard);
    const Color sheen = c.status == ConsoleStatus::Unavailable ? Color{90, 96, 108, 42}
                                                               : Color{0, 135, 70, 56};
    ui.radial_wash(x, y, w, h * 72 / 100, 0.50f, 0.36f, 0.55f, 0.65f, sheen);
    ui.icon(console_type_icon(c.type), x + w / 2, y + h * 36 / 100, icon_size, icon_color);
}

namespace {

void draw_console_cast_pill(Ui &ui, int idx, int x, int y, int w, int h, bool focused,
                            int clip_top, int clip_bottom) {
#if defined(XC_ENABLE_GOOGLE_CAST) && XC_ENABLE_GOOGLE_CAST
    const bool show_foc = ds::show_focus_ring(ui, focused);
    const bool hov = (clip_bottom > clip_top)
                         ? hover_clipped(ui, hit::kConsoleCastBase + idx, x, y, w, h, clip_top, clip_bottom)
                         : ui.hover(hit::kConsoleCastBase + idx, x, y, w, h);
    ui.rounded(x, y, w, h, kRadiusPill,
               (show_foc || hov) ? kGlassButtonHover : Color{36, 40, 48, 224});
    ui.rounded_outline(x, y, w, h, kRadiusPill, 1, show_foc ? kFocusRing : kGlassBorderBright);
    const int icon_sz = 18;
    const std::string lbl = T("Cast");
    const int text_w = ui.measure_raw(lbl, kTypeCaption, Weight::Bold);
    const int content_w = std::min(w - 16, icon_sz + 8 + text_w);
    const int sx = x + (w - content_w) / 2;
    ui.icon(Icon::Cast, sx + icon_sz / 2, y + h / 2, icon_sz, kText);
    fit_text_raw(ui, lbl, sx + icon_sz + 8, vcenter(ui, y, h, kTypeCaption, Weight::Bold),
                 kTypeCaption, 12, std::max(24, w - (sx + icon_sz + 8 - x) - 8), kText,
                 Weight::Bold);
    if (show_foc) ds::focus_ring(ui, x, y, w, h, kRadiusPill, 1.0f, kFocusRing);
#else
    (void)ui;
    (void)idx;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)focused;
    (void)clip_top;
    (void)clip_bottom;
#endif
}

void console_card(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, bool focused, bool hovered,
                  Color base_bg, MotionState *motion, double time_s, int idx = -1,
                  bool show_cast = false, bool cast_focused = false, int clip_top = 0,
                  int clip_bottom = 0) {
    const bool card_focused = ds::show_focus_ring(ui, focused && !cast_focused);
    const bool fluid = motion && motion->allows_displacement(time_s);
    const float fp = card_focused ? (motion ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kRadiusWide, fp, kFocusRing, fluid, hovered, base_bg, false);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    ui.rounded(cx, cy, cw, ch, r, kCard);

    // Subtle top ambient sheen inside console card
    const Color sheen = (c.status == ConsoleStatus::Unavailable)
                            ? Color{90, 96, 108, 42}
                            : Color{0, 135, 70, static_cast<uint8_t>(card_focused ? 72 : 44)};
    ui.radial_wash(cx, cy, cw, ch * 72 / 100, 0.50f, 0.36f, 0.55f, 0.65f, sheen);

    // Crisp clean-room Series X / Series S / Xbox One silhouette centered in upper art area
    ui.icon(console_type_icon(c.type), cx + cw / 2, cy + 72 + 62, 124,
            (c.status == ConsoleStatus::Unavailable) ? kTextDim : kText);

    // Top-right 10x10 status dot
    const Color dot_color = (c.status == ConsoleStatus::Online)
                                ? kAccentHighlight
                                : ((c.status == ConsoleStatus::Standby) ? kAccentBright : kDividerSubtle);
    ui.rounded(cx + cw - 28, cy + 18, 10, 10, 5, dot_color);

    // Locked base_y + 296px title baseline so focused & unfocused cards align pixel-for-pixel
    const int tx = x + 22;
    const int tw = w - 44;
    fit_optional(ui, c.name, "Xbox console", tx, y + 296, 24, 18, tw, kText, Weight::Bold);
    const PowerInfo pi = pretty_power(ui, c.status);
    draw_wrapped(ui, pi.label, tx, y + 332, kTypeCaption, tw, 4, muted_color(ui), Weight::Regular,
                 Align::Left, 2);

    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (card_focused) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
    if (show_cast && idx >= 0) {
        const int pw = std::clamp(cw * 40 / 100, 96, 126);
        const int ph = 38;
        draw_console_cast_pill(ui, idx, cx + 14, cy + 14, pw, ph, cast_focused, clip_top,
                               clip_bottom);
    }
}

void connect_console_card(Ui &ui, int x, int y, int w, int h, bool focused, bool hovered,
                          Color base_bg, MotionState *motion, double time_s) {
    const bool show_foc = ds::show_focus_ring(ui, focused);
    const bool fluid = motion && motion->allows_displacement(time_s);
    const float fp = show_foc ? (motion ? motion->focus_progress(time_s) : 1.0f) : 0.0f;
    const ds::FocusBox fb =
        ds::focus_frame(ui, x, y, w, h, kRadiusWide, fp, kFocusRing, fluid, hovered, base_bg, false);
    const int cx = fb.x, cy = fb.y, cw = fb.w, ch = fb.h, r = fb.radius;

    ui.rounded(cx, cy, cw, ch, r, kCard);
    ui.rounded_outline(cx, cy, cw, ch, r, 1, kHairline);

    // Circular 80x80 glass emblem with Fluent Plus icon
    const int circle_s = 80;
    const int circle_x = cx + (cw - circle_s) / 2;
    const int circle_y = cy + 92;
    ui.rounded(circle_x, circle_y, circle_s, circle_s, circle_s / 2,
               (show_foc || hovered) ? kGlassButtonHover : kGlassButton);
    ui.icon(Icon::Plus, circle_x + circle_s / 2, circle_y + circle_s / 2, 36, kText);

    // Locked to exact same y + 296px baseline as console cards
    const int tx = x + 22;
    const int tw = w - 44;
    fit_text_raw(ui, T("Connect a console"), tx, y + 296, 24, 18, tw, kText, Weight::Bold);
    draw_wrapped(ui, T("Enable remote features on your console to connect"), tx, y + 332,
                 kTypeCaption, tw, 4, muted_color(ui), Weight::Regular, Align::Left, 2);

    if (show_foc) ds::focus_ring(ui, cx, cy, cw, ch, r, fp, kFocusRing);
}

}  // namespace

ConsolesScrollMetrics consoles_scroll_metrics(Ui &ui, int console_count) {
    ConsolesScrollMetrics m;
    const LayoutMode mode = ui.layout_mode();
    m.responsive = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait ||
                    mode == LayoutMode::PhoneLandscape);
    m.cols = consoles_columns_for_mode(mode);
    if (!m.responsive) return m;
    const ShellChromeMetrics cm = shell_chrome_metrics(ui);
    const int title_y = cm.header_bottom + (mode == LayoutMode::PhoneLandscape ? 10 : 16);
    const int title_fs = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::PhoneLandscape)
                             ? 28
                             : kTypePageTitle;
    m.top_y = title_y + ui.line_height(title_fs, Weight::Bold) + 20;
    m.card_h = (mode == LayoutMode::PhonePortrait) ? 124 : (mode == LayoutMode::PhoneLandscape ? 236 : 300);
    m.pitch = m.card_h + kConsolesGap;
    m.bottom_lim = content_bottom_y(ui) - 12;
    m.avail_h = std::max(1, m.bottom_lim - m.top_y);
    if (console_count > 0) {
        const int total_items = console_count + 1;
        const int total_rows = (total_items + m.cols - 1) / std::max(1, m.cols);
        m.content_h = total_rows * m.card_h + std::max(0, total_rows - 1) * kConsolesGap;
        m.max_scroll_px = std::max(0, m.content_h - m.avail_h);
    }
    return m;
}

int consoles_responsive_visible_rows(Ui &ui) {
    const ConsolesScrollMetrics m = consoles_scroll_metrics(ui, 1);
    if (!m.responsive || m.pitch <= 0) return 1;
    return std::max(1, (m.bottom_lim - m.top_y + kConsolesGap) / m.pitch);
}

void consoles_contents(Ui &ui, const ConsolesState &c, const Shell &sh, bool draw_hints,
                       MotionState *motion, double t) {
    (void)draw_hints;
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const ShellChromeMetrics cm = shell_chrome_metrics(ui);
    const int m_l = cm.margin_x + safe.left;
    const int avail_w = std::max(320, W - m_l - cm.margin_x - safe.right);
    const bool responsive = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait ||
                             mode == LayoutMode::PhoneLandscape);
#if defined(XC_ENABLE_GOOGLE_CAST) && XC_ENABLE_GOOGLE_CAST
    const bool show_cast = c.supports_google_cast && (mode != LayoutMode::Tv);
#else
    const bool show_cast = false;
#endif
    constexpr int kBaseGridW = kConsolesPerPage * kConsolesCardW + (kConsolesPerPage - 1) * kConsolesGap;
    const int M = (!responsive && avail_w > kBaseGridW) ? (m_l + (avail_w - kBaseGridW) / 2) : m_l;
    const int cw = responsive ? avail_w : std::min(avail_w, kBaseGridW);
    const int card_w_eff = (cw >= kBaseGridW)
                               ? kConsolesCardW
                               : std::max(140, (cw - (kConsolesPerPage - 1) * kConsolesGap) / kConsolesPerPage);
    stage_bg(ui);

    // Subtle green-tinted atmospheric radial wash matching xbox-tv-ui-port Remote Play
    ui.radial_wash(-32, 0, W + 64, H, 0.44f, 0.0f, 0.44f, 0.62f, Color{66, 98, 76, 145});

    const int title_y = responsive ? (cm.header_bottom + (mode == LayoutMode::PhoneLandscape ? 10 : 16))
                                   : kPageTitleY;
    const int title_fs = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::PhoneLandscape)
                             ? 28
                             : kTypePageTitle;
    const int top_y = responsive ? (title_y + ui.line_height(title_fs, Weight::Bold) + 20)
                                 : kConsolesTop;

    if (c.loading) {
        const float shimmer = motion::shimmer_phase(t, motion ? motion->tier : MotionTier::Fluid);
        ui.shimmer_rect(M, title_y + 6, std::min(520, cw), 44, 10, shimmer, kStage);
        const int sk_cols = (mode == LayoutMode::PhonePortrait) ? 1 : (responsive ? 2 : 3);
        const int sk_w = (cw - (sk_cols - 1) * kConsolesGap) / sk_cols;
        const int sk_h = (mode == LayoutMode::PhonePortrait) ? 160 : (responsive ? 280 : kConsolesCardH);
        for (int i = 0; i < sk_cols; i++) {
            const int x = M + i * (sk_w + kConsolesGap);
            ui.rounded(x, top_y, sk_w, sk_h, kRadiusWide, kCard);
            ui.shimmer_rect(x, top_y, sk_w, sk_h, kRadiusWide,
                            shimmer - static_cast<float>(i) * 0.08f, kStage);
        }
        draw_header(ui, sh, 2);
        return;
    }

    fit_text(ui, T("Play your console remotely"), M, title_y, title_fs, 26, cw, kText, Weight::Bold);

    const int n = static_cast<int>(c.consoles.size());
    if (n == 0) {
        // Empty onboarding panel (exact [80, 284, 1060, 464] at TV W=1920, clamped otherwise).
        const int bottom_lim = content_bottom_y(ui) - 24;
        const int px = M, py = responsive ? top_y : 284;
        const int pw = std::min(1060, avail_w);
        const int ph = std::min(464, std::max(320, bottom_lim - py));
        const int pad_x = (pw < 700) ? 28 : 48;
        ds::sheet_panel(ui, px, py, pw, ph, kRadiusSheet, kElevation2, 120, kHairline);
        ui.icon(Icon::XboxSeriesX, px + pad_x + 36, py + 44 + 36, 72, kAccentHighlight);
        fit_text(ui, T("Set up a console for remote play"), px + pad_x + 96, py + 44, kTypeSection, 20,
                 pw - pad_x * 2 - 104, kText, Weight::Bold);
        fit_text(ui, T("Stream games installed on your Xbox console straight to this TV."),
                 px + pad_x + 96, py + 86, kTypeMeta, 15, pw - pad_x * 2 - 104, muted_color(ui),
                 Weight::Regular);

        const char *steps[3] = {
            "1. Sign in to the same Xbox account on your console.",
            "2. Open Settings > Devices & connections > Remote features.",
            "3. Enable Remote features and set Power option to Sleep.",
        };
        int sy = py + 150;
        for (int i = 0; i < 3; i++) {
            sy = draw_wrapped(ui, T(steps[i]), px + pad_x, sy, kTypeBody, pw - 2 * pad_x, 4, kText,
                              Weight::Regular, Align::Left, 2) + 12;
        }

        const int bw = std::min(360, pw - 2 * pad_x), bh = (mode == LayoutMode::PhonePortrait) ? 80 : 63;
        const int rbx = px + pad_x, rby = py + ph - 32 - bh;
        const bool hov = ui.hover(hit::kConsolesRefresh, rbx, rby, bw, bh);
        const bool focused = ds::show_focus_ring(ui, !sh.header_focused && c.focus == application::kConsolesFocusRefresh);
        ui.rounded(rbx, rby, bw, bh, kRadiusPill, focused || hov ? kAccentCtaHover : kAccentCta);
        fit_text_raw(ui, T("Check for consoles"), rbx + bw / 2,
                     vcenter(ui, rby, bh, kTypeTitle, Weight::Bold), kTypeTitle, 18, bw - 32,
                     kAccentCtaInk, Weight::Bold, Align::Center);
        if (focused) ds::focus_ring(ui, rbx, rby, bw, bh, kRadiusPill, 1.0f, kFocusRing);
    } else if (responsive) {
        const ConsolesScrollMetrics sm = consoles_scroll_metrics(ui, n);
        const int cols = sm.cols;
        const int card_w = (cw - (cols - 1) * kConsolesGap) / cols;
        const int card_h = sm.card_h;
        const int pitch = sm.pitch;
        const int bottom_lim = sm.bottom_lim;
        const int total_items = n + 1;  // consoles + "Connect a console" card
        const int vis_rows = consoles_responsive_visible_rows(ui);
        const int scroll_y = effective_consoles_portable_scroll_px(
            true, c.touch_scroll_active, c.scroll_px, c.scroll_row, c.focus, c.saved_focus,
            sh.header_focused, n, cols, vis_rows, pitch, sm.max_scroll_px,
            application::kConsolesFocusRefresh);
        const int focus_idx = (!sh.header_focused && c.focus >= 0) ? c.focus : -1;

        const int draw_clip_top = (scroll_y > 0) ? sm.top_y : (sm.top_y - 12);
        {
            ScopedClipRect clip(ui, M - 16, draw_clip_top, cw + 32, std::max(0, bottom_lim - draw_clip_top));
            for (int idx = 0; idx < total_items; ++idx) {
                const int row = idx / cols;
                const int col = idx % cols;
                const int x = M + col * (card_w + kConsolesGap);
                const int y = sm.top_y + row * pitch - scroll_y;
                if (y + card_h <= draw_clip_top || y >= bottom_lim) continue;
                if (idx < n) {
                    const bool focused = focus_idx == idx;
                    const bool hov = hover_clipped(ui, hit::kConsoleCardBase + idx, x, y, card_w, card_h,
                                                   sm.top_y, bottom_lim);
                    if (mode == LayoutMode::PhonePortrait) {
                        const auto &con = c.consoles[static_cast<size_t>(idx)];
                        const bool cast_foc = show_cast && focused && c.cast_subfocus;
                        const bool card_foc = ds::show_focus_ring(ui, focused && !cast_foc);
                        ui.rounded(x, y, card_w, card_h, kRadiusCard, card_foc || hov ? kSurfaceRaised : kCard);
                        ui.rounded_outline(x, y, card_w, card_h, kRadiusCard, 1, Color{255, 255, 255, 24});
                        const int box_s = 68;
                        const int box_x = x + 18;
                        const int box_y = y + (card_h - box_s) / 2;
                        const Color box_bg = (con.status == ConsoleStatus::Unavailable)
                                                 ? kSurfaceRaised
                                                 : Color{0, 135, 70, 44};
                        ui.rounded(box_x, box_y, box_s, box_s, 14, box_bg);
                        ui.icon(console_type_icon(con.type), box_x + box_s / 2, box_y + box_s / 2, 40,
                                (con.status == ConsoleStatus::Unavailable) ? kTextDim : kText);
                        const Color dot_c = (con.status == ConsoleStatus::Online)
                                                ? kAccentHighlight
                                                : ((con.status == ConsoleStatus::Standby) ? kAccentBright : kDividerSubtle);
                        const int cast_pw = show_cast ? 116 : 0;
                        const int tx = box_x + box_s + 16;
                        const int text_w = card_w - (tx - x) - (show_cast ? (cast_pw + 26) : 44);
                        fit_optional(ui, con.name, "Xbox console", tx, y + 28, 22, 16,
                                     std::max(120, text_w), kText, Weight::Bold);
                        const PowerInfo pi = pretty_power(ui, con.status);
                        const int sub_y = y + 64;
                        const int sub_lh = ui.line_height(17, Weight::Regular);
                        ui.rounded(tx, sub_y + (sub_lh - 8) / 2, 8, 8, 4, dot_c);
                        fit_text_raw(ui, pi.label, tx + 14, sub_y, 17, 13,
                                     std::max(106, text_w - 14), muted_color(ui), Weight::Regular);
                        if (card_foc) ds::focus_ring(ui, x, y, card_w, card_h, kRadiusCard, 1.0f, kFocusRing);
                        if (show_cast) {
                            const int ph = 42;
                            draw_console_cast_pill(ui, idx, x + card_w - 18 - cast_pw,
                                                   y + (card_h - ph) / 2, cast_pw, ph, cast_foc,
                                                   sm.top_y, bottom_lim);
                        } else {
                            ui.icon(Icon::ChevronRight, x + card_w - 24, y + card_h / 2, 20, muted_color(ui));
                        }
                    } else {
                        const bool cast_foc = show_cast && focused && c.cast_subfocus;
                        console_card(ui, c.consoles[static_cast<size_t>(idx)], x, y, card_w, card_h, focused, hov,
                                     kStage, motion, t, idx, show_cast, cast_foc, sm.top_y, bottom_lim);
                    }
                } else {
                    const bool focused_add = !sh.header_focused && c.focus == application::kConsolesFocusRefresh;
                    const bool show_add_foc = ds::show_focus_ring(ui, focused_add);
                    const bool hov_add =
                        hover_clipped(ui, hit::kConsolesRefresh, x, y, card_w, card_h, sm.top_y, bottom_lim);
                    if (mode == LayoutMode::PhonePortrait) {
                        ui.rounded(x, y, card_w, card_h, kRadiusCard, show_add_foc || hov_add ? kSurfaceRaised : kCard);
                        ui.rounded_outline(x, y, card_w, card_h, kRadiusCard, 1, Color{255, 255, 255, 24});
                        const int box_s = 68;
                        const int box_x = x + 18;
                        const int box_y = y + (card_h - box_s) / 2;
                        ui.rounded(box_x, box_y, box_s, box_s, 14, kGlassButton);
                        ui.icon(Icon::Plus, box_x + box_s / 2, box_y + box_s / 2, 30, kText);
                        const int tx = box_x + box_s + 16;
                        fit_text_raw(ui, T("Connect a console"), tx, y + 28, 22, 16,
                                     card_w - (tx - x) - 44, kText, Weight::Bold);
                        fit_text_raw(ui, T("Enable remote features on your console to connect"), tx, y + 64,
                                     17, 13, card_w - (tx - x) - 44, muted_color(ui), Weight::Regular);
                        ui.icon(Icon::ChevronRight, x + card_w - 24, y + card_h / 2, 20, muted_color(ui));
                        if (show_add_foc) ds::focus_ring(ui, x, y, card_w, card_h, kRadiusCard, 1.0f, kFocusRing);
                    } else {
                        connect_console_card(ui, x, y, card_w, card_h, focused_add, hov_add, kStage, motion, t);
                    }
                }
            }
        }
        if (sm.max_scroll_px > 0) {
            const int sb_x = std::min(W - safe.right - 8, M + cw + 8);
            draw_slim_scrollbar(ui, sb_x, sm.top_y, std::max(40, bottom_lim - sm.top_y), sm.avail_h,
                                sm.content_h, scroll_y);
        }
    } else {
        const int card_w = card_w_eff;
        const int card_h = kConsolesCardH;
        const int top = kConsolesTop;
        const int focus_idx = c.focus >= 0 ? c.focus : -1;
        const auto win = application::consoles_page_window(n, focus_idx, c.saved_focus, kConsolesPerPage);
        int focus_local = -1;
        for (int i = win.start; i < win.end; i++) {
            const int col = i - win.start;
            const int x = M + col * (card_w + kConsolesGap);
            const bool focused = focus_idx == i;
            if (focused) {
                focus_local = col;
                continue;
            }
            const bool hov = ui.hover(hit::kConsoleCardBase + i, x, top, card_w, card_h);
            console_card(ui, c.consoles[static_cast<size_t>(i)], x, top, card_w, card_h, false, hov, kStage,
                         motion, t, i, show_cast, false);
        }

        // Draw Connect a console card (unfocused first, or focused on top)
        const bool focused_add =
            win.connect_card_visible && !sh.header_focused && c.focus == application::kConsolesFocusRefresh;
        if (win.connect_card_visible && !focused_add) {
            const int ax = M + win.shown * (card_w + kConsolesGap);
            const bool hov_add = ui.hover(hit::kConsolesRefresh, ax, top, card_w, card_h);
            connect_console_card(ui, ax, top, card_w, card_h, false, hov_add, kStage, motion, t);
        }

        if (focus_local >= 0) {
            const int i = win.start + focus_local;
            const int x = M + focus_local * (card_w + kConsolesGap);
            ui.hover(hit::kConsoleCardBase + i, x, top, card_w, card_h);
            console_card(ui, c.consoles[static_cast<size_t>(i)], x, top, card_w, card_h, true, false, kStage,
                         motion, t, i, show_cast, show_cast && c.cast_subfocus);
        } else if (focused_add) {
            const int ax = M + win.shown * (card_w + kConsolesGap);
            ui.hover(hit::kConsolesRefresh, ax, top, card_w, card_h);
            connect_console_card(ui, ax, top, card_w, card_h, true, false, kStage, motion, t);
        }
    }

    draw_header(ui, sh, 2);
}

uint64_t consoles_backdrop_key(Ui &ui, const ConsolesState &c, const Shell &sh) {
    uint64_t k = backdrop_base_key(ui);
    hash_shell_header(k, sh);
    const int n = static_cast<int>(c.consoles.size());
    hash_mix(k, c.loading ? 1u : 0u);
    hash_mix(k, c.supports_google_cast ? 1u : 0u);
    hash_mix(k, c.cast_subfocus ? 1u : 0u);
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(c.focus)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(c.saved_focus)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(c.scroll_row)));
    hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(c.scroll_px)));
    hash_mix(k, c.touch_scroll_active ? 1u : 0u);
    hash_mix(k, static_cast<uint64_t>(n));
    const ConsolesScrollMetrics sm = consoles_scroll_metrics(ui, n);
    if (sm.responsive && n > 0) {
        const int vis_rows = consoles_responsive_visible_rows(ui);
        const int scroll_y = effective_consoles_portable_scroll_px(
            true, c.touch_scroll_active, c.scroll_px, c.scroll_row, c.focus, c.saved_focus,
            sh.header_focused, n, sm.cols, vis_rows, sm.pitch, sm.max_scroll_px,
            application::kConsolesFocusRefresh);
        const int draw_clip_top = (scroll_y > 0) ? sm.top_y : (sm.top_y - 12);
        hash_mix(k, static_cast<uint64_t>(static_cast<int64_t>(scroll_y)));
        for (int i = 0; i < n; ++i) {
            const int row = i / std::max(1, sm.cols);
            const int y = sm.top_y + row * sm.pitch - scroll_y;
            if (y + sm.card_h <= draw_clip_top || y >= sm.bottom_lim) continue;
            hash_console_tile(k, c.consoles[static_cast<size_t>(i)]);
        }
    } else {
        const int focus_idx = c.focus >= 0 ? c.focus : -1;
        const auto win = application::consoles_page_window(n, focus_idx, c.saved_focus, kConsolesPerPage);
        for (int i = win.start; i < win.end; i++) hash_console_tile(k, c.consoles[static_cast<size_t>(i)]);
    }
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
    draw_shell_overlay(ui, sh, t, op, motion ? motion->tier : MotionTier::Fluid);
}

}  // namespace xs::screens
