// Xbox-style TV screens (1920x1080 logical canvas) drawn with ui::Ui on top of tokens.hpp.
// Pure drawing plus pointer hit regions: all navigation state stays in the App.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "adapters/ui/sdl/detail_layout.hpp"
#include "adapters/ui/sdl/motion.hpp"
#include "adapters/ui/sdl/tokens.hpp"
#include "adapters/ui/sdl/ui.hpp"
#include "core/domain/catalog.hpp"
#include "core/domain/console.hpp"
#include "core/domain/game.hpp"
#include "core/domain/social.hpp"

namespace xs::screens {

struct SignIn {
    std::string uri;          // verification URI from Microsoft, e.g. https://www.microsoft.com/link
    std::string code;         // user code; empty while it is being requested
    double seconds_left = 0;  // until the code expires
    std::string error;        // shown instead of the waiting line, if set
};

std::string signin_qr_url(const std::string &uri, const std::string &code);
void boot_intro(ui::Ui &ui, double elapsed_s, bool preview);
void sign_in(ui::Ui &ui, const SignIn &s, double t);
void set_logo(SDL_Texture *logo);
void set_logo_mask(SDL_Texture *logo_mask);
// Build-time application version (XC_APP_VERSION, or "dev" when not provided).
const char *app_version();
// Fixed bottom-left preview watermark with the preview build label; empty in release builds.
void preview_watermark(ui::Ui &ui);
// Button prompts: when a PlayStation controller is the active input, draw Cross/Circle/Square/Triangle
// glyphs and L1/R1 labels; layout_swaps mirrors the controller_layout remap bits.
void set_controller_hints(bool playstation, int layout_swaps);

constexpr int kJumpPerPage = ui::tok::kHomeColumns;          // six square 280x280 cards per page
constexpr int kLowerPerPage = 3;                             // wide 724x407 16:9 shelf (3 cards across)
constexpr int kConsolesPerPage = ui::tok::kConsolesColumns;  // 6-column 280x391 Remote Play grid
constexpr int kLibraryColumns = ui::tok::kLibraryColumns;    // shared grid; continuous vertical scroll
constexpr int kSettingCategories = 4;

// Number of complete 5-column card rows that fit between the pinned search/filter header and
// the footer hints (or the keyboard overlay while it is open).
int library_visible_rows(int screen_h, bool keyboard_open);
// Number of complete Achievement cards or Friend rows visible in the Home or In-Stream Guide.
int guide_social_visible_rows(int tab, int screen_h, bool in_stream);

struct Badges {
    bool game_pass = false;
    bool free_to_play = false;
    bool owned = false;
    bool early_access = false;
    bool cloud_playable = false;
    bool ea_play = false;
    bool ubisoft_plus = false;
};

inline uint32_t badge_hash_bits(const Badges &b) {
    return (b.game_pass ? 1u : 0u) | (b.free_to_play ? 2u : 0u) | (b.owned ? 4u : 0u) |
           (b.early_access ? 8u : 0u) | (b.cloud_playable ? 16u : 0u) | (b.ea_play ? 32u : 0u) |
           (b.ubisoft_plus ? 64u : 0u);
}

struct TitleTile {
    GameId game_id;
    ProductId product_id;
    std::string name;  // store display name when loaded, else descriptive fallback
    std::string publisher;
    std::string description;
    std::string genre;
    std::string age_rating;
    int supported_language_count = 0;
    int64_t last_played_epoch = 0;
    GameCapabilities capabilities;
    Badges badges;
    SDL_Texture *art = nullptr;       // lazy-loaded cover art (borrowed)
    SDL_Texture *hero_art = nullptr;  // lazy-loaded spotlight art (borrowed)
    bool meta_loaded = false;
};

struct GameDetailState {
    TitleTile tile;
    int focus = detail_focus::kPlay;  // 0 = Play, 1 = Back
    bool pad_present = false;
    std::string pad_name;
    bool hint_pad = false;
    bool suppress_hints = false;
    int total_playtime_minutes = 0;
    int64_t now_epoch = 0;
};
struct Shell;
void game_detail(ui::Ui &ui, const GameDetailState &d, ui::MotionState *motion = nullptr, double t = 0.0,
                 const Shell *shell = nullptr);

struct ConsoleTile {
    std::string name, type;
    ConsoleStatus status = ConsoleStatus::Unavailable;
};

enum class Overlay { None, Guide, Profile };

constexpr int kConfirmNone = 0;
constexpr int kConfirmQuit = 1;
constexpr int kConfirmSignOut = 2;

namespace update_dialog {
constexpr int kNone = 0;
constexpr int kChecking = 1;
constexpr int kUpToDate = 2;
constexpr int kAvailable = 3;
constexpr int kNetworkError = 4;
constexpr int kServerError = 5;
constexpr int kBrowserError = 6;

// Shared dialog button policy used by screen drawing, app focus handling and diagnostics.
bool two_buttons(int kind);
// English source string for the primary button (pass through xs::i18n::tr).
const char *primary_action_label(int kind, bool supports_store_update = false);
}  // namespace update_dialog

namespace guide_tab {
constexpr int kPrimary = 0;       // Home (shell Guide) or Session (in-stream Guide)
constexpr int kAchievements = 1;
constexpr int kFriends = 2;
constexpr int kCount = 3;
}  // namespace guide_tab

struct SocialListView {
    std::vector<AchievementSummary> achievements;
    std::vector<FriendPresence> friends;
    bool achievements_loading = false;
    bool achievements_loaded = false;
    bool achievements_unavailable = false;
    bool friends_loading = false;
    bool friends_loaded = false;
    bool friends_unavailable = false;
    int scroll = 0;
    bool tab_bar_focused = false;
};

namespace shell_focus {
constexpr int kGuide = 0;
constexpr int kHome = 1;
constexpr int kLibrary = 2;
constexpr int kSearch = 3;
constexpr int kConsoles = 4;
constexpr int kControllers = 5;
constexpr int kProfile = 6;
constexpr int kCount = 7;
}  // namespace shell_focus

namespace guide_focus {
constexpr int kProfile = 0;
constexpr int kLastPlayed = 1;
constexpr int kHome = 2;
constexpr int kLibrary = 3;
constexpr int kConsoles = 4;
constexpr int kRecent = 5;
constexpr int kSearch = 6;
constexpr int kControllers = 7;
constexpr int kSettings = 8;
constexpr int kSignOut = 9;
constexpr int kQuit = 10;
constexpr int kCount = 11;
}  // namespace guide_focus

namespace profile_focus {
constexpr int kConsoles = 0;
constexpr int kControllers = 1;
constexpr int kSettings = 2;
constexpr int kSearch = 3;
constexpr int kSignOut = 4;
constexpr int kCount = 5;
}  // namespace profile_focus

// Global shell state: header/profile, Guide/Profile overlays and modal confirmations.
struct Shell {
    std::string gamertag, display_name, real_name;
    SDL_Texture *avatar = nullptr;
    bool header_focused = false;
    int header_cursor = shell_focus::kHome;
    bool pad_present = false;
    std::string pad_name;
    bool hint_pad = false;
    bool suppress_hints = false;
    bool session_active = false;
    Overlay overlay = Overlay::None;
    int overlay_focus = guide_focus::kHome;
    int guide_tab = guide_tab::kPrimary;
    SocialListView social;
    TitleTile last_played;
    bool has_last_played = false;
    int cloud_count = 0;
    int console_count = 0;
    int confirm = kConfirmNone;
    bool confirm_session = false;
    int dialog_focus = 1;  // 0 = confirm action, 1 = cancel
};

struct Home {
    std::vector<TitleTile> titles;       // "Jump back in" (recent titles first)
    std::vector<ConsoleTile> consoles;   // lower row: "Your consoles"
    std::vector<TitleTile> featured;     // lower row fallback when no consoles
    int focus = 1;                       // -2 header, -4 lower row, >=1 jump title (1-based)
    int saved_jump_focus = 1;
    int lower_focus = 0;                 // console or featured index
    SDL_Texture *prev_hero_art = nullptr;  // borrowed previous hero texture during crossfade
    float hero_blend = 1.0f;               // 0..1 crossfade progress from prev_hero_art -> current
    int64_t now_epoch = 0;
};
void home(ui::Ui &ui, const Home &h, const Shell &sh, bool pip = false,
          ui::MotionState *motion = nullptr, double t = 0.0);

constexpr int kLibraryFocusFilters = -3;
constexpr int kLibraryFocusSearch = -4;

struct LibraryState {
    std::vector<TitleTile> titles;  // cloud titles matching current query and filter facets
    CatalogFilterMask filters = catalog_filter::kAll;
    int facet_counts[6] = {0, 0, 0, 0, 0, 0};  // clamp 0..5: UI chip order
    int filter_cursor = 0;                     // focused chip when focus == kLibraryFocusFilters
    std::string query;                         // retained across Library exit/re-entry
    bool search_mode = false;                  // dedicated Xbox Search layout (/en-us/search)
    bool keyboard_open = false;                // inline keyboard panel over the grid
    int key_focus = 0;                         // flattened keyboard key index while open
    int focus = 1;                             // -4 search, -3 filters, >=1 card (1-based)
    int saved_focus = 1;
    int scroll_row = 0;                        // first visible grid row
    int64_t now_epoch = 0;
};
void library(ui::Ui &ui, const LibraryState &l, const Shell &sh, bool pip = false,
             ui::MotionState *motion = nullptr, double t = 0.0);

struct ConsolesState {
    std::vector<ConsoleTile> consoles;
    int focus = 0;       // -2 header, >=0 console index
    int saved_focus = 0;
};
void consoles(ui::Ui &ui, const ConsolesState &c, const Shell &sh, bool pip = false,
              ui::MotionState *motion = nullptr, double t = 0.0);

// Settings categories: 0 Audio & video, 1 Streaming, 2 Input, 3 Account.
enum SettingGroup : int { kGroupAudioVideo = 0, kGroupStreaming = 1, kGroupInput = 2, kGroupAccount = 3 };

struct SettingRow {
    std::string label, value, help;
    bool action = false;  // OK triggers the action instead of cycling Left/Right
    ui::Icon icon = ui::Icon::Settings;
    int group = kGroupAudioVideo;
    int value_index = -1;  // >=0 renders a slider for continuous ranges
    int value_count = 0;
    bool toggle = false;   // boolean On/Off switch; other rows keep slider/choice rendering
};

struct SettingsState {
    int focus = 0;           // global row index
    int category = kGroupAudioVideo;
    bool category_focus = false;
    int confirm_action = 0;  // 0 none, 1 sign out, 2 restore defaults
    int dialog_focus = 1;
    bool pip = false;
    bool hint_pad = false;
    int update_dialog = update_dialog::kNone;  // status dialog over the Settings window
    int update_dialog_focus = 0;               // 0 primary, 1 secondary
    std::string update_latest_version;
    std::string update_dialog_url;
    bool supports_store_update = false;
    int toast_height = 0;  // stacked toast height reserved above the footer hints
};

const char *setting_group_label(int group);
void settings(ui::Ui &ui, const std::vector<SettingRow> &rows, const SettingsState &v,
              const Home *backdrop = nullptr, const Shell *backdrop_shell = nullptr, double t = 0.0,
              ui::MotionState *motion = nullptr);

// Shared floating toast overlay drawn after normal screens and PiP. Entries are newest-last;
// at most two are stacked, wrapping text instead of truncating, with no hit targets or focus.
int toast_overlay_height(ui::Ui &ui, const std::vector<std::string> &messages, bool pip = false);
void toast_overlay(ui::Ui &ui, const std::vector<std::string> &messages, bool pip = false);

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
    bool pad_playstation = false;
    std::string pad_name;
    std::string last_button;
    double last_button_age_s = 999.0;
    bool hint_pad = false;
    bool confirm_unpair = false;
    int confirm_focus = 1;            // 0 = Unpair, 1 = Cancel
    std::string confirm_name;
};
void pairing(ui::Ui &ui, const PairState &s, bool pip = false);

// Keyboard rows: QWERTYUIOP / ASDFGHJKL / ZXCVBNM + DEL / SPACE + CLEAR + SEARCH.
std::vector<std::vector<std::string>> keyboard_rows();

void idle_warning(ui::Ui &ui, int seconds);
// Non-destructive mid-stream overlay shown when a connected controller drops out.
void controller_disconnected_overlay(ui::Ui &ui, bool hint_pad = false);
// Pre-flight modal shown before launch when no physical controller is connected.
void controller_preflight_modal(ui::Ui &ui, int focus, bool hint_pad = false);
// confirm_dialog: 0 = none, 1 = end session, 2 = quit app, 3 = restart Xbox (Remote Play only).
void stream_menu(ui::Ui &ui, int focus, bool hud_on, bool logs_on, bool local_coop_on,
                 bool local_coop_pending, const std::string &title = "", bool cloud = true,
                 int confirm_dialog = 0, int confirm_focus = 1, int remaining_playtime_seconds = 0,
                 int active_tab = guide_tab::kPrimary, const SocialListView *social = nullptr,
                 const AchievementSummary *game_achievement = nullptr);
// Transparent on-stream log overlay (caller clears to transparent first).
void log_overlay(ui::Ui &ui, const std::vector<std::string> &lines);
void stream_hint(ui::Ui &ui, const std::string &text);
// Transparent overlay (caller clears to transparent first): performance statistics box.
void hud(ui::Ui &ui, const std::vector<std::string> &lines);

// Floating bottom-right video window while browsing with a live session (PiP).
struct PipRect {
    int x = 0, y = 0, w = 0, h = 0;
};
PipRect pip_rect(const ui::Ui &ui);
// Draws the floating PiP window at pip_rect(). `live` punches the transparent video hole; `paused` is
// the fallback card when the hardware plane cannot be resized.
void pip_overlay(ui::Ui &ui, const std::string &title, bool live, bool paused);

// Pointer hit target ids registered with Ui::hover() while screens draw.
namespace hit {
constexpr int kNone = 0;
constexpr int kTabBase = 100;             // semantic automation: 0 Home, 1 Consoles, 2 Settings
constexpr int kFilterBase = 110;          // + Library filter chip index 0..5
// Fixed control ids stay below kTitleBase. Title and console ranges are disjoint and sized so
// large catalogs/console lists cannot collide with each other or with modal/menu targets.
constexpr int kTitleBase = 10000;         // + absolute title index (Home/Library/search)
constexpr int kTitleCapacity = 10000;     // reserved title indices: 10000..19999
constexpr int kConsoleCardBase = 200000;  // + console/lower tile index
constexpr int kConsoleCardCapacity = 1024;
constexpr int kDialogConfirm = 150;
constexpr int kDialogCancel = 151;
constexpr int kSettingRowBase = 160;      // + global setting row index
constexpr int kPairRowBase = 200;         // + pairing row index
constexpr int kPairScan = 220;
constexpr int kKeyboardBase = 230;        // + flattened keyboard key index
constexpr int kStreamItemBase = 270;      // + stream menu item index
constexpr int kPip = 290;
constexpr int kSettingCategoryBase = 300; // + category index
constexpr int kSettingClose = 310;
constexpr int kHeaderGuide = 320;
constexpr int kHeaderHome = 321;
constexpr int kHeaderConsoles = 322;
constexpr int kHeaderLibrary = 323;
constexpr int kHeaderControllers = 324;
constexpr int kHeaderProfile = 325;
constexpr int kHeaderSearch = 326;
constexpr int kProfileRowBase = 330;      // + profile row (330..334)
constexpr int kGuideProfile = 340;
constexpr int kGuidePlay = 341;
constexpr int kGuideRowBase = 350;        // + Guide nav row (350..354)
constexpr int kGuideConsolesBottom = 360;
constexpr int kGuideControllers = 361;
constexpr int kGuideSettings = 362;
constexpr int kGuideClose = 363;
constexpr int kGuideSignOut = 364;
constexpr int kGuideQuit = 365;
constexpr int kGuideTabProfile = 366;
constexpr int kSearchField = 370;
constexpr int kSearchClear = 371;
// Overlay-only targets stay outside row, header and Guide ranges.
constexpr int kProfileDismiss = 380;      // full-screen outside-click close target
constexpr int kProfilePanel = 381;        // blank panel area: swallows clicks
constexpr int kProfileClose = 382;        // profile close pill
constexpr int kErrorOk = 390;             // error screen primary button
constexpr int kErrorAlt = 391;            // error screen secondary button
constexpr int kDetailPlay = 400;          // game detail Play button
constexpr int kDetailBack = 401;          // game detail Back button
constexpr int kPreflightConnect = 410;    // controller pre-flight Connect controller button
constexpr int kPreflightContinue = 411;   // controller pre-flight Continue anyway button
constexpr int kPreflightClose = 412;      // controller pre-flight top-right close button
constexpr int kStreamPadLostContinue = 420;  // mid-stream reconnect overlay Continue button
constexpr int kGuideTabBase = 430;           // + Home Guide tab (430..432)
constexpr int kStreamTabBase = 435;          // + In-Stream Guide tab (435..437)
constexpr int kConsolesRefresh = 440;        // Consoles empty onboarding / Connect a console card
constexpr int kHomeRecentlyPlayed = 441;     // Home 6th "Recently played" collage tile

static_assert(kProfileDismiss < kProfileRowBase ||
                  kProfileDismiss >= kProfileRowBase + profile_focus::kCount,
              "profile dismiss must not alias a profile row hit");
static_assert(kProfilePanel < kProfileRowBase ||
                  kProfilePanel >= kProfileRowBase + profile_focus::kCount,
              "profile panel must not alias a profile row hit");
static_assert(kProfileClose < kProfileRowBase ||
                  kProfileClose >= kProfileRowBase + profile_focus::kCount,
              "profile close must not alias a profile row hit");
static_assert(kProfileDismiss != kProfilePanel && kProfileDismiss != kProfileClose &&
                  kProfilePanel != kProfileClose,
              "profile overlay hit ids must be distinct");
static_assert(kDialogConfirm != kDialogCancel && kDialogConfirm != kSettingClose &&
                  kDialogCancel != kSettingClose && kSettingClose != kGuideClose &&
                  kGuideClose != kProfileDismiss && kGuideClose != kProfilePanel &&
                  kGuideClose != kProfileClose,
              "overlay dismiss/close hit ids must be unique");
static_assert(kTitleBase > kHomeRecentlyPlayed, "title hit range must stay above fixed controls");
static_assert(kConsoleCardBase >= kTitleBase + kTitleCapacity,
              "console hit range must not alias title hit range");
static_assert(kConsoleCardBase > kProfileClose, "console hit range must stay above fixed controls");
static_assert(kDialogConfirm < kTitleBase && kDialogCancel < kTitleBase,
              "dialog targets must stay outside the title/console ranges");
static_assert(kSettingClose >= kSettingRowBase + 32,
              "settings close must stay outside the dispatched setting row range");
static_assert(kHeaderSearch < kProfileRowBase, "header search must not alias profile rows");
static_assert(kGuideTabProfile < kSearchField, "guide utility/tab hits must not alias search field");
static_assert(kGuideClose < kGuideRowBase || kGuideClose >= kGuideRowBase + 5,
              "guide close must not alias a Guide row hit");
static_assert(kSettingClose < kSettingCategoryBase ||
                  kSettingClose >= kSettingCategoryBase + kSettingCategories,
              "settings close must not alias a category hit");
static_assert(kProfileDismiss > kSearchClear && kProfileClose < kTitleBase,
              "profile overlay ids must not alias earlier screen targets");
}  // namespace hit

struct BusyContext {
    SDL_Texture *hero_art = nullptr;   // borrowed hero/cover texture for dimmed OLED backdrop
    std::string display_name;          // game or console display name
    std::string queue_detail;          // optional queue ETA / wait detail line
    bool is_remote_play = false;       // Remote Play launch vs Cloud Gaming launch
    std::string console_type;          // console model type for the Remote Play silhouette
    float progress = -1.0f;            // determinate launch progress; < 0 derives from stage text
    int step_index = 0;                // 1-based launch stage
    int step_count = 0;                // total launch stages (5 cloud, 4 remote play)
    bool fluid = true;                 // smooth motion enabled; false renders static loading bar
    bool hint_pad = false;             // true when controller prompts (B) should be shown
};

void busy(ui::Ui &ui, const std::string &title, const std::string &detail, double t,
          const std::vector<std::string> &log_lines = {}, const BusyContext *ctx = nullptr);
void error(ui::Ui &ui, const std::string &title, const std::string &message,
           const std::vector<std::string> &log_lines = {}, const char *ok_label = "Try again",
           const char *alt_label = nullptr, int focus = 0);

}  // namespace xs::screens
