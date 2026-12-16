#include "adapters/ui/sdl/screens.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "adapters/ui/sdl/i18n.hpp"

#ifndef XC_APP_VERSION
#define XC_APP_VERSION "dev"
#endif

namespace xs::screens {

using namespace ui;
using namespace ui::colors;

// ---------------------------------------------------------------------------------------------
// OpenXCloud console UI: one tinted ink ramp, quiet chrome and one green accent. Game artwork
// is the rich visual moment; the rest is typography, hairlines and surfaces. Console-first
// focus is a bright neutral ring plus a surface step, never colored glow. Pure drawing: all
// navigation indices, PiP geometry and stream contracts stay owned by the App.
// ---------------------------------------------------------------------------------------------
SDL_Texture *g_logo = nullptr;
bool g_ps_hints = false;
int g_layout_swaps = 0;

const char *T(const char *english) { return i18n::tr(english); }

// Shared interactive surface state: keyboard focus keeps the white ring; pointer hover is a
// quieter surface step + thin bright ring so it never competes with D-pad focus.
Color item_fill(bool focused, bool hovered) { return focused || hovered ? kSurfaceHi : kSurface; }
void item_state_ring(Ui &ui, int x, int y, int w, int h, int r, bool focused, bool hovered) {
    if (focused) ui.focus_ring(x, y, w, h, r, 2, kSnow);
    else if (hovered) ui.focus_ring(x, y, w, h, r, 2, kHoverRing);
}
constexpr Color kPsCross{96, 165, 250};
constexpr Color kPsCircle{248, 113, 113};
constexpr Color kPsSquare{244, 114, 182};
constexpr Color kPsTriangle{74, 222, 128};

int margin(const Ui &ui) { return std::max(48, ui.width() * 64 / 1920); }

Color alpha(Color c, int a) {
    c.a = static_cast<uint8_t>(std::clamp(a, 0, 255));
    return c;
}

int vcenter(Ui &ui, int y, int h, int size, Weight w = Weight::Regular) {
    return y + (h - ui.line_height(size, w)) / 2;
}

void trim_last_cp(std::string &s) {
    if (s.empty()) return;
    size_t n = s.size() - 1;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) n--;
    s.erase(n);
}

std::string ellipsize(Ui &ui, std::string text, int size, Weight w, int tracking, int max_w) {
    const std::string ell = "\xE2\x80\xA6";
    if (ui.measure(text, size, w, tracking) <= max_w) return text;
    while (!text.empty()) {
        trim_last_cp(text);
        std::string cand = text + ell;
        if (ui.measure(cand, size, w, tracking) <= max_w) return cand;
    }
    return ell;
}

int fit_text(Ui &ui, const std::string &s, int x, int y, int size, int min_size, int max_w, Color c, Weight w,
             Align a = Align::Left, int tracking = 0) {
    if (max_w <= 0 || s.empty()) return 0;
    if (ui.measure(s, size, w, tracking) <= max_w) return ui.text(s, x, y, size, c, w, a, tracking);
    std::string text = s;
    while (size > min_size && ui.measure(text, size, w, tracking) > max_w) size -= 2;
    if (ui.measure(text, size, w, tracking) > max_w) text = ellipsize(ui, text, size, w, tracking, max_w);
    return ui.text(text, x, y, size, c, w, a, tracking);
}

int draw_wrapped(Ui &ui, const std::string &text, int x, int y, int size, int max_w, int line_gap, Color c,
                 Weight w, Align a = Align::Left, int max_lines = 2) {
    if (text.empty() || max_lines <= 0 || max_w <= 0) return y;
    std::vector<std::string> lines;
    size_t para_start = 0;
    while (para_start <= text.size() && static_cast<int>(lines.size()) <= max_lines) {
        size_t eol = text.find('\n', para_start);
        std::string para = text.substr(para_start, eol == std::string::npos ? std::string::npos : eol - para_start);
        if (para.empty()) lines.emplace_back();
        std::string line;
        size_t i = 0;
        while (i < para.size()) {
            while (i < para.size() && para[i] == ' ') i++;
            size_t j = i;
            while (j < para.size() && para[j] != ' ') j++;
            if (j == i) break;
            std::string word = para.substr(i, j - i);
            i = j;
            if (line.empty()) {
                line = std::move(word);
            } else {
                std::string cand = line + " " + word;
                if (ui.measure(cand, size, w) <= max_w) line = std::move(cand);
                else {
                    lines.push_back(line);
                    line = std::move(word);
                }
            }
            if (static_cast<int>(lines.size()) > max_lines) break;
        }
        if (!line.empty()) lines.push_back(line);
        if (static_cast<int>(lines.size()) > max_lines) break;
        if (eol == std::string::npos) break;
        para_start = eol + 1;
    }
    if (static_cast<int>(lines.size()) > max_lines) {
        lines.resize(static_cast<size_t>(max_lines));
        lines.back() = ellipsize(ui, lines.back() + " \xE2\x80\xA6", size, w, 0, max_w);
    }
    const int lh = ui.line_height(size, w);
    int cy = y;
    for (const auto &line : lines) {
        ui.text(line, x, cy, size, c, w, a);
        cy += lh + line_gap;
    }
    return cy;
}

// ---------------------------------------------------------------------------------------------
// Living-room backdrop and identity
// ---------------------------------------------------------------------------------------------
void stage_bg(Ui &ui) {
    const int W = ui.width(), H = ui.height();
    ui.clear(kAbyss);
    ui.gradient(0, 0, W, H, Color{16, 18, 23, 255}, Color{6, 7, 10, 255}, false);
}

void brand_mark(Ui &ui, int x, int y, int size) {
    if (g_logo) {
        ui.image_fit(g_logo, x, y, size, size);
        return;
    }
    ui.icon(Icon::Brand, x + size / 2, y + size / 2, size * 76 / 100, kSnow);
}

void brand_lockup(Ui &ui, int x, int y) {
    brand_mark(ui, x, y, 42);
    ui.text("OpenXCloud", x + 42 + 14, vcenter(ui, y, 42, 24, Weight::Bold), 24, kSnow, Weight::Bold);
}

void top_scrim(Ui &ui) {
    const int W = ui.width();
    ui.gradient(0, 0, W, 148, alpha(kAbyss, 238), alpha(kAbyss, 0), false);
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
    color = glyph == Glyph::Cross    ? kPsCross
            : glyph == Glyph::Circle ? kPsCircle
            : glyph == Glyph::Square ? kPsSquare
                                     : kPsTriangle;
    return true;
}

bool face_button_color(char c, Color &out) {
    if (c == 'A') out = kIon;
    else if (c == 'B') out = kCoral;
    else if (c == 'X') out = kCyan;
    else if (c == 'Y') out = kAmber;
    else return false;
    return true;
}

std::string hint_key_label(const std::string &key) {
    if (g_ps_hints && (key == "LB / RB" || key == "LB/RB")) return "L1 / R1";
    return key;
}

int key_cap_width(Ui &ui, const std::string &key) {
    Glyph g;
    Color gc;
    if (ps_hint_glyph(key, g, gc)) return 34;
    Color fc;
    if (key.size() == 1 && face_button_color(key[0], fc)) return 34;
    std::string shown = hint_key_label(key);
    return std::max(38, ui.measure(shown, 17, Weight::Regular) + 24);
}

void draw_key_cap(Ui &ui, const std::string &key, int x, int y, int h = 34) {
    Glyph g;
    Color gc;
    if (ps_hint_glyph(key, g, gc)) {
        ui.rounded(x, y, 34, h, 8, kSurfaceHi);
        ui.glyph(g, x + 17, y + h / 2, 21, gc);
        return;
    }
    Color fc;
    if (key.size() == 1 && face_button_color(key[0], fc)) {
        ui.rounded(x, y, 34, h, 8, fc);
        ui.text(key, x + 17, vcenter(ui, y, h, 17, Weight::Bold), 17, kAbyss, Weight::Bold, Align::Center);
        return;
    }
    std::string shown = hint_key_label(key);
    int w = std::max(38, ui.measure(shown, 17, Weight::Regular) + 24);
    ui.rounded(x, y, w, h, 8, kSurfaceHi);
    fit_text(ui, shown, x + w / 2, vcenter(ui, y, h, 17, Weight::Regular), 17, 13, w - 8, kSnow, Weight::Regular,
             Align::Center);
}

struct Hint {
    const char *key;
    const char *label;
};

int hint_width(Ui &ui, const Hint &h) {
    return key_cap_width(ui, h.key) + 10 + ui.measure(T(h.label), 21, Weight::Regular);
}

void hint_draw(Ui &ui, const Hint &h, int x, int y) {
    int kw = key_cap_width(ui, h.key);
    draw_key_cap(ui, h.key, x, y, 34);
    ui.text(T(h.label), x + kw + 10, vcenter(ui, y, 34, 21, Weight::Regular), 21, kFog, Weight::Regular);
}

int inline_hint(Ui &ui, const char *key, const char *label, int x, int y) {
    Hint h{key, label};
    hint_draw(ui, h, x, y);
    return hint_width(ui, h);
}

void footer_hints(Ui &ui, const Hint *hints, int n) {
    if (n <= 0) return;
    const int W = ui.width(), H = ui.height(), M = margin(ui);
    ui.gradient(0, H - 150, W, 150, alpha(kAbyss, 0), alpha(kAbyss, 240), false);
    const int y = H - 66;
    int x = W - M;
    for (int i = n - 1; i >= 0; i--) {
        int w = hint_width(ui, hints[static_cast<size_t>(i)]);
        x -= w;
        hint_draw(ui, hints[static_cast<size_t>(i)], x, y);
        x -= 30;
    }
}

// ---------------------------------------------------------------------------------------------
// Top navigation bar
// ---------------------------------------------------------------------------------------------
const char *tab_label(int i) {
    static const char *const names[] = {"Cloud", "Consoles", "Settings"};
    return T(names[std::clamp(i, 0, 2)]);
}

int draw_tabs(Ui &ui, int active_tab, int focus_tab, int x0) {
    int x = x0;
    const int y = 22, h = 48;
    for (int i = 0; i < 3; i++) {
        const char *label = tab_label(i);
        int tw = ui.measure(label, 26, Weight::Regular);
        int w = tw + 42;
        bool active = i == active_tab;
        bool focused = i == focus_tab;
        bool hovered = ui.hover(hit::kTabBase + i, x, y, w, h);
        int ty = vcenter(ui, y, h - 8, 26, Weight::Regular);
        if (focused || hovered) {
            ui.rounded(x, y, w, h, 10, kSurfaceHi);
            if (focused) ui.focus_ring(x, y, w, h, 10, 2, kSnow);
            else ui.focus_ring(x, y, w, h, 10, 1, kHoverRing);
        }
        ui.text(label, x + w / 2, ty, 26, active || focused || hovered ? kSnow : kFog, Weight::Regular,
                Align::Center);
        if (active) ui.rounded(x + w / 2 - 14, y + h - 8, 28, 3, 1, kIon);
        x += w + 4;
    }
    return x;
}

void controller_pill(Ui &ui, bool pad_present, const std::string &pad_name, int right_x, int cy) {
    std::string label = pad_present ? (pad_name.empty() ? T("Controller") : pad_name) : T("Remote");
    int lw = std::min(ui.measure(label, 17, Weight::Regular), 176);
    const int h = 36;
    int w = 44 + lw;
    int x = right_x - w, y = cy - h / 2;
    ui.rounded(x, y, w, h, 10, kSurface);
    ui.icon(Icon::Controller, x + 21, cy, 17, pad_present ? kSnow : kSteel);
    fit_text(ui, label, x + 36, vcenter(ui, y, h, 17, Weight::Regular), 17, 14, lw, pad_present ? kSnow : kFog,
             Weight::Regular, Align::Left);
}

void account_chip(Ui &ui, const Home &h, int right) {
    const int av = 44, ay = 24, cy = 46;
    int ax = right - av;
    if (h.avatar) {
        ui.image_cover(h.avatar, ax, ay, av, av);
    } else {
        ui.rounded(ax, ay, av, av, av / 2, kSurfaceHi);
        char ch = h.gamertag.empty() ? 'P' : h.gamertag[0];
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
        ui.text(std::string(1, ch), ax + av / 2, vcenter(ui, ay, av, 22, Weight::Bold), 22, kSnow, Weight::Bold,
                Align::Center);
    }
    const std::string &sub = !h.real_name.empty() ? h.real_name : h.display_name;
    const int maxW = 220;
    int nameW = h.gamertag.empty() ? 0 : std::min(maxW, ui.measure(h.gamertag, 22, Weight::Regular));
    int subW = sub.empty() ? 0 : std::min(maxW, ui.measure(sub, 17, Weight::Regular));
    int textW = std::max(nameW, subW);
    int text_right = ax - 14;
    if (!h.gamertag.empty())
        fit_text(ui, h.gamertag, text_right, 22, 22, 16, maxW, kSnow, Weight::Regular, Align::Right);
    if (!sub.empty()) fit_text(ui, sub, text_right, 50, 17, 14, maxW, kSteel, Weight::Regular, Align::Right);
    int pillRight = text_right - textW - 16;
    controller_pill(ui, h.pad_present, h.pad_name, pillRight, cy);
}

void top_bar_home(Ui &ui, const Home &h) {
    const int W = ui.width(), M = margin(ui);
    top_scrim(ui);
    brand_lockup(ui, M, 26);
    int tx = M + 42 + 14 + ui.measure("OpenXCloud", 24, Weight::Bold) + 34;
    draw_tabs(ui, h.tab, h.focus == -2 ? h.tab_cursor : -1, tx);
    account_chip(ui, h, W - M);
}

void top_bar_sub(Ui &ui, const char *section, const char *right_meta = nullptr, bool show_pad = false,
                 bool pad_present = false, const std::string *pad_name = nullptr) {
    const int W = ui.width(), M = margin(ui);
    top_scrim(ui);
    brand_lockup(ui, M, 26);
    int x = M + 42 + 14 + ui.measure("OpenXCloud", 24, Weight::Bold) + 22;
    ui.fill(x, 28, 1, 38, kHairlineHi);
    if (section && *section)
        ui.text(T(section), x + 22, vcenter(ui, 24, 46, 22, Weight::Regular), 22, kSnow, Weight::Regular);
    if (show_pad && pad_name) controller_pill(ui, pad_present, *pad_name, W - M, 47);
    else if (right_meta && *right_meta)
        ui.text(right_meta, W - M, vcenter(ui, 24, 46, 18, Weight::Regular), 18, kSteel, Weight::Regular,
                Align::Right);
}

// ---------------------------------------------------------------------------------------------
// Shared controls
// ---------------------------------------------------------------------------------------------
void draw_badges(Ui &ui, const Badges &b, int x, int y, int max_w) {
    struct B {
        bool on;
        const char *label;
    };
    const B list[] = {
        {b.game_pass, "Game Pass"},
        {b.free_to_play, "Free to play"},
        {b.owned, "Owned"},
        {b.early_access, "Early access"},
    };
    int cx = x;
    const int fs = 17;
    bool first = true;
    for (const auto &item : list) {
        if (!item.on) continue;
        const char *label = T(item.label);
        int w = ui.measure(label, fs, Weight::Regular);
        if (cx + w > x + max_w) break;
        if (!first) {
            ui.text("\xC2\xB7", cx, y, fs, kSteel, Weight::Regular);
            cx += ui.measure("\xC2\xB7", fs, Weight::Regular) + 8;
        }
        ui.text(label, cx, y, fs, alpha(kSnow, 224), Weight::Regular);
        cx += w + 8;
        first = false;
    }
}

void action_button(Ui &ui, const std::string &label, int x, int y, int w, int h, bool focused, bool hovered,
                   Color accent, bool quiet_danger = false) {
    if (focused) {
        ui.rounded(x, y, w, h, 12, accent);
        ui.focus_ring(x, y, w, h, 12, 2, kSnow);
    } else {
        ui.rounded(x, y, w, h, 12, kSurfaceHi);
        if (hovered) ui.focus_ring(x, y, w, h, 12, 1, kHoverRing);
    }
    fit_text(ui, label, x + w / 2, vcenter(ui, y, h, 24, Weight::Regular), 24, 17, w - 28,
             focused ? kAbyss : (quiet_danger ? Color{255, 176, 184} : kSnow), Weight::Regular, Align::Center);
}

void confirm_modal(Ui &ui, const char *title, const std::string &body, const char *action, int focus, Icon icon) {
    // Hover and pointer hit-testing stay on the modal's buttons only while it is visible.
    const int W = ui.width(), H = ui.height();
    ui.fill(0, 0, W, H, Color{2, 3, 5, 210});
    const int w = 820, h = 388;
    const int x = (W - w) / 2, y = (H - h) / 2;
    ui.rounded(x, y, w, h, 20, kSurface);
    ui.icon(icon, W / 2, y + 58, 40, kCoral);
    const char *tt = T(title);
    fit_text(ui, tt, W / 2, y + 96, 36, 26, w - 120, kSnow, Weight::Regular, Align::Center);
    const std::string bt = T(body.c_str());
    draw_wrapped(ui, bt, W / 2, y + 154, 24, w - 120, 6, kFog, Weight::Regular, Align::Center, 2);
    // The modal owns pointer hit-testing while it is visible.
    ui.set_hover_enabled(true);
    const int bw = 300, bh = 64, by = y + h - 100;
    const int bx1 = x + w / 2 - bw - 12, bx2 = x + w / 2 + 12;
    bool hov_ok = ui.hover(hit::kDialogConfirm, bx1, by, bw, bh);
    bool hov_cancel = ui.hover(hit::kDialogCancel, bx2, by, bw, bh);
    action_button(ui, T(action), bx1, by, bw, bh, focus == 0, hov_ok, kCoral, true);
    action_button(ui, T("Cancel"), bx2, by, bw, bh, focus == 1, hov_cancel, kSnow, false);
}

void empty_panel(Ui &ui, Icon icon, const char *title, const char *line, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    ui.rounded(x, y, w, h, 16, kSurface);
    int cx = x + w / 2, cy = y + h / 2;
    ui.icon(icon, cx, cy - 64, 44, kSteel);
    fit_text(ui, T(title), cx, cy + 10, 30, 22, w - 100, kSnow, Weight::Regular, Align::Center);
    draw_wrapped(ui, T(line), cx, cy + 58, 23, std::min(w - 140, 900), 4, kFog, Weight::Regular, Align::Center, 2);
}

void log_panel(Ui &ui, const std::vector<std::string> &lines, int x, int y, int w, int max_lines) {
    int n = std::min<int>(static_cast<int>(lines.size()), max_lines);
    if (n <= 0) return;
    const int lh = 32;
    int h = 50 + n * lh + 14;
    ui.rounded(x, y, w, h, 14, kSurface);
    ui.text(T("Activity"), x + 22, y + 12, 18, kSteel, Weight::Regular);
    ui.fill(x + 22, y + 44, w - 44, 1, kHairline);
    int ly = y + 54;
    for (int i = static_cast<int>(lines.size()) - n; i < static_cast<int>(lines.size()); i++) {
        fit_text(ui, lines[static_cast<size_t>(i)], x + 22, ly, 20, 16, w - 44, kFog, Weight::Regular, Align::Left);
        ly += lh;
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

std::string display_uri(std::string uri) {
    for (const char *p : {"https://", "http://", "www."})
        if (uri.rfind(p, 0) == 0) uri.erase(0, std::strlen(p));
    return uri;
}

const char *pretty_console_type(const std::string &type) {
    if (type == "XboxSeriesX") return "Xbox Series X";
    if (type == "XboxSeriesS") return "Xbox Series S";
    if (type == "XboxOneX") return "Xbox One X";
    if (type == "XboxOneS") return "Xbox One S";
    if (type == "XboxOne") return "Xbox One";
    return type.empty() ? "Xbox" : type.c_str();
}

struct PowerInfo {
    const char *label;
    Color color;
};

PowerInfo pretty_power(ConsoleStatus status) {
    if (status == ConsoleStatus::Online) return {T("Online"), kIon};
    if (status == ConsoleStatus::Standby) return {T("Standby"), kAmber};
    return {T("Offline"), kSteel};
}

void status_dot(Ui &ui, Color c, int cx, int cy, int r = 4) {
    ui.rounded(cx - r, cy - r, r * 2, r * 2, r, c);
}

// ---------------------------------------------------------------------------------------------
// Floating PiP geometry (bottom-right corner above footer hints; overlays page content)
// ---------------------------------------------------------------------------------------------
struct DockGeom {
    int px = 0, py = 0, pw = 0, ph = 0;
    PipRect video;
};

DockGeom dock_geom(const Ui &ui) {
    const int W = ui.width(), H = ui.height();
    DockGeom d;
    d.pw = std::max(320, W * 400 / 1920);
    const int pad = std::max(10, d.pw * 12 / 440);
    const int vw = d.pw - 2 * pad;
    const int vh = vw * 9 / 16;
    d.ph = 44 + vh + 44;
    d.px = W - margin(ui) - d.pw;
    d.py = H - 86 - d.ph;
    d.video = {d.px + pad, d.py + 44, vw, vh};
    return d;
}

int content_right(const Ui &ui) { return ui.width() - margin(ui); }

// ---------------------------------------------------------------------------------------------
// Home — Cloud library (art-forward hero + 2-row rail + quick console cards)
// ---------------------------------------------------------------------------------------------
const char *filter_name(int f) {
    static const char *const names[] = {"Recently played", "All games", "Game Pass", "Free to play", "Owned"};
    return T(names[std::clamp(f, 0, 4)]);
}

void art_cover_rounded(Ui &ui, SDL_Texture *art, int x, int y, int w, int h, int r, Color bg, Icon fallback) {
    ui.rounded(x, y, w, h, r, bg);
    if (art) {
        ui.image_cover(art, x, y, w, h);
        ui.mask_corners(x, y, w, h, r, bg);
    } else {
        ui.icon(fallback, x + w / 2, y + h / 2, std::min(w, h) * 30 / 100, kSteel);
    }
}

void title_card(Ui &ui, const TitleTile &t, int x, int y, int w, int h, bool focused, bool hovered) {
    const int cx = x, cy = y, cw = w, ch = h;
    const Color cardBg = focused || hovered ? kSurfaceHi : kSurface;
    ui.rounded(cx, cy, cw, ch, 14, cardBg);
    art_cover_rounded(ui, t.art, cx, cy, cw, ch, 14, cardBg, Icon::Cloud);
    // Neutral ink scrim keeps the title readable over any artwork.
    ui.gradient(cx, cy + ch * 42 / 100, cw, ch * 58 / 100, alpha(kAbyss, 0), alpha(kAbyss, 240), false);
    ui.mask_corners(cx, cy, cw, ch, 14, cardBg);

    const int inner = 14;
    const int fs = 23;
    const int title_h = ui.line_height(fs, Weight::Regular);
    const int title_y = cy + ch - inner - title_h;
    int badges_y = title_y - 30;
    bool has_badges = t.badges.game_pass || t.badges.free_to_play || t.badges.owned || t.badges.early_access;
    if (has_badges) draw_badges(ui, t.badges, cx + inner, badges_y, cw - 2 * inner);
    fit_text(ui, t.name.empty() ? t.game_id : t.name, cx + inner, title_y, fs, 17, cw - 2 * inner, kSnow,
             Weight::Regular, Align::Left);
    item_state_ring(ui, cx, cy, cw, ch, 14, focused, hovered);
}

int filter_row(Ui &ui, const Home &h, int x_min, int y, int right) {
    static const int filters = 5;
    const int gap = 10, hgt = 46;
    const int avail = right - x_min;
    if (avail <= 0) return right;
    struct Chip {
        int label_w = 0, count_w = 0, w = 0;
        char count[16] = {};
    };
    Chip chips[filters];
    int size = 21;
    bool with_counts = true;
    auto compute = [&](int sz, bool counts) {
        int total = 0;
        for (int i = 0; i < filters; i++) {
            chips[i].label_w = ui.measure(filter_name(i), sz, Weight::Regular);
            chips[i].count[0] = '\0';
            chips[i].count_w = 0;
            if (counts && h.filter_counts[i] > 0) {
                snprintf(chips[i].count, sizeof chips[i].count, "%d", h.filter_counts[i]);
                chips[i].count_w = 8 + ui.measure(chips[i].count, std::max(17, sz - 2), Weight::Regular);
            }
            chips[i].w = 30 + chips[i].label_w + chips[i].count_w;
            total += chips[i].w;
        }
        return total + gap * (filters - 1);
    };
    int total = compute(size, with_counts);
    while (size > 16 && total > avail) total = compute(--size, with_counts);
    if (total > avail) {
        with_counts = false;
        size = 17;
        total = compute(size, with_counts);
        while (size > 15 && total > avail) total = compute(--size, with_counts);
    }
    if (total > avail) return right;
    int x = x_min;
    for (int i = 0; i < filters; i++) {
        int w = chips[i].w;
        bool sel = h.filter == i;
        bool foc = h.focus == -3 && sel;
        bool hov = ui.hover(hit::kFilterBase + i, x, y, w, hgt);
        ui.rounded(x, y, w, hgt, 10, sel || foc || hov ? kSurfaceHi : kSurface);
        item_state_ring(ui, x, y, w, hgt, 10, foc, hov && !foc);
        if (sel && !foc && !hov) ui.rounded(x + 14, y + hgt - 7, w - 28, 3, 1, kIon);
        Color fg = sel || foc || hov ? kSnow : kFog;
        fit_text(ui, filter_name(i), x + 15, vcenter(ui, y, hgt, size, Weight::Regular), size, 15,
                 chips[i].w - 30 - chips[i].count_w, fg, Weight::Regular, Align::Left);
        if (chips[i].count[0]) {
            int csz = std::max(17, size - 2);
            ui.text(chips[i].count, x + w - 15, vcenter(ui, y, hgt, csz, Weight::Regular), csz,
                    sel || foc ? kFog : kSteel, Weight::Regular, Align::Right);
        }
        x += w + gap;
    }
    return right;
}

void cloud_search_box(Ui &ui, const Home &h, int x, int y, int w, int hgt) {
    const bool focused = h.focus == -5;
    const bool hovered = ui.hover(hit::kSearchBox, x, y, w, hgt);
    ui.rounded(x, y, w, hgt, 10, item_fill(focused, hovered));
    item_state_ring(ui, x, y, w, hgt, 10, focused || hovered, false);
    ui.icon(Icon::Search, x + 24, y + hgt / 2, 21, focused || hovered ? kSnow : kFog);
    std::string label = h.search_query.empty() ? std::string(T("Search games"))
                                               : std::string(T("Search")) + ": " + h.search_query;
    fit_text(ui, label, x + 44, vcenter(ui, y, hgt, 21, Weight::Regular), 21, 16, w - 60,
             h.search_query.empty() && !focused ? kFog : kSnow, Weight::Regular, Align::Left);
}

void console_quick_cards(Ui &ui, const Home &h, int x, int y, int w, bool focused) {
    const int show = std::min(static_cast<int>(h.consoles.size()), 3);
    if (show <= 0 || w < 240) return;
    ui.text(T("Consoles"), x, y, 18, kSteel, Weight::Regular);
    const int ch = 58, gap = 6;
    int cy = y + 28;
    for (int i = 0; i < show; i++) {
        const ConsoleTile &c = h.consoles[static_cast<size_t>(i)];
        bool f = focused && h.console_card_focus == i;
        bool hov = ui.hover(hit::kConsoleQuickBase + i, x, cy, w, ch);
        ui.rounded(x, cy, w, ch, 10, item_fill(f, hov));
        item_state_ring(ui, x, cy, w, ch, 10, f, hov && !f);
        ui.icon(Icon::Console, x + 24, cy + ch / 2, 21, f || hov ? kSnow : kFog);
        PowerInfo pi = pretty_power(c.status);
        int text_x = x + 46;
        int status_w = std::max(56, ui.measure(pi.label, 16, Weight::Regular));
        int text_max = w - (text_x - x) - status_w - 30;
        std::string name = c.name.empty() ? "Xbox" : c.name;
        fit_text(ui, name, text_x, cy + 6, 21, 16, text_max, kSnow, Weight::Regular, Align::Left);
        fit_text(ui, pretty_console_type(c.type), text_x, cy + 32, 16, 14, text_max, kSteel, Weight::Regular,
                 Align::Left);
        ui.text(pi.label, x + w - 16, cy + 32, 16, pi.color, Weight::Regular, Align::Right);
        cy += ch + gap;
    }
}

void cloud_home(Ui &ui, const Home &h, int right, bool pip) {
    const int H = ui.height(), M = margin(ui);
    const int cw = right - M;
    const int n = static_cast<int>(h.titles.size());

    const TitleTile *focus_tile = nullptr;
    if (h.focus >= 1 && h.focus <= n) focus_tile = &h.titles[static_cast<size_t>(h.focus - 1)];
    const int grid_focus = h.focus >= 1 ? h.focus : std::max(1, h.saved_grid_focus);
    const int focus_idx = (grid_focus >= 1 && grid_focus <= n) ? grid_focus - 1 : -1;
    const int page = focus_idx >= 0 ? focus_idx / kTitlesPerPage : 0;
    const int pages = std::max(1, (n + kTitlesPerPage - 1) / kTitlesPerPage);

    const bool has_consoles = !h.consoles.empty();
    const int qw = has_consoles ? std::clamp(cw * 28 / 100, 300, 430) : 0;
    const int qx = right - qw;
    const int title_max = cw - (has_consoles ? qw + 44 : 0);
    if (has_consoles) console_quick_cards(ui, h, qx, 132, qw, h.focus == -4);

    const TitleTile *hero_tile = focus_tile;
    if (!hero_tile && n > 0) {
        int idx = h.focus == -4 ? std::clamp(h.saved_grid_focus - 1, 0, n - 1)
                                : (focus_idx >= 0 ? focus_idx : 0);
        hero_tile = &h.titles[static_cast<size_t>(idx)];
    }
    const std::string hero_name = hero_tile && !hero_tile->name.empty()
                                       ? hero_tile->name
                                       : (hero_tile && !hero_tile->game_id.empty() ? hero_tile->game_id
                                                                                    : std::string(T("Cloud")));
    fit_text(ui, hero_name, M, 142, 62, 34, title_max, kSnow, Weight::Regular, Align::Left);
    if (hero_tile) draw_badges(ui, hero_tile->badges, M, 236, title_max);

    const int sec_y = 356;
    const int search_w = 392;
    filter_row(ui, h, M, sec_y, right - search_w - 20);
    cloud_search_box(ui, h, right - search_w, sec_y, search_w, 46);
    if (pages > 1) {
        char page_info[32];
        snprintf(page_info, sizeof page_info, "%d / %d", page + 1, pages);
        ui.text(page_info, right, sec_y + 54, 18, kSteel, Weight::Regular, Align::Right);
    }

    const int rails_y = 428;
    if (n == 0) {
        const char *title = h.filter == 0 ? "No recently played games" : "No games here";
        const char *line = h.filter == 0 ? "Browse All games to pick a cloud title." : "Try another filter.";
        int hgt = std::clamp(H - rails_y - 190, 240, 420);
        empty_panel(ui, Icon::Cloud, title, line, M, rails_y, cw, hgt);
        return;
    }

    const int gap = 16;
    const int tw = (cw - (kTitleColumns - 1) * gap) / kTitleColumns;
    const int th = tw * 10 / 16;
    const int start = page * kTitlesPerPage;
    const int count = std::min(n - start, kTitlesPerPage);
    int focus_local = -1;
    for (int local = 0; local < count; local++) {
        int i = start + local;
        int col = local % kTitleColumns, row = local / kTitleColumns;
        int x = M + col * (tw + gap), y = rails_y + row * (th + gap);
        if (y + th > H - 120) break;
        bool focused = h.focus >= 1 && focus_idx == i;
        if (focused) {
            focus_local = local;
            continue;
        }
        bool hov = ui.hover(hit::kTitleBase + i, x, y, tw, th);
        title_card(ui, h.titles[static_cast<size_t>(i)], x, y, tw, th, false, hov && !focused);
    }
    if (focus_local >= 0) {
        int col = focus_local % kTitleColumns, row = focus_local / kTitleColumns;
        int x = M + col * (tw + gap), y = rails_y + row * (th + gap);
        bool hov = ui.hover(hit::kTitleBase + start + focus_local, x, y, tw, th);
        title_card(ui, h.titles[static_cast<size_t>(start + focus_local)], x, y, tw, th, true, hov);
    }
    (void)pip;
}

void console_card(Ui &ui, const ConsoleTile &c, int x, int y, int w, int h, bool focused, bool hovered) {
    ui.rounded(x, y, w, h, 16, item_fill(focused, hovered));
    item_state_ring(ui, x, y, w, h, 16, focused, hovered && !focused);

    const int pad = 16;
    const int px = x + pad, py = y + pad, pw = w - 2 * pad;
    const int ph = std::clamp(h * 46 / 100, 140, 216);
    ui.rounded(px, py, pw, ph, 12, kInk);
    const int ccx = px + pw / 2, ccy = py + ph / 2;
    ui.icon(Icon::Console, ccx, ccy, std::min(pw, ph) * 36 / 100, focused || hovered ? kSnow : kFog);

    PowerInfo pi = pretty_power(c.status);
    const char *type = pretty_console_type(c.type);
    fit_text(ui, type, px + 16, py + 12, 17, 14, pw - 120, kSteel, Weight::Regular, Align::Left);
    ui.text(pi.label, px + pw - 16, py + 12, 17, pi.color, Weight::Regular, Align::Right);

    const int tx = x + 20;
    const int tw = w - 40;
    int name_y = py + ph + 18;
    fit_text(ui, c.name.empty() ? "Xbox" : c.name, tx, name_y, 30, 20, tw, kSnow, Weight::Regular, Align::Left);

    const int bh = 56, bw = w - 40, bx = x + 20, by = y + h - 20 - bh;
    ui.rounded(bx, by, bw, bh, 10, focused ? kIon : kSurfaceHi);
    if (focused) ui.focus_ring(bx, by, bw, bh, 10, 2, kSnow);
    ui.text(T("Play"), bx + bw / 2, vcenter(ui, by, bh, 23, Weight::Regular), 23, focused ? kAbyss : kSnow,
            Weight::Regular, Align::Center);
}

void console_home(Ui &ui, const Home &h, int right) {
    const int M = margin(ui);
    const int cw = right - M;
    const int n = static_cast<int>(h.consoles.size());
    fit_text(ui, T("Your consoles"), M, 136, 52, 32, cw - 200, kSnow, Weight::Regular, Align::Left);
    {
        std::string meta = std::to_string(n) + " " + T("Consoles");
        ui.text(meta, right, 158, 18, kSteel, Weight::Regular, Align::Right);
    }

    if (n == 0) {
        empty_panel(ui, Icon::Console, "No consoles found", "Enable Remote features on your Xbox.", M, 240, cw,
                    380);
        return;
    }
    const int show = std::min(n, 5);
    const int gap = 16;
    int card_w = (cw - (show - 1) * gap) / show;
    if (show == 1) card_w = std::min(cw, 600);
    const int top = 240;
    const int card_h = std::clamp(ui.height() - top - 176, 360, 470);
    const int focus_idx = h.focus >= 1 ? h.focus - 1 : -1;
    int start = 0;
    if (focus_idx >= show) start = std::clamp(focus_idx - (show - 1) / 2, 0, n - show);
    for (int s = 0; s < show; s++) {
        int i = start + s;
        int x = M + s * (card_w + gap);
        if (x + card_w > right) card_w = right - x;
        if (card_w < 180) break;
        bool hov = ui.hover(hit::kConsoleCardBase + i, x, top, card_w, card_h);
        console_card(ui, h.consoles[static_cast<size_t>(i)], x, top, card_w, card_h, focus_idx == i, hov);
    }
}

// ---------------------------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------------------------
void settings_panel(Ui &ui, int x, int y, int w, int h, Color fill = kSurface) {
    ui.rounded(x, y, w, h, 16, fill);
}

void settings(Ui &ui, const std::vector<SettingRow> &rows, int focus, int confirm_action, int dialog_focus,
              bool pip) {
    const int M = margin(ui);
    const int right = content_right(ui);
    const int cw = right - M;
    stage_bg(ui);
    ui.set_hover_enabled(confirm_action == 0);
    char version[48];
    snprintf(version, sizeof version, "v%s", XC_APP_VERSION);
    top_bar_sub(ui, "Settings", version);

    fit_text(ui, T("Settings"), M, 134, 52, 32, cw, kSnow, Weight::Regular, Align::Left);

    int total = static_cast<int>(rows.size());
    if (total == 0) {
        const Hint hints[] = {{"BACK", pip ? "Resume" : "Save"}};
        footer_hints(ui, hints, 1);
        return;
    }
    focus = std::clamp(focus, 0, total - 1);
    const int visible = 7;
    const int slot_h = 78, row_h = 76, pad = 8;
    const int top = 208;
    const int list_h = visible * slot_h + 2 * pad;
    const int list_w = (cw - 28) * 56 / 100;
    const int detail_x = M + list_w + 28;
    const int detail_w = right - detail_x;
    int start = std::clamp(focus - visible / 2, 0, std::max(0, total - visible));

    char meta[48] = {};
    snprintf(meta, sizeof meta, "%d / %d", focus + 1, total);
    ui.text(meta, right, 158, 18, kSteel, Weight::Regular, Align::Right);

    settings_panel(ui, M, top, list_w, list_h);
    for (int i = start; i < total && i < start + visible; i++) {
        const SettingRow &row = rows[static_cast<size_t>(i)];
        const std::string label = T(row.label.c_str());
        const std::string value = T(row.value.c_str());
        int y = top + pad + (i - start) * slot_h;
        int x = M + pad, w = list_w - 2 * pad;
        bool f = i == focus;
        bool hov = ui.hover(hit::kSettingRowBase + i, x, y, w, row_h);
        bool danger = row.label == "Sign out";
        Color accent = danger ? kCoral : kIon;
        if (f || hov) ui.rounded(x, y, w, row_h, 10, f ? kSurfaceHi : kSurface);
        item_state_ring(ui, x, y, w, row_h, 10, f, hov && !f);
        if (!f && !hov && i + 1 < total) ui.fill(x + 20, y + row_h - 1, w - 40, 1, kHairline);
        const int label_x = x + 20;
        if (row.action) {
            int chip_w = std::clamp(ui.measure(value, 21, Weight::Regular) + 36, 96, 260);
            int chip_x = x + w - 16 - chip_w;
            int chip_y = y + (row_h - 42) / 2;
            ui.rounded(chip_x, chip_y, chip_w, 42, 9, f ? accent : kSurfaceHi);
            if (f) ui.focus_ring(chip_x, chip_y, chip_w, 42, 9, 2, kSnow);
            else if (hov) ui.focus_ring(chip_x, chip_y, chip_w, 42, 9, 1, kHoverRing);
            fit_text(ui, value, chip_x + chip_w / 2, vcenter(ui, chip_y, 42, 21, Weight::Regular), 21, 17,
                     chip_w - 18, f ? kAbyss : (danger ? Color{255, 176, 184} : kSnow), Weight::Regular,
                     Align::Center);
            fit_text(ui, label, label_x, vcenter(ui, y, row_h, 25, Weight::Regular), 25, 19,
                     std::max(50, chip_x - label_x - 14), f || hov ? kSnow : kFog, Weight::Regular, Align::Left);
        } else {
            int val_size = 22;
            int val_w = std::min(ui.measure(value, val_size, Weight::Regular), std::max(80, w / 2));
            int text_right = x + w - 20;
            int chev_l_x = 0;
            if (f) {
                ui.icon(Icon::ChevronRight, x + w - 22, y + row_h / 2, 17, kSnow);
                text_right = x + w - 44;
                fit_text(ui, value, text_right, vcenter(ui, y, row_h, val_size, Weight::Regular), val_size, 17,
                         240, kSnow, Weight::Regular, Align::Right);
                chev_l_x = text_right - val_w - 17;
                ui.icon(Icon::ChevronLeft, chev_l_x, y + row_h / 2, 17, kSnow);
            } else {
                fit_text(ui, value, text_right, vcenter(ui, y, row_h, val_size, Weight::Regular), val_size, 17,
                         240, hov ? kSnow : kFog, Weight::Regular, Align::Right);
            }
            int label_max = std::max(50, (f ? (chev_l_x - 14) : (text_right - val_w - 16)) - label_x);
            fit_text(ui, label, label_x, vcenter(ui, y, row_h, 25, Weight::Regular), 25, 19, label_max,
                     f || hov ? kSnow : kFog, Weight::Regular, Align::Left);
        }
    }

    // Contextual detail panel.
    const SettingRow &sel = rows[static_cast<size_t>(focus)];
    const bool danger = sel.label == "Sign out";
    const Color accent = danger ? kCoral : kSnow;
    settings_panel(ui, detail_x, top, detail_w, list_h);
    const int dx = detail_x + 32;
    const int dw = detail_w - 64;
    const std::string sel_label = T(sel.label.c_str());
    const std::string sel_value = T(sel.value.c_str());
    const std::string sel_help = T(sel.help.c_str());
    fit_text(ui, sel_label, dx, top + 32, 32, 23, dw, kSnow, Weight::Regular, Align::Left);
    fit_text(ui, sel_value, dx, top + 84, 56, 30, dw, accent, Weight::Regular, Align::Left);
    ui.fill(dx, top + 170, dw, 1, kHairline);
    draw_wrapped(ui, sel_help, dx, top + 196, 23, dw, 8, kFog, Weight::Regular, Align::Left, 6);
    const int hy = top + list_h - 58;
    if (sel.action) inline_hint(ui, "OK", "Select", dx, hy);
    else inline_hint(ui, "LEFT / RIGHT", "Change", dx, hy);

    Hint hints[4];
    int hn = 0;
    if (confirm_action != 0) {
        if (confirm_action == 2)
            confirm_modal(ui, "Restore defaults?", "Reset all settings to their recommended values.", "Reset",
                          dialog_focus, Icon::Reset);
        else
            confirm_modal(ui, "Sign out?", "This TV will forget your account.", "Sign out", dialog_focus,
                          Icon::SignOut);
        hints[hn++] = {"LEFT / RIGHT", "Choose"};
        hints[hn++] = {"OK", "Confirm"};
        hints[hn++] = {"BACK", "Cancel"};
        footer_hints(ui, hints, hn);
        return;
    }
    hints[hn++] = {"OK", sel.action ? "Open" : "Select"};
    if (!sel.action) hints[hn++] = {"LEFT / RIGHT", "Change"};
    hints[hn++] = {"BACK", pip ? "Resume" : "Save"};
    footer_hints(ui, hints, hn);
}

// ---------------------------------------------------------------------------------------------
// Controllers / pairing
// ---------------------------------------------------------------------------------------------
void pairing(Ui &ui, const PairState &s, bool pip) {
    (void)pip;
    const int M = margin(ui);
    const int right = content_right(ui);
    const int cw = right - M;
    stage_bg(ui);
    ui.set_hover_enabled(!s.confirm_unpair);
    bool show_pad = s.pad_present || !s.pad_name.empty() || s.hint_pad;
    top_bar_sub(ui, "Controllers", nullptr, show_pad, s.pad_present, &s.pad_name);

    fit_text(ui, T("Controllers"), M, 134, 52, 32, cw - 240, kSnow, Weight::Regular, Align::Left);
    if (!s.scanning) {
        std::string meta = std::to_string(s.connected.size()) + " " + T("Connected");
        ui.text(meta, right, 158, 18, kSteel, Weight::Regular, Align::Right);
    } else {
        ui.text(T("Scanning"), right, 158, 18, kSteel, Weight::Regular, Align::Right);
    }

    const char *ok = s.hint_pad ? "A" : "OK";
    const char *back = s.hint_pad ? "B" : "BACK";

    if (!s.can_pair) {
        const int pw = std::min(cw, 1020), ph = 420;
        const int px = M + (cw - pw) / 2, py = 250;
        ui.rounded(px, py, pw, ph, 16, kSurface);
        int cx = px + pw / 2;
        ui.icon(Icon::Controller, cx, py + 80, 52, kSteel);
        fit_text(ui, T("Pair in TV Settings"), cx, py + 138, 34, 24, pw - 120, kSnow, Weight::Regular,
                 Align::Center);
        std::string status = s.status.empty()
                                 ? std::string(T("Use Bluetooth Connection to add a controller. Connected pads appear here."))
                                 : s.status;
        draw_wrapped(ui, plain_arrow(T(status.c_str())), cx, py + 202, 24, std::min(pw - 180, 880), 6, kFog,
                     Weight::Regular, Align::Center, 3);
        const Hint hints[] = {{back, "Back"}};
        footer_hints(ui, hints, 1);
        return;
    }

    const int paired_n = static_cast<int>(s.paired.size());
    const int disc_n = static_cast<int>(s.devices.size());
    const int total = 1 + paired_n + disc_n;
    const int visible = 7, slot_h = 94, row_h = 90, pad = 8;
    const int top = 210;
    const int list_w = (cw - 26) * 58 / 100;
    const int deck_x = M + list_w + 26;
    const int deck_w = right - deck_x;
    const int need_slots = std::max(total, 1 + std::min(4, static_cast<int>(s.connected.size())) + 1);
    const int slots = std::clamp(need_slots, 3, visible);
    const int list_h = slots * slot_h + pad + 4;
    int focus = std::clamp(s.focus, 0, std::max(0, total - 1));
    int start = std::clamp(focus - std::max(1, slots - 1) / 2, 0, std::max(0, total - slots));

    settings_panel(ui, M, top, list_w, list_h);
    for (int i = start; i < total && i < start + slots; i++) {
        int y = top + pad + (i - start) * slot_h;
        int x = M + pad, w = list_w - 2 * pad;
        bool f = i == focus;
        bool hov = ui.hover(i == 0 ? hit::kPairScan : hit::kPairRowBase + i, x, y, w, row_h);
        bool danger = false;
        if (i >= 1 && i <= paired_n) {
            const PairDevice &d = s.paired[static_cast<size_t>(i - 1)];
            danger = d.action == 1;
        }
        Color accent = danger ? kCoral : kIon;
        if (f || hov) ui.rounded(x, y, w, row_h, 10, f ? kSurfaceHi : kSurface);
        item_state_ring(ui, x, y, w, row_h, 10, f, hov && !f);
        if (!f && !hov && i + 1 < total) ui.fill(x + 20, y + row_h - 1, w - 40, 1, kHairline);
        int text_x = x + 20;
        int chip_right = x + w - 16;
        if (i == 0) {
            fit_text(ui, T("Scan for controllers"), text_x, vcenter(ui, y, row_h, 25, Weight::Regular), 25, 19,
                     chip_right - text_x - 120, f || hov ? kSnow : kFog, Weight::Regular, Align::Left);
            if (s.scanning || s.busy) {
                double tt = static_cast<double>(SDL_GetTicks()) / 1000.0;
                int lw = ui.measure(T("Scanning"), 20, Weight::Regular);
                ui.text(T("Scanning"), chip_right, vcenter(ui, y, row_h, 20, Weight::Regular), 20, kFog,
                        Weight::Regular, Align::Right);
                ui.spinner(chip_right - lw - 26, y + row_h / 2, 14, tt, kSteel);
            } else {
                const char *scan = T("Scan");
                int cwid = std::max(92, ui.measure(scan, 20, Weight::Regular) + 36);
                int chip_x = chip_right - cwid, chip_y = y + (row_h - 42) / 2;
                ui.rounded(chip_x, chip_y, cwid, 42, 9, f ? kIon : kSurfaceHi);
                if (f) ui.focus_ring(chip_x, chip_y, cwid, 42, 9, 2, kSnow);
                else if (hov) ui.focus_ring(chip_x, chip_y, cwid, 42, 9, 1, kHoverRing);
                ui.text(scan, chip_x + cwid / 2, vcenter(ui, chip_y, 42, 20, Weight::Regular), 20,
                        f ? kAbyss : kSnow, Weight::Regular, Align::Center);
            }
        } else if (i <= paired_n) {
            const PairDevice &d = s.paired[static_cast<size_t>(i - 1)];
            const char *act = T(d.action == 1 ? "Unpair" : (d.connected ? "Disconnect" : "Connect"));
            int chip_w = std::clamp(ui.measure(act, 20, Weight::Regular) + 36, 110, 210);
            int chip_x = chip_right - (f ? 28 : 0) - chip_w;
            int chip_y = y + (row_h - 42) / 2;
            if (f) {
                ui.icon(Icon::ChevronLeft, chip_x - 18, y + row_h / 2, 16, kSnow);
                ui.icon(Icon::ChevronRight, chip_x + chip_w + 18, y + row_h / 2, 16, kSnow);
            }
            int name_max = chip_x - 14 - text_x - (f ? 10 : 0);
            fit_text(ui, d.name, text_x, y + 16, 25, 18, name_max, kSnow, Weight::Regular, Align::Left);
            ui.text(T(d.connected ? "Connected" : "Paired"), text_x, y + 50, 18,
                    d.connected ? kSnow : kSteel, Weight::Regular);
            ui.rounded(chip_x, chip_y, chip_w, 42, 9, f ? accent : kSurfaceHi);
            if (f) ui.focus_ring(chip_x, chip_y, chip_w, 42, 9, 2, kSnow);
            else if (hov) ui.focus_ring(chip_x, chip_y, chip_w, 42, 9, 1, kHoverRing);
            fit_text(ui, act, chip_x + chip_w / 2, vcenter(ui, chip_y, 42, 20, Weight::Regular), 20, 16,
                     chip_w - 18, f ? kAbyss : (danger ? Color{255, 176, 184} : kSnow), Weight::Regular,
                     Align::Center);
        } else {
            const PairDevice &d = s.devices[static_cast<size_t>(i - 1 - paired_n)];
            const char *pair_label = T("Pair");
            int chip_w = std::max(92, ui.measure(pair_label, 20, Weight::Regular) + 36);
            int chip_x = chip_right - (f ? 28 : 0) - chip_w;
            int chip_y = y + (row_h - 42) / 2;
            if (f) {
                ui.icon(Icon::ChevronLeft, chip_x - 18, y + row_h / 2, 16, kSnow);
                ui.icon(Icon::ChevronRight, chip_x + chip_w + 18, y + row_h / 2, 16, kSnow);
            }
            fit_text(ui, d.name, text_x, y + 16, 25, 18, chip_x - 14 - text_x - (f ? 10 : 0), kSnow,
                     Weight::Regular, Align::Left);
            fit_text(ui, d.address, text_x, y + 50, 17, 14, chip_x - 14 - text_x, kSteel, Weight::Regular,
                     Align::Left);
            ui.rounded(chip_x, chip_y, chip_w, 42, 9, f ? kIon : kSurfaceHi);
            if (f) ui.focus_ring(chip_x, chip_y, chip_w, 42, 9, 2, kSnow);
            else if (hov) ui.focus_ring(chip_x, chip_y, chip_w, 42, 9, 1, kHoverRing);
            ui.text(pair_label, chip_x + chip_w / 2, vcenter(ui, chip_y, 42, 20, Weight::Regular), 20,
                    f ? kAbyss : kSnow, Weight::Regular, Align::Center);
        }
    }

    // Connected / status deck.
    settings_panel(ui, deck_x, top, deck_w, list_h);
    ui.text(T("Connected"), deck_x + 22, top + 16, 20, kFog, Weight::Regular);
    if (s.scanning || s.busy) {
        double tt = static_cast<double>(SDL_GetTicks()) / 1000.0;
        ui.spinner(deck_x + deck_w - 98, top + 28, 12, tt, kSteel);
        ui.text(T("Scanning"), deck_x + deck_w - 20, top + 16, 18, kSteel, Weight::Regular, Align::Right);
    }
    if (s.connected.empty()) {
        ui.icon(Icon::Controller, deck_x + 44, top + 80, 26, kSteel);
        ui.text(T("No controllers connected"), deck_x + 70, top + 66, 21, kSteel, Weight::Regular);
    } else {
        for (size_t i = 0; i < s.connected.size() && i < 4; i++) {
            int ry = top + 58 + static_cast<int>(i) * 58;
            ui.icon(Icon::Controller, deck_x + 44, ry + 19, 21, kFog);
            fit_text(ui, s.connected[i], deck_x + 70, ry + 6, 21, 16, deck_w - 70 - 116, kSnow, Weight::Regular,
                     Align::Left);
            status_dot(ui, kIon, deck_x + deck_w - 78, ry + 20, 3);
            ui.text(T("Active"), deck_x + deck_w - 20, ry + 8, 18, kSteel, Weight::Regular, Align::Right);
        }
    }
    const int slot_rows = std::max(1, std::min(4, static_cast<int>(s.connected.size())));
    const int divider_y = top + 58 + slot_rows * 58 + 4;
    ui.fill(deck_x + 22, divider_y, deck_w - 44, 1, kHairline);
    const int status_y = divider_y + 24;
    int avail_bottom = top + list_h - 20 - (s.info.empty() ? 0 : 34);
    int lh = ui.line_height(21, Weight::Regular) + 4;
    int max_lines = std::clamp((avail_bottom - status_y) / std::max(1, lh), 1, 4);
    draw_wrapped(ui, T(s.status.c_str()), deck_x + 22, status_y, 21, deck_w - 44, 4, kFog, Weight::Regular,
                 Align::Left, max_lines);
    if (!s.info.empty())
        fit_text(ui, plain_arrow(s.info), deck_x + 22, top + list_h - 40, 18, 15, deck_w - 44, kSteel,
                 Weight::Regular, Align::Left);

    Hint hints[4];
    int hn = 0;
    if (s.confirm_unpair) {
        confirm_modal(ui, "Unpair controller?", s.confirm_name, "Unpair", s.confirm_focus, Icon::Controller);
        hints[hn++] = {"LEFT / RIGHT", "Choose"};
        hints[hn++] = {ok, "Confirm"};
        hints[hn++] = {back, "Cancel"};
        footer_hints(ui, hints, hn);
        return;
    }
    hints[hn++] = {ok, "Select"};
    hints[hn++] = {"LEFT / RIGHT", "Action"};
    hints[hn++] = {s.hint_pad ? "LB / RB" : "CH+ / CH-", "Scan"};
    hints[hn++] = {back, "Back"};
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

void search(Ui &ui, const SearchState &s, bool pip) {
    (void)pip;
    const int H = ui.height(), M = margin(ui);
    const int right = content_right(ui);
    const int cw = right - M;
    stage_bg(ui);
    bool show_pad = s.pad_present || !s.pad_name.empty() || s.hint_pad;
    top_bar_sub(ui, "Search", nullptr, show_pad, s.pad_present, &s.pad_name);

    const int n = static_cast<int>(s.results.size());
    fit_text(ui, T("Search"), M, 134, 52, 32, cw - 280, kSnow, Weight::Regular, Align::Left);
    if (!s.query.empty()) {
        std::string meta = std::to_string(n) + " " + T("Results");
        ui.text(meta, right, 158, 18, kSteel, Weight::Regular, Align::Right);
    }

    // Query field.
    const bool has_query = !s.query.empty();
    const int fy = 204, fh = 74;
    int fx = M, fw = cw;
    ui.rounded(fx, fy, fw, fh, 12, kSurface);
    if (!has_query) {
        ui.text(T("Search games"), fx + 26, vcenter(ui, fy, fh, 28, Weight::Regular), 28, kSteel, Weight::Regular);
    } else {
        int qw = fit_text(ui, s.query, fx + 26, vcenter(ui, fy, fh, 30, Weight::Regular), 30, 21, fw - 76, kSnow,
                          Weight::Regular, Align::Left);
        int cursor_x = std::min(fx + 26 + qw + 5, fx + fw - 26);
        ui.fill(cursor_x, fy + 20, 3, fh - 40, kSnow);
    }

    const int body_y = 300;
    const int col_gap = 22;
    const int left_w = (cw - col_gap) * 57 / 100;
    const int rx = M + left_w + col_gap;
    const int rw = right - rx;
    const int deck_h = std::min(600, H - body_y - 136);

    // Left deck: on-screen keyboard.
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
    const int deck_pad = 14, k_gap = 10;
    const int inner_w = left_w - 2 * deck_pad;
    double limit = 1e9;
    for (const auto &row : rows) {
        double units = 0;
        for (const auto &key : row) units += mult(key) / 100.0;
        int gaps = (static_cast<int>(row.size()) - 1) * k_gap;
        limit = std::min(limit, (inner_w - gaps) / units);
    }
    int unit = std::max(36, static_cast<int>(std::floor(limit)));
    int kh_width = std::clamp(unit * 125 / 100, 62, 124);
    int kh_fill = (deck_h - 2 * deck_pad - 3 * k_gap) / 4;
    int kh = std::clamp(kh_fill, 62, std::max(62, std::min(126, unit * 155 / 100)));
    kh = std::max(kh, std::min(126, kh_width));
    const int rows_h = static_cast<int>(rows.size()) * kh + (static_cast<int>(rows.size()) - 1) * k_gap;
    settings_panel(ui, M, body_y, left_w, deck_h);

    int flat = 0;
    int ky = body_y + (deck_h - rows_h) / 2;
    for (const auto &row : rows) {
        int row_w = 0;
        for (const auto &key : row) row_w += unit * mult(key) / 100;
        row_w += (static_cast<int>(row.size()) - 1) * k_gap;
        int kx = M + (left_w - row_w) / 2;
        for (const auto &key : row) {
            int kw = unit * mult(key) / 100;
            bool focused = s.result_focus < 0 && s.key_focus == flat;
            bool hov = ui.hover(hit::kKeyboardBase + flat, kx, ky, kw, kh);
            bool word = key.size() > 1;
            if (focused) {
                ui.rounded(kx, ky, kw, kh, 9, kSnow);
            } else {
                ui.rounded(kx, ky, kw, kh, 9, kSurfaceHi);
                if (hov) ui.focus_ring(kx, ky, kw, kh, 9, 1, kHoverRing);
            }
            std::string shown = pretty_key(key);
            if (word) {
                int fs = std::clamp(kh * 20 / 100, 20, 24);
                fit_text(ui, shown, kx + kw / 2, vcenter(ui, ky, kh, fs, Weight::Regular), fs, 15, kw - 12,
                         focused ? kAbyss : kSnow, Weight::Regular, Align::Center);
            } else {
                int fs = std::clamp(kh * 44 / 100, 25, 32);
                ui.text(shown, kx + kw / 2, vcenter(ui, ky, kh, fs, Weight::Regular), fs,
                        focused ? kAbyss : kSnow, Weight::Regular, Align::Center);
            }
            kx += kw + k_gap;
            flat++;
        }
        ky += kh + k_gap;
    }

    // Right deck: results.
    settings_panel(ui, rx, body_y, rw, deck_h);
    ui.text(T("Results"), rx + 22, body_y + 16, 20, kSteel, Weight::Regular);
    if (s.query.empty()) {
        int cy = body_y + deck_h / 2;
        ui.text(T("No results yet"), rx + rw / 2, cy, 27, kSteel, Weight::Regular, Align::Center);
    } else if (n == 0) {
        int cy = body_y + deck_h / 2;
        ui.text(T("No matches"), rx + rw / 2, cy, 27, kSteel, Weight::Regular, Align::Center);
    } else {
        int pages = std::max(1, (n + kSearchVisible - 1) / kSearchVisible);
        int page = s.result_focus >= 0 ? s.result_focus / kSearchVisible
                                       : std::clamp(s.result_page, 0, pages - 1);
        char info[48];
        snprintf(info, sizeof info, "%d / %d", page + 1, pages);
        ui.text(info, rx + rw - 22, body_y + 16, 18, kSteel, Weight::Regular, Align::Right);
        const int head_h = 56;
        const int row_gap = 8;
        const int row_h = std::clamp((deck_h - head_h - 12 - (kSearchVisible - 1) * row_gap) / kSearchVisible, 60, 112);
        for (int i = page * kSearchVisible; i < n && i < (page + 1) * kSearchVisible; i++) {
            int local = i - page * kSearchVisible;
            int y = body_y + head_h + local * (row_h + row_gap);
            if (y + row_h > body_y + deck_h - 10) break;
            bool f = s.result_focus == i;
            int x = rx + 10, w = rw - 20;
            bool hov = ui.hover(hit::kSearchResultBase + i, x, y, w, row_h);
            ui.rounded(x, y, w, row_h, 10, f ? kSurfaceHi : (hov ? kSurface : kInk));
            item_state_ring(ui, x, y, w, row_h, 10, f, hov && !f);
            const TitleTile &t = s.results[static_cast<size_t>(i)];
            const int ah = row_h - 16;
            const int aw = ah * 16 / 9;
            int ax = x + 8, ay = y + 8;
            art_cover_rounded(ui, t.art, ax, ay, aw, ah, 8, kInk, Icon::Cloud);
            const int txx = ax + aw + 14;
            const int avail = x + w - 10 - txx;
            fit_text(ui, t.name, txx, y + 12, 25, 18, avail, kSnow, Weight::Regular, Align::Left);
            draw_badges(ui, t.badges, txx, y + row_h - 38, std::max(40, avail));
        }
    }

    Hint hints[5];
    int hn = 0;
    const char *ok = s.hint_pad ? "A" : "OK";
    const char *back = s.hint_pad ? "B" : "BACK";
    if (s.result_focus >= 0) {
        hints[hn++] = {ok, "Play"};
        hints[hn++] = {"UP / DOWN", "Move"};
        hints[hn++] = {s.hint_pad ? "LB / RB" : "CH+ / CH-", "Page"};
        hints[hn++] = {back, "Back"};
    } else {
        hints[hn++] = {ok, "Type"};
        hints[hn++] = {"DOWN", "Results"};
        hints[hn++] = {s.hint_pad ? "LB / RB" : "CH+ / CH-", "Page"};
        hints[hn++] = {back, "Back"};
    }
    footer_hints(ui, hints, hn);
}

// ---------------------------------------------------------------------------------------------
// Streaming overlays
// ---------------------------------------------------------------------------------------------
void idle_warning(Ui &ui, int seconds) {
    const int W = ui.width();
    ui.clear({0, 0, 0, 0});
    const int w = 900, h = 136, x = (W - w) / 2, y = 44;
    ui.rounded(x, y, w, h, 16, kSurface);
    ui.icon(Icon::Warning, x + 49, y + 48, 32, kAmber);
    ui.text(T("Still playing?"), x + 88, y + 22, 32, kSnow, Weight::Regular);
    ui.text(T("Press any button to keep playing"), x + 88, y + 66, 22, kFog, Weight::Regular);
    int secs = std::max(0, seconds);
    char time[32];
    snprintf(time, sizeof time, "%d:%02d", secs / 60, secs % 60);
    Color tc = seconds <= 15 ? kCoral : kAmber;
    ui.text(time, x + w - 30, y + 26, 40, tc, Weight::Regular, Align::Right);
    const int pct = std::clamp(seconds * 100 / 120, 0, 100);
    const int track_x = x + 26, track_w = w - 52;
    ui.rounded(track_x, y + h - 20, track_w, 4, 2, Color{255, 255, 255, 26});
    if (pct > 0) ui.rounded(track_x, y + h - 20, std::max(4, track_w * pct / 100), 4, 2, tc);
}

void stream_menu(Ui &ui, int focus, bool hud_on, bool logs_on, const std::string &title, bool cloud, int confirm_dialog,
                 int confirm_focus) {
    const int W = ui.width(), H = ui.height(), M = margin(ui);
    ui.clear({0, 0, 0, 0});
    ui.set_hover_enabled(confirm_dialog == 0);
    ui.fill(0, 0, W, H, Color{3, 4, 6, 96});
    ui.gradient(0, 0, W, H, Color{3, 4, 6, 212}, Color{3, 4, 6, 0}, true);

    const int px = M, py = 56, pw = 640, ph = H - 112;
    ui.rounded(px, py, pw, ph, 20, kSurface);

    brand_mark(ui, px + 28, py + 24, 38);
    ui.text(T("Guide"), px + 78, vcenter(ui, py + 24, 38, 26, Weight::Regular), 26, kSnow, Weight::Regular);
    ui.text(T(cloud ? "Cloud gaming" : "Remote play"), px + 28, py + 86, 18, kSteel, Weight::Regular);
    fit_text(ui, title.empty() ? std::string(T("Session")) : title, px + 28, py + 112, 34, 24, pw - 56, kSnow,
             Weight::Regular, Align::Left);
    ui.text(T("Streaming"), px + 28, py + 158, 19, kFog, Weight::Regular);

    static const char *const items[] = {"Resume", "Browse while playing", "Performance HUD", "Session logs",
                                        "End session", "Restart Xbox", "Quit app"};
    static const Icon icons[] = {Icon::Play, Icon::PictureInPicture, Icon::Gauge, Icon::Info, Icon::Power,
                                 Icon::Reset, Icon::Exit};
    const int count = cloud ? 6 : 7;
    auto item_at = [cloud](int i) { return cloud && i >= 5 ? i + 1 : i; };
    const int iy0 = py + 206, ih = 86, igap = 8;
    const int ix = px + 20, iw = pw - 40;
    for (int i = 0; i < count; i++) {
        const int k = item_at(i);
        int iy = iy0 + i * (ih + igap);
        bool f = focus == i;
        bool hov = ui.hover(hit::kStreamItemBase + i, ix, iy, iw, ih);
        bool danger = k == 4 || k == 5;
        if (f || hov) ui.rounded(ix, iy, iw, ih, 10, f ? kSurfaceHi : kSurface);
        else ui.rounded(ix, iy, iw, ih, 10, kInk);
        item_state_ring(ui, ix, iy, iw, ih, 10, f, hov && !f);
        ui.icon(icons[k], ix + 36, iy + ih / 2, 24, danger ? kCoral : (f || hov ? kSnow : kSteel));
        fit_text(ui, T(items[k]), ix + 70, vcenter(ui, iy, ih, 24, Weight::Regular), 24, 18, iw - 70 - 112,
                 danger ? kCoral : (f || hov ? kSnow : kFog), Weight::Regular, Align::Left);
        if (k == 2 || k == 3) {
            bool on = k == 2 ? hud_on : logs_on;
            const int sw = 54, sh = 30;
            int sx = ix + iw - 20 - sw, sy = iy + (ih - sh) / 2;
            ui.text(T(on ? "On" : "Off"), sx - 12, vcenter(ui, iy, ih, 18, Weight::Regular), 18,
                    on ? kSnow : kSteel, Weight::Regular, Align::Right);
            ui.rounded(sx, sy, sw, sh, sh / 2, on ? kIon : kSurfaceHi);
            int kx = on ? sx + sw - sh / 2 : sx + sh / 2;
            ui.rounded(kx - 10, sy + 5, 20, 20, 10, on ? kAbyss : kFog);
        }
    }
    const int hy = py + ph - 54;
    int hx = px + 28;
    if (confirm_dialog != 0) {
        const char *title = confirm_dialog == 1 ? "End session?" : confirm_dialog == 2 ? "Quit app?" : "Restart Xbox?";
        const char *body = confirm_dialog == 1 ? "This closes the game on the server."
                           : confirm_dialog == 2 ? "This ends your stream and closes the app."
                           : "This restarts your console and ends Remote Play. Reconnect once it is back online.";
        const char *action = confirm_dialog == 1 ? "End" : confirm_dialog == 2 ? "Quit" : "Restart";
        Icon icon = confirm_dialog == 1 ? Icon::Power : confirm_dialog == 2 ? Icon::Exit : Icon::Reset;
        confirm_modal(ui, title, body, action, confirm_focus, icon);
        hx += inline_hint(ui, "LEFT / RIGHT", "Choose", hx, hy) + 22;
        hx += inline_hint(ui, "A", "Confirm", hx, hy) + 22;
        inline_hint(ui, "B", "Cancel", hx, hy);
        return;
    }
    hx += inline_hint(ui, "A", "Select", hx, hy) + 22;
    inline_hint(ui, "B", "Resume", hx, hy);
}

void stream_hint(Ui &ui, const std::string &text) {
    const int W = ui.width(), H = ui.height();
    int tw = ui.measure(text, 23, Weight::Regular);
    int w = std::min(W - 120, tw + 82);
    int h = 52, x = (W - w) / 2, y = H - 96;
    ui.rounded(x, y, w, h, 12, kSurface);
    ui.icon(Icon::Controller, x + 30, y + h / 2, 21, kSteel);
    fit_text(ui, text, x + 52, vcenter(ui, y, h, 23, Weight::Regular), 23, 16, w - 68, kSnow, Weight::Regular,
             Align::Left);
}

void hud(Ui &ui, const std::vector<std::string> &lines) {
    if (lines.empty()) return;
    const int W = ui.width();
    int max_w = 0;
    for (size_t i = 0; i < lines.size(); i++) {
        int sz = i == 0 ? 18 : 19;
        int w = ui.measure(lines[i], sz, Weight::Regular);
        max_w = std::max(max_w, w);
    }
    const int w = std::clamp(max_w + 52, 400, W - 48);
    const int lh = 31;
    const int h = 52 + (static_cast<int>(lines.size()) - 1) * lh + 12;
    const int x = 24, y = 22;
    ui.rounded(x, y, w, h, 12, kSurface);
    fit_text(ui, lines[0], x + 22, y + 12, 18, 15, w - 44, kSnow, Weight::Regular, Align::Left);
    ui.fill(x + 22, y + 44, w - 44, 1, kHairline);
    int ly = y + 52;
    for (size_t i = 1; i < lines.size(); i++) {
        fit_text(ui, lines[i], x + 22, ly, 19, 15, w - 44, kFog, Weight::Regular, Align::Left);
        ly += lh;
    }
}

void log_overlay(Ui &ui, const std::vector<std::string> &lines) {
    const int W = ui.width(), H = ui.height();
    int n = std::min<int>(static_cast<int>(lines.size()), 9);
    if (n <= 0) return;
    const int x = 24, w = W - 48, lh = 31;
    int h = 48 + n * lh + 12;
    int y = H - 24 - h;
    ui.rounded(x, y, w, h, 12, kSurface);
    ui.text(T("Session log"), x + 22, y + 10, 18, kSteel, Weight::Regular);
    ui.fill(x + 22, y + 40, w - 44, 1, kHairline);
    int ly = y + 48;
    for (int i = static_cast<int>(lines.size()) - n; i < static_cast<int>(lines.size()); i++) {
        fit_text(ui, lines[static_cast<size_t>(i)], x + 22, ly, 19, 15, w - 44, kFog, Weight::Regular, Align::Left);
        ly += lh;
    }
}

// ---------------------------------------------------------------------------------------------
// Sign in
// ---------------------------------------------------------------------------------------------
void sign_in(Ui &ui, const SignIn &s, double t) {
    const int W = ui.width(), M = margin(ui);
    stage_bg(ui);
    brand_lockup(ui, M, 26);

    const int qw = 520, qh = 540;
    const int qx = W - M - qw, qy = 166;
    const int left_max = qx - M - 80;

    fit_text(ui, T("Link your TV."), M, 180, 76, 48, left_max, kSnow, Weight::Regular, Align::Left);
    ui.text(T("Sign in with your Microsoft account to start streaming."), M, 294, 26, kFog, Weight::Regular);

    const std::string base_uri = s.uri.empty() ? "https://www.microsoft.com/link" : s.uri;
    const std::string url = display_uri(base_uri);
    ui.text("1", M, 358, 22, kSteel, Weight::Regular);
    ui.text(T("On your phone or computer"), M + 36, 360, 20, kFog, Weight::Regular);
    fit_text(ui, url, M + 36, 390, 46, 30, left_max - 36, kSnow, Weight::Regular, Align::Left);

    ui.text("2", M, 480, 22, kSteel, Weight::Regular);
    ui.text(T("Enter this code"), M + 36, 482, 20, kFog, Weight::Regular);
    const int code_y = 520, code_h = 104;
    const int cx0 = M + 36;
    if (s.code.empty()) {
        int bw = std::min(560, left_max - 36);
        ui.rounded(cx0, code_y, bw, code_h, 12, kSurface);
        ui.spinner(cx0 + 46, code_y + code_h / 2, 21, t, kSteel);
        ui.text(T("Requesting code\xE2\x80\xA6"), cx0 + 90, vcenter(ui, code_y, code_h, 24, Weight::Regular), 24,
                kFog, Weight::Regular);
    } else {
        int n = static_cast<int>(s.code.size());
        const int gap = 10;
        int avail = left_max - 36;
        int cell = 78;
        if (n > 0) cell = std::min(cell, (avail - (n - 1) * gap) / n);
        cell = std::max(cell, 42);
        int font = std::clamp(cell * 68 / 100, 28, 50);
        int cx = cx0;
        for (int i = 0; i < n; i++) {
            ui.rounded(cx, code_y, cell, code_h, 12, kSurface);
            std::string ch(1, s.code[static_cast<size_t>(i)]);
            ui.text(ch, cx + cell / 2, vcenter(ui, code_y, code_h, font, Weight::Regular), font, kSnow,
                    Weight::Regular, Align::Center);
            cx += cell + gap;
        }
    }

    const int status_y = 662;
    if (!s.error.empty()) {
        ui.icon(Icon::Warning, M + 14, status_y + 30, 26, kCoral);
        draw_wrapped(ui, s.error, M + 46, status_y + 10, 23, std::min(left_max - 46, 960), 4, kCoral,
                     Weight::Regular, Align::Left, 2);
    } else if (!s.code.empty()) {
        ui.spinner(M + 15, status_y + 30, 16, t, kSteel);
        const char *msg = T("Waiting for approval");
        ui.text(msg, M + 44, status_y + 16, 24, kSnow, Weight::Regular);
        int mw = ui.measure(msg, 24, Weight::Regular);
        int secs = std::max(0, static_cast<int>(s.seconds_left));
        char time[32];
        snprintf(time, sizeof time, "%d:%02d", secs / 60, secs % 60);
        int tw = ui.measure(time, 24, Weight::Regular);
        int chip_x = M + 44 + mw + 18;
        ui.rounded(chip_x, status_y + 10, tw + 28, 40, 9, kSurface);
        ui.text(time, chip_x + 14, vcenter(ui, status_y + 10, 40, 24, Weight::Regular), 24, kSnow,
                Weight::Regular);
    } else {
        ui.spinner(M + 15, status_y + 30, 16, t, kSteel);
        ui.text(T("Preparing your sign-in code\xE2\x80\xA6"), M + 44, status_y + 16, 24, kFog, Weight::Regular);
    }

    // QR card.
    ui.rounded(qx, qy, qw, qh, 16, kSurface);
    ui.text(T("Scan with your phone"), qx + qw / 2, qy + 24, 20, kFog, Weight::Regular, Align::Center);
    const int qr_size = 392;
    const int qr_x = qx + (qw - qr_size) / 2, qr_y = qy + 78;
    if (!s.code.empty()) {
        if (!ui.qr(signin_qr_url(base_uri, s.code), qr_x, qr_y, qr_size)) {
            ui.rounded(qr_x, qr_y, qr_size, qr_size, 12, kInk);
            ui.text(T("QR unavailable"), qx + qw / 2, qr_y + qr_size / 2 - 12, 24, kSteel, Weight::Regular,
                    Align::Center);
        }
    } else {
        ui.rounded(qr_x, qr_y, qr_size, qr_size, 12, kInk);
        ui.spinner(qr_x + qr_size / 2, qr_y + qr_size / 2, 32, t, kSteel);
    }

    const Hint hints[] = {{"BACK", "Exit"}};
    footer_hints(ui, hints, 1);
}

// ---------------------------------------------------------------------------------------------
// Home
// ---------------------------------------------------------------------------------------------
void home(Ui &ui, const Home &h, bool pip) {
    const int W = ui.width(), H = ui.height();
    ui.set_hover_enabled(!h.confirm_exit);

    // Full-bleed dynamic background art: focused game fuels the backdrop.
    const int n = static_cast<int>(h.titles.size());
    const TitleTile *bg_tile = nullptr;
    if (n > 0) {
        int idx = 0;
        if (h.tab == 0) {
            if (h.focus >= 1 && h.focus <= n) idx = h.focus - 1;
            else if (h.focus == -4) idx = std::clamp(std::max(1, h.saved_grid_focus) - 1, 0, n - 1);
            else {
                int gf = std::max(1, h.saved_grid_focus);
                idx = std::clamp(gf - 1, 0, n - 1);
            }
        } else if (h.tab == 1) {
            idx = 0;
        }
        for (int k = 0; k < n; k++) {
            const TitleTile &cand = h.titles[static_cast<size_t>((idx + k) % n)];
            if (cand.art || cand.hero_art) {
                bg_tile = &cand;
                break;
            }
        }
    }
    SDL_Texture *bg_art = bg_tile ? (bg_tile->hero_art ? bg_tile->hero_art : bg_tile->art) : nullptr;
    if (bg_art) {
        ui.image_cover(bg_art, 0, 0, W, H);
        // Neutral ink scrims: art stays visible on the right, UI sits on calm darkness.
        ui.gradient(0, 0, W, H, alpha(kAbyss, 230), alpha(kAbyss, 58), true);
        ui.gradient(0, H * 34 / 100, W, H * 66 / 100, alpha(kAbyss, 0), alpha(kAbyss, 246), false);
        ui.gradient(0, 0, W, 152, alpha(kAbyss, 238), alpha(kAbyss, 0), false);
    } else {
        stage_bg(ui);
    }

    top_bar_home(ui, h);
    const int right = content_right(ui);

    if (h.tab == 0) {
        cloud_home(ui, h, right, pip);
    } else {
        console_home(ui, h, right);
    }

    Hint hints[4];
    int hn = 0;
    const char *ok = h.hint_pad ? "A" : "OK";
    const char *back = h.hint_pad ? "B" : "BACK";
    if (h.confirm_exit) {
        confirm_modal(ui, "Quit app?",
                      h.confirm_exit_session ? "This ends your stream and closes the app."
                                             : "Close OpenXCloud and return to your TV.",
                      "Quit", h.dialog_focus, Icon::Exit);
        hints[hn++] = {"LEFT / RIGHT", "Choose"};
        hints[hn++] = {ok, "Confirm"};
        hints[hn++] = {back, "Cancel"};
        footer_hints(ui, hints, hn);
        return;
    }
    if (h.focus == -2) {
        hints[hn++] = {ok, h.tab_cursor == 2 ? "Open" : "Select"};
        hints[hn++] = {"LEFT / RIGHT", "Switch"};
        if (h.tab_cursor < 2) hints[hn++] = {"DOWN", h.tab_cursor == 0 ? "Search" : "Games"};
        hints[hn++] = {back, h.session_active ? "Resume" : "Exit"};
    } else if (h.focus == -5) {
        hints[hn++] = {ok, "Search"};
        hints[hn++] = {"DOWN", "Filters"};
        hints[hn++] = {"UP", "Tabs"};
        hints[hn++] = {back, h.session_active ? "Resume" : "Exit"};
    } else if (h.focus == -3) {
        hints[hn++] = {ok, "Next filter"};
        hints[hn++] = {"LEFT / RIGHT", "Filter"};
        hints[hn++] = {"DOWN", "Games"};
        hints[hn++] = {back, h.session_active ? "Resume" : "Exit"};
    } else if (h.focus == -4) {
        hints[hn++] = {ok, "Play"};
        hints[hn++] = {"LEFT / RIGHT", "Console"};
        hints[hn++] = {"UP", "Games"};
        hints[hn++] = {back, h.session_active ? "Resume" : "Exit"};
    } else if (h.tab == 0) {
        hints[hn++] = {ok, "Play"};
        hints[hn++] = {h.hint_pad ? "LB / RB" : "CH+ / CH-", "Page"};
        hints[hn++] = {"UP", "Filters"};
        hints[hn++] = {back, h.session_active ? "Resume" : "Exit"};
    } else {
        hints[hn++] = {ok, "Play"};
        hints[hn++] = {"UP", "Tabs"};
        hints[hn++] = {back, h.session_active ? "Resume" : "Exit"};
    }
    footer_hints(ui, hints, hn);
}

// ---------------------------------------------------------------------------------------------
// Floating PiP window (drawn last; live mode punches a transparent rounded video hole)
// ---------------------------------------------------------------------------------------------
void pip_overlay_impl(Ui &ui, const std::string &title, bool live, bool paused) {
    const DockGeom d = dock_geom(ui);
    const PipRect r = d.video;
    const Color panel = kSurface;
    const bool is_live = live && !paused;
    // Register the window as the topmost pointer target so clicks resume the session instead of
    // activating content underneath it.
    ui.hover(hit::kPip, d.px, d.py, d.pw, d.ph);
    ui.glow(d.px + d.pw / 2, d.py + d.ph / 2, d.pw * 62 / 100, d.ph * 78 / 100, Color{0, 0, 0, 110});
    ui.rounded(d.px, d.py, d.pw, d.ph, 16, panel);

    ui.text(T(is_live ? "Live" : "Paused"), r.x, d.py + 10, 18, is_live ? kSnow : kAmber, Weight::Regular);

    if (is_live) {
        ui.clear_rect_transparent(r.x, r.y, r.w, r.h);
        ui.mask_corners(r.x, r.y, r.w, r.h, 12, panel);
        ui.focus_ring(r.x, r.y, r.w, r.h, 12, 1, kHairlineHi);
    } else {
        ui.rounded(r.x, r.y, r.w, r.h, 12, kInk);
        const int ccx = r.x + r.w / 2, ccy = r.y + r.h / 2;
        ui.icon(Icon::Pause, ccx, ccy - 20, 26, kAmber);
        ui.text(T("Stream paused"), ccx, ccy + 16, 21, kSnow, Weight::Regular, Align::Center);
    }
    const int title_y = r.y + r.h + 10;
    fit_text(ui, title.empty() ? T("Session") : title, r.x, title_y, 24, 17, r.w, kSnow, Weight::Regular,
             Align::Left);
}

void set_logo(SDL_Texture *logo) { g_logo = logo; }
void set_controller_hints(bool playstation, int layout_swaps) {
    g_ps_hints = playstation;
    g_layout_swaps = layout_swaps & 3;
}

PipRect pip_rect(const Ui &ui) { return dock_geom(ui).video; }

void pip_overlay(Ui &ui, const std::string &title, bool live, bool paused) {
    pip_overlay_impl(ui, title, live, paused);
}

std::string signin_qr_url(const std::string &uri, const std::string &code) {
    if (code.empty()) return uri;
    return uri + (uri.find('?') == std::string::npos ? "?otc=" : "&otc=") + code;
}

// ---------------------------------------------------------------------------------------------
// Busy / Error
// ---------------------------------------------------------------------------------------------
void busy(Ui &ui, const std::string &title, const std::string &detail, double t,
          const std::vector<std::string> &log_lines) {
    const int W = ui.width(), CX = W / 2, M = margin(ui);
    stage_bg(ui);
    top_scrim(ui);
    brand_lockup(ui, M, 26);
    const bool logs = !log_lines.empty();
    const char *head = title.empty() ? T("One moment") : T(title.c_str());

    if (logs) {
        const int cy = 172;
        ui.spinner(CX, cy, 38, t, kIon);
        fit_text(ui, head, CX, cy + 76, 48, 32, W - 2 * M - 140, kSnow, Weight::Regular, Align::Center);
        if (!detail.empty())
            fit_text(ui, T(detail.c_str()), CX, cy + 138, 25, 18, W - 2 * M - 180, kFog, Weight::Regular,
                     Align::Center);
        int lw = std::min(1260, W - 2 * M);
        log_panel(ui, log_lines, (W - lw) / 2, 420, lw, 8);
    } else {
        const int cy = 356;
        ui.spinner(CX, cy, 44, t, kIon);
        fit_text(ui, head, CX, cy + 94, 52, 34, W - 2 * M - 140, kSnow, Weight::Regular, Align::Center);
        if (!detail.empty())
            fit_text(ui, T(detail.c_str()), CX, cy + 166, 27, 19, W - 2 * M - 180, kFog, Weight::Regular,
                     Align::Center);
    }
    const Hint hints[] = {{"BACK", "Cancel"}};
    footer_hints(ui, hints, 1);
}

void error(Ui &ui, const std::string &title, const std::string &message,
           const std::vector<std::string> &log_lines, const char *ok_label) {
    const int W = ui.width(), CX = W / 2, M = margin(ui);
    stage_bg(ui);
    top_scrim(ui);
    brand_lockup(ui, M, 26);
    const bool logs = !log_lines.empty();
    const int icon_y = logs ? 100 : 210;
    ui.icon(Icon::Warning, CX, icon_y + 26, 50, kCoral);
    const int title_y = icon_y + 72;
    fit_text(ui, title.empty() ? T("Something went wrong") : T(title.c_str()), CX, title_y, logs ? 40 : 44, 28,
             W - 2 * M - 140, kSnow, Weight::Regular, Align::Center);
    int msg_y = title_y + ui.line_height(logs ? 40 : 44, Weight::Regular) + 12;
    int after = draw_wrapped(ui, T(message.c_str()), CX, msg_y, 24, 1040, 6, kFog, Weight::Regular, Align::Center,
                             logs ? 2 : 4);
    if (logs) {
        int lw = std::min(1180, W - 2 * M);
        log_panel(ui, log_lines, (W - lw) / 2, std::max(400, after + 24), lw, 7);
    }
    const char *ok = ok_label && *ok_label ? ok_label : "Try again";
    const Hint hints[] = {{"OK", ok}, {"BACK", "Back"}};
    footer_hints(ui, hints, 2);
}

}  // namespace xs::screens
