// XDS Controllers & Pairing screen (#060709 base, subtle green wash, r=32 #1B1D20 sheets,
// Fluent Controller icons, soft glowing white XDS focus halos).
#include "design_system.hpp"
#include "i18n.hpp"
#include "screens_internal.hpp"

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
    ds::sheet_panel(ui, x, y, w, h, kRadiusDialog, kOverlay, 120, kHairline);

    const bool has_pad = s.pad_present || !s.connected.empty();
    // Name the controller in use; the "+N" badge counts the others.
    const size_t active_row = s.last_button_row > 0 ? static_cast<size_t>(s.last_button_row) : 0;
    const std::string active_name =
        active_row < s.connected.size()
            ? s.connected[active_row]
            : (s.pad_present && !s.pad_name.empty() ? s.pad_name : std::string(T("No controllers connected")));
    const bool ps = s.pad_playstation || is_playstation_name(active_name);

    const int icon_box = scaled(68);
    const int ix = x + scaled(26);
    const int iy = y + (h - icon_box) / 2;
    ui.rounded(ix, iy, icon_box, icon_box, kRadiusCard, has_pad ? alpha(kAccentCta, 64) : kCard);
    ui.icon(has_pad ? Icon::Controller : Icon::ControllerDisconnected, ix + icon_box / 2, iy + icon_box / 2,
            scaled(34), has_pad ? kText : muted_color(ui));

    const bool btn_flash = has_pad && !s.last_button.empty() && s.last_button_age_s < 1.6;
    const std::string test_label =
        btn_flash ? (std::string(T("Button pressed")) + ": " + s.last_button)
                  : std::string(T(has_pad ? "Press any button to test" : "Ready when connected"));
    const int pill_h = scaled(40);
    const int test_w = std::min(
        w / 3, std::max(scaled(180), ui.measure_raw(test_label, kTypeBadge, Weight::Bold) + scaled(34)));
    const int test_x = x + w - scaled(26) - test_w;
    const int test_y = y + (h - pill_h) / 2;
    ui.rounded(test_x, test_y, test_w, pill_h, pill_h / 2, btn_flash ? kAccentCta : kGlassButton);
    fit_text_raw(ui, test_label, test_x + test_w / 2,
                 vcenter(ui, test_y, pill_h, kTypeBadge, btn_flash ? Weight::Bold : Weight::Regular),
                 kTypeBadge, scaled(11), test_w - scaled(22),
                 btn_flash ? kAccentCtaInk : (has_pad ? kTextSoft : muted_color(ui)),
                 btn_flash ? Weight::Bold : Weight::Regular, Align::Center);

    const int tx = ix + icon_box + scaled(22);
    const int text_max = std::max(scaled(180), test_x - scaled(24) - tx);
    fit_text_raw(ui, active_name, tx, y + scaled(22), scaled(26), scaled(18), text_max,
                 has_pad ? kText : muted_color(ui), Weight::Bold, Align::Left);

    int bx = tx;
    const int by = y + scaled(66);
    const int badge_h = scaled(28);
    if (has_pad) {
        bx += ds::pill_badge(ui, T("Connected"), bx, by, badge_h, kAccentCta, kAccentCtaInk, kTypeBadge,
                             scaled(12), Weight::Bold) +
              scaled(10);
        bx += ds::pill_badge(ui, ps ? "PlayStation" : "Xbox", bx, by, badge_h, kGlassButton, kTextSoft,
                             kTypeBadge, scaled(12), Weight::Bold) +
              scaled(10);
        if (s.connected.size() > 1) {
            char extra[32];
            snprintf(extra, sizeof extra, "+%d", static_cast<int>(s.connected.size()) - 1);
            ds::pill_badge(ui, extra, bx, by, badge_h, kCard, kTextSoft, kTypeBadge, scaled(11), Weight::Bold);
        }
    } else {
        ds::pill_badge(ui, T("Not connected"), bx, by, badge_h, kCard, muted_color(ui), kTypeBadge,
                       scaled(12), Weight::Bold);
    }
}

void draw_onboarding_steps(Ui &ui, int x, int y, int w, int h, const std::string &note) {
    ds::sheet_panel(ui, x, y, w, h, kRadiusDialog, kOverlay, 120, kHairline);
    ScopedClipRect clip(ui, x + 2, y + 2, std::max(0, w - 4), std::max(0, h - 4));
    const bool compact = (h < scaled(380)) || (!note.empty() && h < scaled(444));
    const int pad = compact ? scaled(22) : scaled(32);
    const int top_pad = compact ? 14 : scaled(26);
    const int title_fs = compact ? kTypeTitle : kTypeSection;
    const int sub_fs = compact ? kTypeCaption : kTypeSmall;
    ui.text(T("Pair in TV Settings"), x + pad, y + top_pad, title_fs, kText, Weight::Bold);
    const int sub_y = compact ? (y + top_pad + ui.line_height(title_fs, Weight::Bold) + 2)
                              : (y + scaled(66));
    fit_text(ui, T("Your TV manages Bluetooth pairing directly."), x + pad, sub_y, sub_fs, 12,
             std::max(120, w - 2 * pad), muted_color(ui), Weight::Regular, Align::Left);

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
    const int bottom_pad = compact ? 12 : 16;
    const int note_lh = ui.line_height(kTypeCaption, Weight::Regular);
    const int note_max_lines = (compact && h < 360) ? 1 : 2;
    const int note_gap = compact ? 8 : scaled(16);
    const int note_reserve =
        note.empty() ? 0 : (note_gap + note_max_lines * (note_lh + (compact ? 2 : scaled(4))) + 6);
    const int step_y0 = compact ? (sub_y + ui.line_height(sub_fs, Weight::Regular) + 12)
                                : (y + scaled(118));
    const int steps_avail_h = std::max(120, (y + h - bottom_pad - note_reserve) - step_y0);
    const int row_h = compact ? std::min(scaled(82), steps_avail_h / 3) : scaled(82);
    const int dot = compact ? std::clamp(row_h - 18, 26, scaled(38)) : scaled(38);
    const int st_fs = compact ? (row_h < 68 ? 16 : 18) : scaled(22);
    const int ss_fs = compact ? (row_h < 68 ? 13 : 15) : scaled(18);
    const int st_lh = ui.line_height(st_fs, Weight::Bold);
    const int dot_fs = compact ? std::min(scaled(19), std::max(13, dot / 2)) : scaled(19);
    for (int i = 0; i < 3; i++) {
        const int ry = step_y0 + i * row_h;
        const int dot_y = compact ? (ry + std::max(2, (row_h - dot) / 2)) : (ry + scaled(8));
        ui.rounded(x + pad, dot_y, dot, dot, dot / 2, kSurfaceRaised);
        ui.text_raw(steps[i].num, x + pad + dot / 2,
                    vcenter(ui, dot_y, dot, dot_fs, Weight::Bold), dot_fs, kAccentHighlight,
                    Weight::Bold, Align::Center);
        const int tx = x + pad + dot + (compact ? 14 : scaled(18));
        const int tw = std::max(120, w - 2 * pad - dot - (compact ? 14 : scaled(18)));
        const int t_off = compact ? 2 : scaled(4);
        const int s_off = compact ? (t_off + st_lh + 1) : scaled(34);
        fit_text(ui, T(steps[i].title), tx, ry + t_off, st_fs, compact ? 13 : scaled(16), tw, kText,
                 Weight::Bold, Align::Left);
        fit_text(ui, T(steps[i].sub), tx, ry + s_off, ss_fs, compact ? 11 : scaled(14), tw,
                 muted_color(ui), Weight::Regular, Align::Left);
    }
    if (!note.empty()) {
        const int max_note_bottom = y + h - bottom_pad;
        const int min_div_y = step_y0 + 3 * row_h + (compact ? 4 : scaled(8));
        const int div_y = std::min(compact ? min_div_y : (y + scaled(372)),
                                   max_note_bottom - note_gap - note_lh);
        if (div_y >= step_y0 + 3 * row_h - 2 && div_y + note_gap + note_lh <= max_note_bottom) {
            ui.fill(x + pad, div_y, w - 2 * pad, 1, kHairline);
            const int note_y = div_y + note_gap;
            const int line_gap = compact ? 2 : scaled(4);
            const int fit_lines = std::clamp(
                (max_note_bottom - note_y + line_gap) / std::max(1, note_lh + line_gap), 1,
                note_max_lines);
            draw_wrapped(ui, T(note.c_str()), x + pad, note_y, kTypeCaption, w - 2 * pad, line_gap,
                         muted_color(ui), Weight::Regular, Align::Left, fit_lines);
        }
    }
}

}  // namespace

void pairing(Ui &ui, const PairState &s, bool pip) {
    (void)pip;
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const ShellChromeMetrics cm = shell_chrome_metrics(ui);
    const bool is_portrait = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait);
    const bool is_phone_land = (mode == LayoutMode::PhoneLandscape);
    const int margin = (mode == LayoutMode::Tv) ? kMargin : cm.margin_x;
    const int M = margin + safe.left, right = W - margin - safe.right, cw = std::max(320, right - M);
    stage_bg(ui);
    ui.radial_wash(0, 0, W, H, 0.50f, 0.08f, 0.65f, 0.55f, Color{0, 135, 70, 68});
    const bool modal = s.confirm_unpair || s.external_modal;
    ui.set_hover_enabled(!modal);

    int title_x = M;
    const int title_y = is_phone_land ? (24 + safe.top) : (is_portrait ? (24 + safe.top) : (84 + safe.top));
    const int title_fs = (mode == LayoutMode::PhonePortrait || is_phone_land) ? 38 : kTypePageTitle;
    if (s.show_back_button) {
        const std::string back_lbl = T("Back");
        const int bh = (mode == LayoutMode::PhonePortrait) ? 72 : 56;
        const int tw = ui.measure_raw(back_lbl, kTypeMeta, Weight::Bold);
        const int bw = std::clamp(tw + 68, 128, 200);
        const int by = title_y + (ui.line_height(title_fs, Weight::Bold) - bh) / 2;
        const bool hov_back = !modal && ui.hover(hit::kHeaderBack, M, by, bw, bh);
        ui.rounded(M, by, bw, bh, kRadiusPill, hov_back ? kGlassButtonHover : kGlassButton);
        ui.rounded_outline(M, by, bw, bh, kRadiusPill, 1, kGlassBorderBright);
        ui.icon(Icon::ChevronLeft, M + 26, by + bh / 2, 22, kText);
        fit_text_raw(ui, back_lbl, M + 44, vcenter(ui, by, bh, kTypeMeta, Weight::Bold), kTypeMeta,
                     14, bw - 58, kText, Weight::Bold);
        title_x += bw + 20;
    }
    fit_text(ui, T("Controllers"), title_x, title_y, title_fs, 26, std::max(140, right - title_x - 160),
             kText, Weight::Bold);
    {
        char meta[64];
        snprintf(meta, sizeof meta, "%d %s", static_cast<int>(s.connected.size()), T("Connected"));
        ui.text(s.scanning ? T("Scanning") : meta, right,
                vcenter(ui, title_y, ui.line_height(title_fs, Weight::Bold), kTypeSmall, Weight::Regular),
                kTypeSmall, s.scanning ? kAccentHighlight : muted_color(ui), Weight::Regular, Align::Right);
    }

    const int card_y = is_phone_land ? (title_y + 68) : (is_portrait ? (title_y + 78) : (scaled(162) + safe.top));
    const int card_h = is_phone_land ? 98 : scaled(118);
    draw_controller_status_card(ui, s, M, card_y, cw, card_h);

    const int body_y = card_y + card_h + (is_phone_land ? 16 : scaled(24));
    const int gap = kGridGap;

    if (!s.can_pair) {
        int steps_y = body_y;
        if (s.supports_phone_controller) {
            const int card_h_pc = is_phone_land ? 82 : (is_portrait ? 96 : 92);
            const bool f_pc = !modal && (s.focus == 0);
            const bool hov_pc =
                !modal && ui.hover(hit::kPairPhoneController, M, steps_y, cw, card_h_pc);
            ui.rounded(M, steps_y, cw, card_h_pc, kRadiusDialog,
                       (f_pc || hov_pc) ? kSurfaceRaised : kCard);
            ui.rounded_outline(M, steps_y, cw, card_h_pc, kRadiusDialog, 1,
                               (f_pc || hov_pc) ? alpha(kBrandLime, 165) : kHairline);

            const int ibox = is_phone_land ? 52 : 60;
            const int ix = M + 22;
            const int iy = steps_y + (card_h_pc - ibox) / 2;
            ui.rounded(ix, iy, ibox, ibox, kRadiusCard, Color{20, 56, 32, 230});
            ui.rounded_outline(ix, iy, ibox, ibox, kRadiusCard, 1, alpha(kBrandLime, 145));
            ui.icon(Icon::Controller, ix + ibox / 2, iy + ibox / 2, is_phone_land ? 26 : 30,
                    kAccentHighlight);

            const std::string cta_lbl = T("Open");
            const int cta_h = is_phone_land ? 46 : 52;
            const int cta_w =
                std::clamp(ui.measure_raw(cta_lbl, kTypeBody, Weight::Bold) + 44, 108, 172);
            const int cta_x = M + cw - 22 - cta_w;
            const int cta_y = steps_y + (card_h_pc - cta_h) / 2;
            ui.rounded(cta_x, cta_y, cta_w, cta_h, kRadiusPill,
                       (f_pc || hov_pc) ? kAccentCtaHover : kAccentCta);
            fit_text_raw(ui, cta_lbl, cta_x + cta_w / 2,
                         vcenter(ui, cta_y, cta_h, kTypeBody, Weight::Bold), kTypeBody, 14,
                         cta_w - 20, kText, Weight::Bold, Align::Center);

            const int tx = ix + ibox + 18;
            const int tw = std::max(120, cta_x - 16 - tx);
            fit_text_raw(ui, T("Use as TV controller"), tx, steps_y + (is_phone_land ? 14 : 18),
                         is_phone_land ? kTypeTitle : scaled(24), 16, tw, kText, Weight::Bold,
                         Align::Left);
            const std::string sub =
                s.phone_controller_paired_count > 0
                    ? (i18n::tr_count("{n} paired", s.phone_controller_paired_count) + "  " +
                       std::string(T("Control OpenXCloud on a TV over Wi-Fi")))
                    : std::string(T("Control OpenXCloud on a TV over Wi-Fi"));
            fit_text_raw(ui, sub, tx, steps_y + card_h_pc - (is_phone_land ? 30 : 34),
                         kTypeCaption, 12, tw, muted_color(ui), Weight::Regular, Align::Left);
            if (f_pc) ds::focus_ring(ui, M, steps_y, cw, card_h_pc, kRadiusDialog, 1.0f, kFocusRing);
            steps_y += card_h_pc + (is_phone_land ? 12 : 18);
        }

        const int steps_avail_h = std::max(180, H - safe.bottom - 20 - steps_y);
        const int target_h = s.status.empty() ? scaled(392) : scaled(456);
        const int panel_h =
            (is_phone_land || s.supports_phone_controller) ? std::min(target_h, steps_avail_h) : target_h;
        if (s.connected.empty()) {
            draw_onboarding_steps(ui, M, steps_y, cw, panel_h, s.status);
            return;
        }
        const int left_w = is_portrait ? cw : (cw - gap) * 56 / 100;
        const int right_x = is_portrait ? M : (M + left_w + gap);
        const int right_w = is_portrait ? cw : (right - right_x);
        const int right_y = is_portrait ? (steps_y + panel_h + 20) : steps_y;
        const int right_h = is_portrait ? std::min(300, std::max(180, H - safe.bottom - 24 - right_y)) : panel_h;
        draw_onboarding_steps(ui, M, steps_y, left_w, panel_h, s.status);
        ds::sheet_panel(ui, right_x, right_y, right_w, right_h, kRadiusDialog, kOverlay, 120, kHairline);
        const int pad = scaled(24);
        ui.text(T("Active controllers"), right_x + pad, right_y + scaled(22), kTypeCard, kTextSoft,
                Weight::Bold);
        const int row_h = scaled(64), row_gap = scaled(10);
        const int ry0 = right_y + scaled(68);
        const int shown = std::min(4, static_cast<int>(s.connected.size()));
        for (int i = 0; i < shown; i++) {
            const int ry = ry0 + i * (row_h + row_gap);
            if (ry + row_h > right_y + right_h - 12) break;
            const int rx = right_x + pad, rw = right_w - 2 * pad;
            const bool pressed = i == s.last_button_row && s.last_button_age_s < 1.6;
            ui.rounded(rx, ry, rw, row_h, kRadiusCard, pressed ? alpha(kAccentCta, 64) : kCard);
            ui.icon(Icon::Controller, rx + scaled(30), ry + row_h / 2, scaled(24), kText);
            const int pill_w = ds::pill_badge(ui, T("Active"), rx + rw - scaled(106),
                                              ry + (row_h - scaled(26)) / 2, scaled(26), kAccentCta,
                                              kAccentCtaInk, kTypeBadge, scaled(12));
            fit_text_raw(ui, s.connected[static_cast<size_t>(i)], rx + scaled(58),
                         vcenter(ui, ry, row_h, scaled(20), Weight::Regular), scaled(20), scaled(14),
                         rw - scaled(82) - pill_w, kText, Weight::Regular, Align::Left);
        }
        return;
    }

    // Legacy in-app Bluetooth pairing (webOS 4.x).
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

    ds::sheet_panel(ui, M, body_y, list_w, list_h, kRadiusDialog, kOverlay, 120, kHairline);
    ui.text(T("Pair a new controller"), M + pad + scaled(16), body_y + scaled(16), kTypeSmall,
            muted_color(ui), Weight::Bold);
    const int rows_top = body_y + scaled(46);
    const int chip_h = scaled(38), chip_radius = chip_h / 2;

    for (int i = start; i < total && i < start + slots; i++) {
        const int y = rows_top + (i - start) * slot_h;
        const int x = M + pad, w = list_w - 2 * pad;
        const bool f = !modal && (i == focus);
        const bool hov = !modal && ui.hover(i == 0 ? hit::kPairScan : hit::kPairRowBase + i, x, y, w, row_h);
        bool danger = false;
        if (i >= 1 && i <= paired_n) {
            const PairDevice &d = s.paired[static_cast<size_t>(i - 1)];
            danger = d.action == 1;
        }
        ui.rounded(x, y, w, row_h, kRadiusCard, f || hov ? kSurfaceRaised : kCard);
        if (f) ds::focus_ring(ui, x, y, w, row_h, kRadiusCard, 1.0f, danger ? kDanger : kFocusRing);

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
                        scanning_fs, kAccentHighlight, Weight::Regular, Align::Right);
                ui.spinner(chip_right - lw - scaled(22), y + row_h / 2, scaled(12), tt, kAccentHighlight);
            } else {
                const char *scan = T("Scan");
                const int chip_fs = scaled(17);
                const int cwid = std::max(scaled(96), ui.measure(scan, chip_fs, Weight::Bold) + scaled(34));
                const int chip_x = chip_right - cwid, chip_y = y + (row_h - chip_h) / 2;
                ds::pill_badge(ui, scan, chip_x, chip_y, chip_h,
                               f ? kAccentCtaHover : (hov ? kGlassButtonHover : kGlassButton), kText,
                               chip_fs, scaled(16), Weight::Bold);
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
            const Color chip_bg =
                f ? (danger ? kDanger : kAccentCtaHover) : (hov ? kGlassButtonHover : kGlassButton);
            ui.rounded(chip_x, chip_y, chip_w, chip_h, chip_radius, chip_bg);
            fit_text_raw(ui, act, chip_x + chip_w / 2, vcenter(ui, chip_y, chip_h, chip_fs, Weight::Bold),
                         chip_fs, 13, chip_w - 16, f ? kAccentCtaInk : (danger ? kDangerText : kText),
                         Weight::Bold, Align::Center);
        }
    }

    ds::sheet_panel(ui, deck_x, body_y, deck_w, list_h, kRadiusDialog, kOverlay, 120, kHairline);
    const int deck_pad = scaled(26);
    ui.text(T("Status"), deck_x + deck_pad, body_y + scaled(22), kTypeCard, kTextSoft, Weight::Bold);
    if (s.scanning || s.busy) {
        const double tt = static_cast<double>(SDL_GetTicks()) / 1000.0;
        const int scan_fs = scaled(17);
        const int scan_w = ui.measure(T("Scanning"), scan_fs, Weight::Regular);
        const int scan_x = deck_x + deck_w - deck_pad - scan_w;
        const int scan_cy = body_y + scaled(22) + ui.line_height(kTypeCard, Weight::Bold) / 2;
        ui.spinner(scan_x - scaled(18), scan_cy, scaled(11), tt, kAccentHighlight);
        ui.text(T("Scanning"), scan_x, body_y + scaled(22), scan_fs, kAccentHighlight, Weight::Regular);
    }
    const int status_y = body_y + scaled(68);
    const int status_fs = scaled(19);
    const int avail_bottom = body_y + list_h - scaled(24) - (s.info.empty() ? 0 : scaled(38));
    const int lh = ui.line_height(status_fs, Weight::Regular) + scaled(5);
    const int max_lines = std::clamp((avail_bottom - status_y) / std::max(1, lh), 1, 6);
    const std::string status =
        s.status.empty() ? std::string(T("Select your controller and press OK / A to pair."))
                         : std::string(T(s.status.c_str()));
    draw_wrapped(ui, status, deck_x + deck_pad, status_y, status_fs, deck_w - 2 * deck_pad, scaled(5),
                 muted_color(ui), Weight::Regular, Align::Left, max_lines);
    if (!s.info.empty()) {
        fit_text_raw(ui, plain_arrow(s.info), deck_x + deck_pad, body_y + list_h - scaled(40), scaled(16),
                     scaled(13), deck_w - 2 * deck_pad, kTextDim, Weight::Regular, Align::Left);
    }

    if (s.confirm_unpair) {
        ui.set_hover_enabled(true);
        draw_confirm_modal(ui, "Unpair controller?", s.confirm_name, "Unpair", s.confirm_focus,
                           Icon::Controller, true);
    }
}

}  // namespace xs::screens
