// Wireless Phone Controller modals: TV Pairing Modal (PIN + QR + LAN endpoint), TV 1-click
// approval modal, and Portable Phone Controller Picker/PIN/Controller surface.
#include "design_system.hpp"
#include "i18n.hpp"
#include "screens_internal.hpp"
#include "domain/companion.hpp"

#include <algorithm>
#include <cstdio>
#include <string>

#ifndef XC_ENABLE_COMPANION_SENDER
#define XC_ENABLE_COMPANION_SENDER 1
#endif

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

namespace {

void draw_btn(Ui &ui, int x, int y, int w, int h, int hit_id, const std::string &label,
              bool primary, bool focused, bool danger = false, Icon icon = Icon::Close,
              bool has_icon = false, int font_size = kTypeBody, int radius = kRadiusIcon) {
    const bool hov = ui.hover(hit_id, x, y, w, h);
    Color bg = kGlassButton;
    if (primary) {
        bg = (focused || hov) ? kAccentCtaHover : kAccentCta;
    } else if (danger) {
        bg = (focused || hov) ? Color{180, 32, 38, 235} : Color{96, 26, 30, 210};
    } else {
        bg = (focused || hov) ? kGlassButtonHover : kGlassButton;
    }
    ui.rounded(x, y, w, h, radius, bg);
    if (!primary) {
        ui.rounded_outline(x, y, w, h, radius, 1,
                           danger ? alpha(kDanger, 130) : Color{107, 117, 132, 72});
    }
    const int icon_sz = std::min(22, std::max(16, h - 22));
    const int pad = 12;
    if (has_icon && label.empty()) {
        ui.icon(icon, x + w / 2, y + h / 2, icon_sz, kText);
    } else if (has_icon) {
        const int gap = 8;
        const int max_tw = std::max(24, w - 2 * pad - icon_sz - gap);
        const int tw = std::min(ui.measure_raw(label, font_size, Weight::Bold), max_tw);
        const int sx = x + (w - (icon_sz + gap + tw)) / 2;
        ui.icon(icon, sx + icon_sz / 2, y + h / 2, icon_sz, kText);
        fit_text_raw(ui, label, sx + icon_sz + gap, vcenter(ui, y, h, font_size, Weight::Bold),
                     font_size, 12, max_tw, kText, Weight::Bold);
    } else {
        fit_text_raw(ui, label, x + w / 2, vcenter(ui, y, h, font_size, Weight::Bold), font_size,
                     12, std::max(20, w - 2 * pad), kText, Weight::Bold, Align::Center);
    }
    if (focused) ds::focus_ring(ui, x, y, w, h, radius, 1.0f, kFocusRing);
}

std::string format_mm_ss(int secs) {
    const int s = std::max(0, secs);
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%d:%02d", s / 60, s % 60);
    return buf;
}

std::string format_endpoint(const std::string &host, uint16_t port) {
    if (host.empty()) return {};
    if (port == 0) return host;
    return host + ":" + std::to_string(port);
}

void draw_tv_pair_panel(Ui &ui, const TvCompanionPairState &s, bool interactive) {
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const int avail_w = std::max(320, W - safe.left - safe.right - 48);
    const int avail_h = std::max(440, H - safe.top - safe.bottom - 48);
    const int w = std::min(980, avail_w);
    const int h = std::min(720, avail_h);
    const int x = safe.left + (W - safe.left - safe.right - w) / 2;
    const int y = safe.top + (H - safe.top - safe.bottom - h) / 2;
    const int pad = (w < 720) ? 28 : 40;

    ds::sheet_scrim(ui, 1.0f, 210);
    if (interactive) ui.hover(hit::kCastModalDismiss, 0, 0, W, H);
    ds::sheet_panel(ui, x, y, w, h, kRadiusDialog, kElevation2Translucent, 244, kGlassBorderBright);
    if (interactive) ui.hover(hit::kCastModalPanel, x, y, w, h);

    // Header: Cast icon + title + Close X.
    const int close_s = 48;
    const int close_x = x + w - 24 - close_s;
    const int close_y = y + 26;
    const bool hov_close = interactive && ui.hover(hit::kCastModalClose, close_x, close_y, close_s, close_s);
    if (hov_close) ui.rounded(close_x, close_y, close_s, close_s, kRadiusPill, kGlassButtonHover);
    ui.icon(Icon::Close, close_x + close_s / 2, close_y + close_s / 2, 24, kText);

    const int hdr_cy = close_y + close_s / 2;
    ui.icon(Icon::Controller, x + pad + 18, hdr_cy, 34, kAccentHighlight);
    fit_text_raw(ui, T("Pair phone controller"), x + pad + 48,
                 vcenter(ui, close_y, close_s, kTypeSection, Weight::Bold), kTypeSection, 18,
                 std::max(120, close_x - (x + pad + 48) - 16), kText, Weight::Bold);
    const int div_y = close_y + close_s + 16;
    ui.fill(x + 28, div_y, w - 56, 1, kHairline);

    // Bottom stacked CTAs (D-pad Up/Down; safe default focus == 2 Close).
    const bool show_unpair = s.paired_count > 0;
    const int btn_count = show_unpair ? 3 : 2;
    const int btn_h = (btn_count == 3) ? 54 : 58;
    const int btn_gap = 10;
    const int cta_block_h = btn_count * btn_h + (btn_count - 1) * btn_gap;
    const int cta_y0 = y + h - 26 - cta_block_h;
    const int bw = w - 2 * pad;
    const int bx = x + pad;

    const bool pin_needs_refresh = s.locked_out || s.pin.size() != 6 || s.expires_in_s <= 0;
    int by = cta_y0;
    draw_btn(ui, bx, by, bw, btn_h, hit::kCastModalNewPin, T("New PIN"), pin_needs_refresh,
             interactive && s.focus == 0, false, Icon::Reset, false, kTypeTitle);
    by += btn_h + btn_gap;
    if (show_unpair) {
        draw_btn(ui, bx, by, bw, btn_h, hit::kCastModalUnpairAll, T("Unpair all devices"), false,
                 interactive && s.focus == 1, true, Icon::Warning, false, kTypeTitle);
        by += btn_h + btn_gap;
    }
    draw_btn(ui, bx, by, bw, btn_h, hit::kCastModalClose, T("Close"), !pin_needs_refresh,
             interactive && s.focus == 2, false, Icon::Close, false, kTypeTitle);

    // Middle 2-column body: Left = TV info + PIN card + paired count; Right = QR + caption.
    const int body_y = div_y + 20;
    const int body_h = std::max(160, cta_y0 - 20 - body_y);
    const int qr_col_w = std::min(300, (w - 2 * pad) * 37 / 100);
    const int qr_col_x = x + w - pad - qr_col_w;
    const int left_x = x + pad;
    const int left_w = std::max(220, qr_col_x - left_x - 32);

    int ly = body_y;
    const std::string tv_name = s.tv_label.empty() ? std::string("OpenXCloud TV") : s.tv_label;
    fit_text_raw(ui, tv_name, left_x, ly, kTypeTitle, 16, left_w, kText, Weight::Bold);
    ly += ui.line_height(kTypeTitle, Weight::Bold) + 6;

    const std::string ep = format_endpoint(s.host, s.tcp_port);
    if (!ep.empty()) {
        fit_text_raw(ui, ep, left_x, ly, kTypeBody, 14, left_w, kAccentHighlight, Weight::Bold);
    } else {
        fit_text_raw(ui, T("No local network address detected"), left_x, ly, kTypeBody, 14, left_w,
                     kWarning, Weight::Bold);
    }
    ly += ui.line_height(kTypeBody, Weight::Bold) + 16;

    // High-contrast 6-digit PIN box with expiry / lockout status.
    const int pin_h = std::min(126, std::max(96, body_h - 140));
    ui.rounded(left_x, ly, left_w, pin_h, kRadiusCard, kSurfaceRaised);
    ui.rounded_outline(left_x, ly, left_w, pin_h, kRadiusCard, 2,
                       alpha(s.locked_out ? kWarning : kBrandLime, 165));
    if (s.locked_out) {
        const std::string msg = i18n::tr_count("Locked for {n} s", std::max(1, s.lockout_remaining_s));
        ui.icon(Icon::Warning, left_x + 34, ly + pin_h / 2, 28, kWarning);
        fit_text_raw(ui, msg, left_x + 62, vcenter(ui, ly, pin_h, kTypeTitle, Weight::Bold), kTypeTitle,
                     15, left_w - 82, kWarning, Weight::Bold);
    } else if (s.pin.size() == 6) {
        const std::string pretty_pin = s.pin.substr(0, 3) + " " + s.pin.substr(3, 3);
        const std::string exp_label =
            s.expires_in_s > 0
                ? i18n::tr_replace("Expires in {time}", "{time}", format_mm_ss(s.expires_in_s))
                : std::string(T("PIN expired"));
        const int pin_top = ly + 14;
        const int pin_h_band = std::max(44, pin_h - 52);
        fit_text_raw(ui, pretty_pin, left_x + 24, vcenter(ui, pin_top, pin_h_band, 46, Weight::Bold),
                     46, 28, left_w - 48, kText, Weight::Bold);
        fit_text_raw(ui, exp_label, left_x + 24, ly + pin_h - 32, kTypeCaption, 12, left_w - 48,
                     s.expires_in_s > 0 ? muted_color(ui) : kWarning, Weight::Bold);
    } else {
        fit_text_raw(ui, T("PIN expired"), left_x + 24, vcenter(ui, ly, pin_h, kTypeTitle, Weight::Bold),
                     kTypeTitle, 16, left_w - 48, kWarning, Weight::Bold);
    }
    ly += pin_h + 16;

    // Paired devices count pill.
    const std::string paired_text =
        s.paired_count <= 0 ? std::string(T("No paired devices"))
                            : (s.paired_count == 1 ? std::string(T("1 paired device"))
                                                   : i18n::tr_count("{n} paired devices", s.paired_count));
    const int pill_h = 38;
    const int pill_w = std::min(left_w, ui.measure_raw(paired_text, kTypeCaption, Weight::Bold) + 56);
    ui.rounded(left_x, ly, pill_w, pill_h, kRadiusPill,
               s.paired_count > 0 ? Color{22, 46, 30, 220} : kCard);
    ui.rounded_outline(left_x, ly, pill_w, pill_h, kRadiusPill, 1,
                       s.paired_count > 0 ? alpha(kBrandLime, 140) : kHairline);
    ui.icon(s.paired_count > 0 ? Icon::Check : Icon::Info, left_x + 22, ly + pill_h / 2, 18,
            s.paired_count > 0 ? kAccentHighlight : muted_color(ui));
    fit_text_raw(ui, paired_text, left_x + 40, vcenter(ui, ly, pill_h, kTypeCaption, Weight::Bold),
                 kTypeCaption, 12, pill_w - 52, s.paired_count > 0 ? kText : muted_color(ui), Weight::Bold);
    ly += pill_h + 10;

    if (!s.status_error.empty() && ly + 24 < body_y + body_h) {
        draw_wrapped(ui, s.status_error, left_x, ly, kTypeCaption, left_w, 4, kWarning, Weight::Bold,
                     Align::Left, 2);
    }

    // Right column: QR code + caption.
    const int qr_sz = std::clamp(std::min(qr_col_w - 16, body_h - 72), 140, 232);
    const int qr_x = qr_col_x + (qr_col_w - qr_sz) / 2;
    const int qr_y = body_y + 4;
    if (!s.qr_uri.empty() && !s.locked_out && ui.qr(s.qr_uri, qr_x, qr_y, qr_sz)) {
        // Rendered scannable QR code cleanly.
    } else {
        ui.rounded(qr_x, qr_y, qr_sz, qr_sz, kRadiusTile, kCard);
        ui.rounded_outline(qr_x, qr_y, qr_sz, qr_sz, kRadiusTile, 1, kHairline);
        ui.icon(Icon::Controller, qr_x + qr_sz / 2, qr_y + qr_sz / 2, 48, muted_color(ui));
    }
    const int cap_y = qr_y + qr_sz + 12;
    const int cap_avail = body_y + body_h - cap_y;
    if (cap_avail >= 20) {
        const int cap_lines = max_wrapped_lines_for_height(
            cap_avail, ui.line_height(kTypeCaption, Weight::Regular), 4);
        draw_wrapped(ui, T("Enter this PIN or IP in OpenXCloud on your phone"),
                     qr_col_x + qr_col_w / 2, cap_y, kTypeCaption, qr_col_w, 4, muted_color(ui),
                     Weight::Regular, Align::Center, std::min(cap_lines, 3));
    }
}

#if XC_ENABLE_COMPANION_SENDER
void draw_pin_boxes(Ui &ui, int x, int y, int w, int h, const std::string &pin, bool active) {
    const int gap = 8;
    const int mid_gap = 18;
    const int box_w = std::min(78, std::max(36, (w - 4 * gap - mid_gap) / 6));
    const int total_w = 6 * box_w + 4 * gap + mid_gap;
    int bx = x + (w - total_w) / 2;
    const size_t next_slot = std::min<size_t>(pin.size(), 5);
    for (size_t i = 0; i < 6; ++i) {
        if (i == 3) bx += mid_gap - gap;
        const bool filled = i < pin.size();
        const bool cur = active && i == next_slot && pin.size() < 6;
        ui.rounded(bx, y, box_w, h, kRadiusTile, filled ? kSurfaceRaised : kCard);
        ui.rounded_outline(bx, y, box_w, h, kRadiusTile, cur ? 2 : 1,
                           cur ? kAccentHighlight : (filled ? alpha(kBrandLime, 130) : kHairline));
        if (filled) {
            const std::string digit(1, pin[i]);
            fit_text_raw(ui, digit, bx + box_w / 2, vcenter(ui, y, h, 40, Weight::Bold), 40, 22,
                         box_w - 8, kText, Weight::Bold, Align::Center);
        } else if (cur) {
            ui.rounded(bx + box_w / 2 - 10, y + h - 16, 20, 3, 2, kAccentHighlight);
        }
        bx += box_w + gap;
    }
}

void draw_keypad(Ui &ui, int x, int y, int w, int key_h, int gap, bool manual_ip, int key_focus) {
    const int col_w = (w - 2 * gap) / 3;
    const char *labels[12] = {"1", "2", "3", "4", "5", "6", "7", "8", "9",
                              manual_ip ? "." : "", "0", ""};
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 3; ++col) {
            const int idx = row * 3 + col;
            const int kx = x + col * (col_w + gap);
            const int ky = y + row * (key_h + gap);
            const bool f = (key_focus == idx);
            if (idx == 9 && !manual_ip) {
                draw_btn(ui, kx, ky, col_w, key_h, hit::kCastModalKeyBase + idx, T("Clear"), false, f,
                         false, Icon::Close, false, kTypeBody, kRadiusTile);
            } else if (idx == 11) {
                draw_btn(ui, kx, ky, col_w, key_h, hit::kCastModalKeyBase + idx, "", false, f, false,
                         Icon::Backspace, true, kTypeTitle, kRadiusTile);
            } else {
                draw_btn(ui, kx, ky, col_w, key_h, hit::kCastModalKeyBase + idx, labels[idx], false, f,
                         false, Icon::Close, false, kTypeTitle, kRadiusTile);
            }
        }
    }
    if (manual_ip) {
        const int uy = y + 4 * (key_h + gap);
        const int uh = std::max(46, key_h - 10);
        const int hw = (w - gap) / 2;
        draw_btn(ui, x, uy, hw, uh, hit::kCastModalKeyBase + 12, ":", false, key_focus == 12, false,
                 Icon::Close, false, kTypeTitle, kRadiusTile);
        draw_btn(ui, x + hw + gap, uy, w - hw - gap, uh, hit::kCastModalKeyBase + 13, T("Clear"), false,
                 key_focus == 13, false, Icon::Close, false, kTypeBody, kRadiusTile);
    }
}

int paired_card_height(bool phone_port, bool portrait, bool compact_land) {
    if (portrait) return phone_port ? 168 : 142;
    if (compact_land) return 132;
    return 138;
}

void draw_paired_tv_card(Ui &ui, const CastPeerRow &tv, int idx, int x, int y, int w, int h,
                         bool row_focused, int subfocus, bool phone_port, int clip_top, int clip_bottom) {
    ui.rounded(x, y, w, h, kRadiusCard, row_focused ? kSurfaceRaised : kCard);
    ui.rounded_outline(x, y, w, h, kRadiusCard, 1,
                       row_focused ? alpha(kBrandLime, 150) : kHairline);

    const int pad = 16;
    const int top_y = y + 12;
    const std::string badge = T("Paired");
    const int badge_w = std::clamp(ui.measure_raw(badge, kTypeBadge, Weight::Bold) + 28, 74, 130);
    const int badge_h = 26;
    const int badge_x = x + w - pad - badge_w;
    ui.rounded(badge_x, top_y, badge_w, badge_h, kRadiusPill,
               tv.online ? Color{20, 62, 34, 230} : Color{40, 44, 52, 220});
    if (tv.online) {
        ui.rounded(badge_x + 10, top_y + (badge_h - 8) / 2, 8, 8, 4, kAccentBright);
    }
    fit_text_raw(ui, badge, badge_x + (tv.online ? 24 : badge_w / 2),
                 vcenter(ui, top_y, badge_h, kTypeBadge, Weight::Bold), kTypeBadge, 11,
                 badge_w - (tv.online ? 32 : 16), tv.online ? kAccentHighlight : muted_color(ui),
                 Weight::Bold, tv.online ? Align::Left : Align::Center);

    ui.icon(Icon::Display, x + pad + 14, top_y + 14, 24, kAccentHighlight);
    fit_text_raw(ui, tv.label.empty() ? std::string("OpenXCloud TV") : tv.label, x + pad + 34, top_y,
                 kTypeBody, 14, std::max(80, badge_x - (x + pad + 34) - 10), kText, Weight::Bold);
    const std::string ep = format_endpoint(tv.host, tv.tcp_port);
    const int ep_y = top_y + ui.line_height(kTypeBody, Weight::Bold) + 2;
    fit_text_raw(ui, ep, x + pad + 34, ep_y, kTypeCaption, 12, w - 2 * pad - 34,
                 muted_color(ui), Weight::Regular);

    const int btn_gap = 10;
    const int inner_w = w - 2 * pad;
    const int fs = phone_port ? kTypeMeta : kTypeCaption;
    const int btn_h = phone_port ? 64 : 44;
    const int btn_y = y + h - 14 - btn_h;
    const int ctrl_w = std::max(120, inner_w * 64 / 100);
    const int forget_w = std::max(84, inner_w - ctrl_w - btn_gap);

    auto draw_clipped_action = [&](int bx, int by, int bw, int bh, int hit_id,
                                   const std::string &lbl, bool primary, bool foc, bool danger) {
        const ClippedRect cr = clip_hit_rect_vertical(bx, by, bw, bh, clip_top, clip_bottom);
        const bool hov = !cr.empty() && ui.hover(hit_id, cr.x, cr.y, cr.w, cr.h);
        const bool show_foc = ds::show_focus_ring(ui, foc);
        Color bg = primary ? (show_foc || hov ? kAccentCtaHover : kAccentCta)
                           : (danger ? (show_foc || hov ? Color{176, 30, 36, 235} : Color{86, 24, 28, 200})
                                     : (show_foc || hov ? kGlassButtonHover : kGlassButton));
        ui.rounded(bx, by, bw, bh, kRadiusTile, bg);
        if (!primary) {
            ui.rounded_outline(bx, by, bw, bh, kRadiusTile, 1,
                               danger ? alpha(kDanger, 120) : kHairline);
        }
        fit_text_raw(ui, lbl, bx + bw / 2, vcenter(ui, by, bh, fs, Weight::Bold), fs, 11,
                     bw - 14, kText, Weight::Bold, Align::Center);
        if (show_foc) ds::focus_ring(ui, bx, by, bw, bh, kRadiusTile, 1.0f, kFocusRing);
    };

    // Clean 2-button bar: [Use as controller] (primary) + [Forget] (danger).
    draw_clipped_action(x + pad, btn_y, ctrl_w, btn_h, hit::kCastModalPeerControllerBase + idx,
                        T("Use as controller"), true, row_focused && subfocus == 0, false);
    draw_clipped_action(x + pad + ctrl_w + btn_gap, btn_y, forget_w, btn_h,
                        hit::kCastModalPeerForgetBase + idx, T("Forget"), false,
                        row_focused && subfocus == 1, true);
}

void draw_discovered_tv_card(Ui &ui, const CastPeerRow &tv, int idx, int x, int y, int w, int h,
                             bool focused, bool phone_port, int clip_top, int clip_bottom) {
    const ClippedRect cr = clip_hit_rect_vertical(x, y, w, h, clip_top, clip_bottom);
    const bool hov = !cr.empty() && ui.hover(hit::kCastModalDiscoveredBase + idx, cr.x, cr.y, cr.w, cr.h);
    const bool show_foc = ds::show_focus_ring(ui, focused);
    ui.rounded(x, y, w, h, kRadiusCard, show_foc || hov ? kSurfaceRaised : kCard);
    ui.rounded_outline(x, y, w, h, kRadiusCard, 1, show_foc ? alpha(kBrandLime, 150) : kHairline);

    const int pad = 16;
    const int btn_w = phone_port ? 132 : 110;
    const int btn_h = phone_port ? 68 : 46;
    const int btn_x = x + w - pad - btn_w;
    const int btn_y = y + (h - btn_h) / 2;

    const int text_w = std::max(80, btn_x - (x + pad + 34) - 12);
    ui.icon(Icon::Controller, x + pad + 14, y + h / 2, 24, kAccentHighlight);
    fit_text_raw(ui, tv.label.empty() ? std::string("OpenXCloud TV") : tv.label, x + pad + 34, y + 14,
                 kTypeBody, 14, text_w, kText, Weight::Bold);
    const std::string sub = format_endpoint(tv.host, tv.tcp_port) + "  " +
                            std::string(T(tv.pairing_open ? "Ready to pair" : "Tap to connect"));
    fit_text_raw(ui, sub, x + pad + 34, y + h - 34, kTypeCaption, 11, text_w,
                 kAccentHighlight, Weight::Regular);

    ui.rounded(btn_x, btn_y, btn_w, btn_h, kRadiusTile,
               show_foc || hov ? kAccentCtaHover : kAccentCta);
    fit_text_raw(ui, T("Connect"), btn_x + btn_w / 2,
                 vcenter(ui, btn_y, btn_h, phone_port ? kTypeMeta : kTypeCaption, Weight::Bold),
                 phone_port ? kTypeMeta : kTypeCaption, 12, btn_w - 16, kText, Weight::Bold,
                 Align::Center);
    if (show_foc) ds::focus_ring(ui, x, y, w, h, kRadiusCard, 1.0f, kFocusRing);
}
#endif

}  // namespace

void companion_tv_pair_modal(Ui &ui, const TvCompanionPairState &s, double t) {
    (void)t;
    if (!s.open) return;
    if (s.confirm_unpair_all) {
        ui.set_hover_enabled(false);
        draw_tv_pair_panel(ui, s, false);
        ui.set_hover_enabled(true);
        draw_confirm_modal(
            ui, "Unpair all devices?",
            "All paired phones and tablets will need a new PIN to connect to this TV.", "Unpair",
            s.confirm_focus, Icon::Warning, true);
        return;
    }
    draw_tv_pair_panel(ui, s, true);
}

void companion_tv_approval_modal(Ui &ui, const TvApprovalModalState &s, double t) {
    (void)t;
    if (!s.open) return;

    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const int avail_w = std::max(320, W - safe.left - safe.right - 64);
    const int avail_h = std::max(320, H - safe.top - safe.bottom - 64);
    const int w = std::min(780, avail_w);
    const int h = std::min(460, avail_h);
    const int x = safe.left + (W - safe.left - safe.right - w) / 2;
    const int y = safe.top + (H - safe.top - safe.bottom - h) / 2;
    const int pad = (w < 640) ? 28 : 40;
    const int inner_x = x + pad;
    const int inner_w = w - 2 * pad;

    ds::sheet_scrim(ui, 1.0f, 210);
    ui.hover(hit::kCastModalDismiss, 0, 0, W, H);
    ds::sheet_panel(ui, x, y, w, h, kRadiusDialog, kElevation2Translucent, 246, kGlassBorderBright);
    ui.hover(hit::kCastModalPanel, x, y, w, h);

    // Header: Controller badge + title.
    const int hdr_y = y + 32;
    const int badge_s = 50;
    ui.rounded(inner_x, hdr_y, badge_s, badge_s, kRadiusPill, Color{20, 56, 32, 230});
    ui.rounded_outline(inner_x, hdr_y, badge_s, badge_s, kRadiusPill, 1, alpha(kBrandLime, 150));
    ui.icon(Icon::Controller, inner_x + badge_s / 2, hdr_y + badge_s / 2, 26, kAccentHighlight);
    fit_text_raw(ui, T("Allow phone controller?"), inner_x + badge_s + 18,
                 vcenter(ui, hdr_y, badge_s, kTypeSection, Weight::Bold), kTypeSection, 20,
                 std::max(120, inner_w - badge_s - 18), kText, Weight::Bold);

    const int div_y = hdr_y + badge_s + 18;
    ui.fill(inner_x, div_y, inner_w, 1, kHairline);

    // Horizontal CTA row at bottom: [ Allow ] (initial focus = 0)  [ Decline ] (focus = 1).
    const int btn_h = 62;
    const int btn_gap = 16;
    const int btn_y = y + h - 32 - btn_h;
    const int half_w = (inner_w - btn_gap) / 2;
    draw_btn(ui, inner_x, btn_y, half_w, btn_h, hit::kCastApprovalAllow, T("Allow"), true,
             s.focus == 0, false, Icon::Check, true, kTypeTitle);
    draw_btn(ui, inner_x + half_w + btn_gap, btn_y, inner_w - half_w - btn_gap, btn_h,
             hit::kCastApprovalDecline, T("Decline"), false, s.focus == 1, false, Icon::Close,
             false, kTypeTitle);

    // Body: "[Phone Name] wants to connect as a controller on this TV." + 4-digit match code pill.
    const std::string dev_name = s.device_name.empty() ? std::string("Phone") : s.device_name;
    const std::string body_msg = i18n::tr_replace(
        "{device} wants to connect as a controller on this TV.", "{device}", dev_name);
    const int body_y = div_y + 24;
    const int pill_h = 54;
    const int max_pill_y = btn_y - 24 - pill_h;
    const int body_line_h = ui.line_height(kTypeTitle, Weight::Regular);
    const int body_avail_h = std::max(body_line_h, max_pill_y - 16 - body_y);
    const int body_max_lines =
        std::clamp(max_wrapped_lines_for_height(body_avail_h, body_line_h, 6), 1, 3);
    const int after_body_y =
        draw_wrapped(ui, body_msg, inner_x, body_y, kTypeTitle, inner_w, 6, kText, Weight::Regular,
                     Align::Left, body_max_lines) +
        18;
    const int pill_y = std::min(after_body_y, max_pill_y);
    const std::string code_str =
        s.match_code.empty()
            ? std::string()
            : i18n::tr_replace("Code: {code}", "{code}", s.match_code);
    const std::string cd_str = std::to_string(std::max(0, s.expires_in_s)) + "s";
    const int cd_w = std::max(60, ui.measure_raw(cd_str, kTypeBody, Weight::Bold) + 28);
    const int code_w = code_str.empty()
                           ? 0
                           : std::min(inner_w - cd_w - 28,
                                      ui.measure_raw(code_str, kTypeTitle, Weight::Bold) + 56);
    const int pill_w = std::clamp(code_w + cd_w + 18, 220, inner_w);
    ui.rounded(inner_x, pill_y, pill_w, pill_h, kRadiusCard, kSurfaceRaised);
    ui.rounded_outline(inner_x, pill_y, pill_w, pill_h, kRadiusCard, 1, alpha(kBrandLime, 145));
    if (!code_str.empty()) {
        fit_text_raw(ui, code_str, inner_x + 22, vcenter(ui, pill_y, pill_h, kTypeTitle, Weight::Bold),
                     kTypeTitle, 16, std::max(80, pill_w - cd_w - 36), kAccentHighlight, Weight::Bold);
    }
    const int cd_x = inner_x + pill_w - cd_w - 10;
    const int cd_y = pill_y + 9;
    const int cd_h = pill_h - 18;
    ui.rounded(cd_x, cd_y, cd_w, cd_h, kRadiusPill, kCard);
    fit_text_raw(ui, cd_str, cd_x + cd_w / 2, vcenter(ui, cd_y, cd_h, kTypeBody, Weight::Bold),
                 kTypeBody, 13, cd_w - 12, muted_color(ui), Weight::Bold, Align::Center);
}

void companion_cast_modal(Ui &ui, const CastModalState &s, double t) {
#if !XC_ENABLE_COMPANION_SENDER
    (void)ui;
    (void)s;
    (void)t;
    return;
#else
    if (!s.open) return;

    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const bool portrait = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait);
    const bool phone_port = (mode == LayoutMode::PhonePortrait);
    const bool compact_land = (!portrait && H <= 760);

    const int avail_w = std::max(320, W - safe.left - safe.right - (phone_port ? 20 : 40));
    const int avail_h = std::max(360, H - safe.top - safe.bottom - (phone_port ? 32 : 28));
    const int w = portrait ? std::min(phone_port ? 684 : 860, avail_w)
                           : std::min(compact_land ? 1380 : 1120, avail_w);
    const int portrait_max_h =
        s.view == CastModalView::WaitingApproval
            ? (phone_port ? 760 : 720)
            : (s.view == CastModalView::PinEntry
                   ? (phone_port ? 920 : 880)
                   : (s.view == CastModalView::ManualIp ? (phone_port ? 1040 : 980)
                                                        : (phone_port ? 1340 : 1200)));
    const int h = portrait ? std::min(portrait_max_h, avail_h)
                           : std::min(s.view == CastModalView::WaitingApproval
                                          ? (compact_land ? 560 : 600)
                                          : (compact_land ? 672 : 760),
                                      avail_h);
    const int x = safe.left + (W - safe.left - safe.right - w) / 2;
    const int y = safe.top + (H - safe.top - safe.bottom - h) / 2;
    const int pad = phone_port ? 22 : (compact_land ? 26 : 36);
    const int inner_x = x + pad;
    const int inner_w = w - 2 * pad;

    ds::sheet_scrim(ui, 1.0f, 210);
    ui.hover(hit::kCastModalDismiss, 0, 0, W, H);
    ds::sheet_panel(ui, x, y, w, h, kRadiusDialog, kElevation2Translucent, 244, kGlassBorderBright);
    ui.hover(hit::kCastModalPanel, x, y, w, h);

    // Header row.
    const int close_s = phone_port ? 54 : 46;
    const int close_x = x + w - pad - close_s;
    const int close_y = y + (compact_land ? 16 : 22);
    const bool hov_close = ui.hover(hit::kCastModalClose, close_x, close_y, close_s, close_s);
    if (hov_close) ui.rounded(close_x, close_y, close_s, close_s, kRadiusPill, kGlassButtonHover);
    ui.icon(Icon::Close, close_x + close_s / 2, close_y + close_s / 2, 24, kText);

    const char *hdr_title =
        s.view == CastModalView::PinEntry
            ? "Pair with TV"
            : (s.view == CastModalView::ManualIp ? "Enter IP manually" : "Phone controller");
    const int hdr_cy = close_y + close_s / 2;
    ui.icon(Icon::Controller, inner_x + 16, hdr_cy, 30, kAccentHighlight);
    int title_max_w = std::max(120, close_x - (inner_x + 44) - 16);
    const bool show_spinner =
        s.scanning ||
        (s.view == CastModalView::WaitingApproval ? (s.busy && s.error.empty()) : s.busy);
    if (show_spinner) {
        ui.spinner(close_x - 24, hdr_cy, 14, t, kAccentHighlight);
        title_max_w = std::max(100, title_max_w - 40);
    }
    fit_text_raw(ui, T(hdr_title), inner_x + 44,
                 vcenter(ui, close_y, close_s, compact_land ? kTypeTitle : kTypeSection, Weight::Bold),
                 compact_land ? kTypeTitle : kTypeSection, 18, title_max_w, kText, Weight::Bold);

    int cur_y = close_y + close_s + (compact_land ? 10 : 14);
    ui.fill(inner_x, cur_y, inner_w, 1, kHairline);
    cur_y += compact_land ? 10 : 16;

    // Optional error or busy status banner.
    if (!s.error.empty() || !s.busy_message.empty()) {
        const bool is_err = !s.error.empty();
        const int bh = 46;
        ui.rounded(inner_x, cur_y, inner_w, bh, kRadiusTile,
                   is_err ? Color{92, 26, 30, 225} : Color{22, 46, 30, 220});
        ui.rounded_outline(inner_x, cur_y, inner_w, bh, kRadiusTile, 1,
                           is_err ? alpha(kDanger, 150) : alpha(kBrandLime, 130));
        ui.icon(is_err ? Icon::Warning : Icon::Info, inner_x + 24, cur_y + bh / 2, 20,
                is_err ? kWarning : kAccentHighlight);
        fit_text_raw(ui, is_err ? s.error : s.busy_message, inner_x + 46,
                     vcenter(ui, cur_y, bh, kTypeCaption, Weight::Bold), kTypeCaption, 12,
                     inner_w - 60, kText, Weight::Bold);
        cur_y += bh + (compact_land ? 10 : 14);
    }

    // ---- View C: Waiting for 1-click TV Approval --------------------------------------------
    if (s.view == CastModalView::WaitingApproval) {
        const int btn_h = phone_port ? 70 : (compact_land ? 54 : 58);
        const int btn_gap = 12;
        const int actions_h = portrait ? (2 * btn_h + btn_gap) : btn_h;
        const int actions_y = y + h - (compact_land ? 20 : 26) - actions_h;
        const char *primary_lbl = s.busy ? "Cancel" : "Back";

        if (portrait) {
            draw_btn(ui, inner_x, actions_y, inner_w, btn_h, hit::kCastWaitingCancel,
                     T(primary_lbl), false, s.approval_focus == 0, false, Icon::Close, false,
                     kTypeTitle);
            draw_btn(ui, inner_x, actions_y + btn_h + btn_gap, inner_w, btn_h,
                     hit::kCastWaitingPinFallback, T("Enter PIN instead"), !s.busy,
                     s.approval_focus == 1, false, Icon::Keyboard, false, kTypeBody);
        } else {
            const int half_w = (inner_w - btn_gap) / 2;
            draw_btn(ui, inner_x, actions_y, half_w, btn_h, hit::kCastWaitingCancel, T(primary_lbl),
                     false, s.approval_focus == 0, false, Icon::Close, false, kTypeBody);
            draw_btn(ui, inner_x + half_w + btn_gap, actions_y, inner_w - half_w - btn_gap, btn_h,
                     hit::kCastWaitingPinFallback, T("Enter PIN instead"), !s.busy,
                     s.approval_focus == 1, false, Icon::Keyboard, false, kTypeBody);
        }

        const int body_top = cur_y + (compact_land ? 12 : 24);
        const int body_bottom = actions_y - 18;
        const int cx = inner_x + inner_w / 2;
        int cy = body_top;

        const int ring_s = phone_port ? 76 : 64;
        ui.rounded(cx - ring_s / 2, cy, ring_s, ring_s, kRadiusPill,
                   s.busy ? Color{20, 56, 32, 230} : kCard);
        ui.rounded_outline(cx - ring_s / 2, cy, ring_s, ring_s, kRadiusPill, 1,
                           s.busy ? alpha(kBrandLime, 150) : kHairline);
        ui.icon(s.busy ? Icon::Controller : Icon::Warning, cx, cy + ring_s / 2,
                phone_port ? 34 : 28, s.busy ? kAccentHighlight : kWarning);
        cy += ring_s + (compact_land ? 14 : 20);

        const std::string target_name =
            s.target_label.empty() ? std::string("OpenXCloud TV") : s.target_label;
        fit_text_raw(ui, T(s.busy ? "Check your TV" : "Pair with TV"), cx, cy,
                     phone_port ? kTypeSection : kTypeTitle, 18, inner_w, kText, Weight::Bold,
                     Align::Center);
        cy += ui.line_height(phone_port ? kTypeSection : kTypeTitle, Weight::Bold) + 10;

        if (s.busy) {
            const std::string sub = i18n::tr_replace("Select Allow on {tv}", "{tv}", target_name);
            cy = draw_wrapped(ui, sub, cx, cy, kTypeBody, inner_w - 24, 5, muted_color(ui),
                              Weight::Regular, Align::Center, 2) +
                 22;

            if (!s.approval_code.empty() && cy + 54 <= body_bottom) {
                const std::string code_str =
                    i18n::tr_replace("Code: {code}", "{code}", s.approval_code);
                const std::string cd_str =
                    std::to_string(std::max(0, s.approval_expires_in_s)) + "s";
                const int pill_h = phone_port ? 62 : 54;
                const int cd_w = std::max(58, ui.measure_raw(cd_str, kTypeBody, Weight::Bold) + 24);
                const int code_w =
                    ui.measure_raw(code_str, kTypeTitle, Weight::Bold) + 44;
                const int pill_w = std::clamp(code_w + cd_w + 20, 230, inner_w);
                const int px = cx - pill_w / 2;
                ui.rounded(px, cy, pill_w, pill_h, kRadiusCard, kSurfaceRaised);
                ui.rounded_outline(px, cy, pill_w, pill_h, kRadiusCard, 1, alpha(kBrandLime, 150));
                fit_text_raw(ui, code_str, px + 20, vcenter(ui, cy, pill_h, kTypeTitle, Weight::Bold),
                             kTypeTitle, 16, std::max(80, pill_w - cd_w - 34), kAccentHighlight,
                             Weight::Bold);
                const int cd_x = px + pill_w - cd_w - 10;
                const int cd_y = cy + 9;
                const int cd_h = pill_h - 18;
                ui.rounded(cd_x, cd_y, cd_w, cd_h, kRadiusPill, kCard);
                fit_text_raw(ui, cd_str, cd_x + cd_w / 2,
                             vcenter(ui, cd_y, cd_h, kTypeBody, Weight::Bold), kTypeBody, 12,
                             cd_w - 10, muted_color(ui), Weight::Bold, Align::Center);
            }
        } else if (!s.target_label.empty()) {
            fit_text_raw(ui, target_name, cx, cy, kTypeBody, 14, inner_w, muted_color(ui),
                         Weight::Regular, Align::Center);
        }
        return;
    }

    // ---- View A: TV Picker ------------------------------------------------------------------
    if (s.view == CastModalView::Picker) {
        const int paired_n = static_cast<int>(s.paired.size());
        const int disc_n = static_cast<int>(s.discovered.size());
        const int footer_base = paired_n + disc_n;

        // Bottom footer action bar.
        const int footer_btn_h = phone_port ? 68 : (compact_land ? 52 : 56);
        const int footer_gap = 10;
        const int footer_h = portrait ? (2 * footer_btn_h + footer_gap) : footer_btn_h;
        const int footer_y = y + h - (compact_land ? 18 : 22) - footer_h;

        if (portrait) {
            const int half_w = (inner_w - footer_gap) / 2;
            draw_btn(ui, inner_x, footer_y, half_w, footer_btn_h, hit::kCastModalScan,
                     T(s.scanning ? "Scanning..." : "Scan again"), false, s.focus == footer_base,
                     false, Icon::Reset, false, kTypeMeta);
            draw_btn(ui, inner_x + half_w + footer_gap, footer_y, inner_w - half_w - footer_gap,
                     footer_btn_h, hit::kCastModalManual, T("Enter IP manually"), false,
                     s.focus == footer_base + 1, false, Icon::Keyboard, false, kTypeMeta);
            draw_btn(ui, inner_x, footer_y + footer_btn_h + footer_gap, inner_w, footer_btn_h,
                     hit::kCastModalClose, T("Close"), false, s.focus == footer_base + 2, false,
                     Icon::Close, false, kTypeMeta);
        } else {
            const int third_w = (inner_w - 2 * footer_gap) / 3;
            draw_btn(ui, inner_x, footer_y, third_w, footer_btn_h, hit::kCastModalScan,
                     T(s.scanning ? "Scanning..." : "Scan again"), false, s.focus == footer_base,
                     false, Icon::Reset, false, kTypeBody);
            draw_btn(ui, inner_x + third_w + footer_gap, footer_y, third_w, footer_btn_h,
                     hit::kCastModalManual, T("Enter IP manually"), false,
                     s.focus == footer_base + 1, false, Icon::Keyboard, false, kTypeBody);
            draw_btn(ui, inner_x + 2 * (third_w + footer_gap), footer_y,
                     inner_w - 2 * (third_w + footer_gap), footer_btn_h, hit::kCastModalClose,
                     T("Close"), false, s.focus == footer_base + 2, false, Icon::Close, false,
                     kTypeBody);
        }

        const int body_top = cur_y;
        const int body_bottom = footer_y - (compact_land ? 12 : 16);
        const int body_h = std::max(80, body_bottom - body_top);

        if (!portrait) {
            // Landscape 2-column split: Left = Paired TVs, Right = Nearby TVs.
            const int col_gap = 22;
            const int col_w = (inner_w - col_gap) / 2;
            const int left_x = inner_x;
            const int right_x = inner_x + col_w + col_gap;
            const int heading_h = ui.line_height(kTypeBody, Weight::Bold) + 10;

            fit_text_raw(ui, T("Paired TVs"), left_x, body_top, kTypeBody, 15, col_w, kText,
                         Weight::Bold);
            fit_text_raw(ui, T("Nearby TVs"), right_x, body_top, kTypeBody, 15, col_w, kText,
                         Weight::Bold);

            const int list_top = body_top + heading_h;
            const int list_h = std::max(60, body_bottom - list_top);
            {
                ScopedClipRect clip(ui, left_x - 8, list_top - 6, col_w + 16, list_h + 12);
                if (s.paired.empty()) {
                    ui.rounded(left_x, list_top, col_w, std::min(116, list_h), kRadiusCard, kCard);
                    draw_wrapped(ui, T("No paired devices"), left_x + col_w / 2, list_top + 36,
                                 kTypeCaption, col_w - 32, 4, muted_color(ui), Weight::Regular,
                                 Align::Center, 2);
                } else {
                    const int card_gap = 10;
                    int total_h = 0;
                    int focus_y = 0;
                    int focus_h = 0;
                    for (int i = 0; i < paired_n && i < 8; ++i) {
                        const int ch = paired_card_height(false, false, compact_land);
                        if (s.focus == i) {
                            focus_y = total_h;
                            focus_h = ch;
                        }
                        total_h += ch + card_gap;
                    }
                    int scroll_y = 0;
                    if (total_h > list_h && s.focus >= 0 && s.focus < paired_n) {
                        scroll_y = std::clamp(focus_y + focus_h / 2 - list_h / 2, 0,
                                              std::max(0, total_h - list_h));
                    }
                    int py = list_top - scroll_y;
                    for (int i = 0; i < paired_n && i < 8; ++i) {
                        const int ch = paired_card_height(false, false, compact_land);
                        if (py + ch > list_top && py < body_bottom) {
                            draw_paired_tv_card(ui, s.paired[static_cast<size_t>(i)], i, left_x, py,
                                                col_w, ch, s.focus == i, s.peer_subfocus, false,
                                                list_top, body_bottom);
                        }
                        py += ch + card_gap;
                    }
                }
            }
            {
                ScopedClipRect clip(ui, right_x - 8, list_top - 6, col_w + 16, list_h + 12);
                if (s.discovered.empty()) {
                    ui.rounded(right_x, list_top, col_w, std::min(156, list_h), kRadiusCard, kCard);
                    fit_text_raw(ui, T(s.scanning ? "Scanning..." : "No TVs found on your network"),
                                 right_x + col_w / 2, list_top + 28, kTypeBody, 14, col_w - 32, kText,
                                 Weight::Bold, Align::Center);
                    if (!s.scanning) {
                        draw_wrapped(
                            ui,
                            T("Enable 'Allow phone controllers' in Settings on your TV, or enter its IP manually."),
                            right_x + col_w / 2, list_top + 66, kTypeCaption, col_w - 36, 4,
                            muted_color(ui), Weight::Regular, Align::Center, 3);
                    }
                } else {
                    const int card_h = compact_land ? 82 : 88;
                    const int card_gap = 10;
                    const int vis = std::max(1, (list_h + card_gap) / (card_h + card_gap));
                    const int disc_focus = s.focus - paired_n;
                    const int start = (disc_focus >= 0 && disc_focus < disc_n)
                                          ? std::clamp(disc_focus - vis + 1, 0, std::max(0, disc_n - vis))
                                          : 0;
                    int dy = list_top;
                    for (int i = start; i < disc_n && i < 8 && dy + 24 < body_bottom; ++i) {
                        draw_discovered_tv_card(ui, s.discovered[static_cast<size_t>(i)], i, right_x, dy,
                                                col_w, card_h, s.focus == paired_n + i, false, list_top,
                                                body_bottom);
                        dy += card_h + card_gap;
                    }
                }
            }
        } else {
            // Portrait stacked list with generous touch targets.
            ScopedClipRect clip(ui, inner_x - 8, body_top - 6, inner_w + 16, body_h + 12);
            const int disc_card_h = phone_port ? 108 : 94;
            const int gap = 12;
            const int sec_h = ui.line_height(kTypeBody, Weight::Bold) + 8;

            // Compute total content height & keep focused row scrolled into view.
            int total_h = 0;
            int focus_y = 0;
            int focus_h = 0;
            if (!s.paired.empty()) {
                total_h += sec_h;
                for (int i = 0; i < paired_n && i < 8; ++i) {
                    const int ch = paired_card_height(phone_port, true, false);
                    if (s.focus == i) {
                        focus_y = total_h;
                        focus_h = ch;
                    }
                    total_h += ch + gap;
                }
                total_h += 8;
            }
            total_h += sec_h;
            if (s.discovered.empty()) {
                total_h += 156;
            } else {
                for (int i = 0; i < disc_n && i < 8; ++i) {
                    if (s.focus == paired_n + i) {
                        focus_y = total_h;
                        focus_h = disc_card_h;
                    }
                    total_h += disc_card_h + gap;
                }
            }
            int scroll_y = 0;
            if (total_h > body_h && s.focus < footer_base) {
                scroll_y = std::clamp(focus_y + focus_h / 2 - body_h / 2, 0, total_h - body_h);
            }

            int py = body_top - scroll_y;
            if (!s.paired.empty()) {
                fit_text_raw(ui, T("Paired TVs"), inner_x, py, kTypeBody, 15, inner_w, kText,
                             Weight::Bold);
                py += sec_h;
                for (int i = 0; i < paired_n && i < 8; ++i) {
                    const int ch = paired_card_height(phone_port, true, false);
                    if (py + ch > body_top && py < body_bottom) {
                        draw_paired_tv_card(ui, s.paired[static_cast<size_t>(i)], i, inner_x, py,
                                            inner_w, ch, s.focus == i, s.peer_subfocus, phone_port,
                                            body_top, body_bottom);
                    }
                    py += ch + gap;
                }
                py += 8;
            }
            fit_text_raw(ui, T("Nearby TVs"), inner_x, py, kTypeBody, 15, inner_w, kText, Weight::Bold);
            py += sec_h;
            if (s.discovered.empty()) {
                ui.rounded(inner_x, py, inner_w, 156, kRadiusCard, kCard);
                fit_text_raw(ui, T(s.scanning ? "Scanning..." : "No TVs found on your network"),
                             inner_x + inner_w / 2, py + 28, kTypeBody, 15, inner_w - 32, kText,
                             Weight::Bold, Align::Center);
                if (!s.scanning) {
                    draw_wrapped(
                        ui,
                        T("Enable 'Allow phone controllers' in Settings on your TV, or enter its IP manually."),
                        inner_x + inner_w / 2, py + 68, kTypeCaption, inner_w - 40, 4, muted_color(ui),
                        Weight::Regular, Align::Center, 3);
                }
            } else {
                for (int i = 0; i < disc_n && i < 8; ++i) {
                    if (py + disc_card_h > body_top && py < body_bottom) {
                        draw_discovered_tv_card(ui, s.discovered[static_cast<size_t>(i)], i, inner_x, py,
                                                inner_w, disc_card_h, s.focus == paired_n + i, phone_port,
                                                body_top, body_bottom);
                    }
                    py += disc_card_h + gap;
                }
            }
        }
        return;
    }

    // ---- View B: 6-Digit PIN Entry & Manual IP:Port Entry -----------------------------------
    const bool manual = (s.view == CastModalView::ManualIp);
    const int action_h = phone_port ? 72 : (compact_land ? 54 : 60);
    const int action_gap = 12;

    if (portrait) {
        int iy = cur_y;
        if (!manual) {
            const std::string target_name =
                s.target_label.empty() ? std::string("OpenXCloud TV") : s.target_label;
            fit_text_raw(ui, target_name, inner_x, iy, kTypeTitle, 16, inner_w, kText, Weight::Bold);
            iy += ui.line_height(kTypeTitle, Weight::Bold) + 4;
            if (!s.host_input.empty()) {
                fit_text_raw(ui, s.host_input, inner_x, iy, kTypeCaption, 13, inner_w, kAccentHighlight,
                             Weight::Bold);
                iy += ui.line_height(kTypeCaption, Weight::Bold) + 12;
            }
            fit_text_raw(ui, T("Enter the 6-digit PIN shown on your TV"), inner_x, iy, kTypeBody, 14,
                         inner_w, muted_color(ui), Weight::Regular);
            iy += ui.line_height(kTypeBody, Weight::Regular) + 18;
            const int box_h = phone_port ? 90 : 80;
            draw_pin_boxes(ui, inner_x, iy, inner_w, box_h, s.pin_input, true);
            iy += box_h + 24;
        } else {
            // Tappable Host field.
            const int field_h = phone_port ? 84 : 74;
            const bool hov_host = ui.hover(hit::kCastModalFieldHost, inner_x, iy, inner_w, field_h);
            ui.rounded(inner_x, iy, inner_w, field_h, kRadiusCard,
                       s.editing_host || hov_host ? kSurfaceRaised : kCard);
            ui.rounded_outline(inner_x, iy, inner_w, field_h, kRadiusCard, s.editing_host ? 2 : 1,
                               s.editing_host ? kAccentHighlight : kHairline);
            fit_text_raw(ui, T("TV IP address"), inner_x + 18, iy + 10, kTypeBadge, 12, inner_w - 36,
                         muted_color(ui), Weight::Bold);
            const std::string host_disp =
                s.host_input.empty() ? std::string("192.168.1.42") : s.host_input;
            fit_text_raw(ui, host_disp, inner_x + 18, iy + field_h - 38, kTypeTitle, 16, inner_w - 36,
                         s.host_input.empty() ? muted_color(ui) : kText, Weight::Bold);
            iy += field_h + 12;

            // Tappable PIN field.
            const bool hov_pin = ui.hover(hit::kCastModalFieldPin, inner_x, iy, inner_w, field_h);
            ui.rounded(inner_x, iy, inner_w, field_h, kRadiusCard,
                       !s.editing_host || hov_pin ? kSurfaceRaised : kCard);
            ui.rounded_outline(inner_x, iy, inner_w, field_h, kRadiusCard, !s.editing_host ? 2 : 1,
                               !s.editing_host ? kAccentHighlight : kHairline);
            fit_text_raw(ui, T("6-digit PIN"), inner_x + 18, iy + 10, kTypeBadge, 12, inner_w - 36,
                         muted_color(ui), Weight::Bold);
            const std::string pin_disp =
                s.pin_input.empty()
                    ? std::string("------")
                    : (s.pin_input.size() > 3
                           ? s.pin_input.substr(0, 3) + " " + s.pin_input.substr(3)
                           : s.pin_input);
            fit_text_raw(ui, pin_disp, inner_x + 18, iy + field_h - 38, kTypeTitle, 16, inner_w - 36,
                         s.pin_input.empty() ? muted_color(ui) : kText, Weight::Bold);
            iy += field_h + 18;
        }

        const int action_y = y + h - 22 - action_h;
        const int keypad_avail = std::max(240, action_y - 16 - iy);
        const int rows = manual ? 5 : 4;
        const int k_gap = 10;
        const int key_h = std::clamp((keypad_avail - (rows - 1) * k_gap) / rows, 56, phone_port ? 82 : 74);
        draw_keypad(ui, inner_x, iy, inner_w, key_h, k_gap, manual, s.key_focus);

        const int half_w = (inner_w - action_gap) / 2;
        draw_btn(ui, inner_x, action_y, half_w, action_h, hit::kCastModalKeyBase + 14, T("Back"), false,
                 s.key_focus == 14, false, Icon::ChevronLeft, false, kTypeTitle);
        draw_btn(ui, inner_x + half_w + action_gap, action_y, inner_w - half_w - action_gap, action_h,
                 hit::kCastModalKeyBase + 15, T(s.busy ? "Pairing..." : "Pair"), true,
                 s.key_focus == 15, false, Icon::Check, false, kTypeTitle);
    } else {
        // Landscape 2-column View B: Left = fields + Back/Pair; Right = numeric keypad.
        const int col_gap = 28;
        const int left_w = (inner_w - col_gap) * 52 / 100;
        const int right_x = inner_x + left_w + col_gap;
        const int right_w = inner_w - left_w - col_gap;
        const int bottom_y = y + h - 20;

        int ly = cur_y + 4;
        if (!manual) {
            const std::string target_name =
                s.target_label.empty() ? std::string("OpenXCloud TV") : s.target_label;
            fit_text_raw(ui, target_name, inner_x, ly, kTypeTitle, 16, left_w, kText, Weight::Bold);
            ly += ui.line_height(kTypeTitle, Weight::Bold) + 4;
            if (!s.host_input.empty()) {
                fit_text_raw(ui, s.host_input, inner_x, ly, kTypeCaption, 13, left_w, kAccentHighlight,
                             Weight::Bold);
                ly += ui.line_height(kTypeCaption, Weight::Bold) + 12;
            }
            fit_text_raw(ui, T("Enter the 6-digit PIN shown on your TV"), inner_x, ly, kTypeBody, 14,
                         left_w, muted_color(ui), Weight::Regular);
            ly += ui.line_height(kTypeBody, Weight::Regular) + 18;
            draw_pin_boxes(ui, inner_x, ly, left_w, 82, s.pin_input, true);
        } else {
            const int field_h = 74;
            const bool hov_host = ui.hover(hit::kCastModalFieldHost, inner_x, ly, left_w, field_h);
            ui.rounded(inner_x, ly, left_w, field_h, kRadiusCard,
                       s.editing_host || hov_host ? kSurfaceRaised : kCard);
            ui.rounded_outline(inner_x, ly, left_w, field_h, kRadiusCard, s.editing_host ? 2 : 1,
                               s.editing_host ? kAccentHighlight : kHairline);
            fit_text_raw(ui, T("TV IP address"), inner_x + 16, ly + 8, kTypeBadge, 12, left_w - 32,
                         muted_color(ui), Weight::Bold);
            fit_text_raw(ui, s.host_input.empty() ? std::string("192.168.1.42") : s.host_input,
                         inner_x + 16, ly + field_h - 36, kTypeTitle, 15, left_w - 32,
                         s.host_input.empty() ? muted_color(ui) : kText, Weight::Bold);
            ly += field_h + 12;

            const bool hov_pin = ui.hover(hit::kCastModalFieldPin, inner_x, ly, left_w, field_h);
            ui.rounded(inner_x, ly, left_w, field_h, kRadiusCard,
                       !s.editing_host || hov_pin ? kSurfaceRaised : kCard);
            ui.rounded_outline(inner_x, ly, left_w, field_h, kRadiusCard, !s.editing_host ? 2 : 1,
                               !s.editing_host ? kAccentHighlight : kHairline);
            fit_text_raw(ui, T("6-digit PIN"), inner_x + 16, ly + 8, kTypeBadge, 12, left_w - 32,
                         muted_color(ui), Weight::Bold);
            const std::string pin_disp =
                s.pin_input.empty()
                    ? std::string("------")
                    : (s.pin_input.size() > 3
                           ? s.pin_input.substr(0, 3) + " " + s.pin_input.substr(3)
                           : s.pin_input);
            fit_text_raw(ui, pin_disp, inner_x + 16, ly + field_h - 36, kTypeTitle, 15, left_w - 32,
                         s.pin_input.empty() ? muted_color(ui) : kText, Weight::Bold);
        }

        const int action_y = bottom_y - action_h;
        const int half_w = (left_w - action_gap) / 2;
        draw_btn(ui, inner_x, action_y, half_w, action_h, hit::kCastModalKeyBase + 14, T("Back"), false,
                 s.key_focus == 14, false, Icon::ChevronLeft, false, kTypeBody);
        draw_btn(ui, inner_x + half_w + action_gap, action_y, left_w - half_w - action_gap, action_h,
                 hit::kCastModalKeyBase + 15, T(s.busy ? "Pairing..." : "Pair"), true,
                 s.key_focus == 15, false, Icon::Check, false, kTypeBody);

        const int keypad_avail = std::max(220, bottom_y - cur_y);
        const int rows = manual ? 5 : 4;
        const int k_gap = 8;
        const int key_h = std::clamp((keypad_avail - (rows - 1) * k_gap) / rows, 48, 72);
        draw_keypad(ui, right_x, cur_y, right_w, key_h, k_gap, manual, s.key_focus);
    }
#endif
}

void companion_controller_surface(Ui &ui, const CompanionControllerView &s) {
#if !XC_ENABLE_COMPANION_SENDER
    (void)ui;
    (void)s;
    return;
#else
    const int W = ui.width(), H = ui.height();
    ui.clear(kBase);

    // Subtle low-contrast center controller mark on the dark matte canvas.
    ui.icon(Icon::Controller, W / 2, (H * 56) / 100, std::min(72, H / 10), Color{255, 255, 255, 20});

    const CompanionControllerBarLayout lay =
        compute_companion_controller_bar(W, H, ui.safe_insets());
    ui.rounded(lay.bar_x, lay.bar_y, lay.bar_w, lay.bar_h, kRadiusPill, Color{24, 27, 34, 232});
    ui.rounded_outline(lay.bar_x, lay.bar_y, lay.bar_w, lay.bar_h, kRadiusPill, 1, kGlassBorderBright);

    // Live green status indicator dot + "Connected to {tv}".
    const int cy = lay.bar_y + lay.bar_h / 2;
    status_dot(ui, kAccentBright, lay.bar_x + 22, cy, 5);
    const std::string tv_name =
        s.tv_label.empty() ? std::string("OpenXCloud TV") : s.tv_label;
    const std::string status_text = i18n::tr_replace("Connected to {tv}", "{tv}", tv_name);
    const int text_x = lay.bar_x + 36;
    const int text_max_w = std::max(80, lay.disconnect_x - text_x - 10);
    fit_text_raw(ui, status_text, text_x, vcenter(ui, lay.bar_y, lay.bar_h, kTypeCaption, Weight::Bold),
                 kTypeCaption, 12, text_max_w, kText, Weight::Bold);

    // Compact [Disconnect] pill button (hit-tested before AndroidTouchGamepad).
    const bool hov = ui.hover(hit::kCompanionControllerDisconnect, lay.disconnect_x, lay.disconnect_y,
                              lay.disconnect_w, lay.disconnect_h);
    ui.rounded(lay.disconnect_x, lay.disconnect_y, lay.disconnect_w, lay.disconnect_h, kRadiusPill,
               hov ? Color{176, 34, 40, 240} : Color{110, 28, 34, 220});
    ui.rounded_outline(lay.disconnect_x, lay.disconnect_y, lay.disconnect_w, lay.disconnect_h,
                       kRadiusPill, 1, alpha(kDanger, 150));
    fit_text_raw(ui, T("Disconnect"), lay.disconnect_x + lay.disconnect_w / 2,
                 vcenter(ui, lay.disconnect_y, lay.disconnect_h, kTypeCaption, Weight::Bold),
                 kTypeCaption, 12, lay.disconnect_w - 16, kText, Weight::Bold, Align::Center);
#endif
}

void companion_controller_confirm_modal(Ui &ui, const CompanionControllerView &s) {
#if !XC_ENABLE_COMPANION_SENDER
    (void)ui;
    (void)s;
    return;
#else
    if (!s.confirm_open) return;
    const std::string tv_name =
        s.tv_label.empty() ? std::string("OpenXCloud TV") : s.tv_label;
    ModalDialogSpec spec;
    spec.title = T("Disconnect controller?");
    spec.body = i18n::tr_replace("Disconnect this phone from {tv}?", "{tv}", tv_name);
    spec.primary = T("Disconnect");
    spec.secondary = T("Keep playing");
    spec.icon = Icon::Controller;
    spec.icon_color = kDanger;
    spec.primary_danger = true;
    draw_modal_dialog(ui, spec, s.confirm_focus, 0.0);
#endif
}

void external_display_controller_surface(Ui &ui, const ExternalDisplayControllerView &s) {
    const int W = ui.width(), H = ui.height();
    ui.clear(kBase);

    // Subtle low-contrast center display mark and optional game title on the matte OLED stage.
    const int icon_cy = (H * 54) / 100;
    const int icon_sz = std::min(72, H / 10);
    ui.icon(Icon::Display, W / 2, icon_cy, icon_sz, Color{255, 255, 255, 20});
    if (!s.title.empty()) {
        const int max_title_w = std::max(160, (W * 28) / 100);
        fit_text_raw(ui, s.title, W / 2, icon_cy + icon_sz / 2 + 12, kTypeCaption, 12,
                     max_title_w, Color{255, 255, 255, 84}, Weight::Regular, Align::Center);
    }

    const ExternalDisplayBarLayout lay = compute_external_display_bar(W, H, ui.safe_insets());
    ui.rounded(lay.bar_x, lay.bar_y, lay.bar_w, lay.bar_h, kRadiusPill, Color{24, 27, 34, 232});
    ui.rounded_outline(lay.bar_x, lay.bar_y, lay.bar_w, lay.bar_h, kRadiusPill, 1, kGlassBorderBright);

    const int cy = lay.bar_y + lay.bar_h / 2;
    const int text_x = lay.bar_x + 36;
    const int text_max_w = lay.menu_x - text_x - 10;
    if (text_max_w >= 40) {
        status_dot(ui, kAccentBright, lay.bar_x + 22, cy, 5);
        fit_text_raw(ui, T("External display"), text_x,
                     vcenter(ui, lay.bar_y, lay.bar_h, kTypeCaption, Weight::Bold),
                     kTypeCaption, 12, text_max_w, kText, Weight::Bold);
    }

    const bool hov_menu = ui.hover(hit::kExternalDisplayMenu, lay.menu_x, lay.menu_y,
                                   lay.menu_w, lay.menu_h);
    ui.rounded(lay.menu_x, lay.menu_y, lay.menu_w, lay.menu_h, kRadiusPill,
               hov_menu ? kGlassButtonHover : kGlassButton);
    ui.rounded_outline(lay.menu_x, lay.menu_y, lay.menu_w, lay.menu_h, kRadiusPill, 1, kHairline);
    fit_text_raw(ui, T("Menu"), lay.menu_x + lay.menu_w / 2,
                 vcenter(ui, lay.menu_y, lay.menu_h, kTypeCaption, Weight::Bold),
                 kTypeCaption, 12, lay.menu_w - 14, kText, Weight::Bold, Align::Center);

    const bool hov_end = ui.hover(hit::kExternalDisplayEnd, lay.end_x, lay.end_y,
                                  lay.end_w, lay.end_h);
    ui.rounded(lay.end_x, lay.end_y, lay.end_w, lay.end_h, kRadiusPill,
               hov_end ? Color{176, 34, 40, 240} : Color{110, 28, 34, 220});
    ui.rounded_outline(lay.end_x, lay.end_y, lay.end_w, lay.end_h, kRadiusPill, 1,
                       alpha(kDanger, 150));
    fit_text_raw(ui, T("End"), lay.end_x + lay.end_w / 2,
                 vcenter(ui, lay.end_y, lay.end_h, kTypeCaption, Weight::Bold),
                 kTypeCaption, 12, lay.end_w - 14, kText, Weight::Bold, Align::Center);
}

void google_cast_picker_modal(Ui &ui, const GoogleCastModalState &s, double t) {
#if !defined(XC_ENABLE_GOOGLE_CAST) || !XC_ENABLE_GOOGLE_CAST
    (void)ui;
    (void)s;
    (void)t;
    return;
#else
    if (!s.open) return;
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const bool portrait = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait);
    const bool phone_port = (mode == LayoutMode::PhonePortrait);
    const bool compact_land = (mode == LayoutMode::PhoneLandscape);

    ui.fill(0, 0, W, H, kScrimHeavy);
    ui.hover(hit::kGoogleCastModalDismiss, 0, 0, W, H);

    const int usable_w = std::max(320, W - safe.left - safe.right - (phone_port ? 28 : 64));
    const int usable_h = std::max(320, H - safe.top - safe.bottom - (compact_land ? 24 : 56));
    const int w = portrait ? std::min(760, usable_w) : std::min(920, usable_w);
    const int h = portrait ? std::min(usable_h, phone_port ? 1160 : 980)
                           : std::min(usable_h, compact_land ? 620 : 720);
    const int x = safe.left + (W - safe.left - safe.right - w) / 2;
    const int y = safe.top + (H - safe.top - safe.bottom - h) / 2;

    ds::sheet_panel(ui, x, y, w, h, kRadiusSheet, kElevation2, 250, kOverlayBorder);
    ui.hover(hit::kGoogleCastModalPanel, x, y, w, h);

    const int pad_x = phone_port ? 26 : 36;
    const int inner_x = x + pad_x;
    const int inner_w = w - 2 * pad_x;

    // Header row: Cast icon + title + target subtitle + Close button.
    const int header_y = y + (compact_land ? 18 : 26);
    const int close_s = phone_port ? 56 : 48;
    const int close_x = x + w - pad_x - close_s;
    const bool hov_close = ui.hover(hit::kGoogleCastModalClose, close_x, header_y, close_s, close_s);
    ui.rounded(close_x, header_y, close_s, close_s, close_s / 2,
               hov_close ? kGlassButtonHover : kGlassButton);
    ui.icon(Icon::Close, close_x + close_s / 2, header_y + close_s / 2, 22, kText);

    ui.icon(Icon::Cast, inner_x + 18, header_y + 22, 32, kAccentHighlight);
    const int title_max_w = std::max(140, close_x - (inner_x + 48) - 12);
    fit_text_raw(ui, T("Cast to device"), inner_x + 48, header_y + 4, kTypeModal, 20, title_max_w,
                 kText, Weight::Bold);
    int cur_y = header_y + ui.line_height(kTypeModal, Weight::Bold) + 4;
    if (!s.target_title.empty()) {
        fit_text_raw(ui, s.target_title, inner_x + 48, cur_y, kTypeCaption, 13, title_max_w,
                     muted_color(ui), Weight::Regular);
        cur_y += ui.line_height(kTypeCaption, Weight::Regular) + 6;
    }
    cur_y = std::max(cur_y, header_y + close_s + 10);

    // Inline guidance banner when App ID is not configured.
    if (!s.app_id_configured) {
        const int banner_h = phone_port ? 84 : 68;
        const Color bg = s.show_unconfigured_banner ? alpha(kWarning, 48) : Color{36, 40, 48, 220};
        const Color bdr = s.show_unconfigured_banner ? alpha(kWarning, 180) : kHairline;
        ui.rounded(inner_x, cur_y, inner_w, banner_h, kRadiusCard, bg);
        ui.rounded_outline(inner_x, cur_y, inner_w, banner_h, kRadiusCard, 1, bdr);
        ui.icon(Icon::Info, inner_x + 24, cur_y + banner_h / 2, 24,
                s.show_unconfigured_banner ? kWarning : kInfo);
        draw_wrapped(ui, T("Set a Google Cast App ID in conf/settings.json to start casting"),
                     inner_x + 48, cur_y + 12, kTypeCaption, inner_w - 64, 4, kText,
                     Weight::Regular, Align::Left, 3);
        cur_y += banner_h + 12;
    }

    // Inline error banner if a Cast launch or connection failed.
    if (!s.error.empty()) {
        const int err_h = phone_port ? 76 : 62;
        ui.rounded(inner_x, cur_y, inner_w, err_h, kRadiusCard, alpha(kDanger, 44));
        ui.rounded_outline(inner_x, cur_y, inner_w, err_h, kRadiusCard, 1, alpha(kDanger, 150));
        ui.icon(Icon::Warning, inner_x + 24, cur_y + err_h / 2, 22, kDangerText);
        draw_wrapped(ui, s.error, inner_x + 48, cur_y + 12, kTypeCaption, inner_w - 64, 4, kText,
                     Weight::Regular, Align::Left, 3);
        cur_y += err_h + 12;
    }

    // Indeterminate sweep bar while scanning or connecting.
    if (s.scanning || s.connecting) {
        const float sweep = static_cast<float>(std::fmod(std::max(0.0, t) * 0.65, 1.0));
        ui.indeterminate_comet_bar(inner_x, cur_y, inner_w, 4, std::max(0.0f, sweep - 0.28f),
                                   std::min(1.0f, sweep + 0.12f));
        cur_y += 12;
        if (s.connecting && !s.busy_message.empty()) {
            fit_text_raw(ui, s.busy_message, inner_x, cur_y, kTypeCaption, 13, inner_w,
                         kAccentHighlight, Weight::Bold);
            cur_y += ui.line_height(kTypeCaption, Weight::Bold) + 8;
        }
    }

    const int dev_n = static_cast<int>(std::min<size_t>(s.devices.size(), 16));
    const int scan_slot = dev_n;
    const int ext_slot = s.supports_external_display_settings ? (dev_n + 1) : -1;
    const int close_slot = dev_n + (s.supports_external_display_settings ? 2 : 1);

    // Compute footer geometry cleanly before clipping the scrollable device list.
    const int footer_btn_h = phone_port ? 68 : (compact_land ? 52 : 58);
    const int footer_gap = 12;
    const int footer_bottom = y + h - (compact_land ? 16 : 22);
    int footer_top = footer_bottom - footer_btn_h;
    if (portrait && s.supports_external_display_settings) {
        footer_top -= (footer_btn_h + footer_gap);
    }

    // Device list body.
    const int body_top = cur_y + 4;
    const int body_bottom = std::max(body_top + 80, footer_top - 14);

    fit_text_raw(ui, T("Nearby Cast displays"), inner_x, body_top, kTypeBody, 15, inner_w, kText,
                 Weight::Bold);
    const int list_top = body_top + ui.line_height(kTypeBody, Weight::Bold) + 10;
    const int list_h = std::max(60, body_bottom - list_top);

    if (dev_n == 0) {
        const int empty_h = std::min(list_h, phone_port ? 180 : 148);
        ui.rounded(inner_x, list_top, inner_w, empty_h, kRadiusCard, kCard);
        fit_text_raw(ui, T(s.scanning ? "Scanning for Cast devices..." : "No Cast displays found on your network"),
                     inner_x + inner_w / 2, list_top + 28, kTypeBody, 14, inner_w - 32, kText,
                     Weight::Bold, Align::Center);
        if (!s.scanning) {
            draw_wrapped(
                ui,
                T("Make sure your phone and Cast display are on the same Wi-Fi network, or use External display / Cast screen."),
                inner_x + inner_w / 2, list_top + 68, kTypeCaption, inner_w - 40, 4, muted_color(ui),
                Weight::Regular, Align::Center, 3);
        }
    } else {
        ScopedClipRect clip(ui, inner_x - 8, list_top - 4, inner_w + 16, list_h + 8);
        const int card_h = phone_port ? 96 : (compact_land ? 76 : 84);
        const int card_gap = 10;
        const int total_h = dev_n * card_h + std::max(0, dev_n - 1) * card_gap;
        int scroll_y = 0;
        if (total_h > list_h && s.focus >= 0 && s.focus < dev_n) {
            const int focus_y = s.focus * (card_h + card_gap);
            scroll_y = std::clamp(focus_y + card_h / 2 - list_h / 2, 0, total_h - list_h);
        }
        for (int i = 0; i < dev_n; ++i) {
            const int cy = list_top + i * (card_h + card_gap) - scroll_y;
            if (cy + card_h <= list_top || cy >= body_bottom) continue;
            const auto &dev = s.devices[static_cast<size_t>(i)];
            const bool focused = (s.focus == i);
            const bool hov = hover_clipped(ui, hit::kGoogleCastModalDeviceBase + i, inner_x, cy,
                                           inner_w, card_h, list_top, body_bottom);
            ui.rounded(inner_x, cy, inner_w, card_h, kRadiusCard,
                       (focused || hov) ? kSurfaceRaised : kCard);
            ui.rounded_outline(inner_x, cy, inner_w, card_h, kRadiusCard, 1,
                               focused ? kFocusRing : kHairline);

            ui.rounded(inner_x + 16, cy + (card_h - 48) / 2, 48, 48, 12,
                       alpha(kAccentCta, 52));
            ui.icon(Icon::Cast, inner_x + 40, cy + card_h / 2, 24, kAccentHighlight);

            const int tx = inner_x + 78;
            const int badge_w = 100;
            const int tw = std::max(100, inner_w - 78 - badge_w - 24);
            const std::string name =
                dev.friendly_name.empty() ? (dev.model_name.empty() ? dev.ip : dev.model_name)
                                          : dev.friendly_name;
            fit_text_raw(ui, name, tx, cy + (phone_port ? 18 : 14), kTypeTitle, 16, tw, kText,
                         Weight::Bold);
            std::string sub;
            if (!dev.model_name.empty() && dev.model_name != name) {
                sub = dev.model_name + " \xC2\xB7 " + dev.ip;
            } else {
                sub = dev.ip;
            }
            fit_text_raw(ui, sub, tx, cy + (phone_port ? 54 : 46), kTypeCaption, 12, tw,
                         muted_color(ui), Weight::Regular);

            // Right-aligned [Cast] cue pill.
            const int pill_h = 36;
            const int pill_x = inner_x + inner_w - 16 - badge_w;
            const int pill_y = cy + (card_h - pill_h) / 2;
            ui.rounded(pill_x, pill_y, badge_w, pill_h, kRadiusPill,
                       s.app_id_configured ? kAccentCta : kGlassButton);
            fit_text_raw(ui, T("Cast"), pill_x + badge_w / 2,
                         vcenter(ui, pill_y, pill_h, kTypeCaption, Weight::Bold), kTypeCaption, 12,
                         badge_w - 14, kText, Weight::Bold, Align::Center);

            if (focused) ds::focus_ring(ui, inner_x, cy, inner_w, card_h, kRadiusCard, 1.0f, kFocusRing);
        }
    }

    // Footer buttons matching google_cast_picker_step_focus() layout 1:1.
    if (portrait) {
        int fy = footer_top;
        if (s.supports_external_display_settings) {
            draw_btn(ui, inner_x, fy, inner_w, footer_btn_h, hit::kGoogleCastModalExternalDisplay,
                     T("External display / Cast screen"), false, s.focus == ext_slot, false,
                     Icon::Display, false, kTypeBody);
            fy += footer_btn_h + footer_gap;
        }
        const int half_w = (inner_w - footer_gap) / 2;
        draw_btn(ui, inner_x, fy, half_w, footer_btn_h, hit::kGoogleCastModalScan,
                 T(s.scanning ? "Scanning..." : "Scan again"), false, s.focus == scan_slot, false,
                 Icon::Signal, false, kTypeBody);
        draw_btn(ui, inner_x + half_w + footer_gap, fy, inner_w - half_w - footer_gap, footer_btn_h,
                 hit::kGoogleCastModalClose, T("Close"), false, s.focus == close_slot, false,
                 Icon::Close, false, kTypeBody);
    } else {
        if (s.supports_external_display_settings) {
            const int scan_w = std::clamp(inner_w * 26 / 100, 170, 230);
            const int close_w = std::clamp(inner_w * 20 / 100, 130, 180);
            const int ext_w = std::max(180, inner_w - scan_w - close_w - 2 * footer_gap);
            draw_btn(ui, inner_x, footer_top, scan_w, footer_btn_h, hit::kGoogleCastModalScan,
                     T(s.scanning ? "Scanning..." : "Scan again"), false, s.focus == scan_slot,
                     false, Icon::Signal, false, kTypeBody);
            draw_btn(ui, inner_x + scan_w + footer_gap, footer_top, ext_w, footer_btn_h,
                     hit::kGoogleCastModalExternalDisplay, T("External display / Cast screen"),
                     false, s.focus == ext_slot, false, Icon::Display, false, kTypeBody);
            draw_btn(ui, inner_x + scan_w + footer_gap + ext_w + footer_gap, footer_top, close_w,
                     footer_btn_h, hit::kGoogleCastModalClose, T("Close"), false,
                     s.focus == close_slot, false, Icon::Close, false, kTypeBody);
        } else {
            const int half_w = (inner_w - footer_gap) / 2;
            draw_btn(ui, inner_x, footer_top, half_w, footer_btn_h, hit::kGoogleCastModalScan,
                     T(s.scanning ? "Scanning..." : "Scan again"), false, s.focus == scan_slot,
                     false, Icon::Signal, false, kTypeBody);
            draw_btn(ui, inner_x + half_w + footer_gap, footer_top, inner_w - half_w - footer_gap,
                     footer_btn_h, hit::kGoogleCastModalClose, T("Close"), false,
                     s.focus == close_slot, false, Icon::Close, false, kTypeBody);
        }
    }
#endif
}

void google_cast_controller_surface(Ui &ui, const GoogleCastControllerView &s) {
#if !defined(XC_ENABLE_GOOGLE_CAST) || !XC_ENABLE_GOOGLE_CAST
    (void)ui;
    (void)s;
    return;
#else
    const int W = ui.width(), H = ui.height();
    ui.clear(kBase);

    // Subtle low-contrast center Cast mark + active game/console title on matte dark canvas.
    const int icon_cy = (H * 54) / 100;
    const int icon_sz = std::min(72, H / 10);
    ui.icon(Icon::Cast, W / 2, icon_cy, icon_sz, Color{255, 255, 255, 22});
    if (!s.title.empty()) {
        const int max_title_w = std::max(160, (W * 28) / 100);
        fit_text_raw(ui, s.title, W / 2, icon_cy + icon_sz / 2 + 12, kTypeCaption, 12,
                     max_title_w, Color{255, 255, 255, 88}, Weight::Regular, Align::Center);
    }

    const GoogleCastControllerBarLayout lay =
        compute_google_cast_controller_bar(W, H, ui.safe_insets());
    ui.rounded(lay.bar_x, lay.bar_y, lay.bar_w, lay.bar_h, kRadiusPill, Color{24, 27, 34, 232});
    ui.rounded_outline(lay.bar_x, lay.bar_y, lay.bar_w, lay.bar_h, kRadiusPill, 1, kGlassBorderBright);

    // Green status indicator dot + "Casting to {device}".
    const int cy = lay.bar_y + lay.bar_h / 2;
    status_dot(ui, kAccentBright, lay.bar_x + 22, cy, 5);
    const std::string dev_name =
        s.device_name.empty() ? std::string("Google Cast") : s.device_name;
    const std::string status_text = i18n::tr_replace("Casting to {device}", "{device}", dev_name);
    const int text_x = lay.bar_x + 36;
    const int text_max_w = std::max(60, lay.route_x - text_x - 10);
    fit_text_raw(ui, status_text, text_x, vcenter(ui, lay.bar_y, lay.bar_h, kTypeCaption, Weight::Bold),
                 kTypeCaption, 12, text_max_w, kText, Weight::Bold);

    // Input route badge pill ("UDP" for Route B low-latency LAN, "Cast" for Route A fallback).
    const bool is_udp = (s.input_route == cast::CastInputRoute::LocalUdp);
    const Color route_bg = is_udp ? alpha(kAccentCta, 72) : alpha(kWarning, 56);
    const Color route_bdr = is_udp ? alpha(kAccentHighlight, 140) : alpha(kWarning, 160);
    const Color route_ink = is_udp ? kAccentHighlight : kWarning;
    ui.rounded(lay.route_x, lay.route_y, lay.route_w, lay.route_h, kRadiusPill, route_bg);
    ui.rounded_outline(lay.route_x, lay.route_y, lay.route_w, lay.route_h, kRadiusPill, 1, route_bdr);
    fit_text_raw(ui, is_udp ? "UDP" : "Cast", lay.route_x + lay.route_w / 2,
                 vcenter(ui, lay.route_y, lay.route_h, kTypeBadge, Weight::Bold), kTypeBadge, 11,
                 lay.route_w - 8, route_ink, Weight::Bold, Align::Center);

    // Compact [Stop] danger pill button (hit-tested before AndroidTouchGamepad).
    const bool hov = ui.hover(hit::kGoogleCastControllerStop, lay.stop_x, lay.stop_y,
                              lay.stop_w, lay.stop_h);
    ui.rounded(lay.stop_x, lay.stop_y, lay.stop_w, lay.stop_h, kRadiusPill,
               hov ? Color{176, 34, 40, 240} : Color{110, 28, 34, 220});
    ui.rounded_outline(lay.stop_x, lay.stop_y, lay.stop_w, lay.stop_h, kRadiusPill, 1,
                       alpha(kDanger, 150));
    fit_text_raw(ui, T("Stop"), lay.stop_x + lay.stop_w / 2,
                 vcenter(ui, lay.stop_y, lay.stop_h, kTypeCaption, Weight::Bold), kTypeCaption, 12,
                 lay.stop_w - 14, kText, Weight::Bold, Align::Center);

    if (s.idle_warning_seconds > 0) {
        const std::string warn =
            i18n::tr_replace("Session idle: ending in {sec}s", "{sec}",
                             std::to_string(s.idle_warning_seconds));
        const int wy = lay.bar_y + lay.bar_h + 10;
        const int ww = std::min(lay.bar_w, 420);
        const int wx = (W - ww) / 2;
        ui.rounded(wx, wy, ww, 36, kRadiusPill, alpha(kWarning, 56));
        ui.rounded_outline(wx, wy, ww, 36, kRadiusPill, 1, alpha(kWarning, 160));
        fit_text_raw(ui, warn, wx + ww / 2, vcenter(ui, wy, 36, kTypeCaption, Weight::Bold),
                     kTypeCaption, 11, ww - 20, kText, Weight::Bold, Align::Center);
    }
#endif
}

void google_cast_controller_confirm_modal(Ui &ui, const GoogleCastControllerView &s) {
#if !defined(XC_ENABLE_GOOGLE_CAST) || !XC_ENABLE_GOOGLE_CAST
    (void)ui;
    (void)s;
    return;
#else
    if (!s.confirm_open) return;
    const std::string dev_name =
        s.device_name.empty() ? std::string("Google Cast") : s.device_name;
    ModalDialogSpec spec;
    spec.title = T("Stop casting?");
    spec.body = i18n::tr_replace("Stop casting to {device} and end the Xbox session?",
                                 "{device}", dev_name);
    spec.primary = T("Stop");
    spec.secondary = T("Keep playing");
    spec.icon = Icon::Cast;
    spec.icon_color = kDanger;
    spec.primary_danger = true;
    draw_modal_dialog(ui, spec, s.confirm_focus, 0.0);
#endif
}

}  // namespace xs::screens
