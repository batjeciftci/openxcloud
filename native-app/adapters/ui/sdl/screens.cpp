#include "adapters/ui/sdl/screens.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "adapters/ui/sdl/i18n.hpp"
#include "core/application/art_lookahead.hpp"
#include "core/application/text_wrap.hpp"
#include "core/application/toast.hpp"

#ifndef XC_APP_VERSION
#define XC_APP_VERSION "dev"
#endif

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

// ---------------------------------------------------------------------------------------------
// Shared primitives
// ---------------------------------------------------------------------------------------------
SDL_Texture *g_logo = nullptr;
bool g_ps_hints = false;
int g_layout_swaps = 0;

const char *T(const char *english) { return i18n::tr(english); }
const char *app_version() { return XC_APP_VERSION; }

std::string ellipsize(Ui &ui, std::string text, int size, Weight w, int max_w) {
    const std::string ell = "\xE2\x80\xA6";
    if (ui.measure(text, size, w) <= max_w) return text;
    while (!text.empty()) {
        application::trim_last_utf8_codepoint(text);
        std::string cand = text + ell;
        if (ui.measure(cand, size, w) <= max_w) return cand;
    }
    return ell;
}

int fit_text(Ui &ui, const std::string &s, int x, int y, int size, int min_size, int max_w, Color c, Weight w,
             Align a = Align::Left) {
    if (max_w <= 0 || s.empty()) return 0;
    if (ui.measure(s, size, w) <= max_w) return ui.text(s, x, y, size, c, w, a);
    if (ui.measure(s, min_size, w) > max_w) {
        std::string cut = ellipsize(ui, s, min_size, w, max_w);
        return ui.text(cut, x, y, min_size, c, w, a);
    }
    int lo = min_size, hi = size;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (ui.measure(s, mid, w) <= max_w) lo = mid;
        else hi = mid - 1;
    }
    return ui.text(s, x, y, lo, c, w, a);
}

int vcenter(Ui &ui, int y, int h, int size, Weight w = Weight::Regular) {
    return y + (h - ui.line_height(size, w)) / 2;
}

int draw_wrapped(Ui &ui, const std::string &text, int x, int y, int size, int max_w, int line_gap, Color c,
                 Weight w, Align a = Align::Left, int max_lines = 2) {
    if (text.empty() || max_lines <= 0 || max_w <= 0) return y;
    bool truncated = false;
    auto lines = application::wrap_text_lines(
        text, max_w, [&](const std::string &cand) { return ui.measure_raw(cand, size, w); }, max_lines,
        &truncated);
    if (truncated && !lines.empty()) lines.back() = ellipsize(ui, lines.back() + " \xE2\x80\xA6", size, w, max_w);
    const int lh = ui.line_height(size, w);
    int cy = y;
    for (const auto &line : lines) {
        ui.text_raw(line, x, cy, size, c, w, a);
        cy += lh + line_gap;
    }
    return cy;
}

std::vector<std::string> wrap_lines(Ui &ui, const std::string &text, int size, int max_w, Weight w) {
    return application::wrap_text_lines(
        text, max_w, [&](const std::string &cand) { return ui.measure_raw(cand, size, w); });
}

int wrap_height(Ui &ui, const std::vector<std::string> &lines, int size, int gap, Weight w) {
    return application::wrapped_text_height(static_cast<int>(lines.size()), ui.line_height(size, w), gap);
}

void draw_text_lines(Ui &ui, const std::vector<std::string> &lines, int x, int y, int size, int gap, Color c,
                     Weight w, Align a = Align::Left) {
    const int lh = ui.line_height(size, w);
    int cy = y;
    for (const auto &line : lines) {
        ui.text_raw(line, x, cy, size, c, w, a);
        cy += lh + gap;
    }
}

std::string plain_arrow(std::string s) {
    const std::string arrow = "\xE2\x86\x92";
    for (size_t p = 0; (p = s.find(arrow, p)) != std::string::npos;) {
        s.replace(p, arrow.size(), ">");
        p += 1;
    }
    return s;
}

void soft_shadow(Ui &ui, int x, int y, int w, int h, int strength = 120) {
    ui.glow(x + w / 2, y + h / 2 + 8, w / 2 + 44, h / 2 + 44, alpha(kShade, strength));
}

void stage_bg(Ui &ui) { ui.clear(kBase); }

void brand_mark(Ui &ui, int x, int y, int size) {
    if (g_logo) {
        ui.image_fit(g_logo, x, y, size, size);
        return;
    }
    ui.icon(Icon::Brand, x + size / 2, y + size / 2, size * 78 / 100, kText);
}

// ---------------------------------------------------------------------------------------------
// Controller cues and footer dock
// ---------------------------------------------------------------------------------------------
bool ps_hint_glyph(const std::string &key, Glyph &glyph, Color &color) {
    if (!g_ps_hints) return false;
    if (key == "A") glyph = (g_layout_swaps & 1) ? Glyph::Circle : Glyph::Cross;
    else if (key == "B") glyph = (g_layout_swaps & 1) ? Glyph::Cross : Glyph::Circle;
    else if (key == "X") glyph = (g_layout_swaps & 2) ? Glyph::Triangle : Glyph::Square;
    else if (key == "Y") glyph = (g_layout_swaps & 2) ? Glyph::Square : Glyph::Triangle;
    else return false;
    color = glyph == Glyph::Cross    ? Color{96, 165, 250}
            : glyph == Glyph::Circle ? Color{248, 113, 113}
            : glyph == Glyph::Square ? Color{244, 114, 182}
                                     : Color{74, 222, 128};
    return true;
}

bool face_button_color(char c, Color &out) {
    if (c == 'A') out = kAccent;
    else if (c == 'B') out = Color{229, 80, 80};
    else if (c == 'X') out = Color{70, 160, 240};
    else if (c == 'Y') out = Color{240, 190, 60};
    else return false;
    return true;
}

std::string hint_key_label(const std::string &key) {
    if (g_ps_hints && (key == "LB / RB" || key == "LB/RB")) return "L1 / R1";
    return key;
}

int key_cap_width(Ui &ui, const std::string &key, int h = kHintKeyH) {
    Glyph g;
    Color gc;
    if (ps_hint_glyph(key, g, gc)) return h;
    Color fc;
    if (key.size() == 1 && face_button_color(key[0], fc)) return h;
    std::string shown = hint_key_label(key);
    return std::max(h, ui.measure(shown, kTypeKey, Weight::Bold) + scaled(20));
}

void draw_key_cap(Ui &ui, const std::string &key, int x, int y, int h = kHintKeyH) {
    Glyph g;
    Color gc;
    if (ps_hint_glyph(key, g, gc)) {
        ui.rounded(x, y, h, h, h / 3, kButton);
        ui.glyph(g, x + h / 2, y + h / 2, h * 62 / 100, gc);
        return;
    }
    Color fc;
    if (key.size() == 1 && face_button_color(key[0], fc)) {
        ui.rounded(x, y, h, h, h / 3, fc);
        ui.text(key, x + h / 2, vcenter(ui, y, h, kTypeKey, Weight::Bold), kTypeKey, Color{17, 18, 19},
                Weight::Bold, Align::Center);
        return;
    }
    std::string shown = hint_key_label(key);
    int w = std::max(h, ui.measure(shown, kTypeKey, Weight::Bold) + scaled(20));
    ui.rounded(x, y, w, h, scaled(8), kButton);
    fit_text(ui, shown, x + w / 2, vcenter(ui, y, h, kTypeKey, Weight::Bold), kTypeKey, scaled(11),
             w - scaled(12), kText, Weight::Bold, Align::Center);
}

struct Hint {
    const char *key;
    const char *label;
};

int hint_width(Ui &ui, const Hint &h) {
    return key_cap_width(ui, h.key, kHintKeyH) + kHintKeyGap +
           ui.measure(T(h.label), kTypeHint, Weight::Regular);
}

void hint_draw(Ui &ui, const Hint &h, int x, int y) {
    int kw = key_cap_width(ui, h.key, kHintKeyH);
    draw_key_cap(ui, h.key, x, y, kHintKeyH);
    ui.text(T(h.label), x + kw + kHintKeyGap, vcenter(ui, y, kHintKeyH, kTypeHint, Weight::Regular), kTypeHint,
            kTextSoft, Weight::Regular);
}

void footer_hints(Ui &ui, const Hint *hints, int n, bool scrim = true) {
    if (n <= 0) return;
    const int W = ui.width(), H = ui.height();
    if (scrim)
        ui.gradient(0, H - kFooterScrimH, W, kFooterScrimH, alpha(kStage, 0), alpha(kStage, 205), false);
    const int y = H - kHintBottom - kHintKeyH;
    int x = W - kMargin;
    for (int i = n - 1; i >= 0; i--) {
        int w = hint_width(ui, hints[static_cast<size_t>(i)]);
        x -= w;
        hint_draw(ui, hints[static_cast<size_t>(i)], x, y);
        x -= kHintGap;
    }
}


// ---------------------------------------------------------------------------------------------
// Entitlement badges, cards, focus chips
// ---------------------------------------------------------------------------------------------
std::string badge_label(const Badges &b) {
    if (!b.cloud_playable) return T("Unavailable");
    if (b.game_pass) return T("Game Pass");
    if (b.early_access) return T("Early access");
    if (b.owned) return T("Owned");
    if (b.free_to_play) return T("Free to play");
    return "";
}

int badge_chip(Ui &ui, const std::string &label, int x, int y, int h = scaled(24)) {
    if (label.empty()) return 0;
    const int fs = kTypeBadge;
    const int w = std::max(scaled(40), ui.measure(label, fs, Weight::Bold) + scaled(14));
    ui.rounded(x, y, w, h, scaled(5), Color{255, 255, 255, 245});
    ui.text(label, x + w / 2, vcenter(ui, y, h, fs, Weight::Bold), fs, Color{17, 18, 19}, Weight::Bold,
            Align::Center);
    return w;
}

int fit_optional(Ui &ui, const std::string &primary, const char *fallback, int x, int y, int size, int min_size,
                 int max_w, Color c, Weight w, Align a = Align::Left) {
    if (!primary.empty()) return fit_text(ui, primary, x, y, size, min_size, max_w, c, w, a);
    return fit_text(ui, std::string(T(fallback)), x, y, size, min_size, max_w, c, w, a);
}

int play_chip(Ui &ui, int x, int y, int h = scaled(34)) {
    const int fs = kTypeSmall;
    const char *label = T("Play");
    const int tw = ui.measure(label, fs, Weight::Bold);
    const int icon = scaled(13);
    const int pad = scaled(14);
    const int gap = scaled(6);
    const int w = pad + icon + gap + tw + pad;
    ui.rounded(x, y, w, h, h / 2, kAccent);
    ui.icon(Icon::Play, x + pad + icon / 2, y + h / 2, icon, kAccentInk);
    ui.text(label, x + pad + icon + gap, vcenter(ui, y, h, fs, Weight::Bold), fs, kAccentInk, Weight::Bold);
    return w;
}

void art_rounded(Ui &ui, SDL_Texture *tex, int x, int y, int w, int h, int r, Color mask_bg, Icon fallback) {
    if (w <= 0 || h <= 0) return;
    ui.rounded(x, y, w, h, r, kSurfaceRaised);
    if (tex) {
        ui.image_cover(tex, x, y, w, h);
        ui.mask_corners(x, y, w, h, r, mask_bg);
        return;
    }
    ui.gradient(x, y, w, h, Color{58, 64, 74, 255}, Color{25, 28, 34, 255}, false);
    ui.mask_corners(x, y, w, h, r, mask_bg);
    ui.icon(fallback, x + w / 2, y + h / 2, std::min(w, h) * 26 / 100, Color{190, 196, 206, 200});
}

// ---------------------------------------------------------------------------------------------
// Confirmation modal and global shell overlays
// ---------------------------------------------------------------------------------------------
struct ModalDialogSpec {
    std::string title;
    std::string body;
    std::string primary;
    std::string secondary;  // empty = single centered primary button
    Icon icon = Icon::Info;
    Color icon_color = kAccent;
    bool primary_danger = false;
    bool spinner = false;
};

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
    soft_shadow(ui, x, y, w, h, 160);
    ui.rounded(x, y, w, h, kRadiusSheet, kSurface);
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
        std::vector<std::string> lines;
        if (ui.measure(label, fs, Weight::Bold) <= bw - 2 * pad) {
            lines.push_back(label);
        } else {
            fs = kTypeSmall;
            lines = wrap_lines(ui, label, fs, bw - 2 * pad, Weight::Bold);
            if (lines.size() > 2 || wrap_height(ui, lines, fs, scaled(1), Weight::Bold) > bh - scaled(8)) {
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

struct PowerInfo {
    const char *label;
    Color color;
};

PowerInfo pretty_power(ConsoleStatus status) {
    if (status == ConsoleStatus::Online) return {T("Online"), kOnline};
    if (status == ConsoleStatus::Standby) return {T("Standby"), kWarning};
    return {T("Offline"), kTextMuted};
}

void status_dot(Ui &ui, Color c, int cx, int cy, int r = scaled(4)) {
    ui.rounded(cx - r, cy - r, r * 2, r * 2, r, c);
}

void draw_guide_overlay(Ui &ui, const Shell &sh) {
    const int W = ui.width(), H = ui.height();
    ui.fill(0, 0, W, H, Color{6, 7, 9, 168});
    const int px = kGuideX, py = kGuideY, pw = kGuideW, ph = kGuideH;
    const int pad = kGuidePad;
    soft_shadow(ui, px, py, pw, ph, 170);
    ui.rounded(px, py, pw, ph, kRadiusSheet, kOverlay);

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

void draw_profile_overlay(Ui &ui, const Shell &sh, bool interactive) {
    const int W = ui.width(), H = ui.height();
    const int pad = kProfilePad;
    if (interactive) ui.fill(0, 0, W, H, kScrimLight);
    const int pw = std::min(kProfileW, std::max(scaled(240), W - scaled(32)));
    const int px = std::max(scaled(16), W - kProfileRight - pw);
    const int py = std::min(kProfileTop, std::max(scaled(16), H - scaled(180)));
    const int rows_y = py + kProfileHeaderH, row_h = kProfileRowH, row_gap = kProfileRowGap;
    const int visible_cap = std::max(1, (H - rows_y - pad + row_gap) / (row_h + row_gap));
    const int visible = std::min(profile_focus::kCount, visible_cap);
    const int focus = std::clamp(sh.overlay_focus, 0, profile_focus::kCount - 1);
    const int start = std::clamp(focus - visible + 1, 0, profile_focus::kCount - visible);
    const int ph = std::min(H - py - pad,
                            kProfileHeaderH + visible * row_h + (visible - 1) * row_gap + pad);
    if (interactive) ui.hover(hit::kProfileDismiss, 0, 0, W, H);
    soft_shadow(ui, px, py, pw, ph, 150);
    ui.rounded(px, py, pw, ph, scaled(18), kBase);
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
    ui.rounded(ax + av - scaled(16), ay + av - scaled(16), scaled(16), scaled(16), scaled(8), kBase);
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

void draw_shell_overlay(Ui &ui, const Shell &sh, double t) {
    (void)t;
    if (sh.confirm != kConfirmNone) {
        if (sh.overlay == Overlay::Profile) {
            ui.set_hover_enabled(false);
            draw_profile_overlay(ui, sh, false);
            ui.set_hover_enabled(true);
        } else if (sh.overlay == Overlay::Guide) {
            ui.set_hover_enabled(false);
            draw_guide_overlay(ui, sh);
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
        draw_guide_overlay(ui, sh);
        const Hint hints[] = {{ok, "Select"}, {back, "Close"}};
        footer_hints(ui, hints, 2, false);
    } else if (sh.overlay == Overlay::Profile) {
        draw_profile_overlay(ui, sh, true);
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


// ---------------------------------------------------------------------------------------------
// Home: full-bleed hero, "Jump back in" portrait cards, lower landscape tiles
// ---------------------------------------------------------------------------------------------
int hero_index(const Home &h) {
    const int n = static_cast<int>(h.titles.size());
    if (n > 0) {
        if (h.focus >= 1 && h.focus <= n) return h.focus - 1;
        if (h.focus == -4 && h.consoles.empty() && !h.featured.empty()) return -1;
        int idx = std::clamp(h.saved_jump_focus - 1, 0, n - 1);
        return idx;
    }
    return -1;
}

const TitleTile *hero_tile(const Home &h) {
    if (h.focus == -4 && h.consoles.empty() && !h.featured.empty())
        return &h.featured[static_cast<size_t>(std::clamp(h.lower_focus, 0,
                                                           static_cast<int>(h.featured.size()) - 1))];
    int idx = hero_index(h);
    if (idx >= 0 && idx < static_cast<int>(h.titles.size())) return &h.titles[static_cast<size_t>(idx)];
    return nullptr;
}

void home_status_icon(Ui &ui, int right_x, int bottom_y, bool cloud_playable) {
    const int s = scaled(22);
    const int x = right_x - s, y = bottom_y - s;
    ui.rounded(x, y, s, s, s / 2, Color{0, 0, 0, 118});
    ui.icon(cloud_playable ? Icon::Controller : Icon::Warning, x + s / 2, y + s / 2, scaled(12),
            Color{255, 255, 255, 228});
}

void home_jump_card(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                    Color base_bg) {
    const int lift = focused ? scaled(8) : (hovered ? scaled(4) : 0);
    const int grow = focused ? scaled(6) : (hovered ? scaled(3) : 0);
    const int cx = x - grow, cy = y - lift, cw = w + grow * 2, ch = h + grow * 2;
    const int r = kHomeCardRadius + (focused ? 2 : 0);
    if (focused)
        ui.glow(cx + cw / 2, cy + ch / 2 + scaled(6), cw * 68 / 100, ch * 68 / 100, Color{0, 0, 0, 130});
    art_rounded(ui, t.art, cx, cy, cw, ch, r, base_bg, Icon::Cloud);
    const std::string bl = badge_label(t.badges);
    const int pad = scaled(12);
    const int badge_h = scaled(24);
    if (!bl.empty()) badge_chip(ui, bl, cx + pad, cy + ch - pad - badge_h, badge_h);
    home_status_icon(ui, cx + cw - pad, cy + ch - pad, t.badges.cloud_playable);
    if (focused && t.badges.cloud_playable) play_chip(ui, cx + pad, cy + pad, scaled(34));
}

void console_tile(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, bool focused, bool hovered,
                  Color base_bg) {
    const int lift = focused ? scaled(8) : (hovered ? scaled(4) : 0);
    const int grow = focused ? scaled(6) : (hovered ? scaled(3) : 0);
    const int cx = x - grow, cy = y - lift, cw = w + grow * 2, ch = h + grow * 2;
    const int r = kHomeCardRadius + (focused ? 2 : 0);
    const int art_h = std::max(scaled(40), ch - kLowerFooterH);
    if (focused)
        ui.glow(cx + cw / 2, cy + ch / 2 + scaled(6), cw * 64 / 100, ch * 70 / 100, Color{0, 0, 0, 134});
    ui.rounded(cx, cy, cw, ch, r, kSurface);
    ui.gradient(cx, cy, cw, art_h, Color{48, 52, 59, 255}, Color{27, 29, 34, 255}, false);
    const int icon_sz = w > kJumpCardW + scaled(40) ? scaled(148) : scaled(88);
    ui.icon(console_type_icon(c.type), cx + cw / 2, cy + art_h / 2, icon_sz, focused ? kText : kTextSoft);
    const int footer_y = cy + art_h;
    ui.fill(cx, footer_y, cw, ch - art_h, kSurfaceRaised);
    const PowerInfo pi = pretty_power(c.status);
    status_dot(ui, pi.color, cx + cw - scaled(20), footer_y + scaled(24), scaled(4));
    fit_optional(ui, c.name, "Xbox console", cx + scaled(16), footer_y + scaled(10), scaled(19), scaled(14),
                 cw - scaled(48), kText, Weight::Bold);
    fit_text(ui, console_type_label(c.type), cx + scaled(16), footer_y + scaled(38), scaled(16), scaled(12),
             cw - scaled(32), kTextMuted, Weight::Regular);
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (focused) play_chip(ui, cx + scaled(12), cy + scaled(12), scaled(34));
}

void featured_tile(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered,
                   Color base_bg) {
    const int lift = focused ? scaled(8) : (hovered ? scaled(4) : 0);
    const int grow = focused ? scaled(6) : (hovered ? scaled(3) : 0);
    const int cx = x - grow, cy = y - lift, cw = w + grow * 2, ch = h + grow * 2;
    const int r = kHomeCardRadius + (focused ? 2 : 0);
    const int art_h = std::max(scaled(40), ch - kLowerFooterH);
    if (focused)
        ui.glow(cx + cw / 2, cy + ch / 2 + scaled(6), cw * 62 / 100, ch * 70 / 100, Color{0, 0, 0, 134});
    ui.rounded(cx, cy, cw, ch, r, kSurface);
    if (t.hero_art) {
        ui.image_cover(t.hero_art, cx, cy, cw, art_h);
    } else {
        ui.gradient(cx, cy, cw, art_h, Color{50, 54, 62, 255}, Color{24, 26, 31, 255}, false);
        if (t.art) {
            const int th = std::max(scaled(40), art_h - scaled(28));
            const int tw = std::min(th * 2 / 3, cw - scaled(40));
            const int ax = cx + (cw - tw) / 2, ay = cy + (art_h - th) / 2;
            const int fp = scaled(6);
            ui.rounded(ax - fp, ay - fp, tw + 2 * fp, th + 2 * fp, kRadiusSm, kSurfaceRaised);
            art_rounded(ui, t.art, ax, ay, tw, th, kRadiusXs, kSurfaceRaised, Icon::Cloud);
        } else {
            ui.icon(Icon::Cloud, cx + cw / 2, cy + art_h / 2, std::min(cw, art_h) * 26 / 100, kTextMuted);
        }
    }
    const std::string bl = badge_label(t.badges);
    const int pad = scaled(12);
    const int badge_h = scaled(24);
    if (!bl.empty()) badge_chip(ui, bl, cx + pad, cy + art_h - pad - badge_h, badge_h);
    home_status_icon(ui, cx + cw - pad, cy + art_h - pad, t.badges.cloud_playable);
    const int footer_y = cy + art_h;
    ui.fill(cx, footer_y, cw, ch - art_h, kSurfaceRaised);
    fit_optional(ui, t.name, "Cloud game", cx + scaled(16),
                 vcenter(ui, footer_y, ch - art_h, scaled(19), Weight::Bold), scaled(19), scaled(14),
                 cw - scaled(32), kText, Weight::Bold);
    ui.mask_corners(cx, cy, cw, ch, r, base_bg);
    if (focused && t.badges.cloud_playable) play_chip(ui, cx + pad, cy + pad, scaled(34));
}

void empty_panel(Ui &ui, Icon icon, const char *title, const char *line, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    ui.rounded(x, y, w, h, kRadiusPanel, alpha(kSurface, 210));
    const int cy = y + h / 2;
    ui.icon(icon, x + w / 2, cy - scaled(56), scaled(44), kTextMuted);
    fit_text(ui, T(title), x + w / 2, cy - scaled(14), kTypeSection, scaled(20), w - scaled(100), kText,
             Weight::Bold, Align::Center);
    draw_wrapped(ui, T(line), x + w / 2, cy + scaled(30), scaled(19), std::min(w - scaled(140), scaled(820)),
                 scaled(4), kTextMuted, Weight::Regular, Align::Center, 2);
}

void home_contents(Ui &ui, const Home &h, const Shell &sh, bool draw_hints) {
    (void)draw_hints;  // Reference Home is an uncluttered canvas; overlays keep their own hints.
    const int W = ui.width(), H = ui.height();
    const int M = kHomeMargin;
    const int cw = W - 2 * M;

    // Backdrop: full-bleed 16:9 hero fading to base before the heading row.
    const TitleTile *hero = hero_tile(h);
    SDL_Texture *bg_art = hero ? hero->hero_art : nullptr;
    const int hero_fade_y = kJumpHeadingY + scaled(22);
    if (bg_art) {
        ui.image_cover(bg_art, 0, 0, W, H);
        ui.gradient(0, scaled(140), W, hero_fade_y - scaled(140), alpha(kBase, 0), kBase, false);
        ui.fill(0, hero_fade_y, W, H - hero_fade_y, kBase);
    } else {
        ui.clear(kBase);
    }

    draw_header(ui, sh, 1);

    const int titles_n = static_cast<int>(h.titles.size());
    const bool has_consoles = !h.consoles.empty();
    const bool has_featured = !h.featured.empty();
    const int lower_n = has_consoles ? static_cast<int>(h.consoles.size())
                                     : (has_featured ? static_cast<int>(h.featured.size()) : 0);
    const int jump_focus_idx = (h.focus >= 1 && h.focus <= titles_n) ? h.focus - 1 : -1;
    const int saved_idx = std::clamp(std::max(1, h.saved_jump_focus) - 1, 0, std::max(0, titles_n - 1));
    const int page = (jump_focus_idx >= 0 ? jump_focus_idx : saved_idx) / kJumpPerPage;

    if (titles_n == 0 && lower_n == 0) {
        empty_panel(ui, Icon::Cloud, "Nothing here yet", "Cloud games and consoles will appear here.", M,
                    kJumpCardsY, cw, kJumpCardH);
        return;
    }

    // Jump back in: square art-only cards in the shared five-column grid with symmetric gutters.
    ui.text(T("Jump back in"), M, kJumpHeadingY, kTypeHeading, kText, Weight::Bold);
    const int card_y = kJumpCardsY;
    if (titles_n == 0) {
        empty_panel(ui, Icon::Cloud, "No recently played games", "Play a cloud game and it will appear here.", M,
                    card_y, cw, kJumpCardH);
    } else {
        const int start = page * kJumpPerPage;
        const int end = std::min(titles_n, start + kJumpPerPage);
        int focus_local = -1;
        for (int i = start; i < end; i++) {
            const int col = i - start;
            const int x = M + col * (kJumpCardW + kJumpGap);
            const bool focused = h.focus >= 1 && jump_focus_idx == i;
            if (focused) {
                focus_local = col;
                continue;
            }
            const bool hov = ui.hover(hit::kTitleBase + i, x, card_y, kJumpCardW, kJumpCardH);
            home_jump_card(ui, h.titles[static_cast<size_t>(i)], x, card_y, kJumpCardW, kJumpCardH, false, hov,
                           kBase);
        }
        if (focus_local >= 0) {
            const int i = start + focus_local;
            const int x = M + focus_local * (kJumpCardW + kJumpGap);
            ui.hover(hit::kTitleBase + i, x, card_y, kJumpCardW, kJumpCardH);
            home_jump_card(ui, h.titles[static_cast<size_t>(i)], x, card_y, kJumpCardW, kJumpCardH, true, false,
                           kBase);
        }
    }

    if (lower_n <= 0) return;

    // Lower row: one double-width primary card plus up to three single cards in the same grid.
    ui.text(has_consoles ? T("Your consoles") : T("Play with Game Pass"), M, kLowerHeadingY, kTypeHeading, kText,
            Weight::Bold);
    const int tile_y = kLowerTilesY;
    const int lp = std::max(0, h.lower_focus) / kLowerPerPage;
    const int lstart = lp * kLowerPerPage;
    const int lend = std::min(lower_n, lstart + kLowerPerPage);
    int focus_local = -1;
    for (int i = lstart; i < lend; i++) {
        const int local = i - lstart;
        const int col = local == 0 ? 0 : local + 1;
        const int w = local == 0 ? (kJumpCardW * 2 + kJumpGap) : kJumpCardW;
        const int x = M + col * (kJumpCardW + kJumpGap);
        const bool focused = h.focus == -4 && h.lower_focus == i;
        if (focused) {
            focus_local = local;
            continue;
        }
        const bool hov = ui.hover(hit::kConsoleCardBase + i, x, tile_y, w, kLowerTileH);
        if (has_consoles)
            console_tile(ui, h.consoles[static_cast<size_t>(i)], x, tile_y, w, kLowerTileH, false, hov, kBase);
        else
            featured_tile(ui, h.featured[static_cast<size_t>(i)], x, tile_y, w, kLowerTileH, false, hov, kBase);
    }
    if (focus_local >= 0) {
        const int i = lstart + focus_local;
        const int col = focus_local == 0 ? 0 : focus_local + 1;
        const int w = focus_local == 0 ? (kJumpCardW * 2 + kJumpGap) : kJumpCardW;
        const int x = M + col * (kJumpCardW + kJumpGap);
        ui.hover(hit::kConsoleCardBase + i, x, tile_y, w, kLowerTileH);
        if (has_consoles)
            console_tile(ui, h.consoles[static_cast<size_t>(i)], x, tile_y, w, kLowerTileH, true, false, kBase);
        else
            featured_tile(ui, h.featured[static_cast<size_t>(i)], x, tile_y, w, kLowerTileH, true, false, kBase);
    }
}

void home(Ui &ui, const Home &h, const Shell &sh, bool pip) {
    (void)pip;
    const bool modal = sh.overlay != Overlay::None || sh.confirm != kConfirmNone;
    if (modal) ui.set_hover_enabled(false);
    home_contents(ui, h, sh, !modal);
    if (modal) {
        ui.set_hover_enabled(true);
        draw_shell_overlay(ui, sh, 0);
    }
}

// ---------------------------------------------------------------------------------------------
// Library: Home-style grid with inline search, on-screen keyboard overlay and multi-select facets
// ---------------------------------------------------------------------------------------------
int library_visible_rows(int screen_h, bool keyboard_open) {
    const int footer_bottom = screen_h - kLibraryFooterSafe;
    const int keyboard_bottom = screen_h - kHintBottom - kHintKeyH - kLibraryKeyboardGap - kLibraryKeyboardH -
                                scaled(16);
    const int bottom = keyboard_open ? std::min(footer_bottom, keyboard_bottom) : footer_bottom;
    const int usable = bottom - kLibraryGridY + kLibraryGapY;
    return std::max(1, usable / kLibraryRowPitch);
}

const char *library_filter_name(int f) {
    static const char *const names[] = {"Recently played", "All games", "Game Pass", "Cloud gaming",
                                        "Free to play", "Owned"};
    return T(names[std::clamp(f, 0, 5)]);
}

CatalogFilterMask library_filter_bit(int facet) {
    switch (facet) {
        case 0: return catalog_filter::kRecent;
        case 2: return catalog_filter::kGamePass;
        case 3: return catalog_filter::kCloudPlayable;
        case 4: return catalog_filter::kFreeToPlay;
        case 5: return catalog_filter::kOwned;
        default: return catalog_filter::kAll;
    }
}

bool library_filter_selected(const LibraryState &l, int facet) {
    if (facet == 1) return l.filters == catalog_filter::kAll;
    return (l.filters & library_filter_bit(facet)) != 0;
}

void draw_keyboard_panel(Ui &ui, int key_focus, int x, int y, int w, int h) {
    static const auto rows = keyboard_rows();
    auto mult = [](const std::string &key) {
        if (key == "SPACE") return 300;
        if (key == "CLEAR" || key == "SEARCH") return 190;
        if (key == "DEL") return 150;
        return 100;
    };
    auto pretty_key = [](const std::string &key) {
        if (key == "SPACE") return std::string(T("Space"));
        if (key == "CLEAR") return std::string(T("Clear"));
        if (key == "SEARCH") return std::string(T("Search"));
        if (key == "DEL") return std::string(T("Del"));
        return key;
    };
    soft_shadow(ui, x, y, w, h, 160);
    ui.rounded(x, y, w, h, kRadiusSheet, kSurface);
    const int pad = kKeyboardPad, gap = kKeyboardGap;
    const int kh = std::max(scaled(40), (h - 2 * pad - (static_cast<int>(rows.size()) - 1) * gap) /
                                             static_cast<int>(rows.size()));
    const int inner_w = w - 2 * pad;
    double limit = 1e9;
    for (const auto &row : rows) {
        double units = 0;
        for (const auto &key : row) units += mult(key) / 100.0;
        const int gaps = (static_cast<int>(row.size()) - 1) * gap;
        limit = std::min(limit, (inner_w - gaps) / units);
    }
    const int unit = std::max(scaled(34), static_cast<int>(std::floor(limit)));
    const int rows_h = static_cast<int>(rows.size()) * kh + (static_cast<int>(rows.size()) - 1) * gap;
    int flat = 0;
    int ky = y + (h - rows_h) / 2;
    for (const auto &row : rows) {
        int row_w = 0;
        for (const auto &key : row) row_w += unit * mult(key) / 100;
        row_w += (static_cast<int>(row.size()) - 1) * gap;
        int kx = x + (w - row_w) / 2;
        for (const auto &key : row) {
            const int kw = unit * mult(key) / 100;
            const bool focused = key_focus == flat;
            const bool hov = ui.hover(hit::kKeyboardBase + flat, kx, ky, kw, kh);
            const bool word = key.size() > 1;
            if (focused) ui.rounded(kx, ky, kw, kh, kRadiusMd, kText);
            else if (hov) ui.rounded(kx, ky, kw, kh, kRadiusMd, kButtonHover);
            else ui.rounded(kx, ky, kw, kh, kRadiusMd, kSurfaceRaised);
            const std::string shown = pretty_key(key);
            const Color tc = focused ? Color{17, 18, 19} : kText;
            if (word) {
                fit_text(ui, shown, kx + kw / 2, vcenter(ui, ky, kh, scaled(20), Weight::Regular), scaled(20),
                         scaled(14), kw - scaled(12), tc, focused ? Weight::Bold : Weight::Regular,
                         Align::Center);
            } else {
                ui.text(shown, kx + kw / 2, vcenter(ui, ky, kh, scaled(27), Weight::Regular), scaled(27), tc,
                        focused ? Weight::Bold : Weight::Regular, Align::Center);
            }
            kx += kw + gap;
            flat++;
        }
        ky += kh + gap;
    }
}

void library_contents(Ui &ui, const LibraryState &l, const Shell &sh, bool draw_hints) {
    const int W = ui.width(), H = ui.height();
    const int M = kHomeMargin;
    const int right = W - M;
    const int cw = right - M;
    stage_bg(ui);
    draw_header(ui, sh, 3);

    ui.text(T("Library"), M, kPageTitleY, kTypeTitle, kText, Weight::Bold);
    const int n = static_cast<int>(l.titles.size());
    {
        char meta[64];
        snprintf(meta, sizeof meta, "%d %s", n, T("Games"));
        ui.text(meta, right,
                vcenter(ui, kPageTitleY, ui.line_height(kTypeTitle, Weight::Bold), kTypeSmall, Weight::Regular),
                kTypeSmall, kTextMuted, Weight::Regular, Align::Right);
    }

    // Inline search field (query retained across screen changes; keyboard opens as an overlay).
    const int sy = kLibrarySearchY, shh = kLibrarySearchH;
    const int sw = std::min(cw, kLibrarySearchW);
    const bool search_active = !sh.header_focused && (l.focus == kLibraryFocusSearch || l.keyboard_open);
    const bool hov_search = ui.hover(hit::kSearchField, M, sy, sw, shh);
    ui.rounded(M, sy, sw, shh, kRadiusPill, search_active ? kText : (hov_search ? kPill : kSurfaceRaised));
    const Color sicon = search_active ? Color{17, 18, 19} : kTextMuted;
    ui.icon(Icon::Search, M + scaled(30), sy + shh / 2, scaled(23), sicon);
    const int qx = M + scaled(62);
    const int clear_s = scaled(34), clear_x = M + sw - scaled(14) - clear_s, clear_y = sy + (shh - clear_s) / 2;
    const int qmax = std::max(scaled(80), clear_x - scaled(12) - qx);
    const int cursor_y = sy + scaled(17), cursor_h = shh - 2 * scaled(17);
    const Color qc = search_active ? Color{17, 18, 19} : (l.query.empty() ? kTextMuted : kText);
    if (l.query.empty()) {
        ui.text(T("Search games"), qx, vcenter(ui, sy, shh, scaled(24), Weight::Regular), scaled(24),
                search_active ? Color{17, 18, 19, 145} : kTextMuted, Weight::Regular);
        if (search_active) ui.fill(qx, cursor_y, 2, cursor_h, qc);
    } else {
        const int qw = fit_text(ui, l.query, qx, vcenter(ui, sy, shh, kTypeSearch, Weight::Regular), kTypeSearch,
                                scaled(18), qmax, qc, Weight::Regular);
        if (search_active)
            ui.fill(std::min(qx + qw + scaled(5), M + sw - scaled(64)), cursor_y, 2, cursor_h, qc);
    }
    if (!l.query.empty()) {
        const bool hov_clear = ui.hover(hit::kSearchClear, clear_x, clear_y, clear_s, clear_s);
        const Color cbg = search_active ? Color{17, 18, 19, 30} : (hov_clear ? kButtonHover : kPill);
        ui.rounded(clear_x, clear_y, clear_s, clear_s, clear_s / 2, cbg);
        ui.icon(Icon::Close, clear_x + clear_s / 2, clear_y + clear_s / 2, scaled(14),
                search_active ? Color{17, 18, 19} : (hov_clear ? kText : kTextSoft));
    }

    // Multi-select facet chips: selected fills are white; focus uses lift/glow, never a border/line.
    const int fy = kLibraryFilterY, fh = kLibraryFilterH, fgap = scaled(8), fs = kTypeSmall, fpad = scaled(16);
    const int count_gap = scaled(8), count_fs = scaled(15), grow = scaled(3);
    int fx = M;
    for (int i = 0; i < 6; i++) {
        char count[16] = {};
        if (l.facet_counts[i] > 0) snprintf(count, sizeof count, "%d", l.facet_counts[i]);
        const bool sel = library_filter_selected(l, i);
        const bool focused = !sh.header_focused && l.focus == kLibraryFocusFilters && l.filter_cursor == i;
        const char *label = library_filter_name(i);
        const int label_w = ui.measure(label, fs, sel ? Weight::Bold : Weight::Regular);
        const int count_w = count[0] ? count_gap + ui.measure(count, count_fs, Weight::Regular) : 0;
        const int w = std::max(scaled(76), fpad + label_w + count_w + fpad);
        const bool hov = ui.hover(hit::kFilterBase + i, fx, fy, w, fh);
        if (focused)
            ui.glow(fx + w / 2, fy + fh / 2 + scaled(4), w * 72 / 100, fh * 160 / 100, Color{0, 0, 0, 150});
        const Color bg = sel ? kText : (focused ? kPill : (hov ? kPillHover : kSurfaceRaised));
        const int gx = focused ? fx - grow : fx, gy = focused ? fy - grow : fy;
        const int gw = focused ? w + 2 * grow : w, gh = focused ? fh + 2 * grow : fh;
        ui.rounded(gx, gy, gw, gh, kRadiusPill, bg);
        const Color tc = sel ? Color{17, 18, 19} : (focused || hov ? kText : kTextSoft);
        ui.text(label, fx + fpad, vcenter(ui, fy, fh, fs, sel ? Weight::Bold : Weight::Regular), fs, tc,
                sel ? Weight::Bold : Weight::Regular);
        if (count[0]) {
            ui.text(count, fx + w - fpad, vcenter(ui, fy, fh, count_fs, Weight::Regular), count_fs,
                    sel ? Color{17, 18, 19, 160} : (focused ? kTextSoft : kTextMuted), Weight::Regular,
                    Align::Right);
        }
        fx += w + fgap;
    }

    const int focus_idx = (l.focus >= 1 && l.focus <= n) ? l.focus - 1 : -1;
    const int saved = std::clamp(std::max(1, l.saved_focus) - 1, 0, std::max(0, n - 1));
    const int visible_rows = library_visible_rows(H, l.keyboard_open);
    if (n == 0) {
        const bool searching = !l.query.empty();
        empty_panel(ui, searching ? Icon::Search : Icon::Cloud, searching ? "No matches" : "No games here",
                    searching ? "Try another search or filter." : "Try another filter.", M, kLibraryGridY, cw,
                    scaled(320));
    } else {
        const int scroll_row =
            l.keyboard_open
                ? 0
                : application::grid_scroll_row_for_focus(l.scroll_row, focus_idx >= 0 ? focus_idx : saved, n,
                                                         kLibraryColumns, visible_rows);
        const int start = scroll_row * kLibraryColumns;
        const int end = std::min(n, start + visible_rows * kLibraryColumns);
        const bool cards_interactive = !l.keyboard_open;
        int focus_local = -1;
        for (int i = start; i < end; i++) {
            const int row = i / kLibraryColumns;
            const int col = i % kLibraryColumns;
            const int x = M + col * (kLibraryCardW + kLibraryGapX);
            const int y = kLibraryGridY + (row - scroll_row) * kLibraryRowPitch;
            const bool focused = focus_idx == i && cards_interactive;
            if (focused) {
                focus_local = i;
                continue;
            }
            const bool hov = cards_interactive && ui.hover(hit::kTitleBase + i, x, y, kLibraryCardW, kLibraryCardH);
            home_jump_card(ui, l.titles[static_cast<size_t>(i)], x, y, kLibraryCardW, kLibraryCardH, false, hov,
                           kBase);
        }
        if (focus_local >= 0) {
            const int row = focus_local / kLibraryColumns;
            const int col = focus_local % kLibraryColumns;
            const int x = M + col * (kLibraryCardW + kLibraryGapX);
            const int y = kLibraryGridY + (row - scroll_row) * kLibraryRowPitch;
            ui.hover(hit::kTitleBase + focus_local, x, y, kLibraryCardW, kLibraryCardH);
            home_jump_card(ui, l.titles[static_cast<size_t>(focus_local)], x, y, kLibraryCardW, kLibraryCardH, true,
                           false, kBase);
        }
    }

    if (l.keyboard_open) {
        const int kh = kLibraryKeyboardH;
        const int ky = H - kHintBottom - kHintKeyH - kLibraryKeyboardGap - kh;
        const int fade_top = ky - scaled(24);
        ui.gradient(0, fade_top, W, H - fade_top, alpha(kStage, 0), alpha(kStage, 232), false);
        draw_keyboard_panel(ui, l.key_focus, M, ky, cw, kh);
    }

    if (draw_hints) {
        Hint hints[7];
        int hn = 0;
        const char *ok = sh.hint_pad ? "A" : "OK";
        const char *back = sh.hint_pad ? "B" : "BACK";
        const char *tab_key = sh.hint_pad ? "LB / RB" : "CH+ / CH-";
        if (sh.header_focused) {
            hints[hn++] = {ok, "Select"};
            hints[hn++] = {"LEFT / RIGHT", "Switch"};
            hints[hn++] = {"DOWN", "Search"};
            hints[hn++] = {back, "Back"};
        } else if (l.keyboard_open) {
            hints[hn++] = {ok, "Type"};
            hints[hn++] = {"LEFT / RIGHT", "Move"};
            hints[hn++] = {"UP / DOWN", "Move"};
            hints[hn++] = {back, "Close"};
        } else if (l.focus == kLibraryFocusSearch) {
            hints[hn++] = {ok, "Type"};
            hints[hn++] = {"DOWN", "Filters"};
            hints[hn++] = {tab_key, "Tabs"};
            hints[hn++] = {back, l.query.empty() ? "Back" : "Clear"};
        } else if (l.focus == kLibraryFocusFilters) {
            hints[hn++] = {ok, "Confirm"};
            hints[hn++] = {"LEFT / RIGHT", "Filter"};
            hints[hn++] = {"DOWN", "Games"};
            hints[hn++] = {tab_key, "Tabs"};
            hints[hn++] = {back, "Back"};
        } else {
            hints[hn++] = {ok, "Play"};
            hints[hn++] = {"UP / DOWN", "Scroll"};
            hints[hn++] = {"LEFT / RIGHT", "Browse"};
            hints[hn++] = {"UP", "Filters"};
            hints[hn++] = {sh.hint_pad ? "LB / RB" : "PAGE UP / PAGE DOWN", "Page"};
            hints[hn++] = {back, "Back"};
        }
        footer_hints(ui, hints, hn);
    }
}

void library(Ui &ui, const LibraryState &l, const Shell &sh, bool pip) {
    (void)pip;
    const bool modal = sh.overlay != Overlay::None || sh.confirm != kConfirmNone;
    if (modal) ui.set_hover_enabled(false);
    library_contents(ui, l, sh, !modal);
    if (modal) {
        ui.set_hover_enabled(true);
        draw_shell_overlay(ui, sh, 0);
    }
}

// ---------------------------------------------------------------------------------------------
// Consoles: wide Remote Play cards
// ---------------------------------------------------------------------------------------------
void console_card(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, bool focused, bool hovered,
                  Color base_bg) {
    const int lift = focused ? scaled(8) : (hovered ? scaled(4) : 0);
    const int grow = focused ? scaled(6) : (hovered ? scaled(3) : 0);
    const int cx = x - grow, cy = y - lift, cw = w + grow * 2, ch = h + grow * 2;
    if (focused)
        ui.glow(cx + cw / 2, cy + ch / 2 + scaled(8), cw * 62 / 100, ch * 72 / 100, Color{0, 0, 0, 140});
    ui.rounded(cx, cy, cw, ch, kRadiusPanel, focused ? kPill : kSurface);
    ui.gradient(cx, cy, cw, ch, Color{255, 255, 255, 12}, alpha(kShade, 0), false);
    ui.mask_corners(cx, cy, cw, ch, kRadiusPanel, base_bg);

    const int art_h = scaled(186);
    const int pad = scaled(20);
    const int ax = cx + pad, ay = cy + pad, aw = cw - 2 * pad;
    ui.rounded(ax, ay, aw, art_h, kRadiusTile, alpha(kBaseDeep, 235));
    ui.glow(ax + aw / 2, ay + art_h / 2, aw * 30 / 100, art_h * 46 / 100, Color{255, 255, 255, 16});
    ui.icon(console_type_icon(c.type), ax + aw / 2, ay + art_h / 2, scaled(92), focused ? kText : kTextSoft);

    const PowerInfo pi = pretty_power(c.status);
    const int pill_h = scaled(32), pill_pad = scaled(14), pill_dot = scaled(8), pill_gap = scaled(8);
    const int pill_fs = kTypeCaption;
    const int pill_w = 2 * pill_pad + pill_dot + pill_gap + ui.measure(pi.label, pill_fs, Weight::Regular);
    const int pill_x = ax + scaled(14), pill_y = ay + scaled(14);
    ui.rounded(pill_x, pill_y, pill_w, pill_h, pill_h / 2, alpha(kBase, 210));
    ui.rounded(pill_x + pill_pad, pill_y + (pill_h - pill_dot) / 2, pill_dot, pill_dot, pill_dot / 2, pi.color);
    ui.text(pi.label, pill_x + pill_pad + pill_dot + pill_gap, vcenter(ui, pill_y, pill_h, pill_fs, Weight::Regular),
            pill_fs, pi.color, Weight::Regular);

    const int tx = cx + scaled(24);
    fit_optional(ui, c.name, "Xbox console", tx, ay + art_h + scaled(16), scaled(28), scaled(19),
                 cw - scaled(48), kText, Weight::Bold);
    fit_text(ui, console_type_label(c.type), tx, ay + art_h + scaled(54), scaled(18), scaled(14), cw - scaled(48),
             kTextMuted, Weight::Regular);

    const int bh = scaled(48), bw = scaled(132), bx = cx + cw - scaled(24) - bw, by = cy + ch - scaled(22) - bh;
    const int label_fs = scaled(16);
    fit_text(ui, T("Remote play"), tx, vcenter(ui, by, bh, label_fs), label_fs, scaled(12),
             std::max(scaled(60), bx - scaled(16) - tx), kTextMuted, Weight::Regular);
    ui.rounded(bx, by, bw, bh, bh / 2, focused ? kAccent : kButton);
    const char *play = T("Play");
    const int play_fs = scaled(19);
    const int plw = ui.measure(play, play_fs, Weight::Bold);
    const int icon = scaled(14), gap = scaled(6);
    const int start = bx + (bw - (icon + gap + plw)) / 2;
    ui.icon(Icon::Play, start + icon / 2, by + bh / 2, icon, focused ? kAccentInk : kText);
    ui.text(play, start + icon + gap, vcenter(ui, by, bh, play_fs, Weight::Regular), play_fs,
            focused ? kAccentInk : kText, focused ? Weight::Bold : Weight::Regular);
}

void consoles_contents(Ui &ui, const ConsolesState &c, const Shell &sh, bool draw_hints) {
    const int W = ui.width();
    const int M = kMargin, right = W - M, cw = right - M;
    stage_bg(ui);
    draw_header(ui, sh, 2);

    ui.text(T("Consoles"), M, kPageTitleY, kTypeTitle, kText, Weight::Bold);
    ui.text(T("Play from your Xbox console on this TV."), M, kPageSubtitleY, scaled(20), kTextMuted,
            Weight::Regular);
    {
        char meta[64];
        snprintf(meta, sizeof meta, "%d %s", static_cast<int>(c.consoles.size()), T("Consoles"));
        ui.text(meta, right,
                vcenter(ui, kPageTitleY, ui.line_height(kTypeTitle, Weight::Bold), kTypeSmall, Weight::Regular),
                kTypeSmall, kTextMuted, Weight::Regular, Align::Right);
    }

    const int n = static_cast<int>(c.consoles.size());
    if (n == 0) {
        empty_panel(ui, Icon::Console, "No consoles found", "Enable Remote features on your Xbox.", M, kConsolesTop,
                    cw, scaled(420));
    } else {
        const int card_w = kConsolesCardW;
        const int card_h = kConsolesCardH;
        const int top = kConsolesTop;
        const int focus_idx = c.focus >= 0 ? c.focus : -1;
        const int saved = std::clamp(std::max(0, c.saved_focus), 0, n - 1);
        const int page = (focus_idx >= 0 ? focus_idx : saved) / kConsolesPerPage;
        const int start = page * kConsolesPerPage;
        const int end = std::min(n, start + kConsolesPerPage);
        int focus_local = -1;
        for (int i = start; i < end; i++) {
            const int col = i - start;
            const int x = M + col * (card_w + kConsolesGap);
            const bool focused = focus_idx == i;
            if (focused) {
                focus_local = col;
                continue;
            }
            const bool hov = ui.hover(hit::kConsoleCardBase + i, x, top, card_w, card_h);
            console_card(ui, c.consoles[static_cast<size_t>(i)], x, top, card_w, card_h, false, hov, kBase);
        }
        if (focus_local >= 0) {
            const int i = start + focus_local;
            const int x = M + focus_local * (card_w + kConsolesGap);
            ui.hover(hit::kConsoleCardBase + i, x, top, card_w, card_h);
            console_card(ui, c.consoles[static_cast<size_t>(i)], x, top, card_w, card_h, true, false, kBase);
        }
    }

    if (draw_hints) {
        Hint hints[5];
        int hn = 0;
        const char *ok = sh.hint_pad ? "A" : "OK";
        const char *back = sh.hint_pad ? "B" : "BACK";
        const char *tab_key = sh.hint_pad ? "LB / RB" : "CH+ / CH-";
        if (sh.header_focused) {
            hints[hn++] = {ok, "Select"};
            hints[hn++] = {"LEFT / RIGHT", "Switch"};
            if (n > 0) hints[hn++] = {"DOWN", "Consoles"};
            hints[hn++] = {back, "Back"};
        } else if (n == 0) {
            hints[hn++] = {back, "Back"};
        } else {
            hints[hn++] = {ok, "Play"};
            hints[hn++] = {"LEFT / RIGHT", "Console"};
            hints[hn++] = {"UP", "Header"};
            hints[hn++] = {tab_key, "Tabs"};
            hints[hn++] = {back, "Back"};
        }
        footer_hints(ui, hints, hn);
    }
}

void consoles(Ui &ui, const ConsolesState &c, const Shell &sh, bool pip) {
    (void)pip;
    const bool modal = sh.overlay != Overlay::None || sh.confirm != kConfirmNone;
    if (modal) ui.set_hover_enabled(false);
    consoles_contents(ui, c, sh, !modal);
    if (modal) {
        ui.set_hover_enabled(true);
        draw_shell_overlay(ui, sh, 0);
    }
}

// ---------------------------------------------------------------------------------------------
// Settings: floating rounded window over dimmed Home
// ---------------------------------------------------------------------------------------------
const char *setting_group_label(int group) {
    static const char *const names[] = {"Audio & video", "Streaming", "Input", "Account"};
    return T(names[std::clamp(group, 0, 3)]);
}


void draw_toggle(Ui &ui, int x, int y, bool on) {
    const int sw = scaled(48), sh = scaled(28);
    ui.rounded(x, y, sw, sh, sh / 2, on ? kAccent : kButton);
    const int knob = scaled(22);
    const int margin = (sh - knob) / 2;
    const int kx = on ? x + sw - knob - margin : x + margin;
    ui.rounded(kx, y + margin, knob, knob, knob / 2, kText);
}

struct SettingRowLayout {
    int index = -1;
    int y = 0;
    int h = 0;
    bool toggle = false;
    bool slider = false;
    SettingsRowColumns cols;
    std::vector<std::string> label_lines;
    std::vector<std::string> value_lines;
};

void settings_window(Ui &ui, const std::vector<SettingRow> &rows, const SettingsState &v, bool interactive) {
    const int W = ui.width(), H = ui.height();
    const int w = kSettingsW, h = kSettingsH;
    int x = (W - w) / 2;
    int y = (H - h) / 2;
    // With a live PiP window, center the Settings window in the space left of the dock so
    // neither the panel nor its help copy sits under the floating video.
    if (v.pip) {
        const int clear_left = pip_left(W);
        if (clear_left > w) x = (clear_left - w) / 2;
    }
    // When a toast is visible, lift the window clear of the stacked toast above the footer hints.
    if (v.toast_height > 0) {
        const int toast_bottom = H - kHintBottom - kHintKeyH - kToastBottomGap;
        const int toast_top = toast_bottom - v.toast_height;
        const int limit_y = toast_top - kSpace3 - h;
        y = std::max(scaled(12), std::min(y, limit_y));
    }
    const int lw = kSettingsLeftW;
    const int pad = kSettingsPad;
    soft_shadow(ui, x, y, w, h, 170);

    // Outer + left sidebar with a straight split.
    ui.rounded(x, y, w, h, kRadiusPanel, kBase);
    ui.rounded(x, y, lw, h, kRadiusPanel, kSidebar);
    ui.fill(x + lw - kRadiusPanel, y, kRadiusPanel, h, kSidebar);

    // Left: heading + categories. Full labels wrap onto a second line instead of truncating.
    const int heading_y = y + scaled(26);
    ui.text(T("Settings"), x + pad, heading_y, kTypePanel, kText, Weight::Bold);
    const int cat_inset = scaled(16);
    const int cat_y = y + scaled(84);
    const int cat_row_h = scaled(54), cat_gap = scaled(4);
    const int cat_text_pad = scaled(14);
    const int cat_lines_gap = scaled(3);
    for (int g = 0; g < kSettingCategories; g++) {
        const int ry = cat_y + g * (cat_row_h + cat_gap);
        const int rx = x + cat_inset, rw = lw - 2 * cat_inset;
        const bool selected = v.category == g;
        const bool focused = v.category_focus && selected;
        const bool hov = interactive && ui.hover(hit::kSettingCategoryBase + g, rx, ry, rw, cat_row_h);
        if (focused) ui.rounded(rx, ry, rw, cat_row_h, kRadiusSm + 2, kText);
        else if (selected) ui.rounded(rx, ry, rw, cat_row_h, kRadiusSm + 2, kPill);
        else if (hov) ui.rounded(rx, ry, rw, cat_row_h, kRadiusSm + 2, kPillHover);
        const Color tc = focused ? Color{17, 18, 19} : (selected || hov ? kText : kTextSoft);
        const Weight cat_weight = selected ? Weight::Bold : Weight::Regular;
        const auto cat_lines =
            wrap_lines(ui, setting_group_label(g), kTypeCard, rw - 2 * cat_text_pad, cat_weight);
        const int cat_h = wrap_height(ui, cat_lines, kTypeCard, cat_lines_gap, cat_weight);
        draw_text_lines(ui, cat_lines, rx + cat_text_pad, ry + (cat_row_h - cat_h) / 2, kTypeCard, cat_lines_gap,
                        tc, cat_weight);
    }

    // Right pane heading + close pill.
    const int rx0 = x + lw;
    const int rw = w - lw;
    const int close_s = scaled(46), close_x = x + w - pad - close_s, close_y = y + scaled(18);
    const bool hov_close = interactive && ui.hover(hit::kSettingClose, close_x, close_y, close_s, close_s);
    ui.rounded(close_x, close_y, close_s, close_s, kRadiusMd, hov_close ? kButtonHover : kButton);
    ui.icon(Icon::Close, close_x + close_s / 2, close_y + close_s / 2, scaled(17), kText);

    const int list_x = rx0 + pad, list_w = rw - 2 * pad;
    const int heading_max = list_w - close_s - scaled(16);
    const auto heading_lines =
        wrap_lines(ui, setting_group_label(v.category), kTypePanel, heading_max, Weight::Bold);
    const int heading_gap = scaled(3);
    draw_text_lines(ui, heading_lines, rx0 + pad, heading_y, kTypePanel, heading_gap, kText, Weight::Bold);

    // Rows for the active category use fixed shared columns: every slider track shares one x and
    // width, every readout right-aligns in the fixed value column, and labels wrap inside the
    // remaining label column. Row heights grow for wrapped text instead of truncating or shrinking.
    const int lx0 = list_x + kSettingsRowPadX, lx1 = list_x + list_w - kSettingsRowPadX;
    const int list_y = y + scaled(96);
    const int row_gap = kSettingRowGap;
    const int label_fs = kTypeCard;
    const int value_fs = kTypeValue;
    const int lines_gap = kSettingsLineGap;

    std::vector<SettingRowLayout> layout;
    layout.reserve(rows.size());
    int row_y = list_y;
    for (int i = 0; i < static_cast<int>(rows.size()); i++) {
        const SettingRow &row = rows[static_cast<size_t>(i)];
        if (row.group != v.category) continue;
        const bool focused = !v.category_focus && v.focus == i;
        const Weight label_weight = focused ? Weight::Bold : Weight::Regular;
        const bool toggle = row.toggle;
        const bool slider = !row.action && !toggle && row.value_index >= 0 && row.value_count > 1;
        const std::string label = T(row.label.c_str());
        const std::string value = T(row.value.c_str());

        SettingRowLayout item;
        item.index = i;
        item.toggle = toggle;
        item.slider = slider;
        item.cols = settings_row_columns(lx0, lx1, toggle, slider);
        item.label_lines = wrap_lines(ui, label, label_fs, item.cols.label_w, label_weight);
        item.value_lines = wrap_lines(ui, value, value_fs, item.cols.value_w, Weight::Regular);
        const int label_h = wrap_height(ui, item.label_lines, label_fs, lines_gap, label_weight);
        const int value_h = wrap_height(ui, item.value_lines, value_fs, lines_gap, Weight::Regular);
        const int control_h = toggle ? kSettingsToggleH
                                     : (slider ? std::max(kSettingsSliderH, kSettingsSliderThumb)
                                               : kSettingsActionIcon);
        const int content_h = std::max(label_h, std::max(value_h, control_h));
        item.h = std::max(kSettingsRowH, content_h + 2 * kSettingsRowPadY);
        item.y = row_y;
        row_y += item.h + row_gap;
        layout.push_back(std::move(item));
    }

    for (const auto &item : layout) {
        const SettingRow &row = rows[static_cast<size_t>(item.index)];
        const bool focused = !v.category_focus && v.focus == item.index;
        const bool hov = interactive && ui.hover(hit::kSettingRowBase + item.index, list_x, item.y, list_w, item.h);
        if (focused || hov)
            ui.rounded(list_x, item.y, list_w, item.h, kRadiusSm, focused ? kRowHighlight : kPillHover);
        const bool danger = row.label == "Sign out";
        const Weight label_weight = focused ? Weight::Bold : Weight::Regular;
        const Color label_color = focused || hov ? (danger ? kDangerText : kText) : kTextSoft;
        const int label_h = wrap_height(ui, item.label_lines, label_fs, lines_gap, label_weight);
        draw_text_lines(ui, item.label_lines, item.cols.label_x, item.y + (item.h - label_h) / 2, label_fs,
                        lines_gap, label_color, label_weight);
        const int value_h = wrap_height(ui, item.value_lines, value_fs, lines_gap, Weight::Regular);
        const int value_y = item.y + (item.h - value_h) / 2;
        const Color value_color =
            item.toggle ? (focused || hov ? kTextSoft : kTextMuted)
                        : (item.slider ? (focused || hov ? kText : kTextSoft)
                                       : (focused || hov ? (danger ? kDangerText : kText) : kTextMuted));
        draw_text_lines(ui, item.value_lines, item.cols.value_right, value_y, value_fs, lines_gap, value_color,
                        Weight::Regular, Align::Right);
        const int cy = item.y + item.h / 2;
        if (item.toggle) {
            draw_toggle(ui, item.cols.control_x, cy - kSettingsToggleH / 2, row.value == "On");
        } else if (item.slider) {
            const int th = kSettingsSliderH;
            const int tx = item.cols.control_x, ty = cy - th / 2;
            ui.rounded(tx, ty, item.cols.control_w, th, th / 2, kButton);
            const int count = std::max(2, row.value_count);
            const int idx = std::clamp(row.value_index, 0, count - 1);
            const int fw = std::max(th, item.cols.control_w * idx / (count - 1));
            ui.rounded(tx, ty, fw, th, th / 2, kAccent);
            const int thumb = kSettingsSliderThumb;
            ui.rounded(tx + fw - thumb / 2, cy - thumb / 2, thumb, thumb, thumb / 2, kText);
        } else {
            const int icon_x = item.cols.control_x + item.cols.control_w / 2;
            ui.icon(Icon::ChevronRight, icon_x, cy, kSettingsActionIcon, focused || hov ? kText : kTextDim);
        }
    }

    // Contextual help card at the bottom of the right pane: wrap every line, never truncate.
    const int sel = std::clamp(v.focus, 0, std::max(0, static_cast<int>(rows.size()) - 1));
    if (!rows.empty()) {
        const int help_pad = scaled(20), help_gap = scaled(5);
        const auto help_lines = wrap_lines(ui, T(rows[static_cast<size_t>(sel)].help.c_str()), kTypeSmall,
                                           list_w - 2 * help_pad, Weight::Regular);
        if (!help_lines.empty()) {
            const int help_h = wrap_height(ui, help_lines, kTypeSmall, help_gap, Weight::Regular) + 2 * help_pad;
            const int hy = y + h - scaled(24) - help_h;
            ui.rounded(list_x, hy, list_w, help_h, kRadiusMd, alpha(kSidebar, 190));
            draw_text_lines(ui, help_lines, list_x + help_pad, hy + help_pad, kTypeSmall, help_gap, kTextMuted,
                            Weight::Regular);
        }
    }
}

namespace update_dialog {
bool two_buttons(int kind) {
    return kind == kAvailable || kind == kNetworkError || kind == kServerError;
}

const char *primary_action_label(int kind) {
    switch (kind) {
        case kAvailable: return "Open release page";
        case kNetworkError:
        case kServerError: return "Try again";
        default: return "Close";
    }
}
}  // namespace update_dialog

ModalDialogSpec update_dialog_spec(const SettingsState &v) {
    ModalDialogSpec spec;
    const std::string version =
        v.update_latest_version.empty() ? std::string(app_version()) : v.update_latest_version;
    spec.primary = T(update_dialog::primary_action_label(v.update_dialog));
    if (update_dialog::two_buttons(v.update_dialog)) spec.secondary = T("Close");
    switch (v.update_dialog) {
        case update_dialog::kChecking:
            spec.title = T("Checking for updates");
            spec.body = T("Checking the latest published release.");
            spec.icon = Icon::Info;
            spec.icon_color = kAccent;
            spec.spinner = true;
            break;
        case update_dialog::kUpToDate:
            spec.title = T("Up to date");
            spec.body = i18n::tr_format("You have the latest version, {version}.", version);
            spec.icon = Icon::Check;
            spec.icon_color = kAccent;
            break;
        case update_dialog::kAvailable:
            spec.title = T("Update available");
            spec.body = i18n::tr_format(
                "Version {version} is available. Open the release page to update through Homebrew Channel.",
                version);
            spec.icon = Icon::Info;
            spec.icon_color = kAccent;
            break;
        case update_dialog::kNetworkError:
            spec.title = T("Couldn’t check for updates");
            spec.body = T("Check your internet connection and try again.");
            spec.icon = Icon::Warning;
            spec.icon_color = kWarning;
            break;
        case update_dialog::kServerError:
            spec.title = T("Couldn’t check for updates");
            spec.body = T("The update server returned an unexpected response. Try again later.");
            spec.icon = Icon::Warning;
            spec.icon_color = kWarning;
            break;
        case update_dialog::kBrowserError:
            spec.title = T("Couldn’t open the browser");
            spec.body = T("Update through Homebrew Channel on your TV instead.");
            spec.icon = Icon::Warning;
            spec.icon_color = kWarning;
            break;
        default:
            break;
    }
    return spec;
}

void settings(Ui &ui, const std::vector<SettingRow> &rows, const SettingsState &v, const Home *backdrop,
              const Shell *backdrop_shell, double t) {
    const int W = ui.width(), H = ui.height();
    const bool confirm = v.confirm_action != 0;
    const bool update_modal = v.update_dialog != update_dialog::kNone;
    const bool modal = confirm || update_modal;

    // Dimmed Home behind the floating window.
    ui.set_hover_enabled(false);
    if (backdrop && backdrop_shell) {
        Shell plain = *backdrop_shell;
        plain.overlay = Overlay::None;
        plain.confirm = kConfirmNone;
        plain.header_focused = false;
        home_contents(ui, *backdrop, plain, false);
    } else {
        stage_bg(ui);
    }
    ui.fill(0, 0, W, H, Color{6, 7, 9, 150});

    ui.set_hover_enabled(!modal);
    settings_window(ui, rows, v, !modal);

    if (confirm) {
        ui.set_hover_enabled(true);
        const bool signout = v.confirm_action == 1;
        if (signout)
            draw_confirm_modal(ui, "Sign out?", "This TV will forget your account.", "Sign out", v.dialog_focus,
                               Icon::SignOut, true);
        else
            draw_confirm_modal(ui, "Restore defaults?",
                               "Reset all settings to their recommended values.", "Reset", v.dialog_focus,
                               Icon::Reset, false);
    } else if (update_modal) {
        ui.set_hover_enabled(true);
        ModalDialogSpec spec = update_dialog_spec(v);
        const int focus = update_dialog::two_buttons(v.update_dialog) ? (v.update_dialog_focus == 1 ? 1 : 0) : 0;
        draw_modal_dialog(ui, spec, focus, t);
    }

    Hint hints[5];
    int hn = 0;
    const char *ok = v.hint_pad ? "A" : "OK";
    const char *back = v.hint_pad ? "B" : "BACK";
    const char *tab_key = v.hint_pad ? "LB / RB" : "CH+ / CH-";
    if (confirm) {
        hints[hn++] = {"LEFT / RIGHT", "Choose"};
        hints[hn++] = {ok, "Confirm"};
        hints[hn++] = {back, "Cancel"};
    } else if (update_modal) {
        if (update_dialog::two_buttons(v.update_dialog)) {
            hints[hn++] = {"LEFT / RIGHT", "Choose"};
            hints[hn++] = {ok, "Confirm"};
            hints[hn++] = {back, "Close"};
        } else {
            hints[hn++] = {ok, "Close"};
            hints[hn++] = {back, "Back"};
        }
    } else if (v.category_focus) {
        hints[hn++] = {"UP / DOWN", "Category"};
        hints[hn++] = {ok, "Open"};
        hints[hn++] = {back, "Back"};
    } else {
        hints[hn++] = {ok, "Select"};
        hints[hn++] = {"LEFT / RIGHT", "Change"};
        hints[hn++] = {"UP / DOWN", "Move"};
        hints[hn++] = {tab_key, "Category"};
        hints[hn++] = {back, "Back"};
    }
    footer_hints(ui, hints, hn, false);
}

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
        std::string status = s.status.empty()
                                 ? std::string(T("Use Bluetooth Connection to add a controller. Connected pads appear here."))
                                 : s.status;
        const int desc_fs = scaled(21), desc_gap = scaled(6);
        const auto desc_lines = wrap_lines(ui, plain_arrow(T(status.c_str())), desc_fs,
                                           std::min(pw - scaled(180), scaled(880)), Weight::Regular);
        const int desc_y = title_y + title_h + scaled(24);
        draw_text_lines(ui, desc_lines, cx, desc_y, desc_fs, desc_gap, kTextMuted, Weight::Regular,
                        Align::Center);
        const Hint hints[] = {{back, "Back"}};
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

// ---------------------------------------------------------------------------------------------
// Search + on-screen keyboard
// ---------------------------------------------------------------------------------------------
std::vector<std::vector<std::string>> keyboard_rows() {
    return {{"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P"},
            {"A", "S", "D", "F", "G", "H", "J", "K", "L"},
            {"Z", "X", "C", "V", "B", "N", "M", "DEL"},
            {"SPACE", "CLEAR", "SEARCH"}};
}

// ---------------------------------------------------------------------------------------------
// Streaming overlays
// ---------------------------------------------------------------------------------------------
void idle_warning(Ui &ui, int seconds) {
    const int W = ui.width();
    ui.clear({0, 0, 0, 0});
    const int w = kIdleW, h = kIdleH, x = (W - w) / 2, y = scaled(44);
    soft_shadow(ui, x, y, w, h, 120);
    ui.rounded(x, y, w, h, kRadiusPanel, kSurface);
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

void stream_menu(Ui &ui, int focus, bool hud_on, bool logs_on, const std::string &title, bool cloud,
                 int confirm_dialog, int confirm_focus) {
    const int W = ui.width(), H = ui.height();
    ui.clear({0, 0, 0, 0});
    const bool modal = confirm_dialog != 0;
    ui.set_hover_enabled(!modal);
    ui.fill(0, 0, W, H, alpha(kStage, 100));
    ui.gradient(0, 0, W, H, alpha(kStage, 196), alpha(kStage, 0), true);

    const int px = kGuideX, py = kGuideY, pw = kGuideW, ph = kGuideH;
    const int pad = kGuidePad;
    soft_shadow(ui, px, py, pw, ph, 160);
    ui.rounded(px, py, pw, ph, kRadiusSheet, kOverlay);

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
                                        "End session", "Restart Xbox", "Quit app"};
    static const Icon icons[] = {Icon::Play, Icon::PictureInPicture, Icon::Gauge, Icon::Info, Icon::Power,
                                 Icon::Reset, Icon::Exit};
    const int count = cloud ? 6 : 7;
    auto item_at = [cloud](int i) { return cloud && i >= 5 ? i + 1 : i; };
    const int ix = px + pad, iw = pw - 2 * pad;
    const int ih = scaled(64), igap = scaled(8);
    const int iy0 = py + scaled(172);
    const int item_fs = scaled(21);
    for (int i = 0; i < count; i++) {
        const int k = item_at(i);
        const int iy = iy0 + i * (ih + igap);
        const bool f = focus == i;
        const bool hov = ui.hover(hit::kStreamItemBase + i, ix, iy, iw, ih);
        const bool danger = k == 4 || k == 6 || k == 5;
        if (f || hov) ui.rounded(ix, iy, iw, ih, kRadiusMd, f ? kPill : kPillHover);
        const int icon = scaled(23), icon_x = ix + scaled(30), text_x = ix + scaled(62);
        ui.icon(icons[k], icon_x, iy + ih / 2, icon, danger ? kDangerText : (f || hov ? kText : kTextSoft));
        fit_text(ui, T(items[k]), text_x, vcenter(ui, iy, ih, item_fs, f ? Weight::Bold : Weight::Regular),
                 item_fs, scaled(16), iw - scaled(62) - (k == 2 || k == 3 ? scaled(130) : scaled(24)),
                 danger ? kDangerText : (f || hov ? kText : kTextSoft), f ? Weight::Bold : Weight::Regular);
        if (k == 2 || k == 3) {
            const bool on = k == 2 ? hud_on : logs_on;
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
    ui.rounded(x, y, w, h, kRadiusPill, alpha(kBase, 238));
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
        max_w = std::max(max_w, ui.measure(lines[i], fs, i == 0 ? Weight::Bold : Weight::Regular));
    }
    const int w = std::clamp(max_w + scaled(44), scaled(360), W - scaled(48));
    const int lh = scaled(27);
    const int n = static_cast<int>(lines.size());
    const int h = n == 1 ? scaled(44) : scaled(46) + (n - 1) * lh + scaled(12);
    const int x = scaled(24), y = scaled(22);
    const int pad_x = scaled(20);
    ui.rounded(x, y, w, h, kRadiusTile, alpha(kBase, 238));
    fit_text(ui, lines[0], x + pad_x, y + scaled(10), fs, scaled(14), w - 2 * pad_x, kText, Weight::Bold,
             Align::Left);
    int ly = y + scaled(44);
    for (size_t i = 1; i < lines.size(); i++) {
        fit_text(ui, lines[i], x + pad_x, ly, fs, scaled(13), w - 2 * pad_x, kTextSoft, Weight::Regular,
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
    ui.rounded(x, y, w, h, kRadiusTile, alpha(kBase, 238));
    ui.text(T("Session log"), x + pad_x, y + scaled(8), fs, kTextMuted, Weight::Bold);
    int ly = y + scaled(42);
    for (int i = static_cast<int>(lines.size()) - n; i < static_cast<int>(lines.size()); i++) {
        fit_text(ui, lines[static_cast<size_t>(i)], x + pad_x, ly, fs, scaled(13), w - 2 * pad_x, kTextSoft,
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
    soft_shadow(ui, d.px, d.py, d.pw, d.ph, 130);
    ui.rounded(d.px, d.py, d.pw, d.ph, kRadiusTile, kSurface);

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
    std::vector<std::string> lines;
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
    if (box.lines.empty()) box.lines.push_back(std::string());
    int natural = 0;
    for (const auto &line : box.lines) natural = std::max(natural, ui.measure_raw(line, kTypeBody, Weight::Regular));
    const int text_w = std::min(natural, max_text_w);
    const int min_w = std::min(kToastMinW, max_w);
    box.w = std::clamp(text_w + 2 * kToastPadX + kToastIcon + kToastGap, min_w, max_w);
    if (box.w & 1) box.w++;
    const int lh = ui.line_height(kTypeBody, Weight::Regular);
    const int text_h =
        application::wrapped_text_height(static_cast<int>(box.lines.size()), lh, kToastLineGap);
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
        soft_shadow(ui, box.x, box.y, box.w, box.h, 170);
        ui.rounded(box.x, box.y, box.w, box.h, kRadiusTile, kSurfaceHigh);
        ui.icon(Icon::Info, box.x + kToastPadX + kToastIcon / 2, box.y + box.h / 2, kToastIcon, kAccent);
        const int text_h = wrap_height(ui, box.lines, kTypeBody, kToastLineGap, Weight::Regular);
        draw_text_lines(ui, box.lines, box.x + kToastPadX + kToastIcon + kToastGap,
                        box.y + (box.h - text_h) / 2, kTypeBody, kToastLineGap, kText, Weight::Regular);
    }
}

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
             scaled(17), left_max, kTextMuted, Weight::Regular, Align::Left);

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
                kTextMuted, Weight::Regular);
    }

    // QR card.
    soft_shadow(ui, qx, qy, qw, qh, 120);
    ui.rounded(qx, qy, qw, qh, kRadiusSheet, kSurface);
    ui.text(T("Scan with your phone"), qx + qw / 2, qy + scaled(28), scaled(21), kTextSoft, Weight::Bold,
            Align::Center);
    const int qr_size = scaled(392);
    const int qr_x = qx + (qw - qr_size) / 2, qr_y = qy + scaled(84);
    if (!s.code.empty()) {
        if (!ui.qr(signin_qr_url(base_uri, s.code), qr_x, qr_y, qr_size)) {
            ui.rounded(qr_x, qr_y, qr_size, qr_size, kRadiusTile, kBase);
            ui.text(T("QR unavailable"), qx + qw / 2, qr_y + qr_size / 2 - scaled(12), scaled(22), kTextMuted,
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
    ui.text(T("Activity"), x + pad_x, y + scaled(12), scaled(16), kTextMuted, Weight::Bold);
    int ly = y + scaled(46);
    for (int i = static_cast<int>(lines.size()) - n; i < static_cast<int>(lines.size()); i++) {
        fit_text(ui, lines[static_cast<size_t>(i)], x + pad_x, ly, scaled(17), scaled(13), w - 2 * pad_x,
                 kTextSoft, Weight::Regular, Align::Left);
        ly += lh;
    }
}

void busy(Ui &ui, const std::string &title, const std::string &detail, double t,
          const std::vector<std::string> &log_lines) {
    const int W = ui.width(), CX = W / 2, M = kMargin;
    stage_bg(ui);
    brand_mark(ui, M, scaled(26), scaled(34));
    const bool logs = !log_lines.empty();
    const char *head = title.empty() ? T("One moment") : T(title.c_str());

    if (logs) {
        const int cy = scaled(176);
        ui.spinner(CX, cy, scaled(38), t, kAccent);
        fit_text(ui, head, CX, cy + scaled(72), scaled(42), scaled(28), W - 2 * M - scaled(140), kText,
                 Weight::Bold, Align::Center);
        if (!detail.empty())
            fit_text(ui, T(detail.c_str()), CX, cy + scaled(132), scaled(22), scaled(16),
                     W - 2 * M - scaled(180), kTextMuted, Weight::Regular, Align::Center);
        const int lw = std::min(scaled_even(1260), W - 2 * M);
        log_panel(ui, log_lines, (CX - lw / 2), scaled(430), lw, 8);
    } else {
        const int cy = scaled(356);
        ui.spinner(CX, cy, scaled(42), t, kAccent);
        fit_text(ui, head, CX, cy + scaled(86), scaled(44), scaled(30), W - 2 * M - scaled(140), kText,
                 Weight::Bold, Align::Center);
        if (!detail.empty())
            fit_text(ui, T(detail.c_str()), CX, cy + scaled(154), scaled(24), scaled(17),
                     W - 2 * M - scaled(180), kTextMuted, Weight::Regular, Align::Center);
    }
    const Hint hints[] = {{"BACK", "Cancel"}};
    footer_hints(ui, hints, 1);
}

void error(Ui &ui, const std::string &title, const std::string &message,
           const std::vector<std::string> &log_lines, const char *ok_label) {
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
    const int after = draw_wrapped(ui, T(message.c_str()), CX, msg_y, msg_fs, scaled(1040), scaled(6), kTextMuted,
                                   Weight::Regular, Align::Center, logs ? 2 : 4);
    if (logs) {
        const int lw = std::min(scaled_even(1180), W - 2 * M);
        log_panel(ui, log_lines, CX - lw / 2, after + scaled(40), lw, 7);
    }
    const char *ok = ok_label && *ok_label ? ok_label : "Try again";
    const Hint hints[] = {{"OK", ok}, {"BACK", "Back"}};
    footer_hints(ui, hints, 2);
}

// ---------------------------------------------------------------------------------------------
// Static hooks
// ---------------------------------------------------------------------------------------------
void set_logo(SDL_Texture *logo) { g_logo = logo; }
void set_controller_hints(bool playstation, int layout_swaps) {
    g_ps_hints = playstation;
    g_layout_swaps = layout_swaps & 3;
}

std::string signin_qr_url(const std::string &uri, const std::string &code) {
    if (code.empty()) return uri;
    return uri + (uri.find('?') == std::string::npos ? "?otc=" : "&otc=") + code;
}

}  // namespace xs::screens
