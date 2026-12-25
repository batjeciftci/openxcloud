// screens_shell
#include "adapters/ui/sdl/screens_internal.hpp"
#include "adapters/ui/sdl/design_system.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// Confirmation modal and global shell overlays
// ---------------------------------------------------------------------------------------------

void draw_modal_dialog(Ui &ui, const ModalDialogSpec &spec, int focus, double t) {
    const int W = ui.width(), H = ui.height();
    const int w = kDialogW;
    const int max_text_w = w - 2 * kDialogPadX;
    const int title_gap = scaled(4);
    const auto title_lines = wrap_lines(ui, spec.title, kTypeModal, max_text_w, Weight::Bold);
    const auto body_lines = wrap_lines(ui, spec.body, kTypeBody, max_text_w, Weight::Regular);
    const int title_h = wrap_height(ui, title_lines, kTypeModal, title_gap, Weight::Bold);
    const int body_h = spec.body.empty() ? 0 : wrap_height(ui, body_lines, kTypeBody, title_gap, Weight::Regular);
    const int icon_size = scaled(42);
    const int top_pad = scaled(36);
    const int section_gap = scaled(12);
    const int before_buttons = scaled(20);
    const int bottom_pad = scaled(28);
    const int content_h = top_pad + icon_size + section_gap + title_h +
                          (spec.body.empty() ? 0 : section_gap + body_h) + before_buttons + kDialogButtonH +
                          bottom_pad;
    int h = content_h;
    if (h & 1) h++;
    const int x = (W - w) / 2, y = (H - h) / 2;

    ui.fill(0, 0, W, H, kScrimHeavy);
    ds::sheet_panel(ui, x, y, w, h, kRadiusSheet, kSurface, 160);
    if (spec.spinner) ui.spinner(W / 2, y + top_pad + icon_size / 2, icon_size / 2, t, spec.icon_color);
    else ui.icon(spec.icon, W / 2, y + top_pad + icon_size / 2, icon_size, spec.icon_color);
    const int title_y = y + top_pad + icon_size + section_gap;
    draw_text_lines(ui, title_lines, W / 2, title_y, kTypeModal, title_gap, kText, Weight::Bold, Align::Center);
    if (!spec.body.empty()) {
        const int body_y = title_y + title_h + section_gap;
        draw_text_lines(ui, body_lines, W / 2, body_y, kTypeBody, title_gap, kTextMuted, Weight::Regular,
                        Align::Center);
    }
    const int bw = kDialogButtonW, bh = kDialogButtonH, by = y + h - bottom_pad - bh;
    const bool two = !spec.secondary.empty();
    const int bx1 = two ? W / 2 - kDialogButtonGap / 2 - bw : W / 2 - bw / 2;
    auto draw_button_label = [&](const std::string &label, int bx, Color color) {
        const int pad = scaled(20);
        int fs = kTypeCard;
        WrappedLines lines;
        if (ui.measure(label, fs, Weight::Bold) <= bw - 2 * pad) {
            lines = std::make_shared<const std::vector<std::string>>(1, label);
        } else {
            fs = kTypeSmall;
            lines = wrap_lines(ui, label, fs, bw - 2 * pad, Weight::Bold);
            if (lines->size() > 2 || wrap_height(ui, lines, fs, scaled(1), Weight::Bold) > bh - scaled(8)) {
                fs = kTypeCaption;
                lines = wrap_lines(ui, label, fs, bw - 2 * pad, Weight::Bold);
            }
        }
        const int gap = scaled(1);
        const int text_h = wrap_height(ui, lines, fs, gap, Weight::Bold);
        draw_text_lines(ui, lines, bx + bw / 2, by + (bh - text_h) / 2, fs, gap, color, Weight::Bold,
                        Align::Center);
    };
    const bool hov_ok = ui.hover(hit::kDialogConfirm, bx1, by, bw, bh);
    const bool f_ok = !two || focus == 0;
    if (f_ok) ui.rounded(bx1, by, bw, bh, kRadiusMd, spec.primary_danger ? kDanger : kAccent);
    else ui.rounded(bx1, by, bw, bh, kRadiusMd, hov_ok ? kButtonHover : kButton);
    draw_button_label(spec.primary, bx1, f_ok ? (spec.primary_danger ? kDangerInk : kAccentInk) : kText);
    if (two) {
        const int bx2 = W / 2 + kDialogButtonGap / 2;
        const bool hov_cancel = ui.hover(hit::kDialogCancel, bx2, by, bw, bh);
        const bool f_cancel = focus == 1;
        if (f_cancel) ui.rounded(bx2, by, bw, bh, kRadiusMd, kText);
        else ui.rounded(bx2, by, bw, bh, kRadiusMd, hov_cancel ? kButtonHover : kButton);
        draw_button_label(spec.secondary, bx2, f_cancel ? Color{17, 18, 19} : kText);
    }
}

void draw_confirm_modal(Ui &ui, const char *title, const std::string &body, const char *action, int focus,
                        Icon icon, bool danger) {
    ModalDialogSpec spec;
    spec.title = T(title);
    spec.body = body.empty() ? std::string() : std::string(T(body.c_str()));
    spec.primary = T(action);
    spec.secondary = T("Cancel");
    spec.icon = icon;
    spec.icon_color = danger ? kDangerText : kAccent;
    spec.primary_danger = danger;
    draw_modal_dialog(ui, spec, focus, 0.0);
}

std::string console_type_label(const std::string &type) {
    const char *name = console_type_display_name(type);
    if (std::strcmp(name, "Xbox console") == 0) return std::string(T(name));
    return std::string(name);
}

Icon console_type_icon(const std::string &type) {
    if (type == "XboxSeriesX") return Icon::XboxSeriesX;
    if (type == "XboxSeriesS") return Icon::XboxSeriesS;
    if (type == "XboxOne" || type == "XboxOneS" || type == "XboxOneX") return Icon::XboxOne;
    return Icon::Console;
}


PowerInfo pretty_power(ConsoleStatus status) {
    if (status == ConsoleStatus::Online) return {T("Online"), kOnline};
    if (status == ConsoleStatus::Standby) return {T("Standby"), kWarning};
    return {T("Offline"), kTextMuted};
}

void status_dot(Ui &ui, Color c, int cx, int cy, int r) {
    ui.rounded(cx - r, cy - r, r * 2, r * 2, r, c);
}

void draw_guide_overlay(Ui &ui, const Shell &sh, float progress = 1.0f) {
    const float p = motion::clamp01(progress);
    ds::sheet_scrim(ui, p, 168);
    const int slide_x = -static_cast<int>(std::lround((1.0f - p) * static_cast<float>(kGuideW + kGuideX)));
    const int px = kGuideX + slide_x, py = kGuideY, pw = kGuideW, ph = kGuideH;
    const int pad = kGuidePad;
    ds::sheet_panel(ui, px, py, pw, ph, kRadiusSheet, kOverlay, 170);

    // Close pill.
    const int cs = scaled(36), cx = px + pw - pad - cs, cy = py + pad;
    const bool hov_close = ui.hover(hit::kGuideClose, cx, cy, cs, cs);
    ui.rounded(cx, cy, cs, cs, kRadiusMd, hov_close ? kButtonHover : alpha(kOverlayBar, 210));
    ui.icon(Icon::Close, cx + cs / 2, cy + cs / 2, scaled(16), hov_close ? kText : kTextSoft);

    // Profile header (Guide focus 0).
    const int prx = px + pad, pry = py + pad, prh = scaled(60);
    const int prw = pw - 2 * pad - cs - scaled(8);
    const bool f_profile = sh.overlay_focus == guide_focus::kProfile;
    const bool hov_profile = ui.hover(hit::kGuideProfile, prx, pry, prw, prh);
    if (f_profile || hov_profile) ui.rounded(prx, pry, prw, prh, kRadiusMd, f_profile ? kPill : kPillHover);
    const int av = scaled(46), ax = prx + scaled(12), ay = pry + scaled(7);
    if (sh.avatar) {
        ui.image_cover(sh.avatar, ax, ay, av, av);
    } else {
        ui.rounded(ax, ay, av, av, av / 2, kSurfaceHigh);
        char ch = sh.gamertag.empty() ? 'P' : sh.gamertag[0];
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        ui.text(std::string(1, ch), ax + av / 2, vcenter(ui, ay, av, scaled(20), Weight::Bold), scaled(20), kText,
                Weight::Bold, Align::Center);
    }
    ui.rounded(ax + av - scaled(15), ay + av - scaled(15), scaled(15), scaled(15), scaled(8),
               alpha(kOverlay, 255));
    ui.rounded(ax + av - scaled(11), ay + av - scaled(11), scaled(8), scaled(8), scaled(4), kOnline);
    const int ptx = ax + av + scaled(12);
    const int name_max = std::max(scaled(80), prw - (ptx - prx) - scaled(16));
    fit_optional(ui, sh.gamertag, "Player", ptx, pry + scaled(8), scaled(22), scaled(16), name_max, kText,
                 Weight::Bold);
    ui.text(T("Online"), ptx, pry + scaled(36), scaled(16), kOnline, Weight::Regular);

    // Last played card (Guide focus 1).
    const int lx = px + pad, ly = py + scaled(88), lw = pw - 2 * pad, lh = scaled(206);
    const int lf = guide_focus::kLastPlayed;
    const bool f_last = sh.has_last_played && sh.overlay_focus == lf;
    const bool hov_last = sh.has_last_played && ui.hover(hit::kGuidePlay, lx, ly, lw, lh);
    const Color lcard = f_last ? kPill : (hov_last ? Color{40, 43, 49, 255} : kOverlayBar);
    ui.rounded(lx, ly, lw, lh, kRadiusTile, lcard);
    const int ax2 = lx + scaled(16), ay2 = ly + scaled(15), aw = scaled(118), ah = scaled(176);
    const int tx = ax2 + aw + scaled(16), tw = lx + lw - tx - scaled(16);
    if (sh.has_last_played) {
        art_rounded(ui, sh.last_played.art, ax2, ay2, aw, ah, kRadiusSm, lcard, Icon::Cloud);
        ui.text(T("Last played"), tx, ly + scaled(18), scaled(14), kTextMuted, Weight::Regular);
        if (sh.last_played.name.empty())
            draw_wrapped(ui, T("Cloud game"), tx, ly + scaled(40), scaled(23), tw, scaled(3), kText, Weight::Bold,
                         Align::Left, 2);
        else
            draw_wrapped(ui, sh.last_played.name, tx, ly + scaled(40), scaled(23), tw, scaled(3), kText,
                         Weight::Bold, Align::Left, 2);
        const std::string bl = badge_label(sh.last_played.badges);
        if (!bl.empty()) badge_chip(ui, bl, tx, ly + scaled(112), scaled(24));
        play_chip(ui, tx, ly + lh - scaled(16) - scaled(38), scaled(38));
    } else {
        ui.rounded(ax2, ay2, aw, ah, kRadiusSm, alpha(kSidebar, 255));
        ui.icon(Icon::Cloud, ax2 + aw / 2, ay2 + ah / 2, scaled(44), kTextMuted);
        ui.text(T("Last played"), tx, ly + scaled(18), scaled(14), kTextMuted, Weight::Regular);
        ui.text(T("No recent games"), tx, ly + scaled(44), scaled(22), kText, Weight::Bold);
        draw_wrapped(ui, T("Play a cloud game and it will appear here."), tx, ly + scaled(82), scaled(17), tw,
                     scaled(4), kTextMuted, Weight::Regular, Align::Left, 3);
    }

    // Navigation rows.
    struct NavRow {
        Icon icon;
        const char *label;
        int focus;
        int hit_id;
    };
    const NavRow navs[5] = {
        {Icon::Home, "Home", guide_focus::kHome, hit::kGuideRowBase + 0},
        {Icon::Library, "Library", guide_focus::kLibrary, hit::kGuideRowBase + 1},
        {Icon::Console, "My consoles", guide_focus::kConsoles, hit::kGuideRowBase + 2},
        {Icon::Clock, "Recently played", guide_focus::kRecent, hit::kGuideRowBase + 3},
        {Icon::Search, "Search", guide_focus::kSearch, hit::kGuideRowBase + 4},
    };
    const int rx = px + pad, rw = pw - 2 * pad, rh = scaled(58), rgap = scaled(8);
    int ry = py + scaled(420);
    for (const auto &row : navs) {
        const bool f = sh.overlay_focus == row.focus;
        const bool hov = ui.hover(row.hit_id, rx, ry, rw, rh);
        if (f || hov) ui.rounded(rx, ry, rw, rh, kRadiusMd, f ? kPill : kPillHover);
        ui.icon(row.icon, rx + scaled(28), ry + rh / 2, scaled(23), f || hov ? kText : kTextSoft);
        fit_text(ui, T(row.label), rx + scaled(56), vcenter(ui, ry, rh, scaled(21), Weight::Regular), scaled(21),
                 scaled(16), rw - scaled(72), f || hov ? kText : kTextSoft,
                 f ? Weight::Bold : Weight::Regular);
        ry += rh + rgap;
    }

    // Bottom icon bar: Consoles, Controllers, Settings (real actions only).
    const int bx = px + pad, bw = pw - 2 * pad, bh = scaled(64), by = py + ph - pad - bh;
    ui.rounded(bx, by, bw, bh, kRadiusTile, alpha(kOverlayBar, 235));
    struct BarItem {
        Icon icon;
        int focus;
        int hit_id;
    };
    const BarItem bars[3] = {
        {Icon::Console, guide_focus::kBottomConsoles, hit::kGuideConsolesBottom},
        {Icon::Controller, guide_focus::kControllers, hit::kGuideControllers},
        {Icon::Settings, guide_focus::kSettings, hit::kGuideSettings},
    };
    const int icon_box = scaled(48);
    for (int i = 0; i < 3; i++) {
        const int col_w = bw / 3;
        const int cxx = bx + col_w * i + (col_w - icon_box) / 2, cyy = by + (bh - icon_box) / 2;
        const bool f = sh.overlay_focus == bars[i].focus;
        const bool hov = ui.hover(bars[i].hit_id, bx + col_w * i, by, col_w, bh);
        if (f) ui.rounded(cxx, cyy, icon_box, icon_box, kRadiusMd, kText);
        else if (hov) ui.rounded(cxx, cyy, icon_box, icon_box, kRadiusMd, kPillHover);
        ui.icon(bars[i].icon, cxx + icon_box / 2, cyy + icon_box / 2, scaled(24),
                f ? Color{17, 18, 19} : (hov ? kText : kTextSoft));
    }
}

void draw_profile_overlay(Ui &ui, const Shell &sh, bool interactive, float progress = 1.0f) {
    const int W = ui.width(), H = ui.height();
    const float p = motion::clamp01(progress);
    const int pad = kProfilePad;
    if (interactive) ds::sheet_scrim(ui, p, kScrimLight.a);
    const int pw = std::min(kProfileW, std::max(scaled(240), W - scaled(32)));
    const int slide_x = static_cast<int>(std::lround((1.0f - p) * static_cast<float>(pw + kProfileRight)));
    const int slide_y = -static_cast<int>(std::lround((1.0f - p) * static_cast<float>(scaled(14))));
    const int px = std::max(scaled(16), W - kProfileRight - pw) + slide_x;
    const int py = std::min(kProfileTop, std::max(scaled(16), H - scaled(180))) + slide_y;
    const int rows_y = py + kProfileHeaderH, row_h = kProfileRowH, row_gap = kProfileRowGap;
    const int visible_cap = std::max(1, (H - rows_y - pad + row_gap) / (row_h + row_gap));
    const int visible = std::min(profile_focus::kCount, visible_cap);
    const int focus = std::clamp(sh.overlay_focus, 0, profile_focus::kCount - 1);
    const int start = std::clamp(focus - visible + 1, 0, profile_focus::kCount - visible);
    const int ph = std::min(H - py - pad,
                            kProfileHeaderH + visible * row_h + (visible - 1) * row_gap + pad);
    if (interactive) ui.hover(hit::kProfileDismiss, 0, 0, W, H);
    ds::sheet_panel(ui, px, py, pw, ph, scaled(18), kOverlay, 150);
    if (interactive) ui.hover(hit::kProfilePanel, px, py, pw, ph);

    // Account header. Reserve space for the online chip and close pill before fitting names.
    const int av = scaled(48), ax = px + pad, ay = py + pad;
    const int cs = scaled(32), close_x = px + pw - pad - cs, close_y = ay + (av - cs) / 2;
    const int tx = ax + av + scaled(14);
    const int chip_h = scaled(28), chip_pad = scaled(10), chip_dot = scaled(8), chip_gap = scaled(6);
    const std::string online = T("Online");
    const int ow = 2 * chip_pad + chip_dot + chip_gap + ui.measure(online, scaled(14), Weight::Bold);
    const int ox = close_x - scaled(10) - ow, oy = ay + (av - chip_h) / 2;
    const int text_w = std::max(scaled(72), ox - scaled(14) - tx);
    if (sh.avatar) {
        ui.image_cover(sh.avatar, ax, ay, av, av);
    } else {
        ui.rounded(ax, ay, av, av, av / 2, kSurfaceHigh);
        char ch = sh.gamertag.empty() ? 'P' : sh.gamertag[0];
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        ui.text(std::string(1, ch), ax + av / 2, vcenter(ui, ay, av, scaled(20), Weight::Bold), scaled(20), kText,
                Weight::Bold, Align::Center);
    }
    ui.rounded(ax + av - scaled(16), ay + av - scaled(16), scaled(16), scaled(16), scaled(8), kOverlay);
    ui.rounded(ax + av - scaled(12), ay + av - scaled(12), scaled(8), scaled(8), scaled(4), kOnline);
    fit_optional(ui, sh.gamertag, "Player", tx, ay, scaled(23), scaled(17), text_w, kText, Weight::Bold);
    const std::string sub = sh.display_name.empty() ? online : sh.display_name;
    fit_text(ui, sub, tx, ay + scaled(32), scaled(17), scaled(13), text_w, kTextMuted, Weight::Regular);
    ui.rounded(ox, oy, ow, chip_h, chip_h / 2, kSurfaceRaised);
    ui.rounded(ox + chip_pad, oy + (chip_h - chip_dot) / 2, chip_dot, chip_dot, chip_dot / 2, kOnline);
    ui.text(online, ox + chip_pad + chip_dot + chip_gap, vcenter(ui, oy, chip_h, scaled(14), Weight::Bold),
            scaled(14), kTextSoft, Weight::Bold);
    const bool hov_close = interactive && ui.hover(hit::kProfileClose, close_x, close_y, cs, cs);
    ui.rounded(close_x, close_y, cs, cs, kRadiusSm, hov_close ? kButtonHover : kSurfaceRaised);
    ui.icon(Icon::Close, close_x + cs / 2, close_y + cs / 2, scaled(15), hov_close ? kText : kTextSoft);

    struct Row {
        Icon icon;
        const char *label;
    };
    const Row rows[profile_focus::kCount] = {
        {Icon::Console, "My consoles"},
        {Icon::Controller, "Controllers"},
        {Icon::Settings, "Settings"},
        {Icon::Search, "Search"},
        {Icon::SignOut, "Sign out"},
    };
    const int rx = px + kProfileRowInset, rw = pw - 2 * kProfileRowInset;
    for (int slot = 0; slot < visible; slot++) {
        const int i = start + slot;
        const int y = rows_y + slot * (row_h + row_gap);
        const bool f = focus == i;
        const bool hov = interactive && ui.hover(hit::kProfileRowBase + i, rx, y, rw, row_h);
        if (interactive && (f || hov)) ui.rounded(rx, y, rw, row_h, kRadiusSm, f ? kPill : kPillHover);
        const bool danger = i == profile_focus::kSignOut;
        const Color ic = danger && (f || hov) ? kDangerText : (f || hov ? kText : kTextSoft);
        ui.icon(rows[i].icon, rx + scaled(24), y + row_h / 2, scaled(22), ic);
        fit_text(ui, T(rows[i].label), rx + scaled(54), vcenter(ui, y, row_h, kTypeCard, Weight::Regular),
                 kTypeCard, scaled(16), rw - scaled(72), ic, f ? Weight::Bold : Weight::Regular);
    }
    if (visible < profile_focus::kCount) {
        const int sw = scaled(4);
        const int track_x = px + pw - scaled(7);
        const int track_h = visible * row_h + (visible - 1) * row_gap;
        const int thumb_h = std::max(scaled(24), track_h * visible / profile_focus::kCount);
        const int max_start = profile_focus::kCount - visible;
        const int thumb_y = rows_y + (track_h - thumb_h) * start / std::max(1, max_start);
        ui.rounded(track_x, rows_y, sw, track_h, sw / 2, alpha(kSurfaceHigh, 200));
        ui.rounded(track_x, thumb_y, sw, thumb_h, sw / 2, kTextMuted);
    }
}

void draw_shell_overlay(Ui &ui, const Shell &sh, double t, float overlay_progress) {
    (void)t;
    if (sh.confirm != kConfirmNone) {
        if (sh.overlay == Overlay::Profile) {
            ui.set_hover_enabled(false);
            draw_profile_overlay(ui, sh, false, 1.0f);
            ui.set_hover_enabled(true);
        } else if (sh.overlay == Overlay::Guide) {
            ui.set_hover_enabled(false);
            draw_guide_overlay(ui, sh, 1.0f);
            ui.set_hover_enabled(true);
        }
        if (sh.confirm == kConfirmQuit) {
            const char *body = sh.confirm_session ? "This ends your stream and closes the app."
                                                  : "Close OpenXCloud and return to your TV.";
            draw_confirm_modal(ui, "Quit app?", body, "Quit", sh.dialog_focus, Icon::Exit, true);
        } else {
            draw_confirm_modal(ui, "Sign out?", "This TV will forget your account.", "Sign out", sh.dialog_focus,
                               Icon::SignOut, true);
        }
        const char *ok = sh.hint_pad ? "A" : "OK";
        const char *back = sh.hint_pad ? "B" : "BACK";
        const Hint hints[] = {{"LEFT / RIGHT", "Choose"}, {ok, "Confirm"}, {back, "Cancel"}};
        footer_hints(ui, hints, 3, false);
        return;
    }
    const char *ok = sh.hint_pad ? "A" : "OK";
    const char *back = sh.hint_pad ? "B" : "BACK";
    if (sh.overlay == Overlay::Guide) {
        draw_guide_overlay(ui, sh, overlay_progress);
        const Hint hints[] = {{ok, "Select"}, {back, "Close"}};
        footer_hints(ui, hints, 2, false);
    } else if (sh.overlay == Overlay::Profile) {
        draw_profile_overlay(ui, sh, true, overlay_progress);
        const Hint hints[] = {{ok, "Select"}, {back, "Close"}};
        footer_hints(ui, hints, 2, false);
    }
}

void draw_header(Ui &ui, const Shell &sh, int active_nav) {
    const int W = ui.width();
    ui.gradient(0, 0, W, kHeaderGradientH, alpha(kStage, 170), alpha(kStage, 0), false);

    // Brand / Guide button (left), logo mark only like the reference header.
    const int mark = kBrandMark;
    const int inset = scaled(12);
    const int gh = scaled(56);
    const int gx = kHeaderMargin - inset, gy = kHeaderCenterY - gh / 2, gw = mark + 2 * inset;
    const bool f_guide = sh.header_focused && sh.header_cursor == shell_focus::kGuide;
    const bool hov_guide = ui.hover(hit::kHeaderGuide, gx, gy, gw, gh);
    if (f_guide) ui.rounded(gx, gy, gw, gh, scaled(16), kPill);
    else if (hov_guide || sh.overlay == Overlay::Guide)
        ui.rounded(gx, gy, gw, gh, scaled(16), Color{255, 255, 255, 20});
    brand_mark(ui, kHeaderMargin, kHeaderCenterY - mark / 2, mark);

    // Centered icon navigation: Home, Consoles, Library (reference spacing).
    struct NavItem {
        Icon icon;
        int id;
        int cursor;
        bool active;
    };
    const NavItem nav[3] = {
        {Icon::Home, hit::kHeaderHome, shell_focus::kHome, active_nav == 1},
        {Icon::Console, hit::kHeaderConsoles, shell_focus::kConsoles, active_nav == 2},
        {Icon::Library, hit::kHeaderLibrary, shell_focus::kLibrary, active_nav == 3},
    };
    for (int i = 0; i < 3; i++) {
        const int cx = W / 2 + (i - 1) * kNavSpacing;
        const int x = cx - kNavButton / 2, y = kHeaderCenterY - kNavButton / 2;
        const bool f = sh.header_focused && sh.header_cursor == nav[i].cursor;
        const bool hov = ui.hover(nav[i].id, x, y, kNavButton, kNavButton);
        if (f) ui.rounded(x, y, kNavButton, kNavButton, kNavButton / 2, kText);
        else if (hov) ui.rounded(x, y, kNavButton, kNavButton, kNavButton / 2, Color{255, 255, 255, 22});
        const Color ic = f ? Color{17, 18, 19} : (nav[i].active ? kText : Color{255, 255, 255, 155});
        ui.icon(nav[i].icon, cx, kHeaderCenterY, kNavIcon, ic);
    }

    // Right side: compact controller indicator and larger profile avatar. The profile hit pill
    // mirrors the Guide hit pill inset so both outer edges stay symmetric.
    const int av = kAvatar, ax = W - kHeaderMargin - av, ay = kHeaderCenterY - av / 2;
    const int cbtn = kHeaderController, cbx = ax - scaled(24) - cbtn, cby = kHeaderCenterY - cbtn / 2;
    const bool f_ctrl = sh.header_focused && sh.header_cursor == shell_focus::kControllers;
    const bool hov_ctrl = ui.hover(hit::kHeaderControllers, cbx, cby, cbtn, cbtn);
    if (f_ctrl) ui.rounded(cbx, cby, cbtn, cbtn, kRadiusSm + scaled(4), kText);
    else if (hov_ctrl) ui.rounded(cbx, cby, cbtn, cbtn, kRadiusSm + scaled(4), Color{255, 255, 255, 22});
    const Color ctrl_ic = f_ctrl ? Color{17, 18, 19} : (sh.pad_present ? kText : kTextSoft);
    ui.icon(Icon::Controller, cbx + cbtn / 2, kHeaderCenterY, kHeaderControllerIcon, ctrl_ic);
    const int pbx = ax - inset, pby = ay - inset, pbs = av + 2 * inset;
    const bool f_profile = sh.header_focused && sh.header_cursor == shell_focus::kProfile;
    const bool hov_profile = ui.hover(hit::kHeaderProfile, pbx, pby, pbs, pbs);
    if (f_profile) ui.rounded(pbx, pby, pbs, pbs, pbs / 2, kPill);
    else if (hov_profile || sh.overlay == Overlay::Profile)
        ui.rounded(pbx, pby, pbs, pbs, pbs / 2, Color{255, 255, 255, 24});
    if (sh.avatar) {
        ui.image_cover(sh.avatar, ax, ay, av, av);
    } else {
        ui.rounded(ax, ay, av, av, av / 2, kSurfaceHigh);
        char ch = sh.gamertag.empty() ? 'P' : sh.gamertag[0];
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        ui.text(std::string(1, ch), ax + av / 2, vcenter(ui, ay, av, scaled(24), Weight::Bold), scaled(24), kText,
                Weight::Bold, Align::Center);
    }
}

}  // namespace xs::screens
