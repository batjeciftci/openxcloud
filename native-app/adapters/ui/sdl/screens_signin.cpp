// screens_signin
#include "adapters/ui/sdl/screens_internal.hpp"
#include "adapters/ui/sdl/design_system.hpp"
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
// Sign in
// ---------------------------------------------------------------------------------------------
std::string display_uri(std::string uri) {
    for (const char *p : {"https://", "http://", "www."})
        if (uri.rfind(p, 0) == 0) uri.erase(0, std::strlen(p));
    return uri;
}

void sign_in(Ui &ui, const SignIn &s, double t) {
    const int W = ui.width(), H = ui.height(), M = kMargin;
    stage_bg(ui);
    ui.glow(W - scaled(360), scaled(260), scaled(520), scaled(420), Color{255, 255, 255, 10});
    brand_mark(ui, M, scaled(26), scaled(34));

    const int qw = scaled_even(520), qh = scaled_even(560);
    const int qx = W - M - qw, qy = scaled(164);
    const int left_max = qx - M - scaled(72);

    fit_text(ui, T("Link your TV."), M, scaled(180), kTypeHero, scaled(40), left_max, kText, Weight::Bold,
             Align::Left);
    fit_text(ui, T("Sign in with your Microsoft account to start streaming."), M, scaled(276), scaled(23),
             scaled(17), left_max, muted_color(ui), Weight::Regular, Align::Left);

    const std::string base_uri = s.uri.empty() ? "https://www.microsoft.com/link" : s.uri;
    const std::string url = display_uri(base_uri);
    const int step = scaled(36), step_r = step / 2;
    const int step1_y = scaled(342), step2_y = scaled(464);
    const int step_fs = scaled(19), step_text_fs = scaled(20);
    const int step_text_x = M + scaled(50);
    ui.rounded(M, step1_y, step, step, step_r, kAccent);
    ui.text("1", M + step_r, vcenter(ui, step1_y, step, step_fs, Weight::Bold), step_fs, kAccentInk, Weight::Bold,
            Align::Center);
    ui.text(T("On your phone or computer"), step_text_x, vcenter(ui, step1_y, step, step_text_fs, Weight::Regular),
            step_text_fs, kTextSoft, Weight::Regular);
    fit_text(ui, url, step_text_x, scaled(390), scaled(42), scaled(28), left_max - scaled(50), kText, Weight::Bold,
             Align::Left);

    ui.rounded(M, step2_y, step, step, step_r, kAccent);
    ui.text("2", M + step_r, vcenter(ui, step2_y, step, step_fs, Weight::Bold), step_fs, kAccentInk, Weight::Bold,
            Align::Center);
    ui.text(T("Enter this code"), step_text_x, vcenter(ui, step2_y, step, step_text_fs, Weight::Regular),
            step_text_fs, kTextSoft, Weight::Regular);
    const int code_y = scaled(516), code_h = scaled(100);
    const int cx0 = step_text_x;
    if (s.code.empty()) {
        const int bw = std::min(scaled(540), left_max - scaled(50));
        ui.rounded(cx0, code_y, bw, code_h, kRadiusMd, kSurfaceRaised);
        ui.spinner(cx0 + scaled(46), code_y + code_h / 2, scaled(20), t, kAccent);
        ui.text(T("Requesting code\xE2\x80\xA6"), cx0 + scaled(88), vcenter(ui, code_y, code_h, scaled(22), Weight::Regular),
                scaled(22), kTextSoft, Weight::Regular);
    } else {
        const int n = static_cast<int>(s.code.size());
        const int gap = scaled(10);
        const int avail = left_max - scaled(50);
        int cell = scaled(78);
        if (n > 0) cell = std::min(cell, (avail - (n - 1) * gap) / n);
        cell = std::max(cell, scaled(42));
        const int font = std::clamp(cell * 66 / 100, scaled(26), scaled(46));
        int cx = cx0;
        for (int i = 0; i < n; i++) {
            ui.rounded(cx, code_y, cell, code_h, kRadiusMd, kSurfaceRaised);
            const std::string ch(1, s.code[static_cast<size_t>(i)]);
            ui.text(ch, cx + cell / 2, vcenter(ui, code_y, code_h, font, Weight::Bold), font, kText, Weight::Bold,
                    Align::Center);
            cx += cell + gap;
        }
    }

    const int status_y = scaled(660);
    const int status_fs = scaled(22);
    if (!s.error.empty()) {
        ui.icon(Icon::Warning, M + scaled(16), status_y + scaled(28), scaled(26), kDangerText);
        draw_wrapped(ui, s.error, M + scaled(48), status_y + scaled(8), scaled(21),
                     std::min(left_max - scaled(48), scaled(940)), scaled(5), kDangerText, Weight::Regular,
                     Align::Left, 2);
    } else if (!s.code.empty()) {
        ui.spinner(M + scaled(16), status_y + scaled(28), scaled(15), t, kAccent);
        const char *msg = T("Waiting for approval");
        ui.text(msg, M + scaled(44), status_y + scaled(12), status_fs, kText, Weight::Regular);
        const int mw = ui.measure(msg, status_fs, Weight::Regular);
        const int secs = std::max(0, static_cast<int>(s.seconds_left));
        char time[32];
        snprintf(time, sizeof time, "%d:%02d", secs / 60, secs % 60);
        const int time_fs = scaled(21);
        const int tw = ui.measure(time, time_fs, Weight::Bold);
        const int chip_h = scaled(38), chip_y = status_y + scaled(6);
        const int chip_x = M + scaled(44) + mw + scaled(16);
        ui.rounded(chip_x, chip_y, tw + scaled(28), chip_h, kRadiusPill, kSurfaceRaised);
        ui.text(time, chip_x + scaled(14), vcenter(ui, chip_y, chip_h, time_fs, Weight::Bold), time_fs, kText,
                Weight::Bold);
    } else {
        ui.spinner(M + scaled(16), status_y + scaled(28), scaled(15), t, kAccent);
        ui.text(T("Preparing your sign-in code\xE2\x80\xA6"), M + scaled(44), status_y + scaled(12), status_fs,
                muted_color(ui), Weight::Regular);
    }

    // QR card.
    ds::sheet_panel(ui, qx, qy, qw, qh, kRadiusSheet, kSurface, 120);
    ui.text(T("Scan with your phone"), qx + qw / 2, qy + scaled(28), scaled(21), kTextSoft, Weight::Bold,
            Align::Center);
    const int qr_size = scaled(392);
    const int qr_x = qx + (qw - qr_size) / 2, qr_y = qy + scaled(84);
    if (!s.code.empty()) {
        if (!ui.qr(signin_qr_url(base_uri, s.code), qr_x, qr_y, qr_size)) {
            ui.rounded(qr_x, qr_y, qr_size, qr_size, kRadiusTile, kBase);
            ui.text(T("QR unavailable"), qx + qw / 2, qr_y + qr_size / 2 - scaled(12), scaled(22), muted_color(ui),
                    Weight::Regular, Align::Center);
        }
    } else {
        ui.rounded(qr_x, qr_y, qr_size, qr_size, kRadiusTile, kBase);
        ui.spinner(qr_x + qr_size / 2, qr_y + qr_size / 2, scaled(32), t, kAccent);
    }

    const Hint hints[] = {{"BACK", "Exit"}};
    footer_hints(ui, hints, 1);
    (void)H;
}

// ---------------------------------------------------------------------------------------------
// Busy / Error
// ---------------------------------------------------------------------------------------------
void log_panel(Ui &ui, const std::vector<std::string> &lines, int x, int y, int w, int max_lines) {
    const int n = std::min<int>(static_cast<int>(lines.size()), max_lines);
    if (n <= 0) return;
    const int lh = scaled(29);
    const int h = scaled(46) + n * lh + scaled(14);
    const int pad_x = scaled(20);
    ui.rounded(x, y, w, h, kRadiusTile, kSurface);
    ui.text(T("Activity"), x + pad_x, y + scaled(12), scaled(16), muted_color(ui), Weight::Bold);
    int ly = y + scaled(46);
    for (int i = static_cast<int>(lines.size()) - n; i < static_cast<int>(lines.size()); i++) {
        fit_text(ui, lines[static_cast<size_t>(i)], x + pad_x, ly, scaled(17), scaled(13), w - 2 * pad_x,
                 kTextSoft, Weight::Regular, Align::Left);
        ly += lh;
    }
}

namespace {
float cloud_fill_progress(double t) {
    // Sweep across the logo's visible vertical span (y=50..202 in 256px) so no time is spent
    // inside transparent padding.
    constexpr float kMarkBottom = 54.0f / 256.0f;
    constexpr float kMarkSpan = 152.0f / 256.0f;
    constexpr double kPeriod = 2.2;
    const double p = std::fmod(std::max(0.0, t), kPeriod) / kPeriod;
    auto ease_cubic = [](double u) {
        return u < 0.5 ? 4.0 * u * u * u : 1.0 - std::pow(-2.0 * u + 2.0, 3.0) / 2.0;
    };
    double phase = 0.0;
    if (p < 0.62) phase = ease_cubic(p / 0.62);
    else if (p < 0.80) phase = 1.0;
    else phase = 1.0 - ease_cubic((p - 0.80) / 0.20);
    return kMarkBottom + kMarkSpan * static_cast<float>(phase);
}
}  // namespace

void busy(Ui &ui, const std::string &title, const std::string &detail, double t,
          const std::vector<std::string> &log_lines, const BusyContext *ctx) {
    const int W = ui.width(), H = ui.height(), CX = W / 2, M = kMargin;
    stage_bg(ui);
    if (ctx && ctx->hero_art) {
        ui.image_cover(ctx->hero_art, 0, 0, W, H);
        ui.fill(0, 0, W, H, alpha(kStage, 186));
        ui.gradient(0, 0, W, H * 42 / 100, alpha(kStage, 210), alpha(kStage, 0), false);
        ui.gradient(0, H * 48 / 100, W, H - H * 48 / 100, alpha(kStage, 0), alpha(kStage, 244), false);
    }
    brand_mark(ui, M, scaled(26), scaled(34));
    const bool logs = !log_lines.empty();
    const char *head = title.empty() ? T("One moment") : T(title.c_str());
    constexpr Color kCloudBase{244, 247, 251};
    const std::string display_name = ctx ? ctx->display_name : std::string{};
    const std::string sub_detail =
        (ctx && !ctx->queue_detail.empty()) ? ctx->queue_detail : (detail.empty() ? std::string{} : std::string(T(detail.c_str())));

    if (logs) {
        const int cy = scaled(172);
        SDL_Texture *fill_logo = g_logo_mask ? g_logo_mask : g_logo;
        if (fill_logo) {
            const int mark = scaled(108);
            ui.image_vertical_fill(fill_logo, CX - mark / 2, cy - mark / 2, mark, mark,
                                   cloud_fill_progress(t), kCloudBase, kAccent);
        } else {
            ui.spinner(CX, cy, scaled(38), t, kAccent);
        }
        int ty = cy + scaled(68);
        if (!display_name.empty()) {
            fit_text_raw(ui, display_name, CX, ty, kTypeSmall, scaled(14), W - 2 * M - scaled(180),
                         kAccent, Weight::Bold, Align::Center);
            ty += scaled(30);
        }
        fit_text(ui, head, CX, ty, scaled(40), scaled(26), W - 2 * M - scaled(140), kText,
                 Weight::Bold, Align::Center);
        if (!sub_detail.empty())
            fit_text_raw(ui, sub_detail, CX, ty + scaled(54), scaled(22), scaled(15),
                         W - 2 * M - scaled(180), muted_color(ui), Weight::Regular, Align::Center);
        const int lw = std::min(scaled_even(1260), W - 2 * M);
        log_panel(ui, log_lines, (CX - lw / 2), scaled(440), lw, 8);
    } else {
        const int cy = scaled(348);
        SDL_Texture *fill_logo = g_logo_mask ? g_logo_mask : g_logo;
        if (fill_logo) {
            const int mark = scaled(144);
            ui.image_vertical_fill(fill_logo, CX - mark / 2, cy - mark / 2, mark, mark,
                                   cloud_fill_progress(t), kCloudBase, kAccent);
        } else {
            ui.spinner(CX, cy, scaled(42), t, kAccent);
        }
        int ty = cy + scaled(88);
        if (!display_name.empty()) {
            fit_text_raw(ui, display_name, CX, ty, kTypeBody, scaled(16), W - 2 * M - scaled(180),
                         kAccent, Weight::Bold, Align::Center);
            ty += scaled(36);
        }
        fit_text(ui, head, CX, ty, scaled(44), scaled(28), W - 2 * M - scaled(140), kText,
                 Weight::Bold, Align::Center);
        if (!sub_detail.empty())
            fit_text_raw(ui, sub_detail, CX, ty + scaled(64), scaled(24), scaled(16),
                         W - 2 * M - scaled(180), kTextSoft, Weight::Regular, Align::Center);
    }
    const Hint hints[] = {{"BACK", "Cancel"}};
    footer_hints(ui, hints, 1);
}

void error(Ui &ui, const std::string &title, const std::string &message,
           const std::vector<std::string> &log_lines, const char *ok_label, const char *alt_label, int focus) {
    const int W = ui.width(), CX = W / 2, M = kMargin;
    stage_bg(ui);
    brand_mark(ui, M, scaled(26), scaled(34));
    const bool logs = !log_lines.empty();
    const int icon_y = logs ? scaled(112) : scaled(330);
    const int icon_box = scaled(64), icon_half = icon_box / 2;
    ui.rounded(CX - icon_half, icon_y - icon_half, icon_box, icon_box, icon_half, kSurfaceRaised);
    ui.icon(Icon::Warning, CX, icon_y, scaled(32), kDangerText);
    const int title_y = icon_y + scaled(58);
    const int title_fs = logs ? scaled(36) : kTypeTitle;
    fit_text(ui, title.empty() ? T("Something went wrong") : T(title.c_str()), CX, title_y, title_fs, scaled(26),
             W - 2 * M - scaled(140), kText, Weight::Bold, Align::Center);
    const int msg_y = title_y + ui.line_height(title_fs, Weight::Bold) + scaled(12);
    const int msg_fs = scaled(22);
    const int after = draw_wrapped(ui, T(message.c_str()), CX, msg_y, msg_fs, scaled(1040), scaled(6), muted_color(ui),
                                   Weight::Regular, Align::Center, logs ? 2 : 4);
    int content_bottom = after;
    if (logs) {
        const int lw = std::min(scaled_even(1180), W - 2 * M);
        const int panel_y = after + scaled(40);
        const int n = std::min<int>(static_cast<int>(log_lines.size()), 7);
        const int lh = scaled(29);
        log_panel(ui, log_lines, CX - lw / 2, panel_y, lw, 7);
        content_bottom = panel_y + scaled(46) + n * lh + scaled(14);
    }
    const char *ok = ok_label && *ok_label ? ok_label : "Try again";
    const char *alt = alt_label && *alt_label ? alt_label : nullptr;
    if (!alt) {
        const Hint hints[] = {{"OK", ok}, {"BACK", "Back"}};
        footer_hints(ui, hints, 2);
        return;
    }
    const int bw = kDialogButtonW, bh = kDialogButtonH;
    const int by = content_bottom + scaled(40);
    const int bx1 = CX - kDialogButtonGap / 2 - bw;
    const int bx2 = CX + kDialogButtonGap / 2;
    auto draw_button_label = [&](const char *label, int bx, Color color) {
        const std::string text = T(label);
        const int pad = scaled(20);
        int fs = kTypeCard;
        WrappedLines lines;
        if (ui.measure(text, fs, Weight::Bold) <= bw - 2 * pad) {
            lines = std::make_shared<const std::vector<std::string>>(1, text);
        } else {
            fs = kTypeSmall;
            lines = wrap_lines(ui, text, fs, bw - 2 * pad, Weight::Bold);
            if (lines->size() > 2 || wrap_height(ui, lines, fs, scaled(1), Weight::Bold) > bh - scaled(8)) {
                fs = kTypeCaption;
                lines = wrap_lines(ui, text, fs, bw - 2 * pad, Weight::Bold);
            }
        }
        const int gap = scaled(1);
        const int text_h = wrap_height(ui, lines, fs, gap, Weight::Bold);
        draw_text_lines(ui, lines, bx + bw / 2, by + (bh - text_h) / 2, fs, gap, color, Weight::Bold,
                        Align::Center);
    };
    const bool f_ok = focus == 0;
    const bool hov_ok = ui.hover(hit::kErrorOk, bx1, by, bw, bh);
    if (f_ok) ui.rounded(bx1, by, bw, bh, kRadiusMd, kAccent);
    else ui.rounded(bx1, by, bw, bh, kRadiusMd, hov_ok ? kButtonHover : kButton);
    draw_button_label(ok, bx1, f_ok ? kAccentInk : kText);
    const bool f_alt = focus == 1;
    const bool hov_alt = ui.hover(hit::kErrorAlt, bx2, by, bw, bh);
    if (f_alt) ui.rounded(bx2, by, bw, bh, kRadiusMd, kText);
    else ui.rounded(bx2, by, bw, bh, kRadiusMd, hov_alt ? kButtonHover : kButton);
    draw_button_label(alt, bx2, f_alt ? Color{17, 18, 19} : kText);
    const char *confirm = f_alt ? T(alt) : T(ok);
    const Hint hints[] = {{"LEFT / RIGHT", "Select"}, {"OK", confirm}, {"BACK", "Back"}};
    footer_hints(ui, hints, 3);
}

}  // namespace xs::screens
