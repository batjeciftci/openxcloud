// XDS Sign-In, Cloud/Remote Play Provisioning Launch (exact play.xbox.com
// provisioning-screen-container with white comet-glow progress bar), and Error screen.
#include "screens_internal.hpp"
#include "application/navigation.hpp"
#include "design_system.hpp"
#include "i18n.hpp"
#include "launch_guards.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// Sign in (1:1 XDS Device Pairing sheet with Arched Cloud X mark + real scannable QR code)
// ---------------------------------------------------------------------------------------------
std::string display_uri(std::string uri) {
    for (const char *p : {"https://", "http://", "www."})
        if (uri.rfind(p, 0) == 0) uri.erase(0, std::strlen(p));
    return uri;
}

void sign_in(Ui &ui, const SignIn &s, double t) {
    const int W = ui.width(), H = ui.height();
    const SafeInsets safe = ui.safe_insets();
    const LayoutMode mode = ui.layout_mode();
    const bool is_portrait = (mode == LayoutMode::PhonePortrait || mode == LayoutMode::TabletPortrait);
    const bool is_phone_land = (mode == LayoutMode::PhoneLandscape);
    const int usable_w = std::max(320, W - safe.left - safe.right);
    const int usable_h = std::max(320, H - safe.top - safe.bottom);
    stage_bg(ui);
    ui.radial_wash(0, 0, W, H, 0.50f, 0.16f, 0.45f, 0.58f, Color{0, 135, 70, 96});

    const std::string base_uri = s.uri.empty() ? "https://www.microsoft.com/link" : s.uri;
    const std::string url = display_uri(base_uri);
    const bool show_browser_btn = s.can_open_browser && !s.code.empty();
    const int focus = application::normalize_signin_focus(s.focus, show_browser_btn, s.can_cancel);
    const char *page_title =
        s.portable_form_factor ? T("Sign in to Xbox") : T("Sign in on another device");

    auto draw_waiting_status = [&](int lx, int sy, int lw) {
        if (!s.error.empty()) {
            ui.icon(Icon::Warning, lx + 16, sy + 20, 24, kDangerText);
            draw_wrapped(ui, s.error, lx + 44, sy + 4, kTypeBody, lw - 44, 4, kDangerText, Weight::Regular,
                         Align::Left, 3);
        } else if (!s.code.empty()) {
            ui.spinner(lx + 16, sy + 20, 14, t, kAccentHighlight);
            const char *msg = s.browser_opened
                                  ? (s.code_copied ? T("Code copied, finish sign-in in browser")
                                                   : T("Opened in browser"))
                                  : T("Waiting for approval");
            const int secs = std::max(0, static_cast<int>(s.seconds_left));
            char time_buf[32];
            snprintf(time_buf, sizeof time_buf, "%d:%02d", secs / 60, secs % 60);
            const int tw = ui.measure_raw(time_buf, kTypeCaption, Weight::Bold) + 26;
            const int chip_x = lx + lw - tw;
            const int msg_w = std::max(100, chip_x - (lx + 42) - 10);
            fit_text(ui, msg, lx + 42, sy + 6, kTypeBody, 14, msg_w, kText, Weight::Regular);
            ui.rounded(chip_x, sy + 2, tw, 36, kRadiusPill, kSurfaceRaised);
            ui.text_raw(time_buf, chip_x + tw / 2, vcenter(ui, sy + 2, 36, kTypeCaption, Weight::Bold),
                        kTypeCaption, kText, Weight::Bold, Align::Center);
        } else {
            ui.spinner(lx + 16, sy + 20, 14, t, kAccentHighlight);
            fit_text(ui, T("Preparing your sign-in code\xE2\x80\xA6"), lx + 42, sy + 6, kTypeBody, 16,
                     lw - 42, muted_color(ui), Weight::Regular);
        }
    };

    auto draw_pill = [&](int hit_id, Icon ic, const char *label, int bx, int by, int bw, int bh,
                         bool is_focused) {
        const bool hov = ui.hover(hit_id, bx, by, bw, bh);
        const bool focused = ds::show_focus_ring(ui, is_focused);
        ui.rounded(bx, by, bw, bh, kRadiusPill, (focused || hov) ? kGlassButtonHover : kGlassButton);
        ui.rounded_outline(bx, by, bw, bh, kRadiusPill, 1, kHairline);
        const int tw = ui.measure_raw(label, kTypeMeta, Weight::Regular);
        const int max_tw = std::max(40, bw - 68);
        const int shown_tw = std::min(tw, max_tw);
        const int lockup_w = 22 + 8 + shown_tw;
        const int lx0 = bx + (bw - lockup_w) / 2;
        ui.icon(ic, lx0 + 11, by + bh / 2, 22, (focused || hov) ? kText : kTextSoft);
        fit_text_raw(ui, label, lx0 + 30, vcenter(ui, by, bh, kTypeMeta, Weight::Regular), kTypeMeta,
                     15, max_tw, (focused || hov) ? kText : kTextSoft, Weight::Regular);
        if (focused) {
            ds::focus_ring(ui, bx, by, bw, bh, kRadiusPill, 1.0f, kFocusRing);
        }
    };

    auto draw_bottom_pills = [&](int by, int max_w, int bh) {
        const char *diag_label = T("Diagnostics");
        const int diag_tw = ui.measure_raw(diag_label, kTypeMeta, Weight::Regular);
        const bool diag_focus = (focus == application::signin_focus::kDiagnostics);
        if (!s.can_cancel) {
            const int dw = std::clamp(diag_tw + 76, 180, max_w);
            const int dx = safe.left + (usable_w - dw) / 2;
            draw_pill(hit::kSignInDiagnostics, Icon::Info, diag_label, dx, by, dw, bh, diag_focus);
            return;
        }
        const char *back_hint =
            (s.portable_form_factor && !s.hint_pad) ? T("Cancel") : T("Press Back to return");
        const int back_tw = ui.measure_raw(back_hint, kTypeMeta, Weight::Regular);
        const int gap = 16;
        int cw = std::clamp(back_tw + 76, 180, std::max(180, max_w - 180 - gap));
        int dw = std::clamp(diag_tw + 76, 168, std::max(168, max_w - cw - gap));
        if (cw + gap + dw > max_w) {
            const int avail = std::max(240, max_w - gap);
            cw = avail * 3 / 5;
            dw = avail - cw;
        }
        const int total_w = cw + gap + dw;
        const int x0 = safe.left + (usable_w - total_w) / 2;
        draw_pill(hit::kSignInCancel, Icon::ChevronLeft, back_hint, x0, by, cw, bh,
                  focus == application::signin_focus::kCancel);
        draw_pill(hit::kSignInDiagnostics, Icon::Info, diag_label, x0 + cw + gap, by, dw, bh,
                  diag_focus);
    };

    if (is_portrait) {
        // Centered single-column portrait stack (PhonePortrait & TabletPortrait).
        const bool phone = (mode == LayoutMode::PhonePortrait);
        const int mark_sz = phone ? 88 : 116;
        const int top_pad = phone ? 28 : 56;
        const int mark_y = safe.top + top_pad;
        brand_mark(ui, W / 2 - mark_sz / 2, mark_y, mark_sz);

        const int title_y = mark_y + mark_sz + (phone ? 18 : 24);
        const int title_fs = phone ? 38 : kTypePageTitle;
        fit_text(ui, page_title, W / 2, title_y, title_fs, 28, usable_w - 64, kText, Weight::Bold,
                 Align::Center);

        const int pad = phone ? 32 : 48;
        const int pw = std::min(phone ? 640 : 720, usable_w - (phone ? 48 : 96));
        const int inner_w = pw - 2 * pad;
        const int code_h = phone ? 92 : 104;
        const int btn_h = phone ? 84 : 76;
        const int qr_sz = phone ? 200 : 232;
        const int cancel_h = phone ? 76 : 58;
        const int cancel_reserve = cancel_h + 24;

        const int ph_raw = 36 + 38 + 38 + 20 + code_h + (show_browser_btn ? (20 + btn_h) : 0) +
                           24 + 44 + 28 + qr_sz + 36 + 28;
        const int max_ph = std::max(400, usable_h - (title_y - safe.top) - 68 - cancel_reserve - 24);
        const int ph = std::min(ph_raw, max_ph);
        const int px = safe.left + (usable_w - pw) / 2;
        const int py = title_y + ui.line_height(title_fs, Weight::Bold) + (phone ? 24 : 36);
        ds::sheet_panel(ui, px, py, pw, ph, kRadiusDialog, kOverlay, 160, kHairline);

        const int lx = px + pad;
        int cy = py + 32;
        fit_text_raw(ui, std::string(T("1. Go to ")) + url, lx, cy, kTypeBody, 18, inner_w, kTextSoft,
                     Weight::Regular);
        cy += 38;
        fit_text(ui, T("2. Enter this code on your phone or PC:"), lx, cy, kTypeBody, 18, inner_w,
                 muted_color(ui), Weight::Regular);
        cy += 44;

        ui.rounded(lx, cy, inner_w, code_h, kRadiusCard, kSurfaceRaised);
        ui.rounded_outline(lx, cy, inner_w, code_h, kRadiusCard, 2, kAccentCta);
        if (s.code.empty()) {
            ui.spinner(lx + 48, cy + code_h / 2, 18, t, kAccentHighlight);
            fit_text(ui, T("Requesting code\xE2\x80\xA6"), lx + 84,
                     vcenter(ui, cy, code_h, kTypeBody, Weight::Regular), kTypeBody, 16, inner_w - 104,
                     kTextSoft, Weight::Regular);
        } else {
            fit_text_raw(ui, s.code, lx + inner_w / 2, vcenter(ui, cy, code_h, 46, Weight::Bold), 46,
                         28, inner_w - 32, kAccentHighlight, Weight::Bold, Align::Center);
        }
        cy += code_h + 18;

        if (show_browser_btn) {
            const bool hov = ui.hover(hit::kSignInOpenBrowser, lx, cy, inner_w, btn_h);
            const bool focused = ds::show_focus_ring(ui, focus == application::signin_focus::kOpenBrowser);
            ui.rounded(lx, cy, inner_w, btn_h, kRadiusCard,
                       (focused || hov) ? kAccentCtaHover : kAccentCta);
            ui.icon(Icon::Globe, lx + 40, cy + btn_h / 2, 28, kText);
            fit_text(ui, T("Sign in in browser"), lx + inner_w / 2 + 12,
                     vcenter(ui, cy, btn_h, kTypeTitle, Weight::Bold), kTypeTitle, 18, inner_w - 92, kText,
                     Weight::Bold, Align::Center);
            if (focused) ds::focus_ring(ui, lx, cy, inner_w, btn_h, kRadiusCard, 1.0f, kFocusRing);
            cy += btn_h + 20;
        }

        draw_waiting_status(lx, cy, inner_w);
        cy += 58;

        const int qr_fit = std::min(qr_sz, std::max(120, (py + ph - 52) - cy));
        const int qr_x = px + (pw - qr_fit) / 2;
        if (qr_fit >= 120) {
            if (!s.code.empty()) {
                if (!ui.qr(signin_qr_url(base_uri, s.code), qr_x, cy, qr_fit)) {
                    ui.rounded(qr_x, cy, qr_fit, qr_fit, kRadiusCard, kStage);
                    ui.text(T("QR unavailable"), qr_x + qr_fit / 2, cy + qr_fit / 2 - 12, kTypeBody,
                            muted_color(ui), Weight::Regular, Align::Center);
                }
            } else {
                ui.rounded(qr_x, cy, qr_fit, qr_fit, kRadiusCard, kSurfaceRaised);
                ui.spinner(qr_x + qr_fit / 2, cy + qr_fit / 2, 28, t, kAccentHighlight);
            }
            fit_text(ui, T("Or scan QR code"), px + pw / 2, cy + qr_fit + 12, kTypeCaption, 14,
                     inner_w, muted_color(ui), Weight::Regular, Align::Center);
        }

        draw_bottom_pills(py + ph + 24, pw, cancel_h);
        return;
    }

    if (is_phone_land) {
        // Compact landscape layout fitting cleanly inside H = 720 + safe insets.
        const int hdr_y = safe.top + 22;
        brand_mark(ui, W / 2 - 220, hdr_y, 56);
        fit_text(ui, page_title, W / 2 - 148, vcenter(ui, hdr_y, 56, 38, Weight::Bold), 38, 26,
                 usable_w - 220, kText, Weight::Bold, Align::Left);

        const int cancel_reserve = 78;
        const int py = hdr_y + 72;
        const int ph = std::min(show_browser_btn ? 430 : 390,
                                std::max(300, H - safe.bottom - cancel_reserve - py));
        const int pw = std::min(960, usable_w - 64);
        const int px = safe.left + (usable_w - pw) / 2;
        ds::sheet_panel(ui, px, py, pw, ph, kRadiusDialog, kOverlay, 160, kHairline);

        const int pad = 36;
        const int qr_sz = std::min(220, ph - 108);
        const int qr_x = px + pw - pad - qr_sz;
        const int qr_y = py + (ph - qr_sz - 34) / 2;
        const int lx = px + pad;
        const int left_w = std::max(240, qr_x - lx - 40);

        fit_text_raw(ui, std::string(T("1. Go to ")) + url, lx, py + 30, kTypeBody, 16, left_w, kTextSoft,
                     Weight::Regular);
        fit_text(ui, T("2. Enter this code on your phone or PC:"), lx, py + 68, kTypeBody, 16, left_w,
                 muted_color(ui), Weight::Regular);

        const int code_y = py + 114;
        const int code_w = std::min(460, left_w);
        const int code_h = show_browser_btn ? 88 : 96;
        ui.rounded(lx, code_y, code_w, code_h, kRadiusCard, kSurfaceRaised);
        ui.rounded_outline(lx, code_y, code_w, code_h, kRadiusCard, 2, kAccentCta);
        if (s.code.empty()) {
            ui.spinner(lx + 44, code_y + code_h / 2, 18, t, kAccentHighlight);
            fit_text(ui, T("Requesting code\xE2\x80\xA6"), lx + 80,
                     vcenter(ui, code_y, code_h, kTypeBody, Weight::Regular), kTypeBody, 16, code_w - 96,
                     kTextSoft, Weight::Regular);
        } else {
            fit_text_raw(ui, s.code, lx + code_w / 2, vcenter(ui, code_y, code_h, 44, Weight::Bold), 44,
                         26, code_w - 28, kAccentHighlight, Weight::Bold, Align::Center);
        }

        int sy = code_y + code_h + 24;
        if (show_browser_btn) {
            const int btn_y = code_y + code_h + 18, btn_h = 72;
            const bool hov = ui.hover(hit::kSignInOpenBrowser, lx, btn_y, code_w, btn_h);
            const bool focused = ds::show_focus_ring(ui, focus == application::signin_focus::kOpenBrowser);
            ui.rounded(lx, btn_y, code_w, btn_h, kRadiusCard,
                       (focused || hov) ? kAccentCtaHover : kAccentCta);
            ui.icon(Icon::Globe, lx + 36, btn_y + btn_h / 2, 24, kText);
            fit_text(ui, T("Sign in in browser"), lx + code_w / 2 + 12,
                     vcenter(ui, btn_y, btn_h, kTypeTitle, Weight::Bold), kTypeTitle, 16, code_w - 88, kText,
                     Weight::Bold, Align::Center);
            if (focused) ds::focus_ring(ui, lx, btn_y, code_w, btn_h, kRadiusCard, 1.0f, kFocusRing);
            sy = btn_y + btn_h + 20;
        }
        draw_waiting_status(lx, std::min(sy, py + ph - 52), left_w);

        if (!s.code.empty()) {
            if (!ui.qr(signin_qr_url(base_uri, s.code), qr_x, qr_y, qr_sz)) {
                ui.rounded(qr_x, qr_y, qr_sz, qr_sz, kRadiusCard, kStage);
                ui.text(T("QR unavailable"), qr_x + qr_sz / 2, qr_y + qr_sz / 2 - 12, kTypeBody,
                        muted_color(ui), Weight::Regular, Align::Center);
            }
        } else {
            ui.rounded(qr_x, qr_y, qr_sz, qr_sz, kRadiusCard, kSurfaceRaised);
            ui.spinner(qr_x + qr_sz / 2, qr_y + qr_sz / 2, 28, t, kAccentHighlight);
        }
        fit_text(ui, T("Or scan QR code"), qr_x + qr_sz / 2, qr_y + qr_sz + 12, kTypeCaption, 14,
                 qr_sz + 32, muted_color(ui), Weight::Regular, Align::Center);

        draw_bottom_pills(py + ph + 16, pw, 56);
        return;
    }

    // Centered monochrome white Arched Cloud X mark (TV & TabletLandscape).
    // Compact vertical cadence when usable_h < 960 (e.g. 115%/130% UI scales) so the bottom
    // Diagnostics/Cancel pills stay inside H - safe.bottom - 16.
    const bool compact = (usable_h < 960);
    const int pill_h = 48;
    const int pill_gap = compact ? 20 : 32;
    const int mark_sz = compact ? 84 : 136;
    const int mark_y = safe.top + (compact ? 28 : 96);
    brand_mark(ui, W / 2 - mark_sz / 2, mark_y, mark_sz);

    const int title_fs = compact ? 40 : kTypePageTitle;
    const int title_y = compact ? (mark_y + mark_sz + 14) : (240 + safe.top);
    fit_text(ui, page_title, W / 2, title_y, title_fs, 30, usable_w - 80, kText, Weight::Bold,
             Align::Center);

    // Centered elevated sheet; grows slightly when one-tap browser sign-in button is shown.
    const int pw = std::min(960, usable_w - 96);
    const int px = safe.left + (usable_w - pw) / 2;
    const int py = compact ? (title_y + ui.line_height(title_fs, Weight::Bold) + 22) : (336 + safe.top);
    const int max_ph = std::max(360, (H - safe.bottom - 16 - pill_h - pill_gap) - py);
    const int raw_ph = show_browser_btn ? (compact ? 452 : 500) : (compact ? 416 : 464);
    const int ph = std::min(raw_ph, max_ph);
    ds::sheet_panel(ui, px, py, pw, ph, kRadiusDialog, kOverlay, 160, kHairline);

    const int lx = px + 60;
    const int qr_size = std::min(compact ? 228 : 256,
                                 std::min(std::max(160, ph - 120), std::max(180, pw / 3 - 20)));
    const int left_w = std::max(240, pw - 120 - qr_size - 84);
    const int line1_y = py + (compact ? 34 : (show_browser_btn ? 52 : 58));
    const int line2_y = py + (compact ? 74 : (show_browser_btn ? 98 : 110));

    fit_text_raw(ui, std::string(T("1. Go to ")) + url, lx, line1_y, kTypeTitle, 18, left_w, kTextSoft,
                 Weight::Regular);
    fit_text(ui, T("2. Enter this code on your phone or PC:"), lx, line2_y, kTypeTitle, 18, left_w,
             muted_color(ui), Weight::Regular);

    // High-contrast device pairing code box r=16.
    const int code_x = lx;
    const int code_y = py + (compact ? 118 : (show_browser_btn ? 150 : 170));
    const int code_w = std::min(440, left_w);
    const int code_h = compact ? 92 : (show_browser_btn ? 104 : 108);
    ui.rounded(code_x, code_y, code_w, code_h, kRadiusCard, kSurfaceRaised);
    ui.rounded_outline(code_x, code_y, code_w, code_h, kRadiusCard, 2, kAccentCta);
    if (s.code.empty()) {
        ui.spinner(code_x + 48, code_y + code_h / 2, 18, t, kAccentHighlight);
        fit_text(ui, T("Requesting code\xE2\x80\xA6"), code_x + 84,
                 vcenter(ui, code_y, code_h, kTypeBody, Weight::Regular), kTypeBody, 16, code_w - 104,
                 kTextSoft, Weight::Regular);
    } else {
        fit_text_raw(ui, s.code, code_x + code_w / 2, vcenter(ui, code_y, code_h, 48, Weight::Bold), 48,
                     28, code_w - 32, kAccentHighlight, Weight::Bold, Align::Center);
    }

    int sy = py + (compact ? (code_y - py + code_h + 30) : (show_browser_btn ? 372 : 312));
    if (show_browser_btn) {
        const int btn_x = lx;
        const int btn_y = compact ? (code_y + code_h + 18) : (py + 278);
        const int btn_w = code_w;
        const int btn_h = compact ? 60 : 66;
        const bool hov = ui.hover(hit::kSignInOpenBrowser, btn_x, btn_y, btn_w, btn_h);
        const bool focused = ds::show_focus_ring(ui, focus == application::signin_focus::kOpenBrowser);
        ui.rounded(btn_x, btn_y, btn_w, btn_h, kRadiusCard,
                   (focused || hov) ? kAccentCtaHover : kAccentCta);
        ui.icon(Icon::Globe, btn_x + 36, btn_y + btn_h / 2, 24, kText);
        fit_text(ui, T("Sign in in browser"), btn_x + btn_w / 2 + 12,
                 vcenter(ui, btn_y, btn_h, kTypeTitle, Weight::Bold), kTypeTitle, 16, btn_w - 88, kText,
                 Weight::Bold, Align::Center);
        if (focused || hov) {
            ds::focus_ring(ui, btn_x, btn_y, btn_w, btn_h, kRadiusCard, 1.0f, kFocusRing);
        }
        if (compact) sy = btn_y + btn_h + 24;
    }

    // Waiting status / browser feedback / expiry timer / error below code (and button).
    draw_waiting_status(lx, std::min(sy, py + ph - 52), left_w);

    // Right column: real scannable QR code + "Or scan QR code".
    const int qr_x = px + pw - 60 - qr_size;
    const int qr_y = compact ? (py + std::max(36, (ph - qr_size - 40) / 2))
                             : (py + (show_browser_btn ? 88 : 76));
    if (!s.code.empty()) {
        if (!ui.qr(signin_qr_url(base_uri, s.code), qr_x, qr_y, qr_size)) {
            ui.rounded(qr_x, qr_y, qr_size, qr_size, kRadiusCard, kStage);
            ui.text(T("QR unavailable"), qr_x + qr_size / 2, qr_y + qr_size / 2 - 12, kTypeBody,
                    muted_color(ui), Weight::Regular, Align::Center);
        }
    } else {
        ui.rounded(qr_x, qr_y, qr_size, qr_size, kRadiusCard, kSurfaceRaised);
        ui.spinner(qr_x + qr_size / 2, qr_y + qr_size / 2, 28, t, kAccentHighlight);
    }
    fit_text(ui, T("Or scan QR code"), qr_x + qr_size / 2, qr_y + qr_size + 18, kTypeCaption, 14,
             qr_size + 40, muted_color(ui), Weight::Regular, Align::Center);

    draw_bottom_pills(py + ph + pill_gap, pw, pill_h);
}

// ---------------------------------------------------------------------------------------------
// Busy (Exact play.xbox.com provisioning-screen-container) & Error
// ---------------------------------------------------------------------------------------------
void log_panel(Ui &ui, const std::vector<std::string> &lines, int x, int y, int w, int max_lines) {
    const int n = std::min<int>(static_cast<int>(lines.size()), max_lines);
    if (n <= 0) return;
    const int lh = scaled(28);
    const int h = scaled(46) + n * lh + scaled(14);
    const int pad_x = scaled(20);
    ui.rounded(x, y, w, h, kRadiusCard, kCard);
    ui.rounded_outline(x, y, w, h, kRadiusCard, 1, kHairline);
    ui.text(T("Activity"), x + pad_x, y + scaled(12), scaled(16), muted_color(ui), Weight::Bold);
    int ly = y + scaled(44);
    for (int i = static_cast<int>(lines.size()) - n; i < static_cast<int>(lines.size()); i++) {
        fit_text_raw(ui, lines[static_cast<size_t>(i)], x + pad_x, ly, scaled(16), scaled(13), w - 2 * pad_x,
                     kTextSoft, Weight::Regular, Align::Left);
        ly += lh;
    }
}

void busy(Ui &ui, const std::string &title, const std::string &detail, double t,
          const std::vector<std::string> &log_lines, const BusyContext *ctx) {
    (void)log_lines;
    const int W = ui.width(), H = ui.height(), CX = W / 2;
    const MotionTier motion_tier = ctx ? ctx->motion_tier : MotionTier::Fluid;
    const bool remote = ctx && ctx->is_remote_play;
    const bool cloud_launch = !remote && ctx && (!ctx->display_name.empty() || ctx->hero_art);
    const bool launch = cloud_launch || remote;
    stage_bg(ui);

    const char *head = title.empty() ? T("One moment") : T(title.c_str());
    const std::string translated_detail =
        detail.empty() ? std::string{} : std::string(T(detail.c_str()));

    if (!launch) {
        // Generic non-launch Busy (sign-in / profile fetch): Arched Cloud X mark + comet progress bar.
        ui.radial_wash(0, 0, W, H, 0.50f, 0.25f, 0.45f, 0.50f, Color{0, 135, 70, 72});
        brand_mark(ui, CX - 68, 300, 136);
        fit_text(ui, head, CX, 468, kTypePageTitle, 28, W - 240, kText, Weight::Bold, Align::Center);
        if (!translated_detail.empty() && translated_detail != head) {
            fit_text_raw(ui, translated_detail, CX, 532, kTypeTitle, 18, W - 320, muted_color(ui),
                         Weight::Regular, Align::Center);
        }
        const ui::IndeterminateSweepSegment seg = ui::evaluate_indeterminate_sweep(t, motion_tier);
        ui.indeterminate_comet_bar(CX - 340, 608, 680, 12, seg.start, seg.end);
        return;
    }

    // Exact play.xbox.com provisioning-screen-container:
    // 1. Unobstructed full-bleed 16:9 hero art (Cloud) or subtle green top wash + faint console silhouette.
    if (!remote && ctx->hero_art) {
        ui.image_cover(ctx->hero_art, 0, 0, W, H);
    } else if (!remote) {
        ui.radial_wash(-32, 0, W + 64, H + 36, 0.50f, 0.08f, 0.65f, 0.55f, Color{0, 135, 70, 92});
    } else {
        ui.radial_wash(-32, 0, W + 64, H + 36, 0.50f, 0.08f, 0.65f, 0.55f, Color{86, 106, 87, 118});
        ui.icon(console_type_icon(ctx->console_type), CX, 328, 136, Color{255, 255, 255, 24});
    }

    // 2. Bottom-only fade starting at y=594 (55%) to solid #060709 by y=857..1080.
    ui.vertical_fade(0, 0, W, H, kStage, 594.0f / 1080.0f, 772.0f / 1080.0f, 857.0f / 1080.0f, 0, 178, 255);

    // 3. Top-left focusable frosted glass OpenXCloud Guide button [32+safe.left, 32+safe.top, 65, 65] r=12.
    const SafeInsets safe = ui.safe_insets();
    const int bx = 32 + safe.left, by = 32 + safe.top, bs = 65;
    const bool guide_hov = ui.hover(hit::kBusyGuide, bx, by, bs, bs);
    ui.vertical_gradient_rounded(bx, by, bs, bs, kRadiusIcon, Color{72, 78, 88, 228},
                                 Color{37, 40, 44, 238});
    ui.rounded_outline(bx, by, bs, bs, kRadiusIcon, 1, kGlassBorderBright);
    brand_mark(ui, bx + (bs - 38) / 2, by + (bs - 38) / 2, 38);
    if (ctx->guide_focused || guide_hov) {
        ds::focus_ring(ui, bx, by, bs, bs, kRadiusIcon, 1.0f, kFocusRing);
    }

    // 4. Bottom-anchored loader container relative to H and safe margins.
    const int m_l = 80 + safe.left;
    const int m_r = 80 + safe.right;
    const int cw = std::max(320, W - m_l - m_r);
    const int y_primary = H - 224 - safe.bottom;
    const int y_secondary = H - 178 - safe.bottom;
    const int y_bar = H - 128 - safe.bottom;
    const int y_queue = H - 96 - safe.bottom;
    const std::string raw_queue = ctx->queue_detail;
    const std::string queue_detail = !raw_queue.empty() ? std::string(T(raw_queue.c_str())) : std::string{};
    std::string primary_status;
    std::string secondary_status;
    const bool reconnecting = title == "Reconnecting to your session..." ||
                              title.rfind("Reconnecting", 0) == 0;
    if (reconnecting) {
        primary_status = head;
        if (!translated_detail.empty() && translated_detail != primary_status) {
            secondary_status = translated_detail;
        } else if (!ctx->display_name.empty()) {
            secondary_status = ctx->display_name;
        } else {
            secondary_status = std::string(T(remote ? "Establishing direct stream..."
                                                    : "Preparing your cloud gaming session..."));
        }
    } else if (remote) {
        const std::string target =
            ctx->display_name.empty() ? std::string(T("Xbox console")) : ctx->display_name;
        const bool waking = title.find("Waking") != std::string::npos ||
                            detail.find("Waking") != std::string::npos ||
                            detail.find("Standby") != std::string::npos;
        primary_status = std::string(T(waking ? "Waking up " : "Connecting to ")) + target + "...";
        secondary_status = !translated_detail.empty()
                               ? translated_detail
                               : std::string(T(waking ? "Connecting to your console in Connected Standby..."
                                                      : "Establishing direct stream..."));
    } else {
        primary_status = ctx->display_name.empty()
                             ? (!queue_detail.empty() ? std::string(T("Waiting in cloud queue...")) : std::string(head))
                             : (std::string(T("Launching ")) + ctx->display_name + "...");
        if (!queue_detail.empty()) {
            secondary_status = T("Finding an available cloud server...");
        } else {
            secondary_status = !translated_detail.empty() && translated_detail != primary_status
                                   ? translated_detail
                                   : std::string(T("Preparing your cloud gaming session..."));
        }
    }

    int secondary_max_w = cw;
    if (!remote && ctx->remaining_playtime_seconds > 0) {
        const std::string playtime = format_remaining_ui(ctx->remaining_playtime_seconds);
        if (!playtime.empty()) {
            const int pw = ui.measure_raw(playtime, kTypeTitle, Weight::Bold);
            ui.text_raw(playtime, W - m_r, y_secondary, kTypeTitle, kText, Weight::Bold, Align::Right);
            secondary_max_w = std::max(240, cw - pw - 48);
        }
    }

    fit_text_raw(ui, primary_status, m_l, y_primary, kTypeSection, 22, cw, kText, Weight::Bold);
    fit_text_raw(ui, secondary_status, m_l, y_secondary, kTypeTitle, 18, secondary_max_w, muted_color(ui),
                 Weight::Regular);

    // 5. Full-width pure-white pill progress bar with soft leading comet glow.
    ui::LaunchProgress progress =
        ui::evaluate_launch_progress(ctx->is_remote_play, title, detail, ctx->queue_detail);
    float bar_p = (ctx->progress >= 0.0f) ? ctx->progress : progress.progress;
    bar_p = std::clamp(bar_p, 0.06f, 1.0f);
    ui.comet_progress_bar(m_l, y_bar, cw, 16, bar_p, t, motion_tier);

    // 6. Live cloud queue wait-time indicator cleanly below the monotonic progress bar.
    if (!remote && !queue_detail.empty()) {
        std::string wait_line;
        if (raw_queue.rfind("Estimated wait", 0) == 0 || raw_queue.rfind("Queue position", 0) == 0 ||
            raw_queue.rfind("Waiting in cloud queue", 0) == 0) {
            wait_line = queue_detail;
        } else {
            wait_line = std::string(T("Waiting in cloud queue")) + " (" + queue_detail + ")";
        }
        ui.icon(Icon::Clock, m_l + 12, y_queue + 12, 20, kAccentHighlight);
        fit_text_raw(ui, wait_line, m_l + 32, y_queue, kTypeMeta, 15, cw - 32, kTextSoft, Weight::Bold);
    }
}

void error(Ui &ui, const std::string &title, const std::string &message,
           const std::vector<std::string> &log_lines, const char *ok_label, const char *alt_label,
           int focus) {
    const int W = ui.width(), H = ui.height(), CX = W / 2;
    const SafeInsets safe = ui.safe_insets();
    stage_bg(ui);
    const bool logs = !log_lines.empty();

    const int sw = std::min(logs ? 1160 : 780, std::max(320, W - safe.left - safe.right - 64));
    const int sh = std::min(logs ? 780 : 480, std::max(320, H - safe.top - safe.bottom - 64));
    const int sx = safe.left + (W - safe.left - safe.right - sw) / 2;
    const int sy = safe.top + (H - safe.top - safe.bottom - sh) / 2;
    ds::sheet_panel(ui, sx, sy, sw, sh, kRadiusDialog, kOverlay, 200, kGlassBorderBright);

    const int pad = 48;
    ui.icon(Icon::Warning, sx + pad + 20, sy + 64, 38, kDanger);
    fit_text(ui, title.empty() ? T("Something went wrong") : T(title.c_str()), sx + pad + 56, sy + 44,
             kTypeSection, 24, sw - 2 * pad - 60, kText, Weight::Bold);

    const char *ok = ok_label && *ok_label ? ok_label : "Try again";
    const char *alt = alt_label && *alt_label ? alt_label : nullptr;
    const int norm_focus = application::normalize_error_focus(focus, alt != nullptr);
    const int bh1 = 63;
    const int bh2 = alt ? 56 : 54;
    const int gap = 14;
    const int by2 = sy + sh - pad - bh2;
    const int by1 = by2 - gap - bh1;
    const int bw = sw - 2 * pad;

    const int after = draw_wrapped(ui, T(message.c_str()), sx + pad, sy + 116, kTypeTitle, bw, 6,
                                   muted_color(ui), Weight::Regular, Align::Left, logs ? 3 : 4);
    if (logs) {
        const int log_y = after + 24;
        const int avail_h = (by1 - 16) - log_y;
        const int max_lines = std::clamp((avail_h - scaled(60)) / scaled(28), 2, 7);
        log_panel(ui, log_lines, sx + pad, log_y, bw, max_lines);
    }

    const bool f_ok = ds::show_focus_ring(ui, norm_focus == 0);
    const bool hov_ok = ui.hover(hit::kErrorOk, sx + pad, by1, bw, bh1);
    ui.rounded(sx + pad, by1, bw, bh1, kRadiusIcon, (f_ok || hov_ok) ? kAccentCtaHover : kAccentCta);
    fit_text(ui, T(ok), CX, vcenter(ui, by1, bh1, kTypeTitle, Weight::Bold), kTypeTitle, 18, bw - 32, kText,
             Weight::Bold, Align::Center);
    if (f_ok) ds::focus_ring(ui, sx + pad, by1, bw, bh1, kRadiusIcon, 1.0f, kFocusRing);

    const char *diag_label = T("Diagnostics");
    auto draw_diag_btn = [&](int bx, int by, int w, int h, bool focused_btn) {
        const bool hov = ui.hover(hit::kErrorDiagnostics, bx, by, w, h);
        ui.rounded(bx, by, w, h, kRadiusIcon, (focused_btn || hov) ? kGlassButtonHover : kGlassButton);
        ui.rounded_outline(bx, by, w, h, kRadiusIcon, 1, Color{107, 117, 132, 64});
        const int tw = ui.measure_raw(diag_label, kTypeBody, Weight::Bold);
        const int max_tw = std::max(40, w - 64);
        const int shown_tw = std::min(tw, max_tw);
        const int lockup_w = 22 + 10 + shown_tw;
        const int lx0 = bx + (w - lockup_w) / 2;
        ui.icon(Icon::Info, lx0 + 11, by + h / 2, 22, (focused_btn || hov) ? kText : kTextSoft);
        fit_text_raw(ui, diag_label, lx0 + 32, vcenter(ui, by, h, kTypeBody, Weight::Bold), kTypeBody, 15,
                     max_tw, (focused_btn || hov) ? kText : kTextSoft, Weight::Bold);
        if (focused_btn) ds::focus_ring(ui, bx, by, w, h, kRadiusIcon, 1.0f, kFocusRing);
    };

    if (!alt) {
        draw_diag_btn(sx + pad, by2, bw, bh2, ds::show_focus_ring(ui, norm_focus == 1));
        return;
    }

    const int hgap = 16;
    const int half_w = (bw - hgap) / 2;
    const int right_w = bw - hgap - half_w;
    const bool f_alt = ds::show_focus_ring(ui, norm_focus == 1);
    const bool hov_alt = ui.hover(hit::kErrorAlt, sx + pad, by2, half_w, bh2);
    ui.rounded(sx + pad, by2, half_w, bh2, kRadiusIcon, (f_alt || hov_alt) ? kGlassButtonHover : kGlassButton);
    ui.rounded_outline(sx + pad, by2, half_w, bh2, kRadiusIcon, 1, Color{107, 117, 132, 64});
    fit_text(ui, T(alt), sx + pad + half_w / 2, vcenter(ui, by2, bh2, kTypeBody, Weight::Bold), kTypeBody,
             15, half_w - 28, (f_alt || hov_alt) ? kText : kTextSoft, Weight::Bold, Align::Center);
    if (f_alt) ds::focus_ring(ui, sx + pad, by2, half_w, bh2, kRadiusIcon, 1.0f, kFocusRing);

    draw_diag_btn(sx + pad + half_w + hgap, by2, right_w, bh2, ds::show_focus_ring(ui, norm_focus == 2));
}

}  // namespace xs::screens
