// screens_overlays
#include "adapters/ui/sdl/screens_internal.hpp"
#include "adapters/ui/sdl/design_system.hpp"
#include <algorithm>
#include <string>
#include <vector>
#include "core/application/text_wrap.hpp"
#include "core/application/toast.hpp"

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// Streaming overlays
// ---------------------------------------------------------------------------------------------
void idle_warning(Ui &ui, int seconds) {
    const int W = ui.width();
    ui.clear({0, 0, 0, 0});
    const int w = kIdleW, h = kIdleH, x = (W - w) / 2, y = scaled(44);
    ds::sheet_panel(ui, x, y, w, h, kRadiusPanel, kSurface, 120);
    ui.icon(Icon::Warning, x + scaled(52), y + scaled(46), scaled(34), kWarning);
    fit_text(ui, T("Still playing?"), x + scaled(92), y + scaled(20), scaled(29), scaled(21), w - scaled(92) - scaled(150),
             kText, Weight::Bold, Align::Left);
    fit_text(ui, T("Press any button to keep playing"), x + scaled(92), y + scaled(64), scaled(20), scaled(15),
             w - scaled(92) - scaled(30), kTextMuted, Weight::Regular, Align::Left);
    const int secs = std::max(0, seconds);
    char time[32];
    snprintf(time, sizeof time, "%d:%02d", secs / 60, secs % 60);
    const Color tc = seconds <= 15 ? kDangerText : kWarning;
    ui.text(time, x + w - scaled(30), y + scaled(24), scaled(36), tc, Weight::Bold, Align::Right);
    const int pct = std::clamp(seconds * 100 / 120, 0, 100);
    const int track_x = x + scaled(24), track_w = w - scaled(48), track_y = y + h - scaled(22);
    const int track_h = scaled(6);
    ui.rounded(track_x, track_y, track_w, track_h, track_h / 2, Color{255, 255, 255, 26});
    if (pct > 0)
        ui.rounded(track_x, track_y, std::max(track_h, track_w * pct / 100), track_h, track_h / 2, tc);
}

void controller_preflight_modal(Ui &ui, int focus, bool hint_pad) {
    const int W = ui.width(), H = ui.height();
    const int w = std::max(kDialogW, scaled_even(700));
    const int pad_x = kDialogPadX;
    const int max_text_w = w - 2 * pad_x;
    const std::string title = T("A controller is required to play");
    const std::string body = T("Already connected? Press any button on your controller.");
    const std::string primary = T("Connect controller");
    const std::string secondary = T("Continue anyway");
    const auto title_lines = wrap_lines(ui, title, kTypeModal, max_text_w, Weight::Bold);
    const auto body_lines = wrap_lines(ui, body, kTypeBody, max_text_w, Weight::Regular);
    const int title_gap = scaled(4);
    const int title_h = wrap_height(ui, title_lines, kTypeModal, title_gap, Weight::Bold);
    const int body_h = wrap_height(ui, body_lines, kTypeBody, title_gap, Weight::Regular);
    const int top_pad = scaled(38), icon_sz = scaled(52), gap = scaled(14), bottom_pad = scaled(30);
    const int bh = kDialogButtonH;
    int h = top_pad + icon_sz + gap + title_h + scaled(10) + body_h + scaled(28) + bh + bottom_pad;
    if (h & 1) h++;
    const int x = (W - w) / 2, y = (H - h) / 2;

    ds::sheet_scrim(ui, 1.0f, 220);
    ds::sheet_panel(ui, x, y, w, h, kRadiusSheet, kSurface, 180);
    ui.rounded(W / 2 - scaled(40), y + top_pad - scaled(10), scaled(80), scaled(72), scaled(22),
               alpha(kAccent, 32));
    ui.icon(Icon::Controller, W / 2, y + top_pad + icon_sz / 2, icon_sz, kAccent);
    const int title_y = y + top_pad + icon_sz + gap + scaled(6);
    draw_text_lines(ui, title_lines, W / 2, title_y, kTypeModal, title_gap, kText, Weight::Bold,
                    Align::Center);
    const int body_y = title_y + title_h + scaled(10);
    draw_text_lines(ui, body_lines, W / 2, body_y, kTypeBody, title_gap, kTextMuted, Weight::Regular,
                    Align::Center);

    const int bw = std::max(kDialogButtonW, scaled_even(270));
    const int bgap = kDialogButtonGap;
    const int bx1 = W / 2 - bgap / 2 - bw;
    const int bx2 = W / 2 + bgap / 2;
    const int by = y + h - bottom_pad - bh;
    const bool f_connect = focus == 0;
    const bool hov_connect = ui.hover(hit::kPreflightConnect, bx1, by, bw, bh);
    if (f_connect) ui.rounded(bx1, by, bw, bh, kRadiusPill, kAccent);
    else ui.rounded(bx1, by, bw, bh, kRadiusPill, hov_connect ? kButtonHover : kButton);
    fit_text_raw(ui, primary, bx1 + bw / 2, vcenter(ui, by, bh, kTypeCard, Weight::Bold), kTypeCard,
                 scaled(15), bw - scaled(28), f_connect ? kAccentInk : kText, Weight::Bold, Align::Center);

    const bool f_cont = focus == 1;
    const bool hov_cont = ui.hover(hit::kPreflightContinue, bx2, by, bw, bh);
    if (f_cont) ui.rounded(bx2, by, bw, bh, kRadiusPill, kText);
    else ui.rounded(bx2, by, bw, bh, kRadiusPill, hov_cont ? kButtonHover : kButton);
    fit_text_raw(ui, secondary, bx2 + bw / 2, vcenter(ui, by, bh, kTypeCard, Weight::Bold), kTypeCard,
                 scaled(15), bw - scaled(28), f_cont ? Color{17, 18, 19} : kText, Weight::Bold,
                 Align::Center);

    const char *ok = hint_pad ? "A" : "OK";
    const char *back = hint_pad ? "B" : "BACK";
    const Hint hints[] = {{"LEFT / RIGHT", "Choose"}, {ok, "Confirm"}, {back, "Cancel"}};
    footer_hints(ui, hints, 3, false);
}

void controller_disconnected_overlay(Ui &ui, bool hint_pad) {
    const int W = ui.width(), H = ui.height();
    ui.clear({0, 0, 0, 0});
    ds::sheet_scrim(ui, 1.0f, 178);
    const int w = std::max(kDialogW, scaled_even(660));
    const int pad_x = kDialogPadX;
    const int max_text_w = w - 2 * pad_x;
    const std::string title = T("Controller disconnected");
    const std::string body = T("Reconnect your controller to resume playing");
    const std::string action = T("Continue anyway");
    const auto title_lines = wrap_lines(ui, title, kTypeModal, max_text_w, Weight::Bold);
    const auto body_lines = wrap_lines(ui, body, kTypeBody, max_text_w, Weight::Regular);
    const int title_gap = scaled(4);
    const int title_h = wrap_height(ui, title_lines, kTypeModal, title_gap, Weight::Bold);
    const int body_h = wrap_height(ui, body_lines, kTypeBody, title_gap, Weight::Regular);
    const int top_pad = scaled(36), icon_sz = scaled(48), gap = scaled(14), bottom_pad = scaled(28);
    const int bh = kDialogButtonH;
    int h = top_pad + icon_sz + gap + title_h + scaled(8) + body_h + scaled(26) + bh + bottom_pad;
    if (h & 1) h++;
    const int x = (W - w) / 2, y = (H - h) / 2;

    ds::sheet_panel(ui, x, y, w, h, kRadiusSheet, alpha(kOverlay, 245), 180);
    ui.rounded(W / 2 - scaled(36), y + top_pad - scaled(8), scaled(72), scaled(64), scaled(20),
               alpha(kWarning, 34));
    ui.icon(Icon::Controller, W / 2, y + top_pad + icon_sz / 2, icon_sz, kWarning);
    const int title_y = y + top_pad + icon_sz + gap + scaled(4);
    draw_text_lines(ui, title_lines, W / 2, title_y, kTypeModal, title_gap, kText, Weight::Bold,
                    Align::Center);
    const int body_y = title_y + title_h + scaled(8);
    draw_text_lines(ui, body_lines, W / 2, body_y, kTypeBody, title_gap, kTextMuted, Weight::Regular,
                    Align::Center);

    const int bw = std::max(kDialogButtonW, scaled_even(270));
    const int bx = W / 2 - bw / 2;
    const int by = y + h - bottom_pad - bh;
    const bool hov = ui.hover(hit::kStreamPadLostContinue, bx, by, bw, bh);
    ui.rounded(bx, by, bw, bh, kRadiusPill, hov ? kAccent : kAccent);
    fit_text_raw(ui, action, bx + bw / 2, vcenter(ui, by, bh, kTypeCard, Weight::Bold), kTypeCard,
                 scaled(15), bw - scaled(28), kAccentInk, Weight::Bold, Align::Center);

    const char *ok = hint_pad ? "A" : "OK";
    const char *back = hint_pad ? "B" : "BACK";
    const Hint hints[] = {{ok, "Continue anyway"}, {back, "Dismiss"}};
    footer_hints(ui, hints, 2, false);
}

void stream_menu(Ui &ui, int focus, bool hud_on, bool logs_on, bool local_coop_on, bool local_coop_pending,
                 const std::string &title, bool cloud, int confirm_dialog, int confirm_focus) {
    const int W = ui.width(), H = ui.height();
    ui.clear({0, 0, 0, 0});
    const bool modal = confirm_dialog != 0;
    ui.set_hover_enabled(!modal);
    ui.fill(0, 0, W, H, alpha(kStage, 100));
    ui.gradient(0, 0, W, H, alpha(kStage, 196), alpha(kStage, 0), true);

    const int px = kGuideX, py = kGuideY, pw = kGuideW, ph = kGuideH;
    const int pad = kGuidePad;
    ds::sheet_panel(ui, px, py, pw, ph, kRadiusSheet, kOverlay, 160);

    const int mark_sz = scaled(32);
    const int mark_x = px + scaled(24), mark_y = py + scaled(22);
    brand_mark(ui, mark_x, mark_y, mark_sz);
    ui.text(T("Guide"), mark_x + mark_sz + scaled(12), vcenter(ui, mark_y, mark_sz, scaled(23), Weight::Bold),
            scaled(23), kText, Weight::Bold);
    ui.text(T(cloud ? "Cloud gaming" : "Remote play"), px + scaled(24), py + scaled(72), scaled(16), kTextMuted,
            Weight::Regular);
    fit_text(ui, title.empty() ? std::string(T("Session")) : title, px + scaled(24), py + scaled(96), scaled(26),
             scaled(18), pw - scaled(48), kText, Weight::Bold);
    const int stream_fs = scaled(17);
    const int stream_y = py + scaled(134);
    status_dot(ui, kAccent, px + scaled(30), stream_y + ui.line_height(stream_fs, Weight::Regular) / 2, scaled(4));
    ui.text(T("Streaming"), px + scaled(42), stream_y, stream_fs, kTextSoft, Weight::Regular);

    static const char *const items[] = {"Resume", "Browse while playing", "Performance HUD", "Session logs",
                                        "Local co-op", "End session", "Restart Xbox", "Quit app"};
    static const Icon icons[] = {Icon::Play, Icon::PictureInPicture, Icon::Gauge, Icon::Info, Icon::Controller,
                                 Icon::Power, Icon::Reset, Icon::Exit};
    const int count = cloud ? 7 : 8;
    auto item_at = [cloud](int i) { return cloud && i >= 6 ? i + 1 : i; };
    const int ix = px + pad, iw = pw - 2 * pad;
    const int ih = scaled(64), igap = scaled(8);
    const int iy0 = py + scaled(172);
    const int item_fs = scaled(21);
    for (int i = 0; i < count; i++) {
        const int k = item_at(i);
        const int iy = iy0 + i * (ih + igap);
        const bool f = focus == i;
        const bool hov = ui.hover(hit::kStreamItemBase + i, ix, iy, iw, ih);
        const bool danger = k == 5 || k == 6 || k == 7;
        const bool toggle_row = k == 2 || k == 3 || k == 4;
        if (f || hov) ui.rounded(ix, iy, iw, ih, kRadiusMd, f ? kPill : kPillHover);
        const int icon = scaled(23), icon_x = ix + scaled(30), text_x = ix + scaled(62);
        ui.icon(icons[k], icon_x, iy + ih / 2, icon, danger ? kDangerText : (f || hov ? kText : kTextSoft));
        fit_text(ui, T(items[k]), text_x, vcenter(ui, iy, ih, item_fs, f ? Weight::Bold : Weight::Regular),
                 item_fs, scaled(16), iw - scaled(62) - (toggle_row ? scaled(130) : scaled(24)),
                 danger ? kDangerText : (f || hov ? kText : kTextSoft), f ? Weight::Bold : Weight::Regular);
        if (toggle_row) {
            const bool on = k == 2 ? hud_on : k == 3 ? logs_on : local_coop_on;
            const int sw = scaled(48), sh = scaled(28);
            const int toggle_x = ix + iw - scaled(24) - sw;
            draw_toggle(ui, toggle_x, iy + (ih - sh) / 2, on);
            const char *st = T(on ? "On" : "Off");
            const int st_fs = scaled(17);
            const int sw_w = ui.measure(st, st_fs, Weight::Regular);
            ui.text(st, toggle_x - scaled(12) - sw_w, vcenter(ui, iy, ih, st_fs, Weight::Regular), st_fs,
                    on ? kTextSoft : kTextMuted, Weight::Regular);
        }
    }

    if (!modal) {
        const char *note = local_coop_pending ? T("Restart the session to apply Local co-op.")
                                              : T("Local co-op applies on the next session.");
        const int note_y = iy0 + count * (ih + igap) + scaled(2);
        fit_text(ui, note, px + pad, note_y, scaled(15), scaled(12), iw,
                 local_coop_pending ? kWarning : kTextMuted, Weight::Regular);
    }

    if (modal) {
        ui.set_hover_enabled(true);
        const char *title_t = confirm_dialog == 1 ? "End session?"
                              : confirm_dialog == 2 ? "Quit app?" : "Restart Xbox?";
        const char *body = confirm_dialog == 1 ? "This closes the game on the server."
                           : confirm_dialog == 2 ? "This ends your stream and closes the app."
                           : "This restarts your console and ends Remote Play. Reconnect once it is back online.";
        const char *action = confirm_dialog == 1 ? "End" : confirm_dialog == 2 ? "Quit" : "Restart";
        const Icon icon = confirm_dialog == 1 ? Icon::Power : confirm_dialog == 2 ? Icon::Exit : Icon::Reset;
        draw_confirm_modal(ui, title_t, body, action, confirm_focus, icon, confirm_dialog != 3);
    }

    Hint hints[4];
    int hn = 0;
    if (modal) {
        hints[hn++] = {"LEFT / RIGHT", "Choose"};
        hints[hn++] = {"A", "Confirm"};
        hints[hn++] = {"B", "Cancel"};
    } else {
        hints[hn++] = {"A", "Select"};
        hints[hn++] = {"B", "Resume"};
    }
    footer_hints(ui, hints, hn, false);
}

void stream_hint(Ui &ui, const std::string &text) {
    const int W = ui.width(), H = ui.height();
    const int fs = scaled(19);
    const int tw = ui.measure(text, fs, Weight::Regular);
    const int pad = scaled(26), icon = scaled(20), gap = scaled(12);
    int w = std::min(W - 2 * kMargin, tw + 2 * pad + icon + gap);
    if (w & 1) --w;
    const int h = scaled_even(50), x = (W - w) / 2, y = H - scaled(96);
    soft_shadow(ui, x, y, w, h, 100);
    ui.rounded(x, y, w, h, kRadiusPill, alpha(kOverlay, 238));
    ui.icon(Icon::Controller, x + pad + icon / 2, y + h / 2, icon, kTextMuted);
    fit_text(ui, text, x + pad + icon + gap, vcenter(ui, y, h, fs, Weight::Regular), fs, scaled(15),
             w - 2 * pad - icon - gap, kText, Weight::Regular, Align::Left);
}

void hud(Ui &ui, const std::vector<std::string> &lines) {
    if (lines.empty()) return;
    const int W = ui.width();
    const int fs = scaled(17);
    int max_w = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        max_w = std::max(max_w, ui.measure_raw(lines[i], fs, i == 0 ? Weight::Bold : Weight::Regular));
    }
    const int w = std::clamp(max_w + scaled(44), scaled(360), W - scaled(48));
    const int lh = scaled(27);
    const int n = static_cast<int>(lines.size());
    const int h = n == 1 ? scaled(44) : scaled(46) + (n - 1) * lh + scaled(12);
    const int x = scaled(24), y = scaled(22);
    const int pad_x = scaled(20);
    ds::sheet_panel(ui, x, y, w, h, kRadiusTile, alpha(kOverlay, 238), 0);
    fit_text_raw(ui, lines[0], x + pad_x, y + scaled(10), fs, scaled(14), w - 2 * pad_x, kText, Weight::Bold,
                 Align::Left);
    int ly = y + scaled(44);
    for (size_t i = 1; i < lines.size(); i++) {
        fit_text_raw(ui, lines[i], x + pad_x, ly, fs, scaled(13), w - 2 * pad_x, kTextSoft, Weight::Regular,
                     Align::Left);
        ly += lh;
    }
}

void log_overlay(Ui &ui, const std::vector<std::string> &lines) {
    const int W = ui.width(), H = ui.height();
    const int n = std::min<int>(static_cast<int>(lines.size()), 9);
    if (n <= 0) return;
    const int x = scaled(24), w = W - 2 * x, lh = scaled(27);
    const int fs = scaled(17);
    const int h = scaled(44) + n * lh + scaled(12);
    const int y = H - scaled(24) - h;
    const int pad_x = scaled(20);
    ds::sheet_panel(ui, x, y, w, h, kRadiusTile, alpha(kOverlay, 238), 0);
    ui.text(T("Session log"), x + pad_x, y + scaled(8), fs, kTextMuted, Weight::Bold);
    int ly = y + scaled(42);
    for (int i = static_cast<int>(lines.size()) - n; i < static_cast<int>(lines.size()); i++) {
        fit_text_raw(ui, lines[static_cast<size_t>(i)], x + pad_x, ly, fs, scaled(13), w - 2 * pad_x, kTextSoft,
                     Weight::Regular, Align::Left);
        ly += lh;
    }
}

// ---------------------------------------------------------------------------------------------
// Floating PiP window
// ---------------------------------------------------------------------------------------------
struct DockGeom {
    int px = 0, py = 0, pw = 0, ph = 0;
    PipRect video;
};

DockGeom dock_geom(const Ui &ui) {
    const int W = ui.width(), H = ui.height();
    DockGeom d;
    d.pw = pip_width(W);
    const int pad = std::max(scaled(10), d.pw * 12 / 440);
    const int vw = d.pw - 2 * pad;
    const int vh = vw * 9 / 16;
    const int strip = scaled(42);
    d.ph = strip + vh + strip;
    d.px = pip_left(W);
    d.py = H - scaled(78) - d.ph;
    d.video = {d.px + pad, d.py + strip, vw, vh};
    return d;
}

void pip_overlay(Ui &ui, const std::string &title, bool live, bool paused) {
    const DockGeom d = dock_geom(ui);
    const PipRect r = d.video;
    const bool is_live = live && !paused;
    const int strip = r.y - d.py;
    ui.hover(hit::kPip, d.px, d.py, d.pw, d.ph);
    ds::sheet_panel(ui, d.px, d.py, d.pw, d.ph, kRadiusTile, kSurface, 130);

    const int dot = scaled(8);
    ui.rounded(r.x, d.py + (strip - dot) / 2, dot, dot, dot / 2, is_live ? kAccent : kWarning);
    ui.text(T(is_live ? "Live" : "Paused"), r.x + dot + scaled(7), vcenter(ui, d.py, strip, scaled(17), Weight::Bold),
            scaled(17), is_live ? kText : kWarning, Weight::Bold);

    if (is_live) {
        ui.clear_rect_transparent(r.x, r.y, r.w, r.h);
        ui.mask_corners(r.x, r.y, r.w, r.h, kRadiusSm, kSurface);
    } else {
        ui.rounded(r.x, r.y, r.w, r.h, kRadiusSm, kBase);
        const int ccx = r.x + r.w / 2, ccy = r.y + r.h / 2;
        ui.icon(Icon::Pause, ccx, ccy - scaled(20), scaled(26), kWarning);
        ui.text(T("Stream paused"), ccx, ccy + scaled(14), scaled(19), kTextSoft, Weight::Regular, Align::Center);
    }
    fit_text(ui, title.empty() ? std::string(T("Session")) : title, r.x, r.y + r.h + scaled(11), scaled(19),
             scaled(14), r.w, kText, Weight::Bold, Align::Left);
}

PipRect pip_rect(const Ui &ui) { return dock_geom(ui).video; }

// ---------------------------------------------------------------------------------------------
// Floating toast overlay (shared by Home, Library, Consoles and Settings)
// ---------------------------------------------------------------------------------------------
namespace {

struct ToastBox {
    int x = 0, y = 0, w = 0, h = 0;
    WrappedLines lines;
};

int toast_available_right(const Ui &ui, bool pip) {
    int right = ui.width() - kMargin;
    if (pip) {
        const int left_of_pip = pip_left(ui.width()) - kToastPipGap;
        if (left_of_pip > kMargin + kToastMinW) right = std::min(right, left_of_pip);
    }
    return right;
}

ToastBox measure_toast_box(Ui &ui, const std::string &text, bool pip) {
    ToastBox box;
    const int left = kMargin, right = toast_available_right(ui, pip);
    const int max_w = std::max(kToastMinW, std::min(kToastMaxW, right - left));
    const int max_text_w = std::max(1, max_w - 2 * kToastPadX - kToastIcon - kToastGap);
    box.lines = wrap_lines(ui, text, kTypeBody, max_text_w, Weight::Regular);
    if (!box.lines || box.lines->empty())
        box.lines = std::make_shared<const std::vector<std::string>>(1, std::string());
    int natural = 0;
    for (const auto &line : *box.lines)
        natural = std::max(natural, ui.measure_raw(line, kTypeBody, Weight::Regular));
    const int text_w = std::min(natural, max_text_w);
    const int min_w = std::min(kToastMinW, max_w);
    box.w = std::clamp(text_w + 2 * kToastPadX + kToastIcon + kToastGap, min_w, max_w);
    if (box.w & 1) box.w++;
    const int lh = ui.line_height(kTypeBody, Weight::Regular);
    const int text_h =
        application::wrapped_text_height(static_cast<int>(box.lines->size()), lh, kToastLineGap);
    const int content_h = std::max(kToastIcon, text_h);
    box.h = content_h + 2 * kToastPadY;
    if (box.h & 1) box.h++;
    box.x = left + (right - left - box.w) / 2;
    return box;
}

std::vector<ToastBox> layout_toasts(Ui &ui, const std::vector<std::string> &messages, bool pip) {
    std::vector<ToastBox> boxes;
    if (messages.empty()) return boxes;
    const int n = std::min<int>(static_cast<int>(messages.size()), application::kMaxToasts);
    const int start = static_cast<int>(messages.size()) - n;
    int cursor_bottom = ui.height() - kHintBottom - kHintKeyH - kToastBottomGap;
    // Newest toast sits at the bottom; older toasts stack upward.
    for (int i = static_cast<int>(messages.size()) - 1; i >= start; i--) {
        ToastBox box = measure_toast_box(ui, messages[static_cast<size_t>(i)], pip);
        box.y = cursor_bottom - box.h;
        cursor_bottom = box.y - kToastStackGap;
        boxes.push_back(std::move(box));
    }
    return boxes;
}

}  // namespace

int toast_overlay_height(Ui &ui, const std::vector<std::string> &messages, bool pip) {
    if (messages.empty()) return 0;
    const auto boxes = layout_toasts(ui, messages, pip);
    int h = 0;
    for (size_t i = 0; i < boxes.size(); i++) {
        if (i) h += kToastStackGap;
        h += boxes[i].h;
    }
    return h;
}

void toast_overlay(Ui &ui, const std::vector<std::string> &messages, bool pip) {
    const auto boxes = layout_toasts(ui, messages, pip);
    for (const auto &box : boxes) {
        ds::sheet_panel(ui, box.x, box.y, box.w, box.h, kRadiusTile, kSurfaceHigh, 170);
        ui.icon(Icon::Info, box.x + kToastPadX + kToastIcon / 2, box.y + box.h / 2, kToastIcon, kAccent);
        const int text_h = wrap_height(ui, box.lines, kTypeBody, kToastLineGap, Weight::Regular);
        draw_text_lines(ui, box.lines, box.x + kToastPadX + kToastIcon + kToastGap,
                        box.y + (box.h - text_h) / 2, kTypeBody, kToastLineGap, kText, Weight::Regular);
    }
}

}  // namespace xs::screens
