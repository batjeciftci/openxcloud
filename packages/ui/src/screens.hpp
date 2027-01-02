// Xbox-style TV screens (1920x1080 logical canvas) drawn with ui::Ui on top of tokens.hpp.
// Pure drawing plus pointer hit regions: all navigation state stays in the App.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "detail_layout.hpp"
#include "motion.hpp"
#include "tokens.hpp"
#include "ui.hpp"
#include "application/account_roster_policy.hpp"
#include "application/library_grid_layout.hpp"
#include "application/stream_hud.hpp"
#include "domain/catalog.hpp"
#include "domain/console.hpp"
#include "domain/game.hpp"
#include "domain/google_cast.hpp"
#include "domain/social.hpp"

namespace xs::screens {

struct SignIn {
    std::string uri;          // verification URI from Microsoft, e.g. https://www.microsoft.com/link
    std::string code;         // user code; empty while it is being requested
    double seconds_left = 0;  // until the code expires
    std::string error;        // shown instead of the waiting line, if set
    bool can_cancel = false;  // true when adding an account from an active signed-in session
    bool can_open_browser = false;      // true when platform can launch browser and code is ready
    bool portable_form_factor = false;  // true on Phone, Tablet or Desktop
    bool hint_pad = false;              // true when gamepad prompts should be shown
    bool browser_opened = false;        // true after the user launches sign-in in the browser
    bool code_copied = false;           // true when the sign-in code was copied to clipboard
    int focus = 0;                      // 0 = Open in browser, 1 = Back/Cancel, 2 = Diagnostics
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
    bool favorite = false;
};

struct GameDetailState {
    TitleTile tile;
    int focus = detail_focus::kPlay;  // 0 = Play, 1 = Favorite, 2 = Back, 3 = Cast
    bool pad_present = false;
    std::string pad_name;
    bool hint_pad = false;
    bool suppress_hints = false;
    bool supports_google_cast = false;
    int total_playtime_minutes = 0;
    int64_t now_epoch = 0;
    int scroll_px = 0;  // continuous vertical scroll offset on portable layouts (0 on TV)
    bool loading = false;
};
struct DetailScrollMetrics {
    bool scrollable = false;
    int content_top = 0;
    int view_bottom = 0;
    int viewport_h = 0;
    int content_h = 0;
    int max_scroll_px = 0;
    int buttons_top = 0;
    int buttons_h = 0;
};
DetailScrollMetrics detail_scroll_metrics(ui::Ui &ui, const GameDetailState &d);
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

struct SwitchableAccount {
    std::string id;
    std::string gamertag;
    std::string display_name;
};

// Global shell state: header/profile, Guide/Profile overlays and modal confirmations.
struct Shell {
    std::string gamertag, display_name, real_name;
    SDL_Texture *avatar = nullptr;
    OwnPresenceStatus own_presence = OwnPresenceStatus::Unknown;
    std::vector<SwitchableAccount> other_accounts;
    bool can_add_account = true;
    int profile_account_scroll = 0;
    bool header_focused = false;
    int header_cursor = shell_focus::kHome;
    bool pad_present = false;
    std::string pad_name;
    bool hint_pad = false;
    bool suppress_hints = false;
    bool session_active = false;
    bool portable_shell = false;
    bool show_back_button = false;
    Overlay overlay = Overlay::None;
    int overlay_focus = guide_focus::kHome;
    int guide_tab = guide_tab::kPrimary;
    SocialListView social;
    TitleTile last_played;
    bool has_last_played = false;
    int cloud_count = 0;
    int console_count = 0;
    int unread_notifications = 0;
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
    bool loading = false;
};
void home(ui::Ui &ui, const Home &h, const Shell &sh, bool pip = false,
          ui::MotionState *motion = nullptr, double t = 0.0);

constexpr int kLibraryFocusFilters = -3;
constexpr int kLibraryFocusSearch = -4;

struct LibraryState {
    std::vector<TitleTile> titles;  // cloud titles matching current query and filter facets
    CatalogFilterMask filters = catalog_filter::kAll;
    LibrarySort sort = LibrarySort::Default;
    int facet_counts[7] = {0, 0, 0, 0, 0, 0, 0};  // clamp 0..6: UI chip order (+ Favorites)
    int touch_count = 0;
    int mouse_keyboard_count = 0;
    std::string selected_genre;                   // empty = All genres
    std::vector<std::string> available_genres;    // sorted distinct non-empty Game::genre values
    int filter_cursor = 0;                        // focused chip when focus == kLibraryFocusFilters (0..10)
    std::string query;                         // retained across Library exit/re-entry
    bool search_mode = false;                  // dedicated Xbox Search layout (/en-us/search)
    bool keyboard_open = false;                // inline keyboard panel over the grid
    int key_focus = 0;                         // flattened keyboard key index while open
    int focus = 1;                             // -4 search, -3 filters, >=1 card (1-based)
    int saved_focus = 1;
    int scroll_row = 0;                        // first visible grid row
    int scroll_px = 0;                         // continuous pixel scroll offset (portable touch/wheel; 0 on TV)
    bool touch_scroll_active = false;          // true while portable touch/wheel owns scroll position
    int64_t now_epoch = 0;
    bool loading = false;
};
void library(ui::Ui &ui, const LibraryState &l, const Shell &sh, bool pip = false,
             ui::MotionState *motion = nullptr, double t = 0.0);
application::LibraryGridLayout library_grid_layout(const LibraryState &l, int screen_h,
                                                   int64_t now_epoch_override = -1,
                                                   int screen_w = 1920,
                                                   ui::SafeInsets safe = {},
                                                   ui::LayoutMode mode = ui::LayoutMode::Tv);

struct ConsolesState {
    std::vector<ConsoleTile> consoles;
    int focus = 0;       // -2 header, >=0 console index
    int saved_focus = 0;
    int scroll_row = 0;  // first visible row in responsive portrait/phone-landscape grid
    int scroll_px = 0;   // continuous pixel scroll offset on responsive portable layouts (0 on TV)
    bool touch_scroll_active = false;
    bool loading = false;
    bool supports_google_cast = false;
    bool cast_subfocus = false;  // when true on a focused console card, Confirm launches Cast picker
};
struct ConsolesScrollMetrics {
    bool responsive = false;
    int cols = 6;
    int top_y = 0;
    int bottom_lim = 0;
    int avail_h = 0;
    int card_h = 0;
    int pitch = 0;
    int content_h = 0;
    int max_scroll_px = 0;
};
int consoles_responsive_visible_rows(ui::Ui &ui);
ConsolesScrollMetrics consoles_scroll_metrics(ui::Ui &ui, int console_count);
void consoles(ui::Ui &ui, const ConsolesState &c, const Shell &sh, bool pip = false,
              ui::MotionState *motion = nullptr, double t = 0.0);

struct SettingsState {
    int focus = 0;           // global row index
    int category = kGroupAudioVideo;
    bool category_focus = false;
    bool editing = false;    // inline value edit mode on multi-value / slider rows
    int confirm_action = 0;  // 0 none, 1 sign out, 2 restore defaults
    int dialog_focus = 1;
    bool pip = false;
    bool hint_pad = false;
    int update_dialog = update_dialog::kNone;  // status dialog over the Settings window
    int update_dialog_focus = 0;               // 0 primary, 1 secondary
    std::string update_latest_version;
    std::string update_dialog_url;
    std::string update_release_notes;
    bool supports_store_update = false;
    bool supports_browser_open = false;
    bool rollback_dialog = false;
    int rollback_dialog_focus = 1;  // 0 Open Releases, 1 Close
    std::string rollback_version;
    std::string rollback_platform;
    bool rollback_browser_error = false;
    bool diagnostics_dialog = false;
    std::string diagnostics_text;
    int toast_height = 0;  // stacked toast height reserved above the footer hints
    int scroll_px = 0;     // continuous vertical scroll offset on portable layouts (0 on TV)
    bool touch_scroll_active = false;
};

struct SettingsScrollMetrics {
    int list_top = 0;
    int bottom_lim = 0;
    int avail_h = 0;
    int content_h = 0;
    int max_scroll_px = 0;
    int focus_row_y = 0;
    int focus_row_h = 0;
    int focus_centered_scroll_px = 0;
    bool has_focus_row = false;
};
SettingsScrollMetrics settings_scroll_metrics(ui::Ui &ui, const std::vector<SettingRow> &rows,
                                              int category, int focus);

// English source string for platform-specific rollback instructions (pass through xs::i18n::tr).
const char *rollback_instruction_key(std::string_view platform_id);
const char *setting_group_label(int group);
void settings(ui::Ui &ui, const std::vector<SettingRow> &rows, const SettingsState &v,
              const Home *backdrop = nullptr, const Shell *backdrop_shell = nullptr, double t = 0.0,
              ui::MotionState *motion = nullptr);
void diagnostics_modal(ui::Ui &ui, const std::string &diagnostics_text, double t = 0.0);
void quit_confirm_modal(ui::Ui &ui, int focus, bool active_session = false);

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
    int last_button_row = -1;         // index into connected, or -1
    bool hint_pad = false;
    bool show_back_button = false;
    bool supports_phone_controller = false;
    int phone_controller_paired_count = 0;
    bool external_modal = false;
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
// confirm_dialog: 0 = none, 1 = end session/disconnect, 2 = quit app, 3 = restart Xbox (Remote Play).
void stream_menu(ui::Ui &ui, int focus, bool local_coop_on,
                 bool local_coop_pending, const std::string &title = "", bool cloud = true,
                 int confirm_dialog = 0, int confirm_focus = 1, int remaining_playtime_seconds = 0,
                 int active_tab = guide_tab::kPrimary, const SocialListView *social = nullptr,
                 const AchievementSummary *game_achievement = nullptr, int hud_mode = 0);

// ---- Wireless Phone Controller Modals (TV Pairing/Approval & Portable Picker/PIN) -----------

struct TvCompanionPairState {
    bool open = false;
    bool receiver_active = false;
    bool locked_out = false;
    std::string tv_label;
    std::string host;
    uint16_t tcp_port = 0;
    std::string pin;
    std::string qr_uri;
    int expires_in_s = 0;
    int lockout_remaining_s = 0;
    int paired_count = 0;
    std::string status_error;
    int focus = 2;  // 0 = New PIN, 1 = Unpair all (when paired_count > 0), 2 = Close
    bool confirm_unpair_all = false;
    int confirm_focus = 1;  // 0 = Unpair, 1 = Cancel
};
void companion_tv_pair_modal(ui::Ui &ui, const TvCompanionPairState &s, double t = 0.0);

struct TvApprovalModalState {
    bool open = false;
    std::string request_id;
    std::string device_name;
    std::string match_code;  // 4 digits "0000"-"9999"
    int expires_in_s = 30;
    int focus = 0;           // 0 = Allow (initial focus), 1 = Decline
};
void companion_tv_approval_modal(ui::Ui &ui, const TvApprovalModalState &s, double t = 0.0);

enum class CastModalView : uint8_t {
    Picker = 0,
    PinEntry = 1,
    ManualIp = 2,
    WaitingApproval = 4,
};

struct CastPeerRow {
    std::string tv_id;
    std::string label;
    std::string host;
    uint16_t tcp_port = 47961;
    bool online = false;
    bool pairing_open = false;
    uint32_t caps = 0;
};

struct CastModalState {
    bool open = false;
    CastModalView view = CastModalView::Picker;
    bool scanning = false;
    bool busy = false;
    std::string busy_message;
    std::string error;
    std::vector<CastPeerRow> paired;
    std::vector<CastPeerRow> discovered;
    int focus = 0;
    int peer_subfocus = 0;  // 0 = Use as controller, 1 = Forget
    int scroll = 0;
    std::string target_tv_id;
    std::string target_label;
    std::string host_input;
    std::string pin_input;
    bool editing_host = false;
    int key_focus = 0;      // 0..15 keypad index
    std::string approval_code;
    int approval_expires_in_s = 0;
    int approval_focus = 0;  // 0 = Cancel / Back, 1 = Enter PIN instead
};
void companion_cast_modal(ui::Ui &ui, const CastModalState &s, double t = 0.0);

struct CompanionControllerView {
    std::string tv_label;
    bool confirm_open = false;
    int confirm_focus = 1;  // 0 = Disconnect, 1 = Keep playing
};
void companion_controller_surface(ui::Ui &ui, const CompanionControllerView &s);
void companion_controller_confirm_modal(ui::Ui &ui, const CompanionControllerView &s);

struct ExternalDisplayControllerView {
    std::string title;
};
void external_display_controller_surface(ui::Ui &ui, const ExternalDisplayControllerView &s);

// ---- Native Google Cast Picker Modal & Cast Controller Surface (Phone/Tablet + Host) ---------

struct GoogleCastModalState {
    bool open = false;
    bool scanning = false;
    bool connecting = false;
    bool app_id_configured = false;
    bool show_unconfigured_banner = false;
    bool supports_external_display_settings = false;
    std::string target_title;
    bool target_home_mode = false;
    std::string busy_message;
    std::string error;
    std::vector<cast::CastDevice> devices;
    int focus = 0;
};
void google_cast_picker_modal(ui::Ui &ui, const GoogleCastModalState &s, double t = 0.0);

struct GoogleCastControllerView {
    std::string device_name;
    std::string title;
    cast::CastInputRoute input_route = cast::CastInputRoute::LocalUdp;
    int idle_warning_seconds = 0;
    bool confirm_open = false;
    int confirm_focus = 1;  // 0 = Stop, 1 = Keep playing (safe default)
};
void google_cast_controller_surface(ui::Ui &ui, const GoogleCastControllerView &s);
void google_cast_controller_confirm_modal(ui::Ui &ui, const GoogleCastControllerView &s);
void stream_hint(ui::Ui &ui, const std::string &text);
void stream_hud(ui::Ui &ui, const application::StreamHudView &hud,
                const application::StreamHudHistory *history = nullptr);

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
constexpr int kFilterBase = 110;          // + Library filter/sort chip index 0..10
constexpr int kLibrarySort = kFilterBase + 7;
constexpr int kLibraryTouch = kFilterBase + 8;
constexpr int kLibraryMouseKeyboard = kFilterBase + 9;
constexpr int kLibraryGenre = kFilterBase + 10;
// Fixed control ids stay below kTitleBase. Title and console ranges are disjoint and sized so
// large catalogs/console lists cannot collide with each other or with modal/menu targets.
constexpr int kTitleBase = 10000;         // + absolute title index (Home/Library/search)
constexpr int kTitleCapacity = 10000;     // reserved title indices: 10000..19999
constexpr int kConsoleCardBase = 200000;  // + console/lower tile index
constexpr int kConsoleCardCapacity = 1024;
constexpr int kConsoleCastBase = 202000;  // + console index Cast pill button (Phone/Tablet only)
constexpr int kConsoleCastCapacity = 1024;
constexpr int kDialogConfirm = 150;
constexpr int kDialogCancel = 151;
constexpr int kSettingRowBase = 160;      // + global setting row index
constexpr int kPairRowBase = 200;         // + pairing row index
constexpr int kPairScan = 220;
constexpr int kPairPhoneController = 221; // portable Controllers screen "Use as TV controller" card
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
constexpr int kHeaderBack = 327;
constexpr int kProfileRowBase = 330;      // + fixed profile row (330..334)
constexpr int kProfileAddAccount = 335;   // Profile overlay "Add account" row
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
constexpr int kErrorDiagnostics = 392;    // error screen Diagnostics button
constexpr int kDetailPlay = 400;          // game detail Play button
constexpr int kDetailBack = 401;          // game detail Back button
constexpr int kDetailFavorite = 402;      // game detail Favorite toggle button
constexpr int kDetailCast = 403;          // game detail Google Cast button (Phone/Tablet only)
constexpr int kPreflightConnect = 410;    // controller pre-flight Connect controller button
constexpr int kPreflightContinue = 411;   // controller pre-flight Continue anyway button
constexpr int kPreflightClose = 412;      // controller pre-flight top-right close button
constexpr int kStreamPadLostContinue = 420;  // mid-stream reconnect overlay Continue button
constexpr int kGuideTabBase = 430;           // + Home Guide tab (430..432)
constexpr int kStreamTabBase = 435;          // + In-Stream Guide tab (435..437)
constexpr int kConsolesRefresh = 440;        // Consoles empty onboarding / Connect a console card
constexpr int kHomeRecentlyPlayed = 441;     // Home 6th "Recently played" collage tile
constexpr int kBusyGuide = 442;              // Provisioning top-left frosted Guide button
constexpr int kStreamDockBase = 444;         // + In-Stream Guide bottom quick-action dock (444..447)
constexpr int kProfileSwitchAccountBase = 460;  // + other saved household account index (460..467)
constexpr int kSignInCancel = 470;              // Sign-In screen Back/Cancel pill during Add account
constexpr int kSignInOpenBrowser = 471;         // Sign-In screen one-tap browser button
constexpr int kStreamMenuDismiss = 472;         // full-screen outside-click close target for stream menu
constexpr int kStreamMenuPanel = 473;           // blank stream menu panel area: swallows clicks
constexpr int kSignInDiagnostics = 474;         // Sign-In screen Diagnostics pill
// Companion Phone Controller modal targets (TV Pairing/Approval & Phone Picker/keypad).
constexpr int kCastModalDismiss = 480;
constexpr int kCastModalPanel = 481;
constexpr int kCastModalClose = 482;
constexpr int kCastModalScan = 483;
constexpr int kCastModalManual = 484;
constexpr int kCastModalUnpairAll = 485;
constexpr int kCastModalNewPin = 486;
constexpr int kCastModalFieldHost = 487;
constexpr int kCastModalFieldPin = 488;
constexpr int kCastModalKeyBase = 500;          // + keypad index (500..515)
constexpr int kCastModalPeerForgetBase = 530;   // + paired TV index (530..537): Forget TV
constexpr int kCastModalDiscoveredBase = 540;   // + discovered TV index (540..547): Connect
constexpr int kCastApprovalAllow = 550;         // TV 1-click approval Allow button
constexpr int kCastApprovalDecline = 551;       // TV 1-click approval Decline button
constexpr int kCastWaitingCancel = 552;         // Phone waiting view Cancel / Back button
constexpr int kCastWaitingPinFallback = 553;    // Phone waiting view Enter PIN instead button
constexpr int kCastModalPeerControllerBase = 554;  // + paired TV index (554..561): Use as controller
constexpr int kCompanionControllerDisconnect = 564;  // Top-center [Disconnect] pill on Controller surface
constexpr int kExternalDisplayMenu = 565;            // Top-center [Menu] pill during external display stream
constexpr int kExternalDisplayEnd = 566;             // Top-center [End] pill during external display stream
// Native Google Cast Picker & Controller hit targets (strictly disjoint from Companion & titles).
constexpr int kGoogleCastModalDismiss = 570;
constexpr int kGoogleCastModalPanel = 571;
constexpr int kGoogleCastModalClose = 572;
constexpr int kGoogleCastModalScan = 573;
constexpr int kGoogleCastModalExternalDisplay = 574;
constexpr int kGoogleCastModalDeviceBase = 580;      // + discovered Cast device index (580..595)
constexpr int kGoogleCastControllerStop = 600;       // Top-center [Stop] pill on Cast Controller surface

static_assert(kGoogleCastModalDismiss > kExternalDisplayEnd &&
                  kGoogleCastModalExternalDisplay < kGoogleCastModalDeviceBase &&
                  kGoogleCastModalDeviceBase + 16 <= kGoogleCastControllerStop &&
                  kGoogleCastControllerStop < kTitleBase,
              "Google Cast hit subranges must stay strictly disjoint and below title range");
static_assert(kConsoleCastBase >= kConsoleCardBase + kConsoleCardCapacity,
              "console cast hit range must not alias console card hit range");

static_assert(kPairPhoneController > kPairScan && kPairPhoneController < kKeyboardBase,
              "pair phone controller hit must stay between kPairScan and kKeyboardBase");
static_assert(kErrorDiagnostics > kErrorAlt && kErrorDiagnostics < kDetailPlay,
              "error diagnostics hit id must stay between kErrorAlt and kDetailPlay");
static_assert(kSignInDiagnostics > kStreamMenuPanel && kSignInDiagnostics < kCastModalDismiss,
              "sign-in diagnostics hit id must stay between kStreamMenuPanel and kCastModalDismiss");
static_assert(kCastModalDismiss > kStreamMenuPanel,
              "companion modal hit range must stay above stream menu targets");
static_assert(kCastModalFieldPin < kCastModalKeyBase &&
                  kCastModalKeyBase + 16 <= kCastModalPeerForgetBase &&
                  kCastModalPeerForgetBase + 8 <= kCastModalDiscoveredBase &&
                  kCastModalDiscoveredBase + 8 <= kCastApprovalAllow &&
                  kCastApprovalAllow < kCastApprovalDecline &&
                  kCastApprovalDecline < kCastWaitingCancel &&
                  kCastWaitingCancel < kCastWaitingPinFallback &&
                  kCastWaitingPinFallback < kCastModalPeerControllerBase &&
                  kCastModalPeerControllerBase + 8 <= kCompanionControllerDisconnect &&
                  kCompanionControllerDisconnect < kExternalDisplayMenu &&
                  kExternalDisplayMenu < kExternalDisplayEnd &&
                  kExternalDisplayEnd < kTitleBase,
              "companion modal hit subranges must stay strictly disjoint and below title range");

static_assert(kProfileAddAccount < kGuideProfile,
              "profile add account hit must not alias guide profile");
static_assert(kProfileSwitchAccountBase > kStreamDockBase + 4,
              "profile switch account range must stay above stream dock");
static_assert(kProfileSwitchAccountBase + static_cast<int>(kMaxSavedAccounts) <= kSignInCancel,
              "profile switch account range must not alias sign-in cancel");
static_assert(kStreamMenuDismiss > kSignInOpenBrowser && kStreamMenuPanel > kStreamMenuDismiss,
              "stream menu scrim/panel hit ids must be distinct and ordered above sign-in targets");
static_assert(kStreamMenuDismiss != kGuideClose && kStreamMenuPanel != kGuideClose,
              "stream menu scrim/panel hit ids must not alias guide close");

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
static_assert(kTitleBase > kStreamMenuPanel, "title hit range must stay above fixed controls");
static_assert(kConsoleCardBase >= kTitleBase + kTitleCapacity,
              "console hit range must not alias title hit range");
static_assert(kConsoleCardBase > kProfileClose, "console hit range must stay above fixed controls");
static_assert(kDialogConfirm < kTitleBase && kDialogCancel < kTitleBase,
              "dialog targets must stay outside the title/console ranges");
static_assert(kSettingClose >= kSettingRowBase + 32,
              "settings close must stay outside the dispatched setting row range");
static_assert(kHeaderSearch < kProfileRowBase, "header search must not alias profile rows");
static_assert(kHeaderBack < kProfileRowBase, "header back must not alias profile rows");
static_assert(kGuideTabProfile < kSearchField, "guide utility/tab hits must not alias search field");
static_assert(kGuideClose < kGuideRowBase || kGuideClose >= kGuideRowBase + 5,
              "guide close must not alias a Guide row hit");
static_assert(kSettingClose < kSettingCategoryBase ||
                  kSettingClose >= kSettingCategoryBase + kSettingCategories,
              "settings close must not alias a category hit");
static_assert(kProfileDismiss > kSearchClear && kProfileClose < kTitleBase,
              "profile overlay ids must not alias earlier screen targets");
static_assert(kLibraryGenre < kDialogConfirm,
              "library filter/sort/genre hit range must stay below dialog targets");
static_assert(kDetailCast < kPreflightConnect,
              "game detail hit range must stay below preflight targets");
}  // namespace hit

// Single-source mapping between Profile overlay rows and pointer hit IDs.
inline int profile_hit_for_item(const application::ProfileRowItem &item) {
    switch (item.kind) {
        case application::ProfileRowKind::SwitchAccount:
            return item.account_index >= 0 &&
                           item.account_index < static_cast<int>(kMaxSavedAccounts)
                       ? hit::kProfileSwitchAccountBase + item.account_index
                       : hit::kNone;
        case application::ProfileRowKind::AddAccount: return hit::kProfileAddAccount;
        case application::ProfileRowKind::Consoles: return hit::kProfileRowBase + profile_focus::kConsoles;
        case application::ProfileRowKind::Controllers: return hit::kProfileRowBase + profile_focus::kControllers;
        case application::ProfileRowKind::Settings: return hit::kProfileRowBase + profile_focus::kSettings;
        case application::ProfileRowKind::Search: return hit::kProfileRowBase + profile_focus::kSearch;
        case application::ProfileRowKind::SignOut: return hit::kProfileRowBase + profile_focus::kSignOut;
    }
    return hit::kNone;
}

inline std::optional<application::ProfileRowItem> profile_item_for_hit(int hit_id, size_t other_count,
                                                                       bool can_add_account) {
    if (hit_id >= hit::kProfileSwitchAccountBase &&
        hit_id < hit::kProfileSwitchAccountBase + static_cast<int>(other_count)) {
        return application::ProfileRowItem{application::ProfileRowKind::SwitchAccount,
                                           hit_id - hit::kProfileSwitchAccountBase};
    }
    if (hit_id == hit::kProfileAddAccount && can_add_account) {
        return application::ProfileRowItem{application::ProfileRowKind::AddAccount, -1};
    }
    if (hit_id == hit::kProfileRowBase + profile_focus::kConsoles)
        return application::ProfileRowItem{application::ProfileRowKind::Consoles, -1};
    if (hit_id == hit::kProfileRowBase + profile_focus::kControllers)
        return application::ProfileRowItem{application::ProfileRowKind::Controllers, -1};
    if (hit_id == hit::kProfileRowBase + profile_focus::kSettings)
        return application::ProfileRowItem{application::ProfileRowKind::Settings, -1};
    if (hit_id == hit::kProfileRowBase + profile_focus::kSearch)
        return application::ProfileRowItem{application::ProfileRowKind::Search, -1};
    if (hit_id == hit::kProfileRowBase + profile_focus::kSignOut)
        return application::ProfileRowItem{application::ProfileRowKind::SignOut, -1};
    return std::nullopt;
}

struct BusyContext {
    SDL_Texture *hero_art = nullptr;   // borrowed hero/cover texture for dimmed OLED backdrop
    std::string display_name;          // game or console display name
    std::string queue_detail;          // optional queue ETA / wait detail line
    bool is_remote_play = false;       // Remote Play launch vs Cloud Gaming launch
    std::string console_type;          // console model type for the Remote Play silhouette
    float progress = -1.0f;            // determinate launch progress; < 0 derives from stage text
    int step_index = 0;                // 1-based launch stage
    int step_count = 0;                // total launch stages (5 cloud, 4 remote play)
    int remaining_playtime_seconds = 0;  // optional right-aligned remaining playtime (0 = hidden)
    bool guide_focused = false;        // top-left frosted Guide button focus state
    bool fluid = true;                 // smooth motion enabled; false renders static loading bar
    ui::MotionTier motion_tier = ui::MotionTier::Fluid;  // active motion tier (Minimal stays static)
    bool hint_pad = false;             // true when controller prompts (B) should be shown
};

void busy(ui::Ui &ui, const std::string &title, const std::string &detail, double t,
          const std::vector<std::string> &log_lines = {}, const BusyContext *ctx = nullptr);
void error(ui::Ui &ui, const std::string &title, const std::string &message,
           const std::vector<std::string> &log_lines = {}, const char *ok_label = "Try again",
           const char *alt_label = nullptr, int focus = 0);

}  // namespace xs::screens
