// Full-screen layouts (1920x1080) drawn with ui::Ui. Pure drawing: no app state lives here.
#pragma once

#include <string>
#include <vector>

#include "adapters/ui/sdl/ui.hpp"
#include "core/domain/console.hpp"
#include "core/domain/game.hpp"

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
    GameId game_id;
    ProductId product_id;
    std::string name;  // store display name when loaded, else title id
    Badges badges;
    SDL_Texture *art = nullptr;       // lazy-loaded cover art (borrowed)
    SDL_Texture *hero_art = nullptr;  // lazy-loaded spotlight art (borrowed)
    bool meta_loaded = false;
};

struct ConsoleTile {
    std::string name, type;
    ConsoleStatus status = ConsoleStatus::Unavailable;
};

struct Home {
    std::string gamertag, display_name, real_name;
    SDL_Texture *avatar = nullptr;
    int tab = 0;         // active content tab: 0 = Cloud library, 1 = Consoles (Settings opens directly when selected)
    int tab_cursor = 0;  // focused tab when focus == -2 (0 Cloud, 1 Consoles, 2 Settings)
    std::vector<TitleTile> titles;      // filtered cloud titles for the active filter
    std::vector<ConsoleTile> consoles;  // Remote Play consoles
    int filter = 0;                     // 0 Recently played, 1 All, 2 Game Pass, 3 Free to play, 4 Owned
    int filter_counts[5] = {0, 0, 0, 0, 0};
    int total_titles = 0;
    std::string search_query;  // remembered Search query shown in the integrated Cloud search field
    int focus = 1;  // -5 search field, -4 console cards, -3 filters, -2 tabs, >=1 item
    int console_card_focus = 0;
    int saved_grid_focus = 1;
    bool confirm_exit = false;
    bool confirm_exit_session = false;
    int dialog_focus = 1;
    bool pad_present = false;
    std::string pad_name;
    bool hint_pad = false;
    bool session_active = false;
};

void home(ui::Ui &ui, const Home &h, bool pip = false);

struct SettingRow {
    std::string label, value, help;
    bool action = false;  // OK triggers the action instead of cycling Left/Right
    ui::Icon icon = ui::Icon::Settings;
};

// confirm_action: 0 = none, 1 = sign out confirmation, 2 = restore defaults confirmation.
void settings(ui::Ui &ui, const std::vector<SettingRow> &rows, int focus, int confirm_action = 0,
              int dialog_focus = 1, bool pip = false);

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
void pairing(ui::Ui &ui, const PairState &s, bool pip = false);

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
void search(ui::Ui &ui, const SearchState &s, bool pip = false);

void idle_warning(ui::Ui &ui, int seconds);
// confirm_dialog: 0 = none, 1 = end session, 2 = quit app, 3 = restart Xbox (Remote Play only).
void stream_menu(ui::Ui &ui, int focus, bool hud_on, bool logs_on, const std::string &title = "",
                 bool cloud = true, int confirm_dialog = 0, int confirm_focus = 1);
// Transparent on-stream log overlay (caller clears to transparent first).
void log_overlay(ui::Ui &ui, const std::vector<std::string> &lines);
void stream_hint(ui::Ui &ui, const std::string &text);
// Transparent overlay (caller clears to transparent first): hidden performance statistics box.
void hud(ui::Ui &ui, const std::vector<std::string> &lines);

// Floating bottom-right video window while browsing with a live session (PiP).
struct PipRect {
    int x = 0, y = 0, w = 0, h = 0;
};
PipRect pip_rect(const ui::Ui &ui);
// Draws the floating PiP window at pip_rect(). `live` punches the transparent video hole; `paused` is
// the fallback card when the hardware plane cannot be resized.
void pip_overlay(ui::Ui &ui, const std::string &title, bool live, bool paused);

// Pointer hit target ids registered with Ui::hover() while screens draw. Values encode the kind
// in the range; the owning screen/app maps them back to navigation actions.
namespace hit {
constexpr int kNone = 0;
constexpr int kTabBase = 100;             // + tab index (0 Cloud, 1 Consoles, 2 Settings)
constexpr int kFilterBase = 110;          // + filter index
constexpr int kSearchBox = 120;
constexpr int kConsoleQuickBase = 130;    // + quick console index
constexpr int kConsoleCardBase = 140;     // + console index
constexpr int kDialogConfirm = 150;
constexpr int kDialogCancel = 151;
constexpr int kSettingRowBase = 160;      // + setting row index (max ~15)
constexpr int kPairRowBase = 200;         // + pairing row index (max ~20)
constexpr int kPairScan = 220;
constexpr int kKeyboardBase = 230;        // + flattened keyboard key index (max ~30)
constexpr int kStreamItemBase = 270;      // + stream menu item index (7)
constexpr int kPip = 290;                 // floating PiP window (resume on click, blocks hit-through)
constexpr int kTitleBase = 10000;         // + absolute title index in the current filtered list
constexpr int kSearchResultBase = 1000000;  // + absolute search result index
}  // namespace hit

void busy(ui::Ui &ui, const std::string &title, const std::string &detail, double t,
          const std::vector<std::string> &log_lines = {});
void error(ui::Ui &ui, const std::string &title, const std::string &message,
           const std::vector<std::string> &log_lines = {}, const char *ok_label = "Try again");

}  // namespace xs::screens
