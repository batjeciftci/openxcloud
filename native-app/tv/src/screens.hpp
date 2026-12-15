// Full-screen layouts (1920x1080) drawn with ui::Ui. Pure drawing: no app state lives here.
#pragma once

#include <string>
#include <vector>

#include "ui.hpp"

namespace xs::screens {

struct SignIn {
    std::string uri;          // verification URI from Microsoft, e.g. https://www.microsoft.com/link
    std::string code;         // user code; empty while it is being requested
    double seconds_left = 0;  // until the code expires
    std::string error;        // shown instead of the waiting line, if set
};

std::string signin_qr_url(const std::string &uri, const std::string &code);
void sign_in(ui::Ui &ui, const SignIn &s, double t);
void set_logo(SDL_Texture *logo);
// Button prompts: when a PlayStation controller is the active input, draw Cross/Circle/Square/Triangle
// glyphs and L1/R1 labels; layout_swaps mirrors the controller_layout remap bits.
void set_controller_hints(bool playstation, int layout_swaps);

constexpr int kTitleColumns = 5;
constexpr int kTitleRows = 2;
constexpr int kTitlesPerPage = kTitleColumns * kTitleRows;
constexpr int kSearchVisible = 5;

struct Badges {
    bool game_pass = false;
    bool free_to_play = false;
    bool owned = false;
    bool early_access = false;
    bool cloud_playable = true;
};

struct TitleTile {
    std::string title_id;
    std::string product_id;
    std::string name;  // store display name when loaded, else title id
    Badges badges;
    SDL_Texture *art = nullptr;       // lazy-loaded cover art (borrowed)
    SDL_Texture *hero_art = nullptr;  // lazy-loaded spotlight art (borrowed)
    bool meta_loaded = false;
};

struct ConsoleTile {
    std::string name, type, power_state;
};

struct Home {
    std::string gamertag, real_name, email;
    SDL_Texture *avatar = nullptr;
    int tab = 0;         // active content tab: 0 = Cloud, 1 = Consoles, 2 = Search promo, 3 = Settings promo
    int tab_cursor = 0;  // focused tab when focus == -2 (0 Cloud, 1 Consoles, 2 Search, 3 Settings)
    std::vector<TitleTile> titles;      // filtered cloud titles for the active filter
    std::vector<ConsoleTile> consoles;  // Remote Play consoles
    int filter = 0;                     // 0 Recently played, 1 All, 2 Game Pass, 3 Free to play, 4 Owned
    int filter_counts[5] = {0, 0, 0, 0, 0};
    int total_titles = 0;
    int focus = 1;  // -4 console cards, -3 filters, -2 tabs, >=1 item
    int console_card_focus = 0;
    int saved_grid_focus = 1;
    bool confirm_sign_out = false;
    int dialog_focus = 1;
    bool pad_present = false;
    std::string pad_name;
    bool hint_pad = false;
    bool session_active = false;
};

void home(ui::Ui &ui, const Home &h);

struct SettingRow {
    std::string label, value, help;
    bool action = false;  // OK triggers the action instead of cycling Left/Right
};

void settings(ui::Ui &ui, const std::vector<SettingRow> &rows, int focus, bool confirm_sign_out = false,
              int dialog_focus = 1);

struct PairDevice {
    std::string name, address;
    bool paired = false;
    bool connected = false;
    int action = 0;  // paired devices: 0 = Connect/Disconnect, 1 = Unpair
};

struct PairState {
    std::vector<PairDevice> devices;  // discovered, unpaired controllers
    std::vector<PairDevice> paired;   // already-paired controllers (legacy manager)
    std::vector<std::string> connected;
    int focus = 0;                    // 0 = Scan row, 1..paired, then discovered
    std::string status;
    std::string info;
    bool scanning = false;
    bool busy = false;
    bool can_pair = true;
    bool pad_present = false;
    std::string pad_name;
    bool hint_pad = false;
    bool confirm_unpair = false;
    int confirm_focus = 1;            // 0 = Unpair, 1 = Cancel
    std::string confirm_name;
};

// Legacy webOS 4 only: in-app Bluetooth controller discovery/pairing.
void pairing(ui::Ui &ui, const PairState &s);

struct SearchState {
    std::string query;
    std::vector<TitleTile> results;  // already filtered by query
    int key_focus = 0;               // flattened on-screen keyboard index
    int result_focus = -1;           // -1 = keyboard, >=0 = focused result row
    int result_page = 0;
    bool pad_present = false;
    std::string pad_name;
    bool hint_pad = false;
};

// Returns the key label at flattened index; empty string when out of range.
// Keyboard rows: QWERTYUIOP / ASDFGHJKL / ZXCVBNM + DEL / SPACE + CLEAR + SEARCH.
std::vector<std::vector<std::string>> keyboard_rows();
void search(ui::Ui &ui, const SearchState &s);

void idle_warning(ui::Ui &ui, int seconds);
void stream_menu(ui::Ui &ui, int focus, bool hud_on, bool logs_on);
// Transparent on-stream log overlay (caller clears to transparent first).
void log_overlay(ui::Ui &ui, const std::vector<std::string> &lines);
void stream_hint(ui::Ui &ui, const std::string &text);
// Transparent overlay (caller clears to transparent first): hidden performance statistics box.
void hud(ui::Ui &ui, const std::vector<std::string> &lines);

void busy(ui::Ui &ui, const std::string &title, const std::string &detail, double t,
          const std::vector<std::string> &log_lines = {});
void error(ui::Ui &ui, const std::string &title, const std::string &message, const std::string &hint,
           const std::vector<std::string> &log_lines = {});

}  // namespace xs::screens
