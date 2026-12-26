// Redesigned OLED Controllers & Pairing screen using Wave 1 design_system primitives.
#include "adapters/ui/sdl/design_system.hpp"
#include "adapters/ui/sdl/screens_internal.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

namespace {

bool is_playstation_name(const std::string &name) {
    auto contains_ci = [&](const char *needle) {
        std::string low = name;
        for (char &c : low)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return low.find(needle) != std::string::npos;
    };
    return contains_ci("dualsense") || contains_ci("dualshock") || contains_ci("playstation") ||
           contains_ci("sony") || contains_ci("ps4") || contains_ci("ps5");
}

void draw_controller_status_card(Ui &ui, const PairState &s, int x, int y, int w, int h) {
    ds::sheet_panel(ui, x, y, w, h, kRadiusSheet, kSurface, 120, kHairline);

    const bool has_pad = s.pad_present || !s.connected.empty();
    const std::string active_name =
        s.pad_present && !s.pad_name.empty()
            ? s.pad_name
            : (!s.connected.empty() ? s.connected.front() : std::string(T("No controllers connected")));
    const bool ps = s.pad_playstation || is_playstation_name(active_name);

    // Leading controller icon badge.
    const int icon_box = scaled(68);
    const int ix = x + scaled(26);
    const int iy = y + (h - icon_box) / 2;
    ui.rounded(ix, iy, icon_box, icon_box, scaled(18), has_pad ? alpha(kAccent, 28) : kSurfaceRaised);
    ui.icon(Icon::Controller, ix + icon_box / 2, iy + icon_box / 2, scaled(34),
            has_pad ? kAccent : muted_color(ui));

    // Right side: live button-press feedback indicator pill.
    const bool btn_flash = has_pad && !s.last_button.empty() && s.last_button_age_s < 1.6;
    const std::string test_label =
        btn_flash ? (std::string(T("Button pressed")) + ": " + s.last_button)
                  : std::string(T(has_pad ? "Press any button to test" : "Ready when connected"));
    const int pill_h = scaled(40);
    const int test_w =
        std::min(w / 3, std::max(scaled(180), ui.measure_raw(test_label, kTypeBadge, Weight::Bold) + scaled(34)));
    const int test_x = x + w - scaled(26) - test_w;
    const int test_y = y + (h - pill_h) / 2;
    ui.rounded(test_x, test_y, test_w, pill_h, pill_h / 2,
               btn_flash ? kAccent : alpha(kSurfaceRaised, 230));
    fit_text_raw(ui, test_label, test_x + test_w / 2,
                 vcenter(ui, test_y, pill_h, kTypeBadge, btn_flash ? Weight::Bold : Weight::Regular),
                 kTypeBadge, scaled(11), test_w - scaled(22),
                 btn_flash ? kAccentInk : (has_pad ? kTextSoft : muted_color(ui)),
                 btn_flash ? Weight::Bold : Weight::Regular, Align::Center);

    // Center info stack: controller name + status pill + Xbox/PlayStation badge.
    const int tx = ix + icon_box + scaled(22);
    const int text_max = std::max(scaled(180), test_x - scaled(24) - tx);
    fit_text_raw(ui, active_name, tx, y + scaled(22), scaled(26), scaled(18), text_max,
                 has_pad ? kText : muted_color(ui), Weight::Bold, Align::Left);

    int bx = tx;
    const int by = y + scaled(66);
    const int badge_h = scaled(28);
    if (has_pad) {
        bx += ds::pill_badge(ui, T("Connected"), bx, by, badge_h, kAccent, kAccentInk,
                             kTypeBadge, scaled(12), Weight::Bold) +
              scaled(10);
        bx += ds::pill_badge(ui, ps ? "PlayStation" : "Xbox", bx, by, badge_h, kSurfaceHigh, kTextSoft,
                             kTypeBadge, scaled(12), Weight::Bold) +
              scaled(10);
        if (s.connected.size() > 1) {
            char extra[32];
            snprintf(extra, sizeof extra, "+%d", static_cast<int>(s.connected.size()) - 1);
            ds::pill_badge(ui, extra, bx, by, badge_h, kSurfaceRaised, kTextSoft, kTypeBadge, scaled(11),
                           Weight::Bold);
        }
    } else {
        ds::pill_badge(ui, T("Not connected"), bx, by, badge_h, kSurfaceRaised, muted_color(ui),
                       kTypeBadge, scaled(12), Weight::Bold);
    }
}

void draw_onboarding_steps(Ui &ui, int x, int y, int w, int h) {
    ds::sheet_panel(ui, x, y, w, h, kRadiusSheet, kSurface, 120, kHairline);
    const int pad = scaled(32);
    ui.text(T("Pair in TV Settings"), x + pad, y + scaled(26), kTypeSection, kText, Weight::Bold);
    ui.text(T("Your TV manages Bluetooth pairing directly."), x + pad, y + scaled(66), kTypeSmall,
            muted_color(ui), Weight::Regular);

    struct Step {
        const char *num;
        const char *title;
        const char *sub;
    };
    const Step steps[3] = {
        {"1", "Put your controller in pairing mode", "Hold Pair (Xbox) or Create + PS (DualSense)."},
        {"2", "Open Bluetooth in TV Settings", "Select your controller from the TV's device list."},
        {"3", "Return to OpenXCloud", "Connected controllers appear automatically above."},
    };
    const int step_y0 = y + scaled(118);
    const int row_h = scaled(82);
    const int dot = scaled(38);
    for (int i = 0; i < 3; i++) {
        const int ry = step_y0 + i * row_h;
        ui.rounded(x + pad, ry + scaled(8), dot, dot, dot / 2, kAccent);
        ui.text_raw(steps[i].num, x + pad + dot / 2, vcenter(ui, ry + scaled(8), dot, scaled(19), Weight::Bold),
                    scaled(19), kAccentInk, Weight::Bold, Align::Center);
        const int tx = x + pad + dot + scaled(18);
        const int tw = w - 2 * pad - dot - scaled(18);
        fit_text(ui, T(steps[i].title), tx, ry + scaled(4), scaled(22), scaled(16), tw, kText,
                 Weight::Bold, Align::Left);
        fit_text(ui, T(steps[i].sub), tx, ry + scaled(34), scaled(18), scaled(14), tw, muted_color(ui),
                 Weight::Regular, Align::Left);
    }
}

}  // namespace

void pairing(Ui &ui, const PairState &s, bool pip) {
    (void)pip;
    const int W = ui.width();
    const int M = kMargin, right = W - M, cw = right - M;
    stage_bg(ui);
    const bool modal = s.confirm_unpair;
    ui.set_hover_enabled(!modal);

    const int mark_y = scaled(26), mark_sz = scaled(34);
    brand_mark(ui, M, mark_y, mark_sz);
    ui.text(T("Controllers"), M, kPageTitleY, kTypeTitle, kText, Weight::Bold);
    {
        char meta[64];
        snprintf(meta, sizeof meta, "%d %s", static_cast<int>(s.connected.size()), T("Connected"));
        ui.text(s.scanning ? T("Scanning") : meta, right,
                vcenter(ui, kPageTitleY, ui.line_height(kTypeTitle, Weight::Bold), kTypeSmall, Weight::Regular),
                kTypeSmall, s.scanning ? kAccent : muted_color(ui), Weight::Regular, Align::Right);
    }

    const char *back = s.hint_pad ? "B" : "BACK";

    // Top connected-controller status card (always shown).
    const int card_y = scaled(162);
    const int card_h = scaled(118);
    draw_controller_status_card(ui, s, M, card_y, cw, card_h);

    const int body_y = card_y + card_h + scaled(24);
    const int gap = kGridGap;

    if (!s.can_pair) {
        const Hint hints[] = {{back, "Back"}};
        if (s.connected.empty()) {
            draw_onboarding_steps(ui, M, body_y, cw, scaled(392));
            footer_hints(ui, hints, 1);
            return;
        }
        // Two-column OLED view: onboarding card left, connected devices list right.
        const int left_w = (cw - gap) * 56 / 100;
        const int right_x = M + left_w + gap;
        const int right_w = right - right_x;
        const int panel_h = scaled(392);
        draw_onboarding_steps(ui, M, body_y, left_w, panel_h);
        ds::sheet_panel(ui, right_x, body_y, right_w, panel_h, kRadiusSheet, kSidebar, 120, kHairline);
        const int pad = scaled(24);
        ui.text(T("Active controllers"), right_x + pad, body_y + scaled(24), kTypeCard, kTextSoft,
                Weight::Bold);
        const int row_h = scaled(68), row_gap = scaled(10);
        const int ry0 = body_y + scaled(74);
        const int shown = std::min(4, static_cast<int>(s.connected.size()));
        for (int i = 0; i < shown; i++) {
            const int ry = ry0 + i * (row_h + row_gap);
            const int rx = right_x + pad, rw = right_w - 2 * pad;
            ui.rounded(rx, ry, rw, row_h, kRadiusMd, kSurface);
            ui.icon(Icon::Controller, rx + scaled(30), ry + row_h / 2, scaled(24), kAccent);
            const int pill_w = ds::pill_badge(ui, T("Active"), rx + rw - scaled(106),
                                              ry + (row_h - scaled(26)) / 2, scaled(26),
                                              alpha(kAccent, 38), kAccent, kTypeBadge, scaled(12));
            fit_text_raw(ui, s.connected[static_cast<size_t>(i)], rx + scaled(58),
                         vcenter(ui, ry, row_h, scaled(20), Weight::Regular), scaled(20), scaled(14),
                         rw - scaled(82) - pill_w, kText, Weight::Regular, Align::Left);
        }
        footer_hints(ui, hints, 1);
        return;
    }

    // Legacy in-app Bluetooth pairing (webOS 4.x): redesigned with OLED hairline panels.
    const int paired_n = static_cast<int>(s.paired.size());
    const int disc_n = static_cast<int>(s.devices.size());
    const int total = 1 + paired_n + disc_n;
    const int visible = 6, slot_h = scaled(82), row_h = scaled(74), pad = scaled(10);
    const int list_w = (cw - gap) * 60 / 100;
    const int deck_x = M + list_w + gap;
    const int deck_w = right - deck_x;
    const int need_slots = std::max(total, 4);
    const int slots = std::clamp(need_slots, 3, visible);
    const int list_h = slots * slot_h + 2 * pad + scaled(40);
    const int focus = std::clamp(s.focus, 0, std::max(0, total - 1));
    const int start = std::clamp(focus - std::max(1, slots - 1) / 2, 0, std::max(0, total - slots));

    ds::sheet_panel(ui, M, body_y, list_w, list_h, kRadiusSheet, kSidebar, 120, kHairline);
    ui.text(T("Pair a new controller"), M + pad + scaled(16), body_y + scaled(16), kTypeSmall, muted_color(ui),
            Weight::Bold);
    const int rows_top = body_y + scaled(46);
    const int chip_h = scaled(38), chip_radius = chip_h / 2;

    for (int i = start; i < total && i < start + slots; i++) {
        const int y = rows_top + (i - start) * slot_h;
        const int x = M + pad, w = list_w - 2 * pad;
        const bool f = i == focus;
        const bool hov = ui.hover(i == 0 ? hit::kPairScan : hit::kPairRowBase + i, x, y, w, row_h);
        bool danger = false;
        if (i >= 1 && i <= paired_n) {
            const PairDevice &d = s.paired[static_cast<size_t>(i - 1)];
            danger = d.action == 1;
        }
        if (f) {
            const ds::FocusBox fb =
                ds::focus_frame(ui, x, y, w, row_h, kRadiusMd, 1.0f, danger ? kDanger : kAccent, false, hov,
                                kSidebar, false);
            ui.rounded(fb.x, fb.y, fb.w, fb.h, fb.radius, kPill);
        } else {
            ds::action_row(ui, x, y, w, row_h, kRadiusMd, false, hov, kPill, kPillHover);
        }
        const int tx = x + scaled(20);
        const int chip_right = x + w - scaled(16);
        if (i == 0) {
            fit_text(ui, T("Scan for controllers"), tx, vcenter(ui, y, row_h, scaled(21), Weight::Regular),
                     scaled(21), scaled(16), chip_right - tx - scaled(150), f || hov ? kText : kTextSoft,
                     f ? Weight::Bold : Weight::Regular);
            if (s.scanning || s.busy) {
                const double tt = static_cast<double>(SDL_GetTicks()) / 1000.0;
                const int scanning_fs = scaled(17);
                const int lw = ui.measure(T("Scanning"), scanning_fs, Weight::Regular);
                ui.text(T("Scanning"), chip_right, vcenter(ui, y, row_h, scanning_fs, Weight::Regular),
                        scanning_fs, kAccent, Weight::Regular, Align::Right);
                ui.spinner(chip_right - lw - scaled(22), y + row_h / 2, scaled(12), tt, kAccent);
            } else {
                const char *scan = T("Scan");
                const int chip_fs = scaled(17);
                const int cwid = std::max(scaled(96), ui.measure(scan, chip_fs, Weight::Bold) + scaled(34));
                const int chip_x = chip_right - cwid, chip_y = y + (row_h - chip_h) / 2;
                ds::pill_badge(ui, scan, chip_x, chip_y, chip_h,
                               f ? kAccent : (hov ? kButtonHover : kButton),
                               f ? kAccentInk : kText, chip_fs, scaled(16), Weight::Bold);
            }
        } else {
            const bool paired = i <= paired_n;
            const PairDevice &d = paired ? s.paired[static_cast<size_t>(i - 1)]
                                         : s.devices[static_cast<size_t>(i - 1 - paired_n)];
            const char *act =
                T(paired ? (d.action == 1 ? "Unpair" : (d.connected ? "Disconnect" : "Connect")) : "Pair");
            const int chip_fs = scaled(17);
            const int chip_w =
                std::clamp(ui.measure(act, chip_fs, Weight::Bold) + scaled(34), scaled(108), scaled(200));
            const int chip_x = chip_right - (f ? scaled(26) : 0) - chip_w;
            const int chip_y = y + (row_h - chip_h) / 2;
            if (f) {
                const int chev = scaled(15), off = scaled(18);
                ui.icon(Icon::ChevronLeft, chip_x - off, y + row_h / 2, chev, kText);
                ui.icon(Icon::ChevronRight, chip_x + chip_w + off, y + row_h / 2, chev, kText);
            }
            const int name_max = chip_x - scaled(14) - tx - (f ? scaled(10) : 0);
            fit_text_raw(ui, d.name, tx, y + scaled(12), scaled(21), scaled(16), name_max, kText,
                         f ? Weight::Bold : Weight::Regular);
            if (paired) {
                ui.text(T(d.connected ? "Connected" : "Paired"), tx, y + scaled(42), scaled(15),
                        d.connected ? kOnline : muted_color(ui), Weight::Regular);
            } else {
                fit_text_raw(ui, d.address, tx, y + scaled(42), scaled(14), scaled(12), name_max,
                             muted_color(ui), Weight::Regular);
            }
            const Color chip_bg = f ? (danger ? kDanger : kAccent) : (hov ? kButtonHover : kButton);
            ui.rounded(chip_x, chip_y, chip_w, chip_h, chip_radius, chip_bg);
            fit_text_raw(ui, act, chip_x + chip_w / 2, vcenter(ui, chip_y, chip_h, chip_fs, Weight::Bold),
                         chip_fs, scaled(13), chip_w - scaled(16),
                         f ? (danger ? kDangerInk : kAccentInk) : (danger ? kDangerText : kText),
                         Weight::Bold, Align::Center);
        }
    }

    // Status & guidance deck.
    ds::sheet_panel(ui, deck_x, body_y, deck_w, list_h, kRadiusSheet, kSurface, 120, kHairline);
    const int deck_pad = scaled(26);
    ui.text(T("Status"), deck_x + deck_pad, body_y + scaled(22), kTypeCard, kTextSoft, Weight::Bold);
    if (s.scanning || s.busy) {
        const double tt = static_cast<double>(SDL_GetTicks()) / 1000.0;
        const int scan_fs = scaled(17);
        const int scan_w = ui.measure(T("Scanning"), scan_fs, Weight::Regular);
        const int scan_x = deck_x + deck_w - deck_pad - scan_w;
        const int scan_cy = body_y + scaled(22) + ui.line_height(kTypeCard, Weight::Bold) / 2;
        ui.spinner(scan_x - scaled(18), scan_cy, scaled(11), tt, kAccent);
        ui.text(T("Scanning"), scan_x, body_y + scaled(22), scan_fs, kAccent, Weight::Regular);
    }
    const int status_y = body_y + scaled(68);
    const int status_fs = scaled(19);
    const int avail_bottom = body_y + list_h - scaled(24) - (s.info.empty() ? 0 : scaled(38));
    const int lh = ui.line_height(status_fs, Weight::Regular) + scaled(5);
    const int max_lines = std::clamp((avail_bottom - status_y) / std::max(1, lh), 1, 6);
    const std::string status = s.status.empty() ? std::string(T("Select your controller and press OK / A to pair.")) : std::string(T(s.status.c_str()));
    draw_wrapped(ui, status, deck_x + deck_pad, status_y, status_fs, deck_w - 2 * deck_pad, scaled(5),
                 muted_color(ui), Weight::Regular, Align::Left, max_lines);
    if (!s.info.empty()) {
        fit_text_raw(ui, plain_arrow(s.info), deck_x + deck_pad, body_y + list_h - scaled(40), scaled(16),
                     scaled(13), deck_w - 2 * deck_pad, kTextDim, Weight::Regular, Align::Left);
    }

    if (modal) {
        ui.set_hover_enabled(true);
        draw_confirm_modal(ui, "Unpair controller?", s.confirm_name, "Unpair", s.confirm_focus,
                           Icon::Controller, true);
    }
    const char *ok = s.hint_pad ? "A" : "OK";
    Hint hints[4];
    int hn = 0;
    if (modal) {
        hints[hn++] = {"LEFT / RIGHT", "Choose"};
        hints[hn++] = {ok, "Confirm"};
        hints[hn++] = {back, "Cancel"};
    } else {
        hints[hn++] = {ok, "Select"};
        hints[hn++] = {"LEFT / RIGHT", "Action"};
        hints[hn++] = {s.hint_pad ? "LB / RB" : "CH+ / CH-", "Scan"};
        hints[hn++] = {back, "Back"};
    }
    footer_hints(ui, hints, hn);
}

}  // namespace xs::screens
