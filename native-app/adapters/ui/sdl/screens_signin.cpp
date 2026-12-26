// screens_signin
#include "adapters/ui/sdl/screens_internal.hpp"
#include "adapters/ui/sdl/design_system.hpp"
#include "adapters/ui/sdl/i18n.hpp"
#include "adapters/ui/sdl/launch_guards.hpp"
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

// 1:1 Xbox launch loading bar: dark glass track, Signal Lime fill and cached-texture sweep.
void launch_bar(Ui &ui, int x, int y, int w, int h, float progress, bool determinate, bool fluid,
                double t) {
    const int radius = h / 2;
    ui.rounded(x, y, w, h, radius, Color{255, 255, 255, 41});
    if (determinate) {
        const float p = std::clamp(progress, 0.0f, 1.0f);
        const int fill_w = p <= 0.0f ? 0 : std::max(h, static_cast<int>(std::lround(w * p)));
        if (fill_w > 0) ui.rounded(x, y, fill_w, h, radius, kBrandLime);
        if (fluid) {
            const int sweep_w = std::max(h * 8, w / 5);
            const double phase = std::fmod(std::max(0.0, t), 2.4) / 2.4;
            const int sx = x - sweep_w + static_cast<int>(std::lround(phase * (w + sweep_w)));
            const int vx = std::max(x, sx), vright = std::min(x + w, sx + sweep_w);
            if (vright - vx > h) ui.rounded(vx, y, vright - vx, h, radius, Color{255, 255, 255, 64});
        }
        return;
    }
    const int seg_w = std::max(h * 12, w / 3);
    int sx = x + (w - seg_w) / 2;
    if (fluid) {
        const double phase = std::fmod(std::max(0.0, t), 2.2) / 2.2;
        sx = x - seg_w + static_cast<int>(std::lround(phase * (w + seg_w)));
    }
    const int vx = std::max(x, sx), vright = std::min(x + w, sx + seg_w);
    if (vright - vx > 0) ui.rounded(vx, y, vright - vx, h, radius, kBrandLime);
}

void launch_badge(Ui &ui, int cx, int y, Icon icon, const std::string &label, Color icon_color,
                  int height) {
    const int icon_sz = 18, gap = 8, pad = 14;
    const int tw = ui.measure_raw(label, kTypeMeta, Weight::Bold);
    const int w = pad * 2 + icon_sz + gap + tw;
    const int x = cx - w / 2;
    ui.rounded(x, y, w, height, kRadiusPill, Color{10, 12, 14, 238});
    ui.rounded_outline(x, y, w, height, kRadiusPill, 1, Color{255, 255, 255, 32});
    ui.icon(icon, x + pad + icon_sz / 2, y + height / 2, icon_sz, icon_color);
    ui.text_raw(label, x + pad + icon_sz + gap, vcenter(ui, y, height, kTypeMeta, Weight::Bold), kTypeMeta,
                kText, Weight::Bold);
}

void launch_queue_pill(Ui &ui, int cx, int y, const std::string &label) {
    const int h = 38, icon_sz = 18, gap = 8, pad = 14;
    const int tw = ui.measure_raw(label, kTypeMeta, Weight::Bold);
    const int w = pad * 2 + icon_sz + gap + tw;
    const int x = cx - w / 2;
    ds::glass_surface(ui, x, y, w, h, kRadiusPill);
    ui.icon(Icon::Clock, x + pad + icon_sz / 2, y + h / 2, icon_sz, kBrandLime);
    ui.text_raw(label, x + pad + icon_sz + gap, vcenter(ui, y, h, kTypeMeta, Weight::Bold), kTypeMeta,
                kTextSoft, Weight::Bold);
}

std::string launch_step_label(const ui::LaunchProgress &progress) {
    if (progress.step_count <= 0 || progress.step_index <= 0) return {};
    std::string text = i18n::tr_replace(T("Step {n} of {m}"), "{n}", std::to_string(progress.step_index));
    const std::string token = "{m}";
    const size_t pos = text.find(token);
    if (pos != std::string::npos) text.replace(pos, token.size(), std::to_string(progress.step_count));
    return text;
}

void remote_pulse_rings(Ui &ui, int cx, int cy, int icon_size, bool fluid, double t) {
    const int base = icon_size / 2;
    const int inner_r = base + (icon_size >= 120 ? 10 : 4);
    const int outer_r = base + (icon_size >= 120 ? 24 : 12);
    const float pulse = fluid ? static_cast<float>(0.5 + 0.5 * std::sin(t * 2.4)) : 0.5f;
    const int inner_a = fluid ? static_cast<int>(std::lround(58.0f + 58.0f * pulse)) : 82;
    const int outer_a = fluid ? static_cast<int>(std::lround(46.0f - 26.0f * pulse)) : 44;
    if (inner_a > 0)
        ui.rounded_outline(cx - inner_r, cy - inner_r, inner_r * 2, inner_r * 2, inner_r, 2,
                           Color{124, 242, 90, static_cast<uint8_t>(inner_a)});
    if (outer_a > 0)
        ui.rounded_outline(cx - outer_r, cy - outer_r, outer_r * 2, outer_r * 2, outer_r, 2,
                           Color{124, 242, 90, static_cast<uint8_t>(outer_a)});
}

void draw_cloud_centerpiece(Ui &ui, int cx, int cy, int size, double t) {
    ui.glow(cx, cy, size * 11 / 10, size * 11 / 10, Color{0, 135, 70, 72});
    ui.glow(cx, cy, size * 7 / 10, size * 7 / 10, Color{124, 242, 90, 26});
    SDL_Texture *fill_logo = g_logo_mask ? g_logo_mask : g_logo;
    if (fill_logo) {
        constexpr Color kCloudBase{244, 247, 251};
        ui.image_vertical_fill(fill_logo, cx - size / 2, cy - size / 2, size, size,
                               cloud_fill_progress(t), kCloudBase, kAccent);
    } else {
        ui.icon(Icon::Cloud, cx, cy, size * 7 / 10, kBrandLime);
    }
}
}  // namespace

void busy(Ui &ui, const std::string &title, const std::string &detail, double t,
          const std::vector<std::string> &log_lines, const BusyContext *ctx) {
    const int W = ui.width(), H = ui.height(), CX = W / 2, M = kMargin;
    const bool logs = !log_lines.empty();
    const bool fluid = ctx ? ctx->fluid : true;
    const bool remote = ctx && ctx->is_remote_play;
    const bool cloud_launch = !remote && ctx && (!ctx->display_name.empty() || ctx->hero_art);
    const bool launch = cloud_launch || remote;
    stage_bg(ui);

    // Backdrops: vivid full-bleed hero art into pure OLED for Cloud; emerald OLED stage for Remote Play.
    if (remote) {
        ui.glow(CX, scaled(320), scaled(520), scaled(360), Color{0, 135, 70, 52});
        ui.glow(CX, scaled(320), scaled(280), scaled(220), Color{124, 242, 90, 18});
    } else if (cloud_launch) {
        if (ctx->hero_art) {
            ui.image_cover(ctx->hero_art, 0, 0, W, H);
            ui.gradient(0, 0, W, H * 18 / 100, alpha(kStage, 100), alpha(kStage, 0), false);
            const int fade_top = logs ? H * 16 / 100 : H * 48 / 100;
            ui.gradient(0, fade_top, W, H - fade_top, alpha(kStage, 0), alpha(kStage, 244), false);
        } else {
            ui.glow(CX, scaled(320), scaled(520), scaled(360), Color{0, 135, 70, 44});
        }
    }

    const char *head = title.empty() ? T("One moment") : T(title.c_str());
    const std::string translated_detail =
        detail.empty() ? std::string{} : std::string(T(detail.c_str()));
    const std::string queue_detail =
        (ctx && !ctx->queue_detail.empty()) ? std::string(T(ctx->queue_detail.c_str())) : std::string{};

    if (!launch) {
        // Generic Busy (sign-in / profile loading): Arched Cloud X fill + indeterminate bar.
        const int cy = logs ? scaled(150) : scaled(346);
        const int mark = logs ? scaled(108) : scaled(144);
        draw_cloud_centerpiece(ui, CX, cy, mark, t);
        int ty = cy + mark / 2 + scaled(26);
        const int head_fs = logs ? scaled(36) : scaled(44);
        fit_text(ui, head, CX, ty, head_fs, scaled(24), W - 2 * M - scaled(140), kText, Weight::Bold,
                 Align::Center);
        ty += ui.line_height(head_fs, Weight::Bold) + scaled(10);
        if (!translated_detail.empty() && translated_detail != head) {
            fit_text_raw(ui, translated_detail, CX, ty, scaled(22), scaled(15), W - 2 * M - scaled(180),
                         kTextSoft, Weight::Regular, Align::Center);
            ty += ui.line_height(scaled(22), Weight::Regular) + scaled(22);
        } else {
            ty += scaled(16);
        }
        const int bw = logs ? scaled(420) : scaled(480);
        launch_bar(ui, CX - bw / 2, ty, bw, 6, 0.0f, false, fluid, t);
        if (logs) {
            const int lw = std::min(scaled_even(1260), W - 2 * M);
            log_panel(ui, log_lines, (CX - lw / 2), scaled(440), lw, 8);
        }
        const Hint hints[] = {{ctx && ctx->hint_pad ? "B" : "BACK", "Cancel"}};
        footer_hints(ui, hints, 1);
        return;
    }

    ui::LaunchProgress progress =
        ui::evaluate_launch_progress(ctx->is_remote_play, title, detail, ctx->queue_detail);
    if (ctx->progress >= 0.0f) progress.progress = ctx->progress;
    if (ctx->step_index > 0) progress.step_index = ctx->step_index;
    if (ctx->step_count > 0) progress.step_count = ctx->step_count;
    progress.progress = std::clamp(progress.progress, 0.0f, 1.0f);

    const bool cloud_hero = cloud_launch && ctx->hero_art != nullptr;
    const int badge_h = logs ? scaled(30) : scaled(34);
    const int badge_y = logs ? scaled(46) : (cloud_hero ? scaled(598) : scaled(196));
    const int icon_size = logs ? scaled(remote ? 80 : 92) : scaled(148);
    const int icon_cy = logs ? (remote ? scaled(142) : scaled(130)) : (remote ? scaled(314) : scaled(334));
    const int title_y = logs ? (remote ? scaled(204) : (cloud_hero ? scaled(92) : scaled(190)))
                             : (cloud_hero ? scaled(648) : scaled(416));
    const int title_fs = logs ? scaled(34) : (cloud_hero ? 48 : 44);

    if (remote) {
        remote_pulse_rings(ui, CX, icon_cy, icon_size, fluid, t);
        ui.glow(CX, icon_cy, icon_size * 11 / 10, icon_size * 11 / 10, Color{0, 135, 70, 62});
        ui.icon(console_type_icon(ctx->console_type), CX, icon_cy, icon_size, kText);
    } else if (!cloud_hero) {
        draw_cloud_centerpiece(ui, CX, icon_cy, icon_size, t);
    }

    if (remote || logs || !cloud_hero) {
        launch_badge(ui, CX, badge_y, remote ? Icon::Console : Icon::Cloud,
                     std::string(T(remote ? "Remote play" : "Cloud gaming")),
                     remote ? kText : kBrandLime, badge_h);
    }

    // Console / game title.
    const std::string display_name = ctx->display_name.empty() ? queue_detail : ctx->display_name;
    if (!display_name.empty()) {
        fit_text_raw(ui, display_name, CX, title_y, title_fs, scaled(24), W - 2 * M - scaled(160), kText,
                     Weight::Bold, Align::Center);
    }

    const int title_line_h = ui.line_height(title_fs, Weight::Bold);
    int status_y = title_y + title_line_h + (logs ? scaled(4) : scaled(12));
    if (remote) {
        const std::string model = console_type_label(ctx->console_type);
        if (!ctx->console_type.empty()) {
            const int model_fs = logs ? scaled(18) : scaled(22);
            fit_text_raw(ui, model, CX, status_y, model_fs, scaled(14), W - 2 * M - scaled(160),
                         muted_color(ui), Weight::Regular, Align::Center);
            status_y += ui.line_height(model_fs, Weight::Regular) + (logs ? scaled(4) : scaled(14));
        }
    }

    const int head_fs = logs ? scaled(22) : scaled(26);
    fit_text(ui, head, CX, status_y, head_fs, scaled(16), W - 2 * M - scaled(160), kTextSoft,
             Weight::Regular, Align::Center);
    int sub_y = status_y + ui.line_height(head_fs, Weight::Regular) + (logs ? scaled(6) : scaled(12));

    const std::string sub_text =
        !queue_detail.empty() ? queue_detail
                              : ((!translated_detail.empty() && translated_detail != head)
                                     ? translated_detail
                                     : std::string{});
    if (logs) {
        if (!sub_text.empty()) {
            fit_text_raw(ui, sub_text, CX, sub_y, scaled(19), scaled(14), W - 2 * M - scaled(180),
                         muted_color(ui), Weight::Regular, Align::Center);
        }
    } else if (!queue_detail.empty()) {
        launch_queue_pill(ui, CX, sub_y, queue_detail);
    } else if (!sub_text.empty()) {
        fit_text_raw(ui, sub_text, CX, sub_y + scaled(2), scaled(22), scaled(15),
                     W - 2 * M - scaled(180), muted_color(ui), Weight::Regular, Align::Center);
    }

    int bar_y = cloud_hero ? scaled(844) : scaled(606);
    if (logs) {
        const int head_bottom = status_y + ui.line_height(head_fs, Weight::Regular);
        const int content_bottom =
            sub_text.empty() ? head_bottom : (sub_y + ui.line_height(scaled(19), Weight::Regular));
        bar_y = content_bottom + scaled(16);
    } else if (cloud_hero) {
        const int head_bottom = status_y + ui.line_height(head_fs, Weight::Regular);
        const int sub_bottom = !queue_detail.empty()
                                   ? (sub_y + scaled(40))
                                   : (!sub_text.empty()
                                          ? (sub_y + scaled(2) + ui.line_height(scaled(22), Weight::Regular))
                                          : head_bottom);
        bar_y = std::max(scaled(812), sub_bottom + scaled(24));
    }
    const int bar_w = logs ? std::min(scaled(520), W - 2 * M) : scaled(680);
    launch_bar(ui, CX - bar_w / 2, bar_y, bar_w, 8, progress.progress, true, fluid, t);

    const std::string step_text = logs ? launch_step_label(progress) : std::string{};
    const int step_fs = logs ? scaled(16) : scaled(18);
    if (!step_text.empty()) {
        fit_text_raw(ui, step_text, CX, bar_y + scaled(18), step_fs, scaled(12), W - 2 * M - scaled(180),
                     muted_color(ui), Weight::Regular, Align::Center);
    }

    if (logs) {
        const int lw = std::min(scaled_even(1260), W - 2 * M);
        const int step_bottom = step_text.empty()
                                    ? bar_y + 8
                                    : bar_y + scaled(18) + ui.line_height(step_fs, Weight::Regular);
        const int panel_y = step_bottom + scaled(16);
        const int footer_top = H - kFooterScrimH - scaled(8);
        const int available_h = std::max(0, footer_top - panel_y);
        const int max_lines = std::clamp((available_h - scaled(60)) / scaled(29), 1, 8);
        log_panel(ui, log_lines, (CX - lw / 2), panel_y, lw, max_lines);
    }
    const Hint hints[] = {{ctx && ctx->hint_pad ? "B" : "BACK", "Cancel"}};
    footer_hints(ui, hints, 1);
}

void error(Ui &ui, const std::string &title, const std::string &message,
           const std::vector<std::string> &log_lines, const char *ok_label, const char *alt_label, int focus) {
    const int W = ui.width(), CX = W / 2, M = kMargin;
    stage_bg(ui);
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
    if (f_ok) {
        ui.rounded(bx1, by, bw, bh, kRadiusCard, kAccentCtaHover);
        ds::focus_ring(ui, bx1, by, bw, bh, kRadiusCard, 1.0f, kFocusRing);
    } else {
        ds::glass_surface(ui, bx1, by, bw, bh, kRadiusCard, false, hov_ok);
    }
    draw_button_label(ok, bx1, kAccentCtaInk);
    const bool f_alt = focus == 1;
    const bool hov_alt = ui.hover(hit::kErrorAlt, bx2, by, bw, bh);
    ds::glass_surface(ui, bx2, by, bw, bh, kRadiusCard, f_alt, hov_alt);
    draw_button_label(alt, bx2, kText);
    const char *confirm = f_alt ? T(alt) : T(ok);
    const Hint hints[] = {{"LEFT / RIGHT", "Select"}, {"OK", confirm}, {"BACK", "Back"}};
    footer_hints(ui, hints, 3);
}

}  // namespace xs::screens
