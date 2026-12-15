#include "screens.hpp"

#include <algorithm>
#include <cstdio>

#ifndef XC_APP_VERSION
#define XC_APP_VERSION "dev"
#endif

namespace xs::screens {

using namespace ui;
using namespace ui::colors;

namespace {

constexpr int kMargin = 120;
SDL_Texture *g_logo = nullptr;

void draw_badge(Ui &ui, const std::string &text, int x, int y, Color bg, Color fg, int size = 20) {
    int w = ui.measure(text, size, Weight::Bold) + 20;
    ui.rounded(x, y, w, size + 16, 8, bg);
    ui.text(text, x + 10, y + 5, size, fg, Weight::Bold);
}

bool g_ps_hints = false;
int g_layout_swaps = 0;
constexpr Color kPsCross{96, 165, 250};
constexpr Color kPsCircle{248, 113, 113};
constexpr Color kPsSquare{244, 114, 182};
constexpr Color kPsTriangle{74, 222, 128};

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

void footer_hints(Ui &ui, const std::vector<std::pair<std::string, std::string>> &hints) {
    int x = 1920 - kMargin;
    for (auto it = hints.rbegin(); it != hints.rend(); ++it) {
        std::string key = it->first;
        Glyph glyph;
        Color glyph_color;
        bool ps = ps_hint_glyph(key, glyph, glyph_color);
        if (!ps && g_ps_hints && (key == "LB / RB" || key == "LB/RB")) key = "L1 / R1";
        x -= ui.text(it->second, x, 986, 30, kDim, Weight::Regular, Align::Right);
        x -= 14;
        bool circle = !ps && key.size() == 1 && (key[0] >= 'A' && key[0] <= 'Z');
        if (ps) {
            ui.rounded(x - 40, 984, 40, 40, 20, Color{32, 34, 40});
            ui.glyph(glyph, x - 20, 1004, 36, glyph_color);
            x -= 40 + 40;
        } else if (circle) {
            Color bg = key == "A" ? kGreen : key == "B" ? kRed : kPanelHi;
            ui.rounded(x - 40, 984, 40, 40, 20, bg);
            ui.text(key, x - 20, 991, 24, kWhite, Weight::Bold, Align::Center);
            x -= 40 + 40;
        } else {
            int w = ui.measure(key, 22, Weight::Bold) + 24;
            ui.rounded(x - w, 984, w, 38, 8, kPanelHi);
            ui.text(key, x - w / 2, 990, 22, kText, Weight::Bold, Align::Center);
            x -= w + 40;
        }
    }
}

void fit_text(Ui &ui, const std::string &s, int x, int y, int size, int min_size, int max_w, Color c, Weight w,
              Align a) {
    std::string text = s;
    while (size > min_size && ui.measure(text, size, w) > max_w) size -= 2;
    if (ui.measure(text, size, w) > max_w) {
        const std::string ell = "\xE2\x80\xA6";
        while (!text.empty()) {
            size_t n = text.size();
            do {
                n--;
            } while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80);
            text.erase(n);
            if (text.empty()) {
                text = ell;
                break;
            }
            std::string candidate = text + ell;
            if (ui.measure(candidate, size, w) <= max_w) {
                text = candidate;
                break;
            }
        }
    }
    ui.text(text, x, y, size, c, w, a);
}

void button(Ui &ui, const std::string &label, int x, int y, int w, int h, bool focused, bool accent = false) {
    if (focused) ui.focus_ring(x, y, w, h, 14, 5, kGreenHi);
    ui.rounded(x, y, w, h, 14, accent ? kGreen : (focused ? kPanelLighter : kPanelHi));
    ui.text(label, x + w / 2, y + (h - 40) / 2, 32, focused || accent ? kWhite : kText, Weight::Bold, Align::Center);
}

void header(Ui &ui) {
    ui.fill(0, 0, 1920, 116, kBackgroundTop);
    if (g_logo) ui.image(g_logo, kMargin - 12, 26, 64, 64);
    else {
        ui.rounded(kMargin, 36, 44, 44, 22, kGreen);
        ui.rounded(kMargin + 12, 48, 20, 20, 10, kBackground);
    }
    ui.text("OpenXCloud", kMargin + 66, 38, 38, kText, Weight::Bold);
}

std::string display_uri(std::string uri) {
    for (const char *p : {"https://", "http://", "www."})
        if (uri.rfind(p, 0) == 0) uri.erase(0, std::string(p).size());
    return uri;
}

void step_badge(Ui &ui, int x, int y, const char *n) {
    ui.rounded(x, y, 56, 56, 28, kGreen);
    ui.text(n, x + 28, y + 6, 36, kWhite, Weight::Bold, Align::Center);
}

void cloud_glyph(Ui &ui, int mx, int y, Color c) {
    ui.rounded(mx - 54, y + 46, 40, 40, 20, c);
    ui.rounded(mx - 24, y + 26, 56, 56, 28, c);
    ui.rounded(mx + 12, y + 46, 40, 40, 20, c);
    ui.rounded(mx - 54, y + 64, 106, 24, 12, c);
}

void badge_row(Ui &ui, const Badges &b, int x, int y, int max_w) {
    int cx = x;
    auto add = [&](const char *text, Color bg, Color fg) {
        int w = ui.measure(text, 18, Weight::Bold) + 16;
        if (cx + w > x + max_w) return;
        ui.rounded(cx, y, w, 30, 7, bg);
        ui.text(text, cx + 8, y + 4, 18, fg, Weight::Bold);
        cx += w + 8;
    };
    if (b.game_pass) add("GAME PASS", kGreen, kWhite);
    if (b.free_to_play) add("FREE", kBlue, kWhite);
    if (b.owned) add("OWNED", kGold, kBlack);
    if (b.early_access) add("EARLY ACCESS", kPanelLighter, kText);
}

void controller_pill(Ui &ui, bool pad_present, const std::string &pad_name, int right_x) {
    const char *label = pad_present ? (pad_name.empty() ? "Controller" : pad_name.c_str()) : "Remote";
    int w = ui.measure(label, 22, Weight::Regular) + 56;
    int x = right_x - w;
    ui.rounded(x, 42, w, 44, 22, kPanel);
    ui.rounded(x + 14, 57, 14, 14, 7, pad_present ? kGreenHi : kDim);
    ui.text(label, x + 38, 50, 22, pad_present ? kText : kDim, Weight::Regular);
}

void account_chip(Ui &ui, const std::string &gamertag, SDL_Texture *avatar, int x, int y) {
    int av = 44;
    if (avatar) ui.image(avatar, x, y, av, av);
    else {
        ui.rounded(x, y, av, av, av / 2, kPanelHi);
        if (!gamertag.empty())
            ui.text(gamertag.substr(0, 1), x + av / 2, y + 6, 28, kDim, Weight::Bold, Align::Center);
    }
    fit_text(ui, gamertag, x + av + 12, y + 8, 26, 18, 180, kText, Weight::Bold, Align::Left);
}

void tab_bar(Ui &ui, const Home &h) {
    const char *tabs[] = {"Cloud", "Consoles", "Search", "Settings"};
    int x = 400, y = 38;
    for (int i = 0; i < 4; i++) {
        int w = ui.measure(tabs[i], 28, Weight::Bold) + 40;
        bool active = h.tab == i;
        bool focused = h.focus == -2 && h.tab_cursor == i;
        if (focused) ui.rounded(x, y, w, 52, 14, kPanelHi);
        if (active) ui.rounded(x + 14, y + 58, w - 28, 4, 2, kGreenHi);
        ui.text(tabs[i], x + 20, y + 10, 28, active || focused ? kText : kDim, Weight::Bold);
        x += w + 8;
    }
}

void filter_chips(Ui &ui, const Home &h) {
    const char *labels[] = {"Recently played", "All", "Game Pass", "Free to play", "Owned"};
    int x = kMargin, y = 132;
    for (int i = 0; i < 5; i++) {
        char text[64];
        snprintf(text, sizeof text, "%s  %d", labels[i], h.filter_counts[i]);
        int w = ui.measure(text, 21, Weight::Bold) + 28;
        bool sel = h.filter == i;
        bool foc = h.focus == -3 && h.filter == i;
        if (foc) ui.focus_ring(x, y, w, 44, 12, 4, kGreenHi);
        ui.rounded(x, y, w, 44, 12, sel ? kGreen : kPanel);
        ui.text(text, x + 14, y + 10, 21, sel ? kWhite : kDim, Weight::Bold);
        x += w + 8;
    }
}

void console_cards_row(Ui &ui, const Home &h, int y, int height) {
    int n = static_cast<int>(h.consoles.size());
    int show = std::min(n, 3);
    if (show <= 0) return;
    int gap = 18, x0 = kMargin, total_w = 1920 - 2 * kMargin;
    int cw = (total_w - (show - 1) * gap) / show;
    for (int i = 0; i < show; i++) {
        int x = x0 + i * (cw + gap);
        bool focused = h.focus == -4 && h.console_card_focus == i;
        if (focused) ui.focus_ring(x, y, cw, height, 20, 5, kGreenHi);
        ui.rounded(x, y, cw, height, 20, focused ? kPanelLighter : kPanel);
        ui.rounded(x + 18, y + (height - 62) / 2, 62, 62, 31, Color{30, 50, 36});
        ui.text("X", x + 49, y + (height - 62) / 2 + 13, 36, kGreenHi, Weight::Bold, Align::Center);
        fit_text(ui, h.consoles[i].name, x + 96, y + 16, 32, 20, cw - 300, kText, Weight::Bold, Align::Left);
        std::string sub = h.consoles[i].type + "  \xC2\xB7  " + h.consoles[i].power_state;
        fit_text(ui, sub, x + 96, y + 58, 22, 16, cw - 300, kDim, Weight::Light, Align::Left);
        ui.rounded(x + cw - 188, y + (height - 44) / 2, 164, 44, 22, kGreen);
        ui.text("Stream", x + cw - 106, y + (height - 44) / 2 + 7, 23, kWhite, Weight::Bold, Align::Center);
    }
    if (n > show) {
        char more[48];
        snprintf(more, sizeof more, "+%d more", n - show);
        ui.text(more, 1800, y - 28, 22, kDim, Weight::Regular, Align::Right);
    }
}

void cloud_home(Ui &ui, const Home &h) {
    filter_chips(ui, h);
    int n = static_cast<int>(h.titles.size());
    int grid_focus = h.focus >= 1 ? h.focus : std::max(1, h.saved_grid_focus);
    int focus_idx = (grid_focus >= 1 && grid_focus <= n) ? grid_focus - 1 : -1;
    int page = focus_idx >= 0 ? focus_idx / kTitlesPerPage : 0;
    int pages = (n + kTitlesPerPage - 1) / kTitlesPerPage;
    if (pages < 1) pages = 1;
    char info[96];
    snprintf(info, sizeof info, "Page %d of %d  \xC2\xB7  %d games", page + 1, pages, h.total_titles);
    ui.text(info, 1800, 146, 22, kDim, Weight::Regular, Align::Right);

    int gy = 196;
    if (!h.consoles.empty()) {
        ui.text("YOUR CONSOLES", kMargin, 186, 20, kBlue, Weight::Bold);
        console_cards_row(ui, h, 212, 104);
        gy = 332;
    }
    if (n == 0) {
        ui.rounded(kMargin, gy + 20, 1920 - 2 * kMargin, 360, 24, kPanel);
        ui.text(h.filter == 0 ? "No recently played games yet" : "No games match this filter",
                960, gy + 130, 40, kText, Weight::Bold, Align::Center);
        ui.text(h.filter == 0 ? "Switch to All to browse the cloud catalog." : "Try All or another filter above.",
                960, gy + 210, 28, kDim, Weight::Light, Align::Center);
        return;
    }
    constexpr int gap = 18;
    constexpr int tw = 265, th = 290;
    int start = page * kTitlesPerPage;
    for (int i = start; i < n && i < start + kTitlesPerPage; i++) {
        int local = i - start, col = local % kTitleColumns, row = local / kTitleColumns;
        int x = kMargin + col * (tw + gap), y = gy + row * (th + gap);
        bool focused = h.focus >= 1 && focus_idx == i;
        if (focused) ui.focus_ring(x, y, tw, th, 20, 5, kGreenHi);
        ui.rounded(x, y, tw, th, 20, focused ? kPanelLighter : kPanel);
        const TitleTile &t = h.titles[i];
        if (t.art) {
            ui.image(t.art, x + 4, y + 4, tw - 8, 196);
        } else {
            ui.rounded(x + 4, y + 4, tw - 8, 196, 16, Color{28, 42, 34});
            cloud_glyph(ui, x + tw / 2, y + 58, t.meta_loaded ? kGreen : Color{50, 110, 60});
        }
        fit_text(ui, t.name, x + 14, y + 210, 25, 17, tw - 28, kText, Weight::Bold, Align::Left);
        badge_row(ui, t.badges, x + 14, y + 248, tw - 28);
    }
}

void search_promo(Ui &ui) {
    ui.rounded(kMargin, 180, 1920 - 2 * kMargin, 560, 26, kPanel);
    ui.rounded(912, 250, 96, 96, 48, kGreen);
    ui.text("?", 960, 262, 60, kWhite, Weight::Bold, Align::Center);
    ui.text("Search cloud games", 960, 400, 48, kText, Weight::Bold, Align::Center);
    ui.text("Find a game by title or Store name using the remote or controller.", 960, 470, 28, kDim, Weight::Light,
            Align::Center);
    ui.text("Press OK or DOWN to open search", 960, 580, 28, kGreenHi, Weight::Bold, Align::Center);
}

void settings_promo(Ui &ui) {
    ui.rounded(kMargin, 180, 1920 - 2 * kMargin, 560, 26, kPanel);
    ui.rounded(912, 250, 96, 96, 48, kPanelLighter);
    ui.text("S", 960, 262, 56, kText, Weight::Bold, Align::Center);
    ui.text("Settings", 960, 400, 48, kText, Weight::Bold, Align::Center);
    ui.text("Quality, frame rate, bitrate, audio, language and performance HUD.", 960, 470, 28, kDim,
            Weight::Light, Align::Center);
    ui.text("Press OK or DOWN to open settings", 960, 580, 28, kGreenHi, Weight::Bold, Align::Center);
}

void console_list(Ui &ui, const Home &h) {
    int n = static_cast<int>(h.consoles.size());
    char info[64];
    snprintf(info, sizeof info, "%d console%s", n, n == 1 ? "" : "s");
    ui.text(info, 1800, 146, 22, kDim, Weight::Regular, Align::Right);
    if (n == 0) {
        ui.rounded(kMargin, 180, 1920 - 2 * kMargin, 480, 26, kPanel);
        ui.text("No Xbox consoles found", 960, 290, 44, kText, Weight::Bold, Align::Center);
        ui.text("Sign in with the account that owns your Xbox and enable", 960, 370, 28, kDim, Weight::Light,
                Align::Center);
        ui.text("Remote features on the console (Settings \xE2\x86\x92 Devices & connections).", 960, 418, 28, kDim,
                Weight::Light, Align::Center);
        ui.text("Cloud games stay available in the Cloud tab.", 960, 520, 28, kGreenHi, Weight::Bold,
                Align::Center);
        return;
    }
    for (int i = 0; i < n && i < 4; i++) {
        int y = 176 + i * 160;
        bool focused = h.focus == i + 1;
        if (focused) ui.focus_ring(kMargin, y, 1920 - 2 * kMargin, 140, 20, 5, kGreenHi);
        ui.rounded(kMargin, y, 1920 - 2 * kMargin, 140, 20, focused ? kPanelLighter : kPanel);
        ui.rounded(kMargin + 30, y + 36, 68, 68, 34, Color{30, 50, 36});
        ui.text("X", kMargin + 64, y + 48, 40, kGreenHi, Weight::Bold, Align::Center);
        fit_text(ui, h.consoles[i].name, kMargin + 124, y + 24, 40, 26, 900, kText, Weight::Bold, Align::Left);
        std::string sub = h.consoles[i].type + "  \xC2\xB7  " + h.consoles[i].power_state;
        ui.text(sub, kMargin + 124, y + 82, 26, kDim, Weight::Light);
        ui.rounded(1920 - kMargin - 220, y + 46, 190, 50, 25, kGreen);
        ui.text("Stream", 1920 - kMargin - 125, y + 56, 25, kWhite, Weight::Bold, Align::Center);
    }
}

void keyboard_key_style(const std::string &key, bool focused, Color &bg, Color &fg) {
    bg = focused ? kGreen : kPanel;
    fg = focused ? kWhite : kText;
    if (key == "DEL" || key == "CLEAR" || key == "SEARCH") {
        bg = focused ? kPanelLighter : kPanelHi;
        fg = kText;
    }
}

}  // namespace

void set_logo(SDL_Texture *logo) { g_logo = logo; }
void set_controller_hints(bool playstation, int layout_swaps) {
    g_ps_hints = playstation;
    g_layout_swaps = layout_swaps & 3;
}

std::string signin_qr_url(const std::string &uri, const std::string &code) {
    if (code.empty()) return uri;
    return uri + (uri.find('?') == std::string::npos ? "?otc=" : "&otc=") + code;
}

void sign_in(Ui &ui, const SignIn &s, double t) {
    ui.clear(kBackground);
    header(ui);
    ui.text("Sign in with your Microsoft account", kMargin, 190, 68, kText, Weight::Bold);
    ui.text("Use the account with Xbox Game Pass Ultimate or cloud titles.", kMargin, 280, 34, kDim, Weight::Light);

    int x = kMargin, y = 400;
    step_badge(ui, x, y, "1");
    ui.text("On your phone or computer, go to", x + 84, y + 8, 36, kDim);
    ui.text(display_uri(s.uri.empty() ? "https://www.microsoft.com/link" : s.uri), x + 84, y + 62, 76, kText,
            Weight::Bold);

    y = 620;
    step_badge(ui, x, y, "2");
    ui.text("Enter this code", x + 84, y + 8, 36, kDim);
    int bx = x + 84, by = y + 66;
    if (s.code.empty()) {
        ui.rounded(bx, by, 700, 150, 20, kPanel);
        ui.spinner(bx + 350, by + 75, 36, t, kDim);
    } else {
        constexpr int kCell = 84, kGap = 12;
        int w = static_cast<int>(s.code.size()) * (kCell + kGap) - kGap;
        ui.rounded(bx - 24, by, w + 48, 150, 20, kPanel);
        for (size_t i = 0; i < s.code.size(); i++) {
            int cx = bx + static_cast<int>(i) * (kCell + kGap);
            ui.rounded(cx, by + 20, kCell, 110, 12, kPanelHi);
            ui.text(std::string(1, s.code[i]), cx + kCell / 2, by + 28, 84, kText, Weight::Bold, Align::Center);
        }
    }

    constexpr int kQr = 440, qx = 1920 - kMargin - kQr, qy = 380;
    if (!s.code.empty()) ui.qr(signin_qr_url(s.uri, s.code), qx, qy, kQr);
    else ui.rounded(qx, qy, kQr, kQr, 16, kPanel);
    ui.text("Or scan with your phone", qx + kQr / 2, qy + kQr + 28, 34, kDim, Weight::Regular, Align::Center);

    if (!s.error.empty()) {
        ui.text(s.error, kMargin, 984, 32, kRed);
    } else if (!s.code.empty()) {
        ui.spinner(kMargin + 18, 1004, 16, t, kGreenHi);
        int secs = static_cast<int>(s.seconds_left);
        char line[96];
        snprintf(line, sizeof line, "Waiting for you to sign in  \xC2\xB7  code expires in %d:%02d", secs / 60,
                 secs % 60);
        ui.text(line, kMargin + 52, 984, 32, kDim);
    } else {
        ui.text("Getting a code...", kMargin, 984, 32, kDim);
    }
    footer_hints(ui, {{"B", "Exit"}, {"BACK", "Exit"}});
}

void home(Ui &ui, const Home &h) {
    ui.clear(kBackground);
    header(ui);
    tab_bar(ui, h);
    controller_pill(ui, h.pad_present, h.pad_name, 1510);
    account_chip(ui, h.gamertag, h.avatar, 1540, 36);
    if (h.session_active) {
        int w = 286, x = 1120, y = 42;
        ui.rounded(x, y, w, 44, 22, Color{20, 58, 28});
        ui.rounded(x + 14, y + 15, 14, 14, 7, kGreenHi);
        ui.text("SESSION RUNNING", x + 38, y + 10, 22, kGreenHi, Weight::Bold);
        ui.text("BACK", x + w - 108, y + 11, 17, kDim, Weight::Bold);
        ui.text("Resume", x + w - 14, y + 10, 21, kText, Weight::Bold, Align::Right);
    }
    if (h.tab == 0) cloud_home(ui, h);
    else if (h.tab == 1) console_list(ui, h);
    else if (h.tab == 2) search_promo(ui);
    else settings_promo(ui);

    std::vector<std::pair<std::string, std::string>> hints;
    if (h.focus == -2) {
        hints.push_back({h.hint_pad ? "A" : "OK", "Open"});
        hints.push_back({h.hint_pad ? "B" : "BACK", "Exit"});
        hints.push_back({"LEFT / RIGHT", "Tabs"});
    } else if (h.focus == -3) {
        hints.push_back({h.hint_pad ? "A" : "OK", "Next filter"});
        hints.push_back({"LEFT / RIGHT", "Filter"});
        hints.push_back({"DOWN", "Games"});
    } else if (h.focus == -4) {
        hints.push_back({h.hint_pad ? "A" : "OK", "Stream"});
        hints.push_back({"LEFT / RIGHT", "Console"});
        hints.push_back({"UP", "Games"});
    } else {
        hints.push_back({h.hint_pad ? "A" : "OK", h.tab == 1 ? "Stream" : "Play"});
        hints.push_back({h.hint_pad ? "B" : "BACK", h.session_active ? "Resume game" : "Exit"});
        if (h.tab == 0) hints.push_back({h.hint_pad ? "LB / RB" : "CH+ / CH-", "Page"});
        if (h.focus >= 1) hints.push_back({"UP", "Filters"});
    }
    footer_hints(ui, hints);
}

void settings(Ui &ui, const std::vector<SettingRow> &rows, int focus, bool confirm_sign_out, int dialog_focus) {
    ui.clear(kBackground);
    header(ui);
    ui.text("Settings", kMargin, 150, 54, kText, Weight::Bold);
    ui.text("Changes apply to the next stream.", kMargin, 212, 25, kDim, Weight::Light);
    ui.text(std::string("Version ") + XC_APP_VERSION, 1920 - kMargin, 168, 24, kDim, Weight::Regular, Align::Right);
    constexpr int x = kMargin, w = 1920 - 2 * kMargin, h = 68, gap = 4;
    constexpr int visible = 9;
    int total = static_cast<int>(rows.size());
    int start = std::clamp(focus - visible / 2, 0, std::max(0, total - visible));
    for (int i = start; i < total && i < start + visible; i++) {
        int y = 252 + (i - start) * (h + gap);
        bool f = i == focus;
        if (f) ui.focus_ring(x, y, w, h, 14, 4, kGreenHi);
        ui.rounded(x, y, w, h, 14, f ? kPanelLighter : kPanel);
        ui.text(rows[i].label, x + 26, y + 6, 26, kText, Weight::Bold);
        ui.text(rows[i].help, x + 26, y + 38, 17, kDim, Weight::Light);
        if (rows[i].action) {
            ui.text(rows[i].value, x + w - 26, y + 17, 24, f ? kGreenHi : kDim, Weight::Bold, Align::Right);
        } else {
            int vx = x + w - 26;
            Color arrow = f ? kGreenHi : Color{90, 90, 90};
            vx -= ui.text("\xE2\x80\xBA", vx, y + 10, 34, arrow, Weight::Regular, Align::Right) + 12;
            vx -= ui.text(rows[i].value, vx, y + 16, 25, kText, Weight::Bold, Align::Right) + 12;
            ui.text("\xE2\x80\xB9", vx, y + 10, 34, arrow, Weight::Regular, Align::Right);
        }
    }
    if (start > 0) ui.text("\xE2\x96\xB2", 1864, 262, 24, kDim, Weight::Bold, Align::Right);
    if (start + visible < total) ui.text("\xE2\x96\xBC", 1864, 908, 24, kDim, Weight::Bold, Align::Right);
    footer_hints(ui, {{"A", "Select"}, {"LEFT / RIGHT", "Change"}, {"B", "Save"}});
    if (confirm_sign_out) {
        ui.fill(0, 0, 1920, 1080, {0, 0, 0, 190});
        constexpr int dw = 900, dh = 380, dx = (1920 - dw) / 2, dy = (1080 - dh) / 2;
        ui.rounded(dx, dy, dw, dh, 24, kPanel);
        ui.text("Sign out?", 960, dy + 44, 52, kText, Weight::Bold, Align::Center);
        ui.text("This removes your sign-in from this TV.", 960, dy + 128, 32, kDim, Weight::Light, Align::Center);
        button(ui, "Sign out", dx + 90, dy + 230, 340, 80, dialog_focus == 0, true);
        button(ui, "Cancel", dx + dw - 90 - 340, dy + 230, 340, 80, dialog_focus == 1);
    }
}

void pairing(Ui &ui, const PairState &s) {
    ui.clear(kBackground);
    header(ui);
    ui.text("Controllers", kMargin, 145, 50, kText, Weight::Bold);
    if (!s.connected.empty()) {
        std::string names;
        for (size_t i = 0; i < s.connected.size() && i < 4; i++) {
            if (!names.empty()) names += "  ·  ";
            names += s.connected[i];
        }
        ui.text("CONNECTED", kMargin, 206, 19, kGreenHi, Weight::Bold);
        fit_text(ui, names, kMargin + 132, 203, 24, 18, 1540, kText, Weight::Regular, Align::Left);
    } else {
        ui.text("No physical controller connected — the remote works as a gamepad.", kMargin, 203, 23, kDim,
                Weight::Light);
    }
    if (!s.can_pair) {
        constexpr int x = kMargin, w = 1680, y = 252;
        ui.rounded(x, y, w, 190, 20, kPanel);
        ui.text("Pair a new controller", x + 28, y + 24, 30, kText, Weight::Bold);
        ui.text(s.status.empty() ? "Use TV Settings → Bluetooth Connection to pair a controller." : s.status,
                x + 28, y + 76, 24, kDim, Weight::Light);
        ui.text("PS4 / PS5 controllers show PlayStation prompts in menus (Cross = Select, Circle = Back).",
                x + 28, y + 120, 23, kDim, Weight::Light);
        controller_pill(ui, s.pad_present, s.pad_name, 1800);
        footer_hints(ui, {{s.hint_pad ? "B" : "BACK", "Back"}});
        return;
    }

    const int paired_n = static_cast<int>(s.paired.size());
    const int disc_n = static_cast<int>(s.devices.size());
    const int total = 1 + paired_n + disc_n;
    constexpr int x = kMargin, w = 1680, h = 74, gap = 8, visible = 7, top = 260;
    int focus = std::clamp(s.focus, 0, std::max(0, total - 1));
    int start = std::clamp(focus - visible / 2, 0, std::max(0, total - visible));
    if (!s.status.empty()) ui.text(s.status, x, 222, 22, kDim, Weight::Light);
    for (int i = start; i < total && i < start + visible; i++) {
        int yy = top + (i - start) * (h + gap);
        bool f = i == focus;
        if (f) ui.focus_ring(x, yy, w, h, 16, 4, kGreenHi);
        ui.rounded(x, yy, w, h, 16, f ? kPanelLighter : kPanel);
        if (i == 0) {
            ui.rounded(x + 20, yy + 17, 40, 40, 20, Color{30, 50, 36});
            ui.text("+", x + 40, yy + 22, 28, kGreenHi, Weight::Bold, Align::Center);
            ui.text("Scan for a new controller", x + 78, yy + 9, 27, kText, Weight::Bold);
            ui.text("Put it in pairing mode, then scan.", x + 78, yy + 42, 17, kDim, Weight::Light);
            if (s.scanning || s.busy) {
                ui.spinner(x + w - 138, yy + 37, 15, 0.4, kGreenHi);
                ui.text("Scanning\xE2\x80\xA6", x + w - 26, yy + 22, 24, kGreenHi, Weight::Bold, Align::Right);
            } else {
                ui.text("\xE2\x80\xB9 Scan \xE2\x80\xBA", x + w - 26, yy + 22, 24, f ? kGreenHi : kDim,
                        Weight::Bold, Align::Right);
            }
        } else if (i <= paired_n) {
            const PairDevice &d = s.paired[static_cast<size_t>(i - 1)];
            ui.rounded(x + 20, yy + 17, 40, 40, 20, Color{30, 56, 38});
            ui.text("C", x + 40, yy + 22, 24, kGreenHi, Weight::Bold, Align::Center);
            fit_text(ui, d.name, x + 78, yy + 8, 27, 19, w - 430, kText, Weight::Bold, Align::Left);
            ui.text(d.address + (d.connected ? "  ·  Connected" : "  ·  Paired"), x + 78, yy + 42, 17,
                    d.connected ? kGreenHi : kDim, Weight::Light);
            const char *act = d.action == 1 ? "Unpair" : (d.connected ? "Disconnect" : "Connect");
            ui.text(std::string("\xE2\x80\xB9 ") + act + " \xE2\x80\xBA", x + w - 26, yy + 22, 24,
                    d.action == 1 ? Color{255, 130, 120} : (f ? kGreenHi : kText), Weight::Bold, Align::Right);
        } else {
            const PairDevice &d = s.devices[static_cast<size_t>(i - 1 - paired_n)];
            ui.rounded(x + 20, yy + 17, 40, 40, 20, Color{30, 50, 36});
            ui.text("X", x + 40, yy + 22, 26, kGreenHi, Weight::Bold, Align::Center);
            fit_text(ui, d.name, x + 78, yy + 8, 27, 19, w - 430, kText, Weight::Bold, Align::Left);
            ui.text(d.address, x + 78, yy + 42, 17, kDim, Weight::Light);
            ui.text("Pair", x + w - 26, yy + 22, 24, f ? kGreenHi : kText, Weight::Bold, Align::Right);
        }
    }
    if (paired_n == 0 && disc_n == 0 && !s.scanning && !s.busy)
        ui.text("No paired controllers yet. Select Scan for a new controller to add one.", x + 24, top + h + 34, 25,
                kDim, Weight::Light);
    controller_pill(ui, s.pad_present, s.pad_name, 1800);
    footer_hints(ui, {{s.hint_pad ? "A" : "OK", "Select"},
                      {s.hint_pad ? "D-PAD" : "LEFT / RIGHT", "Action"},
                      {s.hint_pad ? "LB / RB" : "CH+ / CH-", "Scan"},
                      {s.hint_pad ? "B" : "BACK", "Back"}});
    if (s.confirm_unpair) {
        ui.fill(0, 0, 1920, 1080, {0, 0, 0, 190});
        constexpr int dw = 940, dh = 360, dx = (1920 - dw) / 2, dy = (1080 - dh) / 2;
        ui.rounded(dx, dy, dw, dh, 24, kPanel);
        ui.text("Unpair controller?", 960, dy + 40, 48, kText, Weight::Bold, Align::Center);
        fit_text(ui, s.confirm_name + " will be removed from this TV and disconnected.", 960, dy + 120, 26, 20,
                 dw - 120, kDim, Weight::Light, Align::Center);
        button(ui, "Unpair", dx + 100, dy + 214, 340, 80, s.confirm_focus == 0, true);
        button(ui, "Cancel", dx + dw - 100 - 340, dy + 214, 340, 80, s.confirm_focus == 1);
    }
}

std::vector<std::vector<std::string>> keyboard_rows() {
    return {{"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P"},
            {"A", "S", "D", "F", "G", "H", "J", "K", "L"},
            {"Z", "X", "C", "V", "B", "N", "M", "DEL"},
            {"SPACE", "CLEAR", "SEARCH"}};
}

void search(Ui &ui, const SearchState &s) {
    ui.clear(kBackground);
    header(ui);
    ui.text("Search cloud games", kMargin, 150, 54, kText, Weight::Bold);
    int fx = kMargin, fy = 230, fw = 760, fh = 84;
    ui.rounded(fx, fy, fw, fh, 16, kPanel);
    if (s.query.empty()) ui.text("Type a game name or title id", fx + 26, fy + 22, 34, kDim, Weight::Light);
    else fit_text(ui, s.query + "_", fx + 26, fy + 18, 42, 26, fw - 52, kText, Weight::Bold, Align::Left);

    // Keyboard.
    auto rows = keyboard_rows();
    int ky = 350;
    int flat = 0;
    for (size_t r = 0; r < rows.size(); r++) {
        int kx = kMargin;
        int key_h = 74;
        for (size_t c = 0; c < rows[r].size(); c++, flat++) {
            const std::string &key = rows[r][c];
            int kw;
            if (key == "SPACE") kw = 320;
            else if (key == "CLEAR" || key == "SEARCH") kw = 190;
            else if (key == "DEL") kw = 130;
            else kw = 74;
            bool focused = s.result_focus < 0 && s.key_focus == flat;
            Color bg, fg;
            keyboard_key_style(key, focused, bg, fg);
            if (focused) ui.focus_ring(kx, ky, kw, key_h, 12, 4, kGreenHi);
            ui.rounded(kx, ky, kw, key_h, 12, bg);
            int fs = key.size() > 1 ? 24 : 34;
            ui.text(key, kx + kw / 2, ky + (key_h - fs) / 2 - 2, fs, fg, Weight::Bold, Align::Center);
            kx += kw + 10;
        }
        ky += key_h + 12;
    }

    // Results list.
    int rx = 960, ry = 230, rw = 840, rh = 700;
    ui.rounded(rx, ry, rw, rh, 20, kPanel);
    if (s.query.empty()) {
        ui.text("Start typing to find a game", rx + 40, ry + 80, 32, kDim, Weight::Light);
        ui.text("Matches game titles and title ids.", rx + 40, ry + 136, 24, kDim, Weight::Light);
    } else if (s.results.empty()) {
        ui.text("No games found", rx + 40, ry + 80, 36, kText, Weight::Bold);
        ui.text("Try a shorter query or check the spelling.", rx + 40, ry + 140, 24, kDim, Weight::Light);
    } else {
        constexpr int visible = 6;
        int n = static_cast<int>(s.results.size());
        int page = s.result_focus >= 0 ? s.result_focus / visible : s.result_page;
        int pages = (n + visible - 1) / visible;
        char info[64];
        snprintf(info, sizeof info, "%d result%s  \xC2\xB7  %d / %d", n, n == 1 ? "" : "s", page + 1, pages);
        ui.text(info, rx + rw - 32, ry + 22, 22, kDim, Weight::Regular, Align::Right);
        for (int i = page * visible; i < n && i < (page + 1) * visible; i++) {
            int row = i - page * visible;
            int y = ry + 64 + row * 102;
            bool focused = s.result_focus == i;
            if (focused) ui.focus_ring(rx + 16, y, rw - 32, 90, 14, 4, kGreenHi);
            ui.rounded(rx + 16, y, rw - 32, 90, 14, focused ? kPanelLighter : Color{30, 32, 36});
            const TitleTile &t = s.results[i];
            if (t.art) ui.image(t.art, rx + 28, y + 9, 72, 72);
            else {
                ui.rounded(rx + 28, y + 9, 72, 72, 12, Color{30, 50, 36});
                cloud_glyph(ui, rx + 64, y + 22, kGreen);
            }
            fit_text(ui, t.name, rx + 116, y + 14, 30, 20, rw - 170, kText, Weight::Bold, Align::Left);
            badge_row(ui, t.badges, rx + 116, y + 52, rw - 170);
        }
    }
    controller_pill(ui, s.pad_present, s.pad_name, 1800);
    footer_hints(ui, {{s.hint_pad ? "A" : "OK", s.result_focus >= 0 ? "Play" : "Type"},
                      {s.hint_pad ? "B" : "BACK", "Back"},
                      {"UP / DOWN", "Keyboard / results"},
                      {s.hint_pad ? "LB / RB" : "CH+ / CH-", "Page"}});
}

void idle_warning(Ui &ui, int seconds) {
    ui.clear({0, 0, 0, 0});
    constexpr int w = 1240, h = 130, x = (1920 - w) / 2, y = 60;
    ui.rounded(x, y, w, h, 24, {28, 28, 32, 235});
    ui.text("Still there?", 960, y + 18, 40, kText, Weight::Bold, Align::Center);
    char line[128];
    snprintf(line, sizeof line, "Your session will end in %d:%02d. Press any button to stay.", seconds / 60,
             seconds % 60);
    ui.text(line, 960, y + 76, 30, kDim, Weight::Light, Align::Center);
}

void stream_menu(Ui &ui, int focus, bool hud_on, bool logs_on) {
    ui.clear({0, 0, 0, 0});
    ui.fill(0, 0, 1920, 1080, {0, 0, 0, 160});
    constexpr int w = 760, h = 720, x = (1920 - w) / 2, y = (1080 - h) / 2;
    ui.rounded(x, y, w, h, 24, {24, 25, 28, 245});
    if (g_logo) ui.image(g_logo, x + 40, y + 30, 56, 56);
    ui.text("Session menu", x + (g_logo ? 110 : 40), y + 34, 38, kText, Weight::Bold);
    ui.text("The game keeps running while you use Home or Settings.", x + 60, y + 96, 22, kDim, Weight::Light);
    char hud_label[64], logs_label[64];
    snprintf(hud_label, sizeof hud_label, "Performance HUD   %s", hud_on ? "On" : "Off");
    snprintf(logs_label, sizeof logs_label, "Session logs   %s", logs_on ? "On" : "Off");
    const char *items[] = {"Resume game", "Home & Settings (game keeps running)", hud_label, logs_label, "End session",
                           "Quit app"};
    for (int i = 0; i < 6; i++) button(ui, items[i], x + 60, y + 142 + i * 92, w - 120, 72, focus == i,
                                       i == 0 && focus == 0);
    footer_hints(ui, {{"A", "Select"}, {"B", "Resume"}});
}

void stream_hint(Ui &ui, const std::string &text) {
    int w = ui.measure(text, 24, Weight::Bold) + 48;
    int x = 1920 - kMargin - w, y = 900;
    ui.rounded(x, y, w, 54, 27, {10, 11, 13, 205});
    ui.text(text, x + 24, y + 13, 24, kText, Weight::Bold);
}

void hud(Ui &ui, const std::vector<std::string> &lines) {
    if (lines.empty()) return;
    int w = 560, h = 34 + static_cast<int>(lines.size()) * 34;
    ui.rounded(32, 30, w, h, 14, {10, 11, 13, 205});
    for (size_t i = 0; i < lines.size(); i++)
        ui.text(lines[i], 52, 46 + static_cast<int>(i) * 34, 24, i == 0 ? kGreenHi : kText, Weight::Regular);
}

void log_overlay(Ui &ui, const std::vector<std::string> &lines) {
    int n = std::min<int>(static_cast<int>(lines.size()), 9);
    if (n <= 0) return;
    constexpr int x = 32, y = 620, w = 1700;
    int h = 38 + n * 28;
    ui.rounded(x, y, w, h, 14, Color{10, 12, 16, 225});
    ui.text("LOG", x + 16, y + 8, 18, kGreenHi, Weight::Bold);
    int ly = y + 34;
    for (int i = static_cast<int>(lines.size()) - n; i < static_cast<int>(lines.size()); i++) {
        fit_text(ui, lines[static_cast<size_t>(i)], x + 16, ly, 20, 13, w - 32, kText, Weight::Regular,
                 Align::Left);
        ly += 28;
    }
}

void log_panel(Ui &ui, const std::vector<std::string> &lines, int x, int y, int w, int max_lines) {
    int n = std::min<int>(static_cast<int>(lines.size()), max_lines);
    if (n <= 0) return;
    int h = 38 + n * 28;
    ui.rounded(x, y, w, h, 14, Color{12, 14, 18});
    ui.text("LOG", x + 16, y + 8, 18, kGreenHi, Weight::Bold);
    int ly = y + 34;
    for (int i = static_cast<int>(lines.size()) - n; i < static_cast<int>(lines.size()); i++) {
        fit_text(ui, lines[static_cast<size_t>(i)], x + 16, ly, 20, 13, w - 32, kText, Weight::Regular,
                 Align::Left);
        ly += 28;
    }
}

void busy(Ui &ui, const std::string &title, const std::string &detail, double t,
          const std::vector<std::string> &log_lines) {
    ui.clear(kBackground);
    header(ui);
    bool logs = !log_lines.empty();
    ui.spinner(960, logs ? 300 : 430, 56, t, kGreenHi);
    ui.text(title, 960, logs ? 400 : 550, 58, kText, Weight::Bold, Align::Center);
    if (!detail.empty()) ui.text(detail, 960, logs ? 480 : 640, 32, kDim, Weight::Light, Align::Center);
    if (logs) log_panel(ui, log_lines, 140, 590, 1640, 10);
    footer_hints(ui, {{"B", "Cancel"}, {"BACK", "Cancel"}});
}

void error(Ui &ui, const std::string &title, const std::string &message, const std::string &hint,
           const std::vector<std::string> &log_lines) {
    ui.clear(kBackground);
    header(ui);
    ui.rounded(960 - 48, 320, 96, 96, 48, kRed);
    ui.text("!", 960, 326, 72, kWhite, Weight::Bold, Align::Center);
    ui.text(title, 960, 460, 58, kText, Weight::Bold, Align::Center);
    std::string rest = message;
    int y = 560;
    int max_lines = log_lines.empty() ? 6 : 2;
    for (int line = 0; line < max_lines && !rest.empty() && y < 900;) {
        if (rest[0] == '\n') {
            rest.erase(0, 1);
            y += 20;
            continue;
        }
        size_t limit = std::min<size_t>({90, rest.size(), rest.find('\n')});
        size_t cut = limit;
        if (limit == 90 && rest.size() > 90 && rest[90] != ' ' && rest[90] != '\n') {
            cut = rest.rfind(' ', 90);
            if (cut == std::string::npos || cut == 0) cut = 90;
        }
        ui.text(rest.substr(0, cut), 960, y, 32, kDim, Weight::Light, Align::Center);
        rest.erase(0, cut);
        if (!rest.empty() && rest[0] == '\n') rest.erase(0, 1);
        while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
        y += 46;
        line++;
    }
    ui.text(hint, 960, 970, 30, kDim, Weight::Regular, Align::Center);
    if (!log_lines.empty()) log_panel(ui, log_lines, 140, 660, 1640, 8);
    footer_hints(ui, {{"A", "Select"}, {"B", "Back"}});
}

}  // namespace xs::screens
