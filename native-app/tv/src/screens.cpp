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

// TV-safe margin derived from the layout width (96 px at 1920x1080, 5%).
int margin(const Ui &ui) { return std::max(56, ui.width() * 96 / 1920); }

SDL_Texture *g_logo = nullptr;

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
    const int W = ui.width(), H = ui.height(), M = margin(ui);
    const int y = H - 104;  // 976 at 1080p; box sits just below the content area
    int x = W - M;
    for (auto it = hints.rbegin(); it != hints.rend(); ++it) {
        std::string key = it->first;
        Glyph glyph;
        Color glyph_color;
        bool ps = ps_hint_glyph(key, glyph, glyph_color);
        if (!ps && g_ps_hints && (key == "LB / RB" || key == "LB/RB")) key = "L1 / R1";
        x -= ui.text(it->second, x, y, 32, kDim, Weight::Regular, Align::Right);
        x -= 16;
        bool circle = !ps && key.size() == 1 && (key[0] >= 'A' && key[0] <= 'Z');
        if (ps) {
            ui.rounded(x - 44, y - 2, 44, 44, 22, Color{32, 34, 40});
            ui.glyph(glyph, x - 22, y + 20, 40, glyph_color);
            x -= 44 + 34;
        } else if (circle) {
            Color bg = key == "A" ? kGreen : key == "B" ? kRed : kPanelHi;
            ui.rounded(x - 44, y - 2, 44, 44, 22, bg);
            ui.text(key, x - 22, y + 5, 26, kWhite, Weight::Bold, Align::Center);
            x -= 44 + 34;
        } else {
            int w = ui.measure(key, 24, Weight::Bold) + 28;
            ui.rounded(x - w, y - 2, w, 42, 10, kPanelHi);
            ui.text(key, x - w / 2, y + 5, 24, kText, Weight::Bold, Align::Center);
            x -= w + 34;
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
    if (focused) ui.focus_ring(x, y, w, h, 16, 5, kGreenHi);
    ui.rounded(x, y, w, h, 16, accent ? kGreen : (focused ? kPanelLighter : kPanelHi));
    ui.text(label, x + w / 2, y + (h - 42) / 2, 34, focused || accent ? kWhite : kText, Weight::Bold, Align::Center);
}

void header(Ui &ui) {
    const int W = ui.width(), M = margin(ui);
    ui.fill(0, 0, W, 128, kBackgroundTop);
    if (g_logo) ui.image(g_logo, M - 10, 30, 68, 68);
    else {
        ui.rounded(M, 40, 48, 48, 24, kGreen);
        ui.rounded(M + 13, 53, 22, 22, 11, kBackground);
    }
    ui.text("OpenXCloud", M + 72, 40, 42, kText, Weight::Bold);
}

std::string display_uri(std::string uri) {
    for (const char *p : {"https://", "http://", "www."})
        if (uri.rfind(p, 0) == 0) uri.erase(0, std::string(p).size());
    return uri;
}

void step_badge(Ui &ui, int x, int y, const char *n) {
    ui.rounded(x, y, 60, 60, 30, kGreen);
    ui.text(n, x + 30, y + 6, 38, kWhite, Weight::Bold, Align::Center);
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
        int w = ui.measure(text, 19, Weight::Bold) + 18;
        if (cx + w > x + max_w) return;
        ui.rounded(cx, y, w, 32, 8, bg);
        ui.text(text, cx + 9, y + 5, 19, fg, Weight::Bold);
        cx += w + 8;
    };
    if (b.game_pass) add("GAME PASS", kGreen, kWhite);
    if (b.free_to_play) add("FREE", kBlue, kWhite);
    if (b.owned) add("OWNED", kGold, kBlack);
    if (b.early_access) add("EARLY ACCESS", kPanelLighter, kText);
}

void controller_pill(Ui &ui, bool pad_present, const std::string &pad_name, int right_x, int y) {
    std::string label = pad_present ? (pad_name.empty() ? "Controller" : pad_name) : "Remote";
    int label_w = std::min(ui.measure(label, 26, Weight::Regular), 260);
    int w = label_w + 70;
    int x = right_x - w;
    ui.rounded(x, y, w, 52, 26, kPanel);
    ui.rounded(x + 16, y + 17, 16, 16, 8, pad_present ? kGreenHi : kDim);
    fit_text(ui, label, x + 44, y + 9, 26, 19, label_w, pad_present ? kText : kDim, Weight::Regular, Align::Left);
}

void account_chip(Ui &ui, const std::string &gamertag, SDL_Texture *avatar, int x, int y) {
    const int av = 56;
    if (avatar) ui.image(avatar, x, y, av, av);
    else {
        ui.rounded(x, y, av, av, av / 2, kPanelHi);
        if (!gamertag.empty())
            ui.text(gamertag.substr(0, 1), x + av / 2, y + 7, 32, kDim, Weight::Bold, Align::Center);
    }
    fit_text(ui, gamertag, x + av + 14, y + 10, 30, 20, 220, kText, Weight::Bold, Align::Left);
}

void tab_bar(Ui &ui, const Home &h) {
    const char *tabs[] = {"Cloud", "Consoles", "Search", "Settings"};
    int x = 470, y = 34;
    for (int i = 0; i < 4; i++) {
        int w = ui.measure(tabs[i], 32, Weight::Bold) + 44;
        bool active = h.tab == i;
        bool focused = h.focus == -2 && h.tab_cursor == i;
        if (focused) ui.rounded(x, y, w, 56, 16, kPanelHi);
        if (active) ui.rounded(x + 16, y + 56, w - 32, 5, 2, kGreenHi);
        ui.text(tabs[i], x + 22, y + 10, 32, active || focused ? kText : kDim, Weight::Bold);
        x += w + 8;
    }
}

void filter_chips(Ui &ui, const Home &h) {
    const char *labels[] = {"Recently played", "All", "Game Pass", "Free to play", "Owned"};
    const int M = margin(ui);
    int x = M, y = 140;
    for (int i = 0; i < 5; i++) {
        char text[64];
        snprintf(text, sizeof text, "%s  %d", labels[i], h.filter_counts[i]);
        int w = ui.measure(text, 23, Weight::Bold) + 32;
        bool sel = h.filter == i;
        bool foc = h.focus == -3 && h.filter == i;
        if (foc) ui.focus_ring(x, y, w, 54, 16, 4, kGreenHi);
        ui.rounded(x, y, w, 54, 16, sel ? kGreen : kPanel);
        ui.text(text, x + 16, y + 12, 23, sel ? kWhite : kDim, Weight::Bold);
        x += w + 10;
    }
}

void console_cards_row(Ui &ui, const Home &h, int y, int height) {
    int n = static_cast<int>(h.consoles.size());
    int show = std::min(n, 3);
    if (show <= 0) return;
    const int W = ui.width(), M = margin(ui);
    int gap = 20, x0 = M, total_w = W - 2 * M;
    int cw = (total_w - (show - 1) * gap) / show;
    for (int i = 0; i < show; i++) {
        int x = x0 + i * (cw + gap);
        bool focused = h.focus == -4 && h.console_card_focus == i;
        if (focused) ui.focus_ring(x, y, cw, height, 20, 5, kGreenHi);
        ui.rounded(x, y, cw, height, 20, focused ? kPanelLighter : kPanel);
        ui.rounded(x + 18, y + (height - 58) / 2, 58, 58, 29, Color{30, 50, 36});
        ui.text("X", x + 47, y + (height - 58) / 2 + 11, 34, kGreenHi, Weight::Bold, Align::Center);
        fit_text(ui, h.consoles[i].name, x + 90, y + 12, 32, 21, cw - 300, kText, Weight::Bold, Align::Left);
        std::string sub = h.consoles[i].type + "  \xC2\xB7  " + h.consoles[i].power_state;
        fit_text(ui, sub, x + 90, y + 52, 22, 16, cw - 300, kDim, Weight::Light, Align::Left);
        int bw = 166, bh = 48;
        ui.rounded(x + cw - bw - 18, y + (height - bh) / 2, bw, bh, bh / 2, kGreen);
        ui.text("Stream", x + cw - bw / 2 - 18, y + (height - bh) / 2 + 8, 25, kWhite, Weight::Bold, Align::Center);
    }
    if (n > show) {
        char more[48];
        snprintf(more, sizeof more, "+%d more", n - show);
        ui.text(more, W - M, y - 28, 22, kDim, Weight::Regular, Align::Right);
    }
}

void cloud_home(Ui &ui, const Home &h) {
    const int W = ui.width(), M = margin(ui);
    filter_chips(ui, h);
    int n = static_cast<int>(h.titles.size());
    int grid_focus = h.focus >= 1 ? h.focus : std::max(1, h.saved_grid_focus);
    int focus_idx = (grid_focus >= 1 && grid_focus <= n) ? grid_focus - 1 : -1;
    int page = focus_idx >= 0 ? focus_idx / kTitlesPerPage : 0;
    int pages = (n + kTitlesPerPage - 1) / kTitlesPerPage;
    if (pages < 1) pages = 1;
    char info[96];
    snprintf(info, sizeof info, "Page %d of %d  \xC2\xB7  %d games", page + 1, pages, h.total_titles);
    ui.text(info, W - M, 156, 24, kDim, Weight::Regular, Align::Right);

    int gy = 212;
    if (!h.consoles.empty()) {
        ui.text("YOUR CONSOLES", M, 200, 22, kBlue, Weight::Bold);
        console_cards_row(ui, h, 230, 96);
        gy = 346;
    }
    if (n == 0) {
        ui.rounded(M, gy + 20, W - 2 * M, 380, 26, kPanel);
        ui.text(h.filter == 0 ? "No recently played games yet" : "No games match this filter",
                W / 2, gy + 136, 42, kText, Weight::Bold, Align::Center);
        ui.text(h.filter == 0 ? "Switch to All to browse the cloud catalog." : "Try All or another filter above.",
                W / 2, gy + 216, 30, kDim, Weight::Light, Align::Center);
        return;
    }
    const int gap = 20;
    const int tw = (W - 2 * M - (kTitleColumns - 1) * gap) / kTitleColumns;
    const int th = 288;
    int start = page * kTitlesPerPage;
    for (int i = start; i < n && i < start + kTitlesPerPage; i++) {
        int local = i - start, col = local % kTitleColumns, row = local / kTitleColumns;
        int x = M + col * (tw + gap), y = gy + row * (th + gap);
        bool focused = h.focus >= 1 && focus_idx == i;
        if (focused) ui.focus_ring(x, y, tw, th, 20, 5, kGreenHi);
        ui.rounded(x, y, tw, th, 20, focused ? kPanelLighter : kPanel);
        const TitleTile &t = h.titles[i];
        if (t.art) {
            ui.image(t.art, x + 6, y + 6, tw - 12, 190);
        } else {
            ui.rounded(x + 6, y + 6, tw - 12, 190, 16, Color{28, 42, 34});
            cloud_glyph(ui, x + tw / 2, y + 52, t.meta_loaded ? kGreen : Color{50, 110, 60});
        }
        fit_text(ui, t.name, x + 16, y + 202, 27, 19, tw - 32, kText, Weight::Bold, Align::Left);
        badge_row(ui, t.badges, x + 16, y + 238, tw - 32);
    }
}

void search_promo(Ui &ui) {
    const int W = ui.width(), CX = W / 2, M = margin(ui);
    ui.rounded(M, 188, W - 2 * M, 580, 28, kPanel);
    ui.rounded(CX - 50, 258, 100, 100, 50, kGreen);
    ui.text("?", CX, 270, 64, kWhite, Weight::Bold, Align::Center);
    ui.text("Search cloud games", CX, 412, 52, kText, Weight::Bold, Align::Center);
    ui.text("Find a game by title or Store name using the remote or controller.", CX, 486, 30, kDim,
            Weight::Light, Align::Center);
    ui.text("Press OK or DOWN to open search", CX, 600, 30, kGreenHi, Weight::Bold, Align::Center);
}

void settings_promo(Ui &ui) {
    const int W = ui.width(), CX = W / 2, M = margin(ui);
    ui.rounded(M, 188, W - 2 * M, 580, 28, kPanel);
    ui.rounded(CX - 50, 258, 100, 100, 50, kPanelLighter);
    ui.text("S", CX, 270, 60, kText, Weight::Bold, Align::Center);
    ui.text("Settings", CX, 412, 52, kText, Weight::Bold, Align::Center);
    ui.text("Quality, frame rate, bitrate, audio, language and performance HUD.", CX, 486, 30, kDim,
            Weight::Light, Align::Center);
    ui.text("Press OK or DOWN to open settings", CX, 600, 30, kGreenHi, Weight::Bold, Align::Center);
}

void console_list(Ui &ui, const Home &h) {
    const int W = ui.width(), M = margin(ui), CX = W / 2;
    int n = static_cast<int>(h.consoles.size());
    char info[64];
    snprintf(info, sizeof info, "%d console%s", n, n == 1 ? "" : "s");
    ui.text(info, W - M, 156, 24, kDim, Weight::Regular, Align::Right);
    if (n == 0) {
        ui.rounded(M, 188, W - 2 * M, 500, 28, kPanel);
        ui.text("No Xbox consoles found", CX, 300, 46, kText, Weight::Bold, Align::Center);
        ui.text("Sign in with the account that owns your Xbox and enable", CX, 384, 30, kDim, Weight::Light,
                Align::Center);
        ui.text("Remote features on the console (Settings \xE2\x86\x92 Devices & connections).", CX, 434, 30, kDim,
                Weight::Light, Align::Center);
        ui.text("Cloud games stay available in the Cloud tab.", CX, 540, 30, kGreenHi, Weight::Bold,
                Align::Center);
        return;
    }
    for (int i = 0; i < n && i < 4; i++) {
        int y = 184 + i * 176;
        bool focused = h.focus == i + 1;
        if (focused) ui.focus_ring(M, y, W - 2 * M, 152, 22, 5, kGreenHi);
        ui.rounded(M, y, W - 2 * M, 152, 22, focused ? kPanelLighter : kPanel);
        ui.rounded(M + 30, y + 40, 72, 72, 36, Color{30, 50, 36});
        ui.text("X", M + 66, y + 52, 42, kGreenHi, Weight::Bold, Align::Center);
        fit_text(ui, h.consoles[i].name, M + 128, y + 26, 42, 28, 960, kText, Weight::Bold, Align::Left);
        std::string sub = h.consoles[i].type + "  \xC2\xB7  " + h.consoles[i].power_state;
        ui.text(sub, M + 128, y + 88, 28, kDim, Weight::Light);
        int bw = 200, bh = 56;
        ui.rounded(W - M - bw - 24, y + (152 - bh) / 2, bw, bh, bh / 2, kGreen);
        ui.text("Stream", W - M - bw / 2 - 24, y + (152 - bh) / 2 + 10, 28, kWhite, Weight::Bold, Align::Center);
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
    const int W = ui.width(), M = margin(ui);
    ui.clear(kBackground);
    header(ui);
    ui.text("Sign in with your Microsoft account", M, 180, 66, kText, Weight::Bold);
    ui.text("Use the account with Xbox Game Pass Ultimate or cloud titles.", M, 272, 36, kDim, Weight::Light);

    int x = M, y = 388;
    step_badge(ui, x, y, "1");
    ui.text("On your phone or computer, go to", x + 90, y + 8, 38, kDim);
    ui.text(display_uri(s.uri.empty() ? "https://www.microsoft.com/link" : s.uri), x + 90, y + 62, 74, kText,
            Weight::Bold);

    y = 610;
    step_badge(ui, x, y, "2");
    ui.text("Enter this code", x + 90, y + 8, 38, kDim);
    int bx = x + 90, by = y + 68;
    if (s.code.empty()) {
        ui.rounded(bx, by, 700, 154, 20, kPanel);
        ui.spinner(bx + 350, by + 77, 38, t, kDim);
    } else {
        constexpr int kCell = 84, kGap = 12;
        int w = static_cast<int>(s.code.size()) * (kCell + kGap) - kGap;
        ui.rounded(bx - 24, by, w + 48, 154, 20, kPanel);
        for (size_t i = 0; i < s.code.size(); i++) {
            int cx = bx + static_cast<int>(i) * (kCell + kGap);
            ui.rounded(cx, by + 21, kCell, 112, 12, kPanelHi);
            ui.text(std::string(1, s.code[i]), cx + kCell / 2, by + 28, 84, kText, Weight::Bold, Align::Center);
        }
    }

    const int kQr = 420, qx = W - M - kQr, qy = 388;
    if (!s.code.empty()) ui.qr(signin_qr_url(s.uri, s.code), qx, qy, kQr);
    else ui.rounded(qx, qy, kQr, kQr, 16, kPanel);
    ui.text("Or scan with your phone", qx + kQr / 2, qy + kQr + 28, 36, kDim, Weight::Regular, Align::Center);

    if (!s.error.empty()) {
        ui.text(s.error, M, ui.height() - 112, 34, kRed);
    } else if (!s.code.empty()) {
        ui.spinner(M + 20, ui.height() - 86, 18, t, kGreenHi);
        int secs = static_cast<int>(s.seconds_left);
        char line[96];
        snprintf(line, sizeof line, "Waiting for you to sign in  \xC2\xB7  code expires in %d:%02d", secs / 60,
                 secs % 60);
        ui.text(line, M + 56, ui.height() - 108, 34, kDim);
    } else {
        ui.text("Getting a code...", M, ui.height() - 108, 34, kDim);
    }
    footer_hints(ui, {{"B", "Exit"}, {"BACK", "Exit"}});
}

void home(Ui &ui, const Home &h) {
    const int W = ui.width(), M = margin(ui);
    ui.clear(kBackground);
    header(ui);
    tab_bar(ui, h);
    const int account_x = W - M - 300;
    account_chip(ui, h.gamertag, h.avatar, account_x, 36);
    if (h.session_active) {
        const int w = 300, x = account_x - 20 - w, y = 40;
        ui.rounded(x, y, w, 52, 26, Color{20, 58, 28});
        ui.rounded(x + 16, y + 18, 16, 16, 8, kGreenHi);
        ui.text("SESSION RUNNING", x + 42, y + 13, 25, kGreenHi, Weight::Bold);
        ui.text("BACK", x + w - 118, y + 14, 19, kDim, Weight::Bold);
        ui.text("Resume", x + w - 16, y + 13, 25, kText, Weight::Bold, Align::Right);
    } else {
        controller_pill(ui, h.pad_present, h.pad_name, account_x - 22, 38);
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
    const int W = ui.width(), M = margin(ui), CX = W / 2;
    ui.clear(kBackground);
    header(ui);
    ui.text("Settings", M, 134, 56, kText, Weight::Bold);
    ui.text("Changes apply to the next stream.", M, 196, 26, kDim, Weight::Light);
    ui.text(std::string("Version ") + XC_APP_VERSION, W - M, 152, 26, kDim, Weight::Regular, Align::Right);
    const int x = M, w = W - 2 * M, h = 82, gap = 6;
    const int visible = 8;
    int total = static_cast<int>(rows.size());
    int start = std::clamp(focus - visible / 2, 0, std::max(0, total - visible));
    for (int i = start; i < total && i < start + visible; i++) {
        int y = 228 + (i - start) * (h + gap);
        bool f = i == focus;
        if (f) ui.focus_ring(x, y, w, h, 16, 5, kGreenHi);
        ui.rounded(x, y, w, h, 16, f ? kPanelLighter : kPanel);
        ui.text(rows[i].label, x + 28, y + 8, 29, kText, Weight::Bold);
        fit_text(ui, rows[i].help, x + 28, y + 44, 20, 15, w - 520, kDim, Weight::Light, Align::Left);
        if (rows[i].action) {
            ui.text(rows[i].value, x + w - 28, y + 22, 27, f ? kGreenHi : kDim, Weight::Bold, Align::Right);
        } else {
            int vx = x + w - 28;
            Color arrow = f ? kGreenHi : Color{90, 90, 90};
            vx -= ui.text("\xE2\x80\xBA", vx, y + 12, 38, arrow, Weight::Regular, Align::Right) + 14;
            vx -= ui.text(rows[i].value, vx, y + 20, 27, kText, Weight::Bold, Align::Right) + 14;
            ui.text("\xE2\x80\xB9", vx, y + 12, 38, arrow, Weight::Regular, Align::Right);
        }
    }
    if (start > 0) ui.text("\xE2\x96\xB2", W - M - 10, 238, 28, kDim, Weight::Bold, Align::Right);
    if (start + visible < total) ui.text("\xE2\x96\xBC", W - M - 10, 920, 28, kDim, Weight::Bold, Align::Right);
    footer_hints(ui, {{"A", "Select"}, {"LEFT / RIGHT", "Change"}, {"B", "Save"}});
    if (confirm_sign_out) {
        ui.fill(0, 0, W, ui.height(), {0, 0, 0, 190});
        const int dw = 980, dh = 420, dx = (W - dw) / 2, dy = (ui.height() - dh) / 2;
        ui.rounded(dx, dy, dw, dh, 26, kPanel);
        ui.text("Sign out?", CX, dy + 46, 56, kText, Weight::Bold, Align::Center);
        ui.text("This removes your sign-in from this TV.", CX, dy + 138, 34, kDim, Weight::Light, Align::Center);
        button(ui, "Sign out", dx + 90, dy + 256, 360, 90, dialog_focus == 0, true);
        button(ui, "Cancel", dx + dw - 90 - 360, dy + 256, 360, 90, dialog_focus == 1);
    }
}

void pairing(Ui &ui, const PairState &s) {
    const int W = ui.width(), H = ui.height(), CX = W / 2, M = margin(ui);
    ui.clear(kBackground);
    header(ui);
    ui.text("Controllers", M, 138, 54, kText, Weight::Bold);
    if (!s.connected.empty()) {
        std::string names;
        for (size_t i = 0; i < s.connected.size() && i < 4; i++) {
            if (!names.empty()) names += "  \xC2\xB7  ";
            names += s.connected[i];
        }
        ui.text("CONNECTED", M, 202, 21, kGreenHi, Weight::Bold);
        fit_text(ui, names, M + 152, 198, 27, 20, W - 2 * M - 152, kText, Weight::Regular, Align::Left);
    } else {
        ui.text("No physical controller connected \xE2\x80\x94 the remote works as a gamepad.", M, 198, 26, kDim,
                Weight::Light);
    }
    if (!s.can_pair) {
        const int x = M, w = W - 2 * M, y = 252;
        ui.rounded(x, y, w, 210, 22, kPanel);
        ui.text("Pair a new controller", x + 30, y + 24, 33, kText, Weight::Bold);
        ui.text(s.status.empty() ? "Use TV Settings \xE2\x86\x92 Bluetooth Connection to pair a controller." : s.status,
                x + 30, y + 82, 26, kDim, Weight::Light);
        ui.text("PS4 / PS5 controllers show PlayStation prompts in menus (Cross = Select, Circle = Back).",
                x + 30, y + 132, 25, kDim, Weight::Light);
        footer_hints(ui, {{s.hint_pad ? "B" : "BACK", "Back"}});
        return;
    }

    const int paired_n = static_cast<int>(s.paired.size());
    const int disc_n = static_cast<int>(s.devices.size());
    const int total = 1 + paired_n + disc_n;
    const int x = M, w = W - 2 * M, h = 84, gap = 10, visible = 7, top = 264;
    int focus = std::clamp(s.focus, 0, std::max(0, total - 1));
    int start = std::clamp(focus - visible / 2, 0, std::max(0, total - visible));
    if (!s.status.empty()) ui.text(s.status, x, 224, 24, kDim, Weight::Light);
    for (int i = start; i < total && i < start + visible; i++) {
        int yy = top + (i - start) * (h + gap);
        bool f = i == focus;
        if (f) ui.focus_ring(x, yy, w, h, 18, 5, kGreenHi);
        ui.rounded(x, yy, w, h, 18, f ? kPanelLighter : kPanel);
        if (i == 0) {
            ui.rounded(x + 22, yy + 19, 46, 46, 23, Color{30, 50, 36});
            ui.text("+", x + 45, yy + 24, 32, kGreenHi, Weight::Bold, Align::Center);
            ui.text("Scan for a new controller", x + 86, yy + 10, 30, kText, Weight::Bold);
            ui.text("Put it in pairing mode, then scan.", x + 86, yy + 49, 19, kDim, Weight::Light);
            if (s.scanning || s.busy) {
                ui.spinner(x + w - 158, yy + 42, 17, 0.4, kGreenHi);
                ui.text("Scanning\xE2\x80\xA6", x + w - 28, yy + 24, 27, kGreenHi, Weight::Bold, Align::Right);
            } else {
                ui.text("\xE2\x80\xB9 Scan \xE2\x80\xBA", x + w - 28, yy + 24, 27, f ? kGreenHi : kDim,
                        Weight::Bold, Align::Right);
            }
        } else if (i <= paired_n) {
            const PairDevice &d = s.paired[static_cast<size_t>(i - 1)];
            ui.rounded(x + 22, yy + 19, 46, 46, 23, Color{30, 56, 38});
            ui.text("C", x + 45, yy + 24, 28, kGreenHi, Weight::Bold, Align::Center);
            fit_text(ui, d.name, x + 86, yy + 9, 30, 21, w - 470, kText, Weight::Bold, Align::Left);
            ui.text(d.address + (d.connected ? "  \xC2\xB7  Connected" : "  \xC2\xB7  Paired"), x + 86, yy + 49, 19,
                    d.connected ? kGreenHi : kDim, Weight::Light);
            const char *act = d.action == 1 ? "Unpair" : (d.connected ? "Disconnect" : "Connect");
            ui.text(std::string("\xE2\x80\xB9 ") + act + " \xE2\x80\xBA", x + w - 28, yy + 24, 27,
                    d.action == 1 ? Color{255, 130, 120} : (f ? kGreenHi : kText), Weight::Bold, Align::Right);
        } else {
            const PairDevice &d = s.devices[static_cast<size_t>(i - 1 - paired_n)];
            ui.rounded(x + 22, yy + 19, 46, 46, 23, Color{30, 50, 36});
            ui.text("X", x + 45, yy + 24, 28, kGreenHi, Weight::Bold, Align::Center);
            fit_text(ui, d.name, x + 86, yy + 9, 30, 21, w - 470, kText, Weight::Bold, Align::Left);
            ui.text(d.address, x + 86, yy + 49, 19, kDim, Weight::Light);
            ui.text("Pair", x + w - 28, yy + 24, 27, f ? kGreenHi : kText, Weight::Bold, Align::Right);
        }
    }
    if (paired_n == 0 && disc_n == 0 && !s.scanning && !s.busy)
        ui.text("No paired controllers yet. Select Scan for a new controller to add one.", x + 24, top + h + 38, 27,
                kDim, Weight::Light);
    footer_hints(ui, {{s.hint_pad ? "A" : "OK", "Select"},
                      {s.hint_pad ? "D-PAD" : "LEFT / RIGHT", "Action"},
                      {s.hint_pad ? "LB / RB" : "CH+ / CH-", "Scan"},
                      {s.hint_pad ? "B" : "BACK", "Back"}});
    if (s.confirm_unpair) {
        ui.fill(0, 0, W, H, {0, 0, 0, 190});
        const int dw = 1000, dh = 400, dx = (W - dw) / 2, dy = (H - dh) / 2;
        ui.rounded(dx, dy, dw, dh, 26, kPanel);
        ui.text("Unpair controller?", CX, dy + 40, 52, kText, Weight::Bold, Align::Center);
        fit_text(ui, s.confirm_name + " will be removed from this TV and disconnected.", CX, dy + 130, 29, 21,
                 dw - 120, kDim, Weight::Light, Align::Center);
        button(ui, "Unpair", dx + 100, dy + 246, 360, 90, s.confirm_focus == 0, true);
        button(ui, "Cancel", dx + dw - 100 - 360, dy + 246, 360, 90, s.confirm_focus == 1);
    }
}

std::vector<std::vector<std::string>> keyboard_rows() {
    return {{"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P"},
            {"A", "S", "D", "F", "G", "H", "J", "K", "L"},
            {"Z", "X", "C", "V", "B", "N", "M", "DEL"},
            {"SPACE", "CLEAR", "SEARCH"}};
}

void search(Ui &ui, const SearchState &s) {
    const int W = ui.width(), M = margin(ui);
    ui.clear(kBackground);
    header(ui);
    ui.text("Search cloud games", M, 136, 54, kText, Weight::Bold);
    int fx = M, fy = 220, fw = 870, fh = 88;
    ui.rounded(fx, fy, fw, fh, 18, kPanel);
    if (s.query.empty()) ui.text("Type a game name or title id", fx + 28, fy + 24, 35, kDim, Weight::Light);
    else fit_text(ui, s.query + "_", fx + 28, fy + 19, 44, 28, fw - 56, kText, Weight::Bold, Align::Left);

    // Keyboard.
    auto rows = keyboard_rows();
    int ky = 342;
    int flat = 0;
    for (size_t r = 0; r < rows.size(); r++) {
        int kx = M;
        int key_h = 82;
        for (size_t c = 0; c < rows[r].size(); c++, flat++) {
            const std::string &key = rows[r][c];
            int kw;
            if (key == "SPACE") kw = 300;
            else if (key == "CLEAR" || key == "SEARCH") kw = 190;
            else if (key == "DEL") kw = 130;
            else kw = 80;
            bool focused = s.result_focus < 0 && s.key_focus == flat;
            Color bg, fg;
            keyboard_key_style(key, focused, bg, fg);
            if (focused) ui.focus_ring(kx, ky, kw, key_h, 14, 4, kGreenHi);
            ui.rounded(kx, ky, kw, key_h, 14, bg);
            int fs = key.size() > 1 ? 26 : 38;
            ui.text(key, kx + kw / 2, ky + (key_h - fs) / 2 - 2, fs, fg, Weight::Bold, Align::Center);
            kx += kw + 10;
        }
        ky += key_h + 12;
    }

    // Results list.
    const int rx = M + 940, ry = 220, rw = W - M - rx;
    const int rh = std::min(730, ui.height() - ry - 180);
    ui.rounded(rx, ry, rw, rh, 22, kPanel);
    if (s.query.empty()) {
        ui.text("Start typing to find a game", rx + 42, ry + 82, 34, kDim, Weight::Light);
        ui.text("Matches game titles and title ids.", rx + 42, ry + 140, 26, kDim, Weight::Light);
    } else if (s.results.empty()) {
        ui.text("No games found", rx + 42, ry + 82, 38, kText, Weight::Bold);
        ui.text("Try a shorter query or check the spelling.", rx + 42, ry + 144, 26, kDim, Weight::Light);
    } else {
        int n = static_cast<int>(s.results.size());
        int page = s.result_focus >= 0 ? s.result_focus / kSearchVisible : s.result_page;
        int pages = (n + kSearchVisible - 1) / kSearchVisible;
        char info[64];
        snprintf(info, sizeof info, "%d result%s  \xC2\xB7  %d / %d", n, n == 1 ? "" : "s", page + 1, pages);
        ui.text(info, rx + rw - 32, ry + 22, 24, kDim, Weight::Regular, Align::Right);
        for (int i = page * kSearchVisible; i < n && i < (page + 1) * kSearchVisible; i++) {
            int row = i - page * kSearchVisible;
            int y = ry + 68 + row * 112;
            bool focused = s.result_focus == i;
            if (focused) ui.focus_ring(rx + 16, y, rw - 32, 100, 16, 4, kGreenHi);
            ui.rounded(rx + 16, y, rw - 32, 100, 16, focused ? kPanelLighter : Color{30, 32, 36});
            const TitleTile &t = s.results[i];
            if (t.art) ui.image(t.art, rx + 28, y + 10, 80, 80);
            else {
                ui.rounded(rx + 28, y + 10, 80, 80, 12, Color{30, 50, 36});
                cloud_glyph(ui, rx + 68, y + 26, kGreen);
            }
            fit_text(ui, t.name, rx + 124, y + 15, 32, 22, rw - 170, kText, Weight::Bold, Align::Left);
            badge_row(ui, t.badges, rx + 124, y + 57, rw - 170);
        }
    }
    footer_hints(ui, {{s.hint_pad ? "A" : "OK", s.result_focus >= 0 ? "Play" : "Type"},
                      {s.hint_pad ? "B" : "BACK", "Back"},
                      {"UP / DOWN", "Keyboard / results"},
                      {s.hint_pad ? "LB / RB" : "CH+ / CH-", "Page"}});
}

void idle_warning(Ui &ui, int seconds) {
    const int W = ui.width();
    ui.clear({0, 0, 0, 0});
    const int w = 1380, h = 156, x = (W - w) / 2, y = 54;
    ui.rounded(x, y, w, h, 26, {28, 28, 32, 235});
    ui.text("Still there?", W / 2, y + 20, 44, kText, Weight::Bold, Align::Center);
    char line[128];
    snprintf(line, sizeof line, "Your session will end in %d:%02d. Press any button to stay.", seconds / 60,
             seconds % 60);
    ui.text(line, W / 2, y + 86, 34, kDim, Weight::Light, Align::Center);
}

void stream_menu(Ui &ui, int focus, bool hud_on, bool logs_on) {
    const int W = ui.width(), H = ui.height();
    ui.clear({0, 0, 0, 0});
    ui.fill(0, 0, W, H, {0, 0, 0, 160});
    const int w = 880, h = 780, x = (W - w) / 2, y = (H - h) / 2;
    ui.rounded(x, y, w, h, 26, {24, 25, 28, 245});
    if (g_logo) ui.image(g_logo, x + 46, y + 34, 64, 64);
    ui.text("Session menu", x + (g_logo ? 126 : 46), y + 40, 42, kText, Weight::Bold);
    ui.text("The game keeps running while you use Home or Settings.", x + 64, y + 112, 24, kDim, Weight::Light);
    char hud_label[64], logs_label[64];
    snprintf(hud_label, sizeof hud_label, "Performance HUD   %s", hud_on ? "On" : "Off");
    snprintf(logs_label, sizeof logs_label, "Session logs   %s", logs_on ? "On" : "Off");
    const char *items[] = {"Resume game", "Home & Settings (game keeps running)", hud_label, logs_label, "End session",
                           "Quit app"};
    for (int i = 0; i < 6; i++) button(ui, items[i], x + 64, y + 160 + i * 100, w - 128, 82, focus == i,
                                       i == 0 && focus == 0);
    footer_hints(ui, {{"A", "Select"}, {"B", "Resume"}});
}

void stream_hint(Ui &ui, const std::string &text) {
    const int W = ui.width(), H = ui.height(), M = margin(ui);
    int w = ui.measure(text, 28, Weight::Bold) + 56;
    int x = W - M - w, y = H - 190;
    ui.rounded(x, y, w, 62, 31, {10, 11, 13, 205});
    ui.text(text, x + 28, y + 14, 28, kText, Weight::Bold);
}

void hud(Ui &ui, const std::vector<std::string> &lines) {
    if (lines.empty()) return;
    int w = 760, lh = 36;
    int h = 42 + static_cast<int>(lines.size()) * lh;
    ui.rounded(32, 30, w, h, 16, {10, 11, 13, 205});
    for (size_t i = 0; i < lines.size(); i++)
        fit_text(ui, lines[i], 54, 48 + static_cast<int>(i) * lh, 26, 18, w - 44,
                 i == 0 ? kGreenHi : kText, Weight::Regular, Align::Left);
}

void log_overlay(Ui &ui, const std::vector<std::string> &lines) {
    const int W = ui.width(), H = ui.height();
    int n = std::min<int>(static_cast<int>(lines.size()), 9);
    if (n <= 0) return;
    const int x = 32, w = W - 64, lh = 32;
    int h = 42 + n * lh;
    int y = H - 32 - h;
    ui.rounded(x, y, w, h, 16, Color{10, 12, 16, 225});
    ui.text("LOG", x + 18, y + 8, 20, kGreenHi, Weight::Bold);
    int ly = y + 38;
    for (int i = static_cast<int>(lines.size()) - n; i < static_cast<int>(lines.size()); i++) {
        fit_text(ui, lines[static_cast<size_t>(i)], x + 18, ly, 22, 15, w - 36, kText, Weight::Regular,
                 Align::Left);
        ly += lh;
    }
}

void log_panel(Ui &ui, const std::vector<std::string> &lines, int x, int y, int w, int max_lines) {
    int n = std::min<int>(static_cast<int>(lines.size()), max_lines);
    if (n <= 0) return;
    int lh = 32;
    int h = 42 + n * lh;
    ui.rounded(x, y, w, h, 16, Color{12, 14, 18});
    ui.text("LOG", x + 18, y + 8, 20, kGreenHi, Weight::Bold);
    int ly = y + 38;
    for (int i = static_cast<int>(lines.size()) - n; i < static_cast<int>(lines.size()); i++) {
        fit_text(ui, lines[static_cast<size_t>(i)], x + 18, ly, 22, 15, w - 36, kText, Weight::Regular,
                 Align::Left);
        ly += lh;
    }
}

void busy(Ui &ui, const std::string &title, const std::string &detail, double t,
          const std::vector<std::string> &log_lines) {
    const int W = ui.width(), H = ui.height(), CX = W / 2, M = margin(ui);
    ui.clear(kBackground);
    header(ui);
    bool logs = !log_lines.empty();
    ui.spinner(CX, logs ? 290 : 430, 60, t, kGreenHi);
    ui.text(title, CX, logs ? 390 : 558, 60, kText, Weight::Bold, Align::Center);
    if (!detail.empty()) ui.text(detail, CX, logs ? 478 : 650, 34, kDim, Weight::Light, Align::Center);
    if (logs) log_panel(ui, log_lines, M, 580, W - 2 * M, 9);
    footer_hints(ui, {{"B", "Cancel"}, {"BACK", "Cancel"}});
    (void)H;
}

void error(Ui &ui, const std::string &title, const std::string &message, const std::string &hint,
           const std::vector<std::string> &log_lines) {
    const int W = ui.width(), H = ui.height(), CX = W / 2, M = margin(ui);
    ui.clear(kBackground);
    header(ui);
    ui.rounded(CX - 50, 300, 100, 100, 50, kRed);
    ui.text("!", CX, 306, 76, kWhite, Weight::Bold, Align::Center);
    ui.text(title, CX, 444, 60, kText, Weight::Bold, Align::Center);
    std::string rest = message;
    int y = 548;
    int max_lines = log_lines.empty() ? 6 : 2;
    for (int line = 0; line < max_lines && !rest.empty() && y < 850;) {
        if (rest[0] == '\n') {
            rest.erase(0, 1);
            y += 22;
            continue;
        }
        size_t limit = std::min<size_t>({90, rest.size(), rest.find('\n')});
        size_t cut = limit;
        if (limit == 90 && rest.size() > 90 && rest[90] != ' ' && rest[90] != '\n') {
            cut = rest.rfind(' ', 90);
            if (cut == std::string::npos || cut == 0) cut = 90;
        }
        ui.text(rest.substr(0, cut), CX, y, 34, kDim, Weight::Light, Align::Center);
        rest.erase(0, cut);
        if (!rest.empty() && rest[0] == '\n') rest.erase(0, 1);
        while (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
        y += 50;
        line++;
    }
    ui.text(hint, CX, H - 176, 32, kDim, Weight::Regular, Align::Center);
    if (!log_lines.empty()) log_panel(ui, log_lines, M, 620, W - 2 * M, 6);
    footer_hints(ui, {{"A", "Select"}, {"B", "Back"}});
}

}  // namespace xs::screens
