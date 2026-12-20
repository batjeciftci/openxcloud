// screens_pairing
#include "adapters/ui/sdl/screens_internal.hpp"
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// Controllers / pairing
// ---------------------------------------------------------------------------------------------
void pairing(Ui &ui, const PairState &s, bool pip) {
    (void)pip;
    const int W = ui.width();
    const int M = kMargin, right = W - M, cw = right - M;
    stage_bg(ui);
    const bool modal = s.confirm_unpair;
    ui.set_hover_enabled(!modal);
    const int mark_y = scaled(26), mark_sz = scaled(34);
    brand_mark(ui, M, mark_y, mark_sz);
    const int chip_cy = mark_y + mark_sz / 2;
    if (s.pad_present || !s.pad_name.empty() || s.hint_pad) {
        std::string label = s.pad_present ? (s.pad_name.empty() ? T("Controller") : s.pad_name) : T("Remote");
        const int pad = scaled(14), icon = scaled(18), gap = scaled(8), h = scaled(38);
        int lw = std::min(ui.measure(label, scaled(16), Weight::Regular), scaled(190));
        int pw = 2 * pad + icon + gap + lw;
        int px = right - pw, py = chip_cy - h / 2;
        ui.rounded(px, py, pw, h, h / 2, alpha(kSurfaceRaised, 220));
        ui.icon(Icon::Controller, px + pad + icon / 2, chip_cy, icon, s.pad_present ? kText : kTextMuted);
        fit_text(ui, label, px + pad + icon + gap, vcenter(ui, py, h, scaled(16), Weight::Regular), scaled(16),
                 scaled(13), lw, s.pad_present ? kTextSoft : kTextMuted, Weight::Regular, Align::Left);
    }

    ui.text(T("Controllers"), M, kPageTitleY, kTypeTitle, kText, Weight::Bold);
    {
        char meta[64];
        snprintf(meta, sizeof meta, "%d %s", static_cast<int>(s.connected.size()), T("Connected"));
        ui.text(s.scanning ? T("Scanning") : meta, right,
                vcenter(ui, kPageTitleY, ui.line_height(kTypeTitle, Weight::Bold), kTypeSmall, Weight::Regular),
                kTypeSmall, kTextMuted, Weight::Regular, Align::Right);
    }

    const char *back = s.hint_pad ? "B" : "BACK";

    if (!s.can_pair) {
        const Hint hints[] = {{back, "Back"}};
        if (s.connected.empty()) {
            const int pw = std::min(cw, scaled_even(1040)), ph = scaled(340);
            const int px = M + (cw - pw) / 2, py = scaled(268);
            ui.rounded(px, py, pw, ph, kRadiusSheet, kSurface);
            const int cx = px + pw / 2;
            const int icon = scaled(52);
            ui.icon(Icon::Controller, cx, py + scaled(72), icon, kTextMuted);
            const int title_fs = scaled(32), title_gap = scaled(3);
            const auto title_lines =
                wrap_lines(ui, std::string(T("Pair in TV Settings")), title_fs, pw - 2 * scaled(60), Weight::Bold);
            const int title_h = wrap_height(ui, title_lines, title_fs, title_gap, Weight::Bold);
            const int title_y = py + scaled(124);
            draw_text_lines(ui, title_lines, cx, title_y, title_fs, title_gap, kText, Weight::Bold, Align::Center);
            std::string status =
                s.status.empty()
                    ? std::string(T("Use Bluetooth Connection to add a controller. Connected pads appear here."))
                    : s.status;
            const int desc_fs = scaled(21), desc_gap = scaled(6);
            const auto desc_lines = wrap_lines(ui, plain_arrow(T(status.c_str())), desc_fs,
                                               std::min(pw - scaled(180), scaled(880)), Weight::Regular);
            const int desc_y = title_y + title_h + scaled(24);
            draw_text_lines(ui, desc_lines, cx, desc_y, desc_fs, desc_gap, kTextMuted, Weight::Regular,
                            Align::Center);
            footer_hints(ui, hints, 1);
            return;
        }

        // Read-only connected list for TVs that manage Bluetooth pairing themselves.
        const int pw = std::min(cw, scaled_even(1040));
        const int px = M + (cw - pw) / 2;
        const int top = scaled(194), pad = scaled(12), gap = scaled(8);
        const int row_h = scaled(78), slot_h = row_h + gap;
        const int status_h = s.status.empty() ? 0 : scaled(48);
        const int avail_h = ui.height() - top - scaled(126);
        const int max_rows = std::max(4, (avail_h - 2 * pad - status_h + gap) / slot_h);
        const int shown = std::min(static_cast<int>(s.connected.size()), max_rows);
        const int sheet_h = 2 * pad + shown * slot_h - gap + status_h;
        ui.rounded(px, top, pw, sheet_h, kRadiusSheet, kSurface);
        const int row_x = px + pad, row_w = pw - 2 * pad;
        const int status_fs = scaled(17), name_fs = scaled(22);
        for (int i = 0; i < shown; i++) {
            const int y = top + pad + i * slot_h;
            ui.rounded(row_x, y, row_w, row_h, kRadiusMd, kSidebar);
            const int cy = y + row_h / 2;
            ui.icon(Icon::Controller, row_x + scaled(42), cy, scaled(26), kTextSoft);
            const int text_x = row_x + scaled(78);
            const char *state = T("Connected");
            const int state_w = ui.measure(state, status_fs, Weight::Regular);
            const int state_x = row_x + row_w - scaled(26) - state_w;
            status_dot(ui, kOnline, state_x - scaled(14), cy, scaled(5));
            ui.text(state, state_x, vcenter(ui, y, row_h, status_fs, Weight::Regular), status_fs, kTextMuted,
                    Weight::Regular);
            fit_text(ui, s.connected[static_cast<size_t>(i)], text_x, vcenter(ui, y, row_h, name_fs, Weight::Regular),
                     name_fs, scaled(15), state_x - scaled(30) - text_x, kText, Weight::Regular, Align::Left);
        }
        if (!s.status.empty()) {
            const int status_y = top + pad + shown * slot_h - gap + scaled(10);
            fit_text(ui, s.status, px + pad + scaled(12), status_y, scaled(17), scaled(13), pw - 2 * pad - scaled(24),
                     kTextMuted, Weight::Regular);
        }
        footer_hints(ui, hints, 1);
        return;
    }

    const int paired_n = static_cast<int>(s.paired.size());
    const int disc_n = static_cast<int>(s.devices.size());
    const int total = 1 + paired_n + disc_n;
    const int visible = 7, slot_h = scaled(84), row_h = scaled(78), pad = scaled(8);
    const int top = scaled(194);
    const int gap = kGridGap;
    const int list_w = (cw - gap) * 58 / 100;
    const int deck_x = M + list_w + gap;
    const int deck_w = right - deck_x;
    const int need_slots = std::max(total, 1 + std::min(4, static_cast<int>(s.connected.size())) + 1);
    const int slots = std::clamp(need_slots, 3, visible);
    const int list_h = slots * slot_h + pad + scaled(4);
    const int focus = std::clamp(s.focus, 0, std::max(0, total - 1));
    const int start = std::clamp(focus - std::max(1, slots - 1) / 2, 0, std::max(0, total - slots));

    const int chip_h = scaled(40), chip_radius = chip_h / 2;
    ui.rounded(M, top, list_w, list_h, kRadiusSheet, kSidebar);
    for (int i = start; i < total && i < start + slots; i++) {
        const int y = top + pad + (i - start) * slot_h;
        const int x = M + pad, w = list_w - 2 * pad;
        const bool f = i == focus;
        const bool hov = ui.hover(i == 0 ? hit::kPairScan : hit::kPairRowBase + i, x, y, w, row_h);
        bool danger = false;
        if (i >= 1 && i <= paired_n) {
            const PairDevice &d = s.paired[static_cast<size_t>(i - 1)];
            danger = d.action == 1;
        }
        if (f || hov) ui.rounded(x, y, w, row_h, kRadiusMd, f ? kPill : kPillHover);
        const int tx = x + scaled(20);
        const int chip_right = x + w - scaled(16);
        if (i == 0) {
            fit_text(ui, T("Scan for controllers"), tx, vcenter(ui, y, row_h, scaled(22), Weight::Regular),
                     scaled(22), scaled(17), chip_right - tx - scaled(130), f || hov ? kText : kTextSoft,
                     f ? Weight::Bold : Weight::Regular);
            if (s.scanning || s.busy) {
                const double tt = static_cast<double>(SDL_GetTicks()) / 1000.0;
                const int scanning_fs = scaled(18);
                const int lw = ui.measure(T("Scanning"), scanning_fs, Weight::Regular);
                ui.text(T("Scanning"), chip_right, vcenter(ui, y, row_h, scanning_fs, Weight::Regular), scanning_fs,
                        kTextMuted, Weight::Regular, Align::Right);
                ui.spinner(chip_right - lw - scaled(24), y + row_h / 2, scaled(13), tt, kTextMuted);
            } else {
                const char *scan = T("Scan");
                const int chip_fs = scaled(18);
                const int cwid = std::max(scaled(92), ui.measure(scan, chip_fs, Weight::Regular) + scaled(36));
                const int chip_x = chip_right - cwid, chip_y = y + (row_h - chip_h) / 2;
                ui.rounded(chip_x, chip_y, cwid, chip_h, chip_radius, f ? kAccent : (hov ? kButtonHover : kButton));
                ui.text(scan, chip_x + cwid / 2, vcenter(ui, chip_y, chip_h, chip_fs, f ? Weight::Bold : Weight::Regular),
                        chip_fs, f ? kAccentInk : kText, f ? Weight::Bold : Weight::Regular, Align::Center);
            }
        } else {
            const bool paired = i <= paired_n;
            const PairDevice &d = paired ? s.paired[static_cast<size_t>(i - 1)]
                                         : s.devices[static_cast<size_t>(i - 1 - paired_n)];
            const char *act = T(paired ? (d.action == 1 ? "Unpair" : (d.connected ? "Disconnect" : "Connect"))
                                       : "Pair");
            const int chip_fs = scaled(18);
            const int chip_w =
                std::clamp(ui.measure(act, chip_fs, Weight::Regular) + scaled(36), scaled(108), scaled(200));
            const int chip_x = chip_right - (f ? scaled(26) : 0) - chip_w;
            const int chip_y = y + (row_h - chip_h) / 2;
            if (f) {
                const int chev = scaled(15), off = scaled(18);
                ui.icon(Icon::ChevronLeft, chip_x - off, y + row_h / 2, chev, kText);
                ui.icon(Icon::ChevronRight, chip_x + chip_w + off, y + row_h / 2, chev, kText);
            }
            const int name_max = chip_x - scaled(14) - tx - (f ? scaled(10) : 0);
            fit_text(ui, d.name, tx, y + scaled(14), scaled(22), scaled(16), name_max, kText,
                     f ? Weight::Bold : Weight::Regular);
            if (paired) {
                ui.text(T(d.connected ? "Connected" : "Paired"), tx, y + scaled(45), scaled(16),
                        d.connected ? kOnline : kTextMuted, Weight::Regular);
            } else {
                fit_text(ui, d.address, tx, y + scaled(45), scaled(15), scaled(12), name_max, kTextMuted,
                         Weight::Regular);
            }
            const Color chip_bg = f ? (danger ? kDanger : kAccent) : (hov ? kButtonHover : kButton);
            ui.rounded(chip_x, chip_y, chip_w, chip_h, chip_radius, chip_bg);
            fit_text(ui, act, chip_x + chip_w / 2, vcenter(ui, chip_y, chip_h, chip_fs, Weight::Regular), chip_fs,
                     scaled(14), chip_w - scaled(16), f ? (danger ? kDangerInk : kAccentInk) : (danger ? kDangerText : kText),
                     f ? Weight::Bold : Weight::Regular, Align::Center);
        }
    }

    // Connected / status deck.
    ui.rounded(deck_x, top, deck_w, list_h, kRadiusSheet, kSurface);
    const int deck_pad = scaled(24);
    const int deck_head_y = top + scaled(18);
    ui.text(T("Connected"), deck_x + deck_pad, deck_head_y, scaled(19), kTextSoft, Weight::Bold);
    if (s.scanning || s.busy) {
        const double tt = static_cast<double>(SDL_GetTicks()) / 1000.0;
        const int scan_fs = scaled(18);
        const int scan_w = ui.measure(T("Scanning"), scan_fs, Weight::Regular);
        const int scan_x = deck_x + deck_w - deck_pad - scan_w;
        const int scan_cy = deck_head_y + ui.line_height(scaled(19), Weight::Bold) / 2;
        ui.spinner(scan_x - scaled(18), scan_cy, scaled(12), tt, kAccent);
        ui.text(T("Scanning"), scan_x, deck_head_y, scan_fs, kTextMuted, Weight::Regular);
    }
    const int conn_x = deck_x + scaled(70);
    if (s.connected.empty()) {
        ui.icon(Icon::Controller, deck_x + scaled(44), top + scaled(82), scaled(26), kTextMuted);
        fit_text(ui, T("No controllers connected"), conn_x, top + scaled(66), scaled(20), scaled(15),
                 deck_w - scaled(70) - scaled(24), kTextMuted, Weight::Regular);
    } else {
        for (size_t i = 0; i < s.connected.size() && i < 4; i++) {
            const int ry = top + scaled(58) + static_cast<int>(i) * scaled(56);
            ui.icon(Icon::Controller, deck_x + scaled(44), ry + scaled(19), scaled(21), kTextSoft);
            fit_text(ui, s.connected[i], conn_x, ry + scaled(6), scaled(20), scaled(15),
                     deck_w - scaled(70) - scaled(130), kText, Weight::Regular, Align::Left);
            const int active_fs = scaled(17);
            const int active_w = ui.measure(T("Active"), active_fs, Weight::Regular);
            const int active_x = deck_x + deck_w - scaled(22) - active_w;
            const int active_cy = ry + scaled(8) + ui.line_height(active_fs, Weight::Regular) / 2;
            status_dot(ui, kOnline, active_x - scaled(12), active_cy, scaled(4));
            ui.text(T("Active"), active_x, ry + scaled(8), active_fs, kTextMuted, Weight::Regular);
        }
    }
    const int slot_rows = std::max(1, std::min(4, static_cast<int>(s.connected.size())));
    const int status_fs = scaled(19);
    const int status_top = top + scaled(58) + slot_rows * scaled(56) + scaled(6);
    const int status_y = status_top + scaled(16);
    const int avail_bottom = top + list_h - scaled(20) - (s.info.empty() ? 0 : scaled(34));
    const int lh = ui.line_height(status_fs, Weight::Regular) + scaled(4);
    const int max_lines = std::clamp((avail_bottom - status_y) / std::max(1, lh), 1, 4);
    draw_wrapped(ui, T(s.status.c_str()), deck_x + deck_pad, status_y, status_fs, deck_w - scaled(48),
                 scaled(4), kTextMuted, Weight::Regular, Align::Left, max_lines);
    if (!s.info.empty())
        fit_text(ui, plain_arrow(s.info), deck_x + deck_pad, top + list_h - scaled(38), scaled(16), scaled(13),
                 deck_w - scaled(48), kTextDim, Weight::Regular, Align::Left);

    if (modal) {
        ui.set_hover_enabled(true);
        draw_confirm_modal(ui, "Unpair controller?", s.confirm_name, "Unpair", s.confirm_focus, Icon::Controller,
                           true);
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
