// Desktop preview tool: renders every screen/state with SDL's software renderer and saves 32-bit
// BMPs (alpha preserved) so layout and PiP transparency can be verified without a TV.
// Usage: ui_preview <font dir> <output dir> [avatar] [logo] [art dir]
#include <SDL2/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "adapters/ui/sdl/i18n.hpp"
#include "adapters/ui/sdl/screens.hpp"
#include "core/application/hud_format.hpp"
#include "core/application/preview_identity.hpp"
#include "core/application/shell_focus.hpp"

using namespace xs;

namespace {
std::string read_file(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void clear_transparent(ui::Ui &ui) { ui.clear({0, 0, 0, 0}); }
}  // namespace

int main(int argc, char *argv[]) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <font dir> <output dir> [avatar] [logo] [art dir]\n", argv[0]);
        return 2;
    }
    const bool small = getenv("XS_PREVIEW_720") != nullptr;
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, small ? 1280 : 1920, small ? 720 : 1080, 32,
                                                       SDL_PIXELFORMAT_ARGB8888);
    if (!surf) return 1;
    SDL_Renderer *ren = SDL_CreateSoftwareRenderer(surf);
    if (!ren) {
        SDL_FreeSurface(surf);
        return 1;
    }
    SDL_RenderSetLogicalSize(ren, 1920, 1080);

    int ret = 0;
    {
        ui::Ui ui(ren, {argv[1], "/usr/share/fonts/truetype/dejavu"});

        SDL_Texture *avatar = nullptr;
        SDL_Texture *logo = nullptr;
        SDL_Texture *logo_mask = nullptr;
        if (argc > 3 && argv[3][0]) {
            std::string bytes = read_file(argv[3]);
            if (!bytes.empty()) avatar = ui.load_image(bytes, true);
        }
        if (argc > 4 && argv[4][0]) {
            std::string bytes = read_file(argv[4]);
            if (!bytes.empty()) {
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
                logo = ui.load_image(bytes, false);
#else
                logo = ui.load_image_white(bytes, false);
#endif
            }
        }
        if (argc > 6 && argv[6][0]) {
            std::string bytes = read_file(argv[6]);
            if (!bytes.empty()) logo_mask = ui.load_image_white(bytes, false);
        }
        screens::set_logo(logo);
        screens::set_logo_mask(logo_mask ? logo_mask : logo);

        std::vector<SDL_Texture *> art;
        std::vector<SDL_Texture *> hero;
        std::vector<SDL_Texture *> owned;
        if (argc > 5 && argv[5][0]) {
            for (int i = 0; i < 28; i++) {
                std::string bytes = read_file(std::string(argv[5]) + "/art" + std::to_string(i) + ".png");
                if (bytes.empty()) continue;
                SDL_Texture *t = ui.load_image(bytes, false);
                if (t) owned.push_back(t);
                art.push_back(t);
            }
            for (int i = 0; i < static_cast<int>(art.size()); i++) {
                std::string bytes = read_file(std::string(argv[5]) + "/hero" + std::to_string(i) + ".png");
                if (bytes.empty()) {
                    hero.push_back(nullptr);
                    continue;
                }
                SDL_Texture *t = ui.load_image(bytes, false);
                if (t) owned.push_back(t);
                hero.push_back(t);
            }
        }

        const char *names[] = {
            "Sea of Thieves", "Forza Horizon 5", "Halo Infinite", "The Outer Worlds 2", "Avowed",
            "Ninja Gaiden 4", "Microsoft Flight Simulator", "Starfield", "DOOM Eternal", "Grounded",
            "Indiana Jones", "Stardew Valley", "Minecraft Dungeons II", "NBA 2K27", "007 First Light",
            "State of Decay 3", "Clockwork Revolution", "Fable", "South of Midnight", "Perfect Dark",
            "Gears of War: E-Day", "Towerborne", "Sniper Elite: Resistance", "Atomfall",
        };
        auto make_tile = [&](int i, bool game_pass = true) {
            screens::TitleTile t;
            t.game_id = "TITLE" + std::to_string(i);
            t.product_id = "PRODUCT" + std::to_string(i);
            t.name = names[i % static_cast<int>(sizeof(names) / sizeof(names[0]))];
            t.meta_loaded = true;
            t.art = art.empty() ? nullptr : art[static_cast<size_t>(i) % art.size()];
            t.hero_art = hero.empty() ? nullptr : hero[static_cast<size_t>(i) % hero.size()];
            t.badges.game_pass = game_pass || (i % 2) == 0;
            t.badges.owned = (i % 4) == 1;
            t.badges.free_to_play = (i % 5) == 3;
            t.badges.early_access = (i == 6);
            t.badges.cloud_playable = true;
            return t;
        };

        std::vector<screens::TitleTile> all_tiles;
        for (int i = 0; i < 24; i++) all_tiles.push_back(make_tile(i, i < 12));
        auto refresh_facet_counts = [](screens::LibraryState &l) {
            int recent = 0, game_pass = 0, cloud = 0, free_to_play = 0, owned = 0;
            for (size_t i = 0; i < l.titles.size(); i++) {
                if (i < static_cast<size_t>(12)) recent++;
                const auto &b = l.titles[i].badges;
                if (b.game_pass) game_pass++;
                if (b.cloud_playable) cloud++;
                if (b.free_to_play) free_to_play++;
                if (b.owned) owned++;
            }
            l.facet_counts[0] = recent;
            l.facet_counts[1] = static_cast<int>(l.titles.size());
            l.facet_counts[2] = game_pass;
            l.facet_counts[3] = cloud;
            l.facet_counts[4] = free_to_play;
            l.facet_counts[5] = owned;
        };

        const PlayerProfile preview_profile = application::preview_identity_profile();
        screens::Shell base_shell;
        base_shell.gamertag = preview_profile.gamertag;
        base_shell.display_name = preview_profile.display_name;
        base_shell.real_name = preview_profile.real_name;
        base_shell.avatar = avatar;
        base_shell.pad_present = true;
        base_shell.pad_name = "Xbox Wireless Controller";
        base_shell.last_played = all_tiles[0];
        base_shell.has_last_played = true;
        base_shell.cloud_count = 120;
        base_shell.console_count = 3;

        screens::Home base_home;
        base_home.titles.assign(all_tiles.begin(), all_tiles.begin() + 12);
        base_home.consoles = {
            {application::preview_identity_console_name(0), "XboxSeriesX", ConsoleStatus::Online},
            {application::preview_identity_console_name(1), "XboxSeriesS", ConsoleStatus::Standby},
            {application::preview_identity_console_name(2), "XboxOneX", ConsoleStatus::Offline}};
        base_home.featured.assign(all_tiles.begin() + 12, all_tiles.begin() + 17);
        base_home.focus = 1;
        base_home.saved_jump_focus = 1;

        screens::LibraryState base_library;
        base_library.titles.assign(all_tiles.begin(), all_tiles.end());
        base_library.filters = catalog_filter::kAll;
        refresh_facet_counts(base_library);
        base_library.filter_cursor = 1;
        base_library.focus = 1;
        base_library.saved_focus = 1;
        base_library.scroll_row = 0;

        screens::ConsolesState base_consoles;
        base_consoles.consoles = base_home.consoles;
        base_consoles.focus = 1;

        std::vector<screens::SettingRow> settings_rows = {
            {"Video quality", "Auto (1080p)",
             "Auto picks 1080p on modern TVs and 720p on legacy TVs. 1080p HQ requests the high-quality 1080p profile; 1440p uses the modern web profile on modern TVs. Some titles may deliver lower.",
             false, ui::Icon::Display, screens::kGroupAudioVideo, 0, 5},
            {"Frame rate", "Auto (60 fps)",
             "Auto uses this TV's maximum decoder rate: 60 fps on modern TVs, 30 fps on legacy TVs.", false,
             ui::Icon::Gauge, screens::kGroupAudioVideo, 0, 3},
            {"Maximum bitrate", "Auto",
             "Auto uses the Xbox profile ceilings: up to 21 Mbit/s for 1080p60 (Wi-Fi starts at 12), 30 Mbit/s for 1440p (Wi-Fi starts at 15), and 15 Mbit/s Ethernet / 12 Mbit/s Wi-Fi on legacy 720p30. It gently lowers on sustained loss or delivery gaps and slowly recovers after three clean windows. Manual caps are a hard maximum: feedback may lower below them but never above, and low manual caps are never raised by the floor. Ethernet is recommended if Wi-Fi stutters.",
             false, ui::Icon::Signal, screens::kGroupAudioVideo, 0, 9},
            {"Video codec", "Compatibility",
             "Auto offers H.264 Main for 60 fps with Baseline fallback. Compatibility forces Baseline.", false,
             ui::Icon::Display, screens::kGroupAudioVideo, 0, 3},
            {"Audio buffer", "100 ms", "Raise it if you hear crackles; lower means less audio delay.", false,
             ui::Icon::Audio, screens::kGroupAudioVideo, 1, 5},
            {"Stream language", "System", "Language hint sent to the game stream.", false, ui::Icon::Globe,
             screens::kGroupStreaming, 0, 11},
            {"Cloud region", "Auto (weu)",
             "Choose a cloud server region; Auto uses the closest region. Applies after refresh or next launch.",
             false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0},
            {"Prefer IPv6", "Off", "Try IPv6 server candidates first; IPv4 candidates stay available as fallback.",
             false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0, true},
            {"Performance HUD", "On",
             "Shows live fps, bitrate, cap, ping, codec, backend, region, delivery gap, jitter and loss while streaming.",
             false, ui::Icon::PictureInPicture, screens::kGroupStreaming, -1, 0, true},
            {"UI animations", "Auto (Smooth)",
             "Auto uses smooth transitions on modern TVs and reduced motion on legacy TVs.", false,
             ui::Icon::Display, screens::kGroupStreaming, 0, 3},
            {"Startup sound", "On",
             "Plays a short startup sound during the opening animation.", false,
             ui::Icon::Audio, screens::kGroupStreaming, -1, 0, true},
            {"Controllers", "Manage",
             "View connected controllers; pair new ones in the TV's Bluetooth settings.", true,
             ui::Icon::Controller, screens::kGroupInput, -1, 0},
            {"Controller rumble", "On",
             "Enable haptic vibration feedback on supported controllers while streaming.",
             false, ui::Icon::Controller, screens::kGroupInput, -1, 0, true},
            {"Local co-op", "Off",
             "Off shares Player 1 across controllers over low-latency V2 input. On gives each controller its own slot on ordered legacy input. Applies on the next session.",
             false, ui::Icon::Controller, screens::kGroupInput, -1, 0, true},
            {"Controller layout", "Swap A/B + X/Y",
             "Remap A/B or X/Y for streaming; PS4/PS5 controllers show PlayStation prompts automatically.", false,
             ui::Icon::Layout, screens::kGroupInput, 0, 4},
            {"Controller deadzone", "Off", "Off sends the official client's raw axes; higher values ignore small stick movement near the center.", false, ui::Icon::Target,
             screens::kGroupInput, 0, 4},
            {"Check for updates", screens::app_version(),
             "Checks the latest Homebrew release. OpenXCloud only notifies you and never downloads or installs updates.",
             true, ui::Icon::Info, screens::kGroupAccount, -1, 0},
            {"High contrast", "Off",
             "Increases border, muted text and focus ring contrast.",
             false, ui::Icon::Display, screens::kGroupAccount, -1, 0, true},
            {"Text size", "Normal",
             "Increases UI text size for easier reading from the couch.",
             false, ui::Icon::Display, screens::kGroupAccount, 0, 2},
            {"Restore defaults", "Reset", "Reset all settings to their recommended values.", true, ui::Icon::Reset,
             screens::kGroupAccount, -1, 0},
            {"Sign out", "Sign out", "Remove your Microsoft account from this TV.", true, ui::Icon::SignOut,
             screens::kGroupAccount, -1, 0}};

        screens::PairState base_pair;
        base_pair.devices = {{"DualSense Wireless Controller", "AA:BB:CC:DD:EE:FF", false, false, 0}};
        base_pair.paired = {{"Xbox Wireless Controller", "11:22:33:44:55:66", true, true, 0}};
        base_pair.connected = {"Xbox Wireless Controller"};
        base_pair.pad_present = true;
        base_pair.pad_name = "Xbox Wireless Controller";
        base_pair.last_button = "A";
        base_pair.last_button_age_s = 0.4;
        base_pair.focus = 2;
        base_pair.status = "Select your controller and press OK / A to pair.";
        base_pair.info = "Bluetooth is on.";

        const std::vector<std::string> logs = {
            "Connecting to Xbox Cloud Gaming\xE2\x80\xA6",
            "Region            west-europe",
            "Negotiated        H.264 1080p60",
            "ICE gathering     candidate pairs ready",
            "Waiting for hardware decoder keyframe",
        };

        std::vector<std::pair<std::string, std::function<void()>>> shots;
        shots.push_back({"boot-intro-frame0", [&] {
            screens::boot_intro(ui, 0.0, false);
        }});
        shots.push_back({"boot-intro-mid", [&] {
            screens::boot_intro(ui, 0.80, false);
        }});
        shots.push_back({"boot-intro-end", [&] {
            screens::boot_intro(ui, 2.50, false);
        }});
        shots.push_back({"boot-intro-preview-frame0", [&] {
            screens::boot_intro(ui, 0.0, true);
        }});
        shots.push_back({"boot-intro-preview-mid", [&] {
            screens::boot_intro(ui, 0.80, true);
        }});
        shots.push_back({"boot-intro-preview-end", [&] {
            screens::boot_intro(ui, 2.50, true);
        }});
        shots.push_back({"home", [&] {
            screens::Shell sh = base_shell;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-header", [&] {
            screens::Shell sh = base_shell;
            sh.header_focused = true;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-guide", [&] {
            screens::Shell sh = base_shell;
            sh.overlay = screens::Overlay::Guide;
            sh.overlay_focus = screens::guide_focus::kHome;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-guide-last", [&] {
            screens::Shell sh = base_shell;
            sh.overlay = screens::Overlay::Guide;
            sh.overlay_focus = screens::guide_focus::kLastPlayed;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-profile", [&] {
            screens::Shell sh = base_shell;
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = screens::profile_focus::kSettings;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-profile-long", [&] {
            screens::Shell sh = base_shell;
            sh.gamertag = "VeryLongGamertagThatNeedsEllipsis#123456";
            sh.display_name = "A Very Long Display Name That Must Fit Without Overflow";
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = screens::profile_focus::kSearch;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-profile-signout", [&] {
            screens::Shell sh = base_shell;
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = screens::profile_focus::kSignOut;
            sh.confirm = screens::kConfirmSignOut;
            sh.dialog_focus = 1;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-lower-focus", [&] {
            auto h = base_home;
            h.focus = -4;
            h.lower_focus = 1;
            screens::home(ui, h, base_shell);
        }});
        shots.push_back({"home-lower-focus-2", [&] {
            auto h = base_home;
            h.focus = -4;
            h.lower_focus = 2;
            screens::home(ui, h, base_shell);
        }});
        shots.push_back({"home-ru-large", [&] {
            i18n::set_language("ru");
            ui.set_accessibility(false, 1);
            screens::home(ui, base_home, base_shell);
            ui.set_accessibility(false, 0);
            i18n::set_language("en");
        }});
        shots.push_back({"home-hover", [&] {
            auto h = base_home;
            h.focus = 2;
            h.saved_jump_focus = 2;
            ui.set_pointer(ui::tok::kHomeMargin + ui::tok::kJumpCardW / 2,
                           ui::tok::kJumpCardsY + ui::tok::kJumpCardH / 2, true);
            screens::home(ui, h, base_shell);
            ui.set_pointer(0, 0, false);
        }});
        shots.push_back({"home-page-two", [&] {
            auto h = base_home;
            h.focus = 8;
            h.saved_jump_focus = 8;
            screens::home(ui, h, base_shell);
        }});
        shots.push_back({"home-one-console", [&] {
            auto h = base_home;
            h.consoles.resize(1);
            screens::home(ui, h, base_shell);
        }});
        shots.push_back({"home-two-consoles", [&] {
            auto h = base_home;
            h.consoles.resize(2);
            screens::home(ui, h, base_shell);
        }});
        shots.push_back({"home-no-recent", [&] {
            screens::Home h;
            h.consoles = base_home.consoles;
            h.focus = -4;
            h.lower_focus = 0;
            screens::Shell sh = base_shell;
            sh.has_last_played = false;
            screens::home(ui, h, sh);
        }});
        shots.push_back({"home-empty", [&] {
            screens::Home h;
            h.focus = -2;
            screens::Shell sh = base_shell;
            sh.has_last_played = false;
            sh.header_focused = true;
            sh.header_cursor = screens::shell_focus::kHome;
            screens::home(ui, h, sh);
        }});
        shots.push_back({"home-noconsoles", [&] {
            auto h = base_home;
            h.consoles.clear();
            h.focus = 1;
            screens::home(ui, h, base_shell);
        }});
        shots.push_back({"home-portrait-fallback", [&] {
            auto h = base_home;
            h.titles[0].hero_art = nullptr;  // portrait cover only: never stretch full-bleed
            screens::home(ui, h, base_shell);
        }});
        shots.push_back({"home-featured-fallback", [&] {
            auto h = base_home;
            h.consoles.clear();
            h.focus = 1;
            for (auto &t : h.featured) t.hero_art = nullptr;  // contained portrait thumbs
            screens::home(ui, h, base_shell);
        }});
        shots.push_back({"home-fallback-labels", [&] {
            auto h = base_home;
            for (auto &t : h.titles) t.name.clear();
            screens::home(ui, h, base_shell);
        }});
        shots.push_back({"home-exit-confirm", [&] {
            screens::Shell sh = base_shell;
            sh.confirm = screens::kConfirmQuit;
            sh.dialog_focus = 1;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"library-pad", [&] {
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            sh.hint_pad = true;
            screens::library(ui, base_library, sh);
        }});
        shots.push_back({"library-ps", [&] {
            screens::set_controller_hints(true, 0);
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            sh.hint_pad = true;
            screens::library(ui, base_library, sh);
            screens::set_controller_hints(false, 0);
        }});
        shots.push_back({"home-pip", [&] {
            screens::Shell sh = base_shell;
            sh.session_active = true;
            screens::home(ui, base_home, sh);
            screens::pip_overlay(ui, "Sea of Thieves", true, false);
        }});
        shots.push_back({"home-pip-paused", [&] {
            screens::Shell sh = base_shell;
            sh.session_active = true;
            screens::home(ui, base_home, sh);
            screens::pip_overlay(ui, "Sea of Thieves", false, true);
        }});
        shots.push_back({"home-exit-session-confirm", [&] {
            screens::Shell sh = base_shell;
            sh.session_active = true;
            sh.confirm = screens::kConfirmQuit;
            sh.confirm_session = true;
            sh.dialog_focus = 1;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"library", [&] {
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, base_library, sh);
        }});
        shots.push_back({"library-filters", [&] {
            auto l = base_library;
            l.filters = catalog_filter::kGamePass | catalog_filter::kCloudPlayable;
            l.filter_cursor = 2;
            l.focus = screens::kLibraryFocusFilters;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-focus", [&] {
            auto l = base_library;
            l.focus = 10;
            l.saved_focus = 10;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-scroll", [&] {
            auto l = base_library;
            l.focus = 18;
            l.saved_focus = 18;
            l.scroll_row = 2;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-bottom", [&] {
            auto l = base_library;
            l.focus = 24;
            l.saved_focus = 24;
            l.scroll_row = 2;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-search-scroll", [&] {
            auto l = base_library;
            l.query = "a";
            l.titles.assign(all_tiles.begin(), all_tiles.begin() + 14);
            refresh_facet_counts(l);
            l.focus = 13;
            l.saved_focus = 13;
            l.scroll_row = 1;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-empty", [&] {
            auto l = base_library;
            l.titles.clear();
            refresh_facet_counts(l);
            l.filters = catalog_filter::kOwned;
            l.filter_cursor = 5;
            l.focus = screens::kLibraryFocusFilters;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-search", [&] {
            auto l = base_library;
            l.search_mode = true;
            l.query = "sea";
            l.titles.assign(all_tiles.begin(), all_tiles.begin() + 6);
            refresh_facet_counts(l);
            l.focus = screens::kLibraryFocusSearch;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kSearch;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-search-keyboard", [&] {
            auto l = base_library;
            l.search_mode = true;
            l.query = "halo";
            l.titles.assign(all_tiles.begin(), all_tiles.begin() + 7);
            refresh_facet_counts(l);
            l.focus = screens::kLibraryFocusSearch;
            l.keyboard_open = true;
            l.key_focus = 3;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-search-empty", [&] {
            auto l = base_library;
            l.query = "xyz";
            l.titles.clear();
            refresh_facet_counts(l);
            l.focus = screens::kLibraryFocusSearch;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-unavailable", [&] {
            auto l = base_library;
            auto tile = all_tiles[3];
            tile.badges.cloud_playable = false;
            tile.badges.game_pass = true;
            l.titles = {tile};
            refresh_facet_counts(l);
            l.focus = 1;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-search-pip", [&] {
            auto l = base_library;
            l.query = "sea";
            l.titles.assign(all_tiles.begin(), all_tiles.begin() + 6);
            refresh_facet_counts(l);
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
            screens::pip_overlay(ui, "Sea of Thieves", true, false);
        }});
        shots.push_back({"consoles", [&] {
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kConsoles;
            screens::consoles(ui, base_consoles, sh);
        }});
        shots.push_back({"consoles-varied", [&] {
            screens::ConsolesState c;
            c.consoles = {{"Living Room", "XboxOne", ConsoleStatus::Online},
                          {"Bedroom", "XboxOneS", ConsoleStatus::Standby},
                          {"Studio", "UnknownConsole", ConsoleStatus::Offline}};
            c.focus = 0;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kConsoles;
            screens::consoles(ui, c, sh);
        }});
        shots.push_back({"consoles-empty", [&] {
            screens::ConsolesState c;
            c.focus = 0;
            screens::Shell sh = base_shell;
            sh.header_focused = true;
            sh.header_cursor = screens::shell_focus::kConsoles;
            screens::consoles(ui, c, sh);
        }});
        shots.push_back({"consoles-one", [&] {
            screens::ConsolesState c;
            c.consoles = {{"Living Room", "XboxSeriesX", ConsoleStatus::Online}};
            c.focus = 0;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kConsoles;
            screens::consoles(ui, c, sh);
        }});
        shots.push_back({"settings", [&] {
            screens::SettingsState v;
            v.focus = 0;
            v.category = screens::kGroupAudioVideo;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-slider", [&] {
            screens::SettingsState v;
            v.focus = 2;
            v.category = screens::kGroupAudioVideo;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-toggle", [&] {
            screens::SettingsState v;
            v.focus = 7;
            v.category = screens::kGroupStreaming;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-categories", [&] {
            screens::SettingsState v;
            v.focus = 5;
            v.category = screens::kGroupStreaming;
            v.category_focus = true;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-input", [&] {
            screens::SettingsState v;
            v.focus = 10;
            v.category = screens::kGroupInput;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-deadzone-4pct", [&] {
            auto rows = settings_rows;
            rows[12].value = "4%";
            rows[12].value_index = 1;
            screens::SettingsState v;
            v.focus = 12;
            v.category = screens::kGroupInput;
            screens::settings(ui, rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-account", [&] {
            screens::SettingsState v;
            v.focus = 13;
            v.category = screens::kGroupAccount;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-auto", [&] {
            auto rows = settings_rows;
            rows[14].value = "On";
            screens::SettingsState v;
            v.focus = 14;
            v.category = screens::kGroupAccount;
            screens::settings(ui, rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-confirm", [&] {
            screens::SettingsState v;
            v.focus = 15;
            v.category = screens::kGroupAccount;
            v.confirm_action = 2;
            v.dialog_focus = 1;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-checking", [&] {
            screens::SettingsState v;
            v.focus = 13;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kChecking;
            v.update_dialog_focus = 0;
            v.update_latest_version = "0.2.10";
            screens::settings(ui, settings_rows, v, &base_home, &base_shell, 0.3);
        }});
        shots.push_back({"settings-update-up-to-date", [&] {
            screens::SettingsState v;
            v.focus = 13;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kUpToDate;
            v.update_dialog_focus = 0;
            v.update_latest_version = "0.2.1";
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-available", [&] {
            screens::SettingsState v;
            v.focus = 13;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kAvailable;
            v.update_dialog_focus = 0;
            v.update_latest_version = "0.2.10";
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-error", [&] {
            screens::SettingsState v;
            v.focus = 13;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kNetworkError;
            v.update_dialog_focus = 1;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-browser-error", [&] {
            screens::SettingsState v;
            v.focus = 13;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kBrowserError;
            v.update_dialog_focus = 0;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-server-error", [&] {
            screens::SettingsState v;
            v.focus = 13;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kServerError;
            v.update_dialog_focus = 0;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-toast", [&] {
            std::vector<std::string> toasts = {i18n::tr_format("Update {version} available", "0.2.10")};
            screens::SettingsState v;
            v.focus = 13;
            v.category = screens::kGroupAccount;
            v.toast_height = screens::toast_overlay_height(ui, toasts, false);
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
            screens::toast_overlay(ui, toasts);
        }});
        shots.push_back({"settings-pip", [&] {
            screens::SettingsState v;
            v.focus = 2;
            v.category = screens::kGroupAudioVideo;
            v.pip = true;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
            screens::pip_overlay(ui, "Sea of Thieves", true, false);
        }});
        shots.push_back({"settings-pip-toast", [&] {
            std::vector<std::string> toasts = {i18n::tr_format("Update {version} available", "0.2.10")};
            screens::SettingsState v;
            v.focus = 13;
            v.category = screens::kGroupAccount;
            v.pip = true;
            v.toast_height = screens::toast_overlay_height(ui, toasts, true);
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
            screens::pip_overlay(ui, "Sea of Thieves", true, false);
            screens::toast_overlay(ui, toasts, true);
        }});
        // Every Settings category in every supported locale: long labels, values, sliders, toggles
        // and help copy must wrap in full without truncation or overlap.
        {
            static const char *const locales[] = {"nl", "tr", "fr", "de", "es", "it", "pt", "pl", "ru"};
            static const char *const cat_ids[] = {"audio", "streaming", "input", "account"};
            static const int cat_focus[] = {2, 8, 10, 13};
            for (const char *locale : locales) {
                for (int cat = 0; cat < screens::kSettingCategories; cat++) {
                    const std::string lang = locale;
                    shots.push_back({std::string("settings-") + cat_ids[cat] + "-" + lang,
                                     [&, lang, cat] {
                                         i18n::set_language(lang);
                                         auto rows = settings_rows;
                                         const std::string auto_label = i18n::tr("Auto");
                                         rows[0].value = auto_label + " (1080p)";
                                         rows[1].value = auto_label + " (60 fps)";
                                         rows[2].value = auto_label;
                                         rows[6].value = auto_label + " (weu)";
                                         screens::SettingsState v;
                                         v.focus = cat_focus[cat];
                                         v.category = cat;
                                         screens::settings(ui, rows, v, &base_home, &base_shell);
                                         i18n::set_language("en");
                                     }});
                }
                shots.push_back({std::string("settings-update-auto-") + locale, [&, locale] {
                                     i18n::set_language(locale);
                                     auto rows = settings_rows;
                                     rows[14].value = i18n::tr("On");
                                     screens::SettingsState v;
                                     v.focus = 14;
                                     v.category = screens::kGroupAccount;
                                     screens::settings(ui, rows, v, &base_home, &base_shell);
                                     i18n::set_language("en");
                                 }});
                shots.push_back({std::string("settings-update-available-") + locale, [&, locale] {
                                     i18n::set_language(locale);
                                     screens::SettingsState v;
                                     v.focus = 13;
                                     v.category = screens::kGroupAccount;
                                     v.update_dialog = screens::update_dialog::kAvailable;
                                     v.update_dialog_focus = 0;
                                     v.update_latest_version = "0.2.10";
                                     screens::settings(ui, settings_rows, v, &base_home, &base_shell);
                                     i18n::set_language("en");
                                 }});
                shots.push_back({std::string("home-toast-") + locale, [&, locale] {
                                     i18n::set_language(locale);
                                     screens::home(ui, base_home, base_shell);
                                     screens::toast_overlay(
                                         ui, {i18n::tr_format("Update {version} available", "0.2.10")});
                                     i18n::set_language("en");
                                 }});
            }
        }
        shots.push_back({"home-toast", [&] {
            screens::home(ui, base_home, base_shell);
            screens::toast_overlay(ui, {i18n::tr_format("Update {version} available", "0.2.10")});
        }});
        shots.push_back({"home-toast-stack", [&] {
            screens::home(ui, base_home, base_shell);
            screens::toast_overlay(ui, {i18n::tr_format("Update {version} available", "0.2.10"),
                                        i18n::tr_format("Update {version} available", "0.2.11")});
        }});
        shots.push_back({"home-pip-toast", [&] {
            screens::Shell sh = base_shell;
            sh.session_active = true;
            screens::home(ui, base_home, sh);
            screens::pip_overlay(ui, "Sea of Thieves", true, false);
            screens::toast_overlay(ui, {i18n::tr_format("Update {version} available", "0.2.10")}, true);
        }});
        shots.push_back({"library-toast", [&] {
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, base_library, sh);
            screens::toast_overlay(ui, {i18n::tr_format("Update {version} available", "0.2.10")});
        }});
        shots.push_back({"pairing", [&] { screens::pairing(ui, base_pair); }});
        shots.push_back({"pairing-pip", [&] {
            screens::pairing(ui, base_pair);
            screens::pip_overlay(ui, "Sea of Thieves", true, false);
        }});
        shots.push_back({"pairing-confirm", [&] {
            auto p = base_pair;
            p.confirm_unpair = true;
            p.confirm_name = "Xbox Wireless Controller";
            p.confirm_focus = 1;
            screens::pairing(ui, p);
        }});
        shots.push_back({"pairing-tvsettings", [&] {
            auto p = base_pair;
            p.can_pair = false;
            p.status.clear();
            p.connected = {"Xbox Wireless Controller", "DualSense Wireless Controller"};
            screens::pairing(ui, p);
        }});
        shots.push_back({"pairing-tvsettings-empty", [&] {
            auto p = base_pair;
            p.can_pair = false;
            p.status.clear();
            p.connected.clear();
            p.pad_present = false;
            p.pad_name.clear();
            p.last_button.clear();
            screens::pairing(ui, p);
        }});
        shots.push_back({"game-detail", [&] {
            screens::GameDetailState d;
            d.tile = all_tiles[0];
            d.tile.name = "Sea of Thieves";
            d.tile.publisher = "Xbox Game Studios";
            d.tile.genre = "Action & Adventure";
            d.tile.age_rating = "PEGI 12";
            d.tile.supported_language_count = 14;
            d.tile.description =
                "Set sail in a shared-world pirate adventure filled with treasure voyages, naval battles, "
                "and legendary tales across an expansive ocean sandbox.";
            d.tile.badges.game_pass = true;
            d.tile.badges.owned = true;
            d.tile.badges.cloud_playable = true;
            d.tile.capabilities.optimized_nextgen = true;
            d.tile.capabilities.smart_delivery = true;
            d.tile.capabilities.achievements = true;
            d.tile.capabilities.cloud_saves = true;
            d.tile.capabilities.mouse_keyboard = true;
            d.tile.capabilities.touch_controls = true;
            d.focus = screens::detail_focus::kPlay;
            d.pad_present = true;
            d.pad_name = "Xbox Wireless Controller";
            d.hint_pad = true;
            screens::game_detail(ui, d);
        }});
        shots.push_back({"game-detail-unavailable", [&] {
            screens::GameDetailState d;
            d.tile = all_tiles[3];
            d.tile.name = "The Outer Worlds 2";
            d.tile.publisher = "Obsidian Entertainment";
            d.tile.genre = "Role playing";
            d.tile.age_rating = "PEGI 18";
            d.tile.description = "Preview of a title that is not currently available to stream on Cloud Gaming.";
            d.tile.badges.cloud_playable = false;
            d.tile.badges.game_pass = false;
            d.tile.capabilities.achievements = true;
            d.focus = screens::detail_focus::kBack;
            d.pad_present = false;
            d.hint_pad = false;
            screens::game_detail(ui, d);
        }});
        shots.push_back({"controller-preflight", [&] {
            screens::Shell sh = base_shell;
            sh.suppress_hints = true;
            screens::home(ui, base_home, sh);
            screens::controller_preflight_modal(ui, 0, false);
        }});
        shots.push_back({"connecting-hero", [&] {
            screens::BusyContext ctx;
            ctx.hero_art = all_tiles[0].hero_art;
            ctx.display_name = "Sea of Thieves";
            ctx.progress = 0.48f;
            ctx.step_index = 3;
            ctx.step_count = 5;
            screens::busy(ui, "Starting cloud session", "Provisioning your cloud session", 0.45, {}, &ctx);
        }});
        shots.push_back({"connecting-queue", [&] {
            screens::BusyContext ctx;
            ctx.hero_art = all_tiles[0].hero_art;
            ctx.display_name = "Sea of Thieves";
            ctx.queue_detail = "Estimated wait: ~2 min";
            ctx.progress = 0.27f;
            ctx.step_index = 2;
            ctx.step_count = 5;
            screens::busy(ui, "Waiting in queue\xE2\x80\xA6", "", 0.45, {}, &ctx);
        }});
        shots.push_back({"connecting-remote-play", [&] {
            screens::BusyContext ctx;
            ctx.is_remote_play = true;
            ctx.console_type = "XboxSeriesX";
            ctx.display_name = "Living Room";
            ctx.progress = 0.45f;
            ctx.step_index = 2;
            ctx.step_count = 4;
            screens::busy(ui, "Connecting to your Xbox", "", 0.75, {}, &ctx);
        }});
        shots.push_back({"connecting-hero-logs", [&] {
            screens::BusyContext ctx;
            ctx.hero_art = all_tiles[0].hero_art;
            ctx.display_name = "Sea of Thieves";
            ctx.queue_detail = "Estimated wait: ~2 min";
            ctx.progress = 0.27f;
            ctx.step_index = 2;
            ctx.step_count = 5;
            screens::busy(ui, "Waiting in queue\xE2\x80\xA6", "", 0.45, logs, &ctx);
        }});
        shots.push_back({"connecting-remote-play-logs", [&] {
            screens::BusyContext ctx;
            ctx.is_remote_play = true;
            ctx.console_type = "XboxSeriesS";
            ctx.display_name = "Bedroom";
            ctx.progress = 0.72f;
            ctx.step_index = 3;
            ctx.step_count = 4;
            screens::busy(ui, "Connecting to session", "", 0.75, logs, &ctx);
        }});
        shots.push_back({"stream-controller-lost", [&] {
            clear_transparent(ui);
            screens::controller_disconnected_overlay(ui, true);
        }});
        shots.push_back({"signin", [&] {
            screens::sign_in(ui, {"https://www.microsoft.com/link", "ABCD1234", 872, ""}, 0.3);
        }});
        shots.push_back({"signin-wait", [&] { screens::sign_in(ui, {"", "", 0, ""}, 0.3); }});
        shots.push_back({"connecting", [&] { screens::busy(ui, "Connecting", "Starting the stream", 0.5); }});
        shots.push_back({"connecting-logs", [&] {
            screens::busy(ui, "Connecting", "Negotiating the session", 0.5, logs);
        }});
        shots.push_back({"error", [&] {
            screens::error(ui, "Couldn\xE2\x80\x99t connect",
                           "Check that your console is on and connected to the internet, then try again.");
        }});
        shots.push_back({"error-logs", [&] {
            screens::error(ui, "Couldn\xE2\x80\x99t connect",
                           "Check that your console is on and connected to the internet, then try again.", logs);
        }});
        shots.push_back({"error-signout", [&] {
            screens::error(ui, "Couldn\xE2\x80\x99t load your profile",
                           "Xbox Live isn't available in this account's region.", {}, "Try again", "Sign out",
                           1);
        }});
        shots.push_back({"idle", [&] { screens::idle_warning(ui, 117); }});
        screens::SocialListView base_social;
        base_social.achievements_loaded = true;
        base_social.friends_loaded = true;
        base_social.achievements = {
            {"TITLE0", "Sea of Thieves", 62, 100, 1240, 2000, 62, 1735170000},
            {"TITLE1", "Forza Horizon 5", 48, 80, 960, 1500, 60, 1735160000},
            {"TITLE2", "Halo Infinite", 35, 110, 420, 1500, 32, 1735100000},
            {"TITLE3", "Avowed", 12, 40, 210, 1000, 30, 1734900000},
            {"TITLE4", "Starfield", 28, 50, 560, 1000, 56, 1734500000},
            {"TITLE5", "Grounded", 10, 0, 0, 0, 0, 1734400000},
        };
        base_social.friends = {
            {"1", "CaptainNova", "CaptainNova", "", true, true, "Sea of Thieves", "Sailing in The Wilds"},
            {"2", "SpartanK", "SpartanK", "", true, true, "Halo Infinite", "Big Team Battle"},
            {"3", "ApexDriver", "ApexDriver", "", true, false, "", "Online on Xbox Series X"},
            {"4", "NightOwl", "NightOwl", "", false, false, "", "Last seen 2h ago"},
            {"5", "PixelForge", "PixelForge", "", false, false, "", "Offline"},
        };
        application::apply_preview_identity(base_social.friends);

        shots.push_back({"home-guide-achievements", [&] {
            screens::Shell sh = base_shell;
            sh.overlay = screens::Overlay::Guide;
            sh.guide_tab = screens::guide_tab::kAchievements;
            sh.social = base_social;
            sh.social.tab_bar_focused = true;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-guide-friends", [&] {
            screens::Shell sh = base_shell;
            sh.overlay = screens::Overlay::Guide;
            sh.guide_tab = screens::guide_tab::kFriends;
            sh.social = base_social;
            sh.social.tab_bar_focused = true;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"stream-menu-unified", [&] {
            screens::stream_menu(ui, 1, true, false, false, false, "Sea of Thieves", true, 0, 1, 2640,
                                 screens::guide_tab::kPrimary, &base_social, &base_social.achievements[0]);
        }});
        shots.push_back({"update-available-qr", [&] {
            screens::SettingsState v;
            v.focus = 16;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kAvailable;
            v.update_dialog_focus = 0;
            v.update_latest_version = "0.5.0";
            v.update_dialog_url = "https://github.com/batjeciftci/openxcloud/releases/tag/v0.5.0";
            v.supports_store_update = true;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"consoles-empty-onboarding", [&] {
            screens::ConsolesState c;
            c.focus = application::kConsolesFocusRefresh;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kConsoles;
            screens::consoles(ui, c, sh);
        }});
        shots.push_back({"game-detail-playtime", [&] {
            screens::GameDetailState d;
            d.tile = all_tiles[0];
            d.tile.name = "Sea of Thieves";
            d.tile.publisher = "Xbox Game Studios";
            d.tile.genre = "Action & Adventure";
            d.tile.age_rating = "PEGI 12";
            d.tile.supported_language_count = 14;
            d.tile.last_played_epoch = 1735170000 - 7200;
            d.tile.description =
                "Set sail in a shared-world pirate adventure filled with treasure voyages, naval battles, "
                "and legendary tales across an expansive ocean sandbox.";
            d.tile.badges.game_pass = true;
            d.tile.badges.ea_play = true;
            d.tile.badges.ubisoft_plus = true;
            d.tile.badges.owned = true;
            d.tile.badges.cloud_playable = true;
            d.tile.capabilities.optimized_nextgen = true;
            d.tile.capabilities.smart_delivery = true;
            d.tile.capabilities.achievements = true;
            d.tile.capabilities.cloud_saves = true;
            d.total_playtime_minutes = 750;
            d.now_epoch = 1735170000;
            d.focus = screens::detail_focus::kPlay;
            d.pad_present = true;
            d.pad_name = "Xbox Wireless Controller";
            d.hint_pad = true;
            screens::game_detail(ui, d);
        }});

        shots.push_back({"stream-menu", [&] {
            screens::stream_menu(ui, 2, true, false, false, false, "Sea of Thieves", true);
        }});
        shots.push_back({"stream-menu-coop-pending", [&] {
            screens::stream_menu(ui, 5, true, false, true, true, "Sea of Thieves", true);
        }});
        shots.push_back({"stream-menu-confirm", [&] {
            screens::stream_menu(ui, 1, true, false, false, false, "Sea of Thieves", true, 1, 1);
        }});
        shots.push_back({"stream-menu-quit-confirm", [&] {
            screens::stream_menu(ui, 6, true, false, false, false, "Sea of Thieves", true, 2, 1);
        }});
        shots.push_back({"stream-menu-remote", [&] {
            screens::stream_menu(ui, 6, true, false, false, false, "Sea of Thieves", false);
        }});
        shots.push_back({"stream-menu-restart-confirm", [&] {
            screens::stream_menu(ui, 6, true, false, false, false, "Sea of Thieves", false, 3, 1);
        }});
        shots.push_back({"stream-hint", [&] {
            clear_transparent(ui);
            screens::stream_hint(ui, "EXIT / hold Guide: menu");
        }});
        shots.push_back({"hud", [&] {
            clear_transparent(ui);
            application::HudInputs in;
            in.cloud = true;
            in.width = 1920;
            in.height = 1080;
            in.fps_tenths = 600;
            in.mbps_tenths = 148;
            in.decoded_frames = 4198;
            in.decoder_errors = 0;
            in.audio_dropped_ms_tenths = 0;
            in.audio_feed_errors = 0;
            in.stats.region = "weu";
            in.stats.video_codec = "H.264 Main L4.2";
            in.stats.backend = "ndl-webos5";
            in.stats.rtt_valid = true;
            in.stats.rtt_ms = 24;
            in.stats.effective_cap_kbps = 15000;
            in.stats.cap_reason = CapReason::Auto;
            in.stats.window.window_ms = 3000;
            in.stats.window.arrival_packets = 300;
            in.stats.window.packets = 300;
            in.stats.window.max_gap_ms = 18;
            in.stats.window.p95_gap_ms = 12;
            in.stats.window.jitter_ms = 2;
            in.stats.window.loss_permille = 0;
            in.stats.receive_buffer_kib = 1024;
            in.stats.recovery.packets = 6200;
            in.stats.recovery.recovered = 0;
            in.stats.recovery.rtx = 0;
            in.stats.recovery.nacks = 0;
            in.stats.recovery.plis = 0;
            in.stats.keyframes = 12;
            in.stats.keyframe_age_valid = true;
            in.stats.keyframe_age_ms = 1234;
            in.stats.reorder_buffer = 0;
            in.stats.pending_missing = 0;
            in.stats.frame_queue = 0;
            screens::hud(ui, application::format_hud_lines(in, nullptr));
        }});
        shots.push_back({"log-overlay", [&] {
            clear_transparent(ui);
            screens::log_overlay(ui, logs);
        }});

        for (auto &[name, draw] : shots) {
            SDL_SetRenderDrawColor(ren, 5, 7, 12, 255);
            SDL_RenderClear(ren);
            draw();
            if (name.rfind("boot-intro-", 0) != 0) screens::preview_watermark(ui);
            SDL_RenderPresent(ren);
            std::string path = std::string(argv[2]) + "/" + name + ".bmp";
            SDL_SaveBMP(surf, path.c_str());
            printf("%s\n", path.c_str());
            if (name.find("-pip") != std::string::npos && name.find("-paused") == std::string::npos) {
                screens::PipRect r = screens::pip_rect(ui);
                int px = (r.x + r.w / 2) * surf->w / ui.width();
                int py = (r.y + r.h / 2) * surf->h / ui.height();
                if (SDL_LockSurface(surf) == 0) {
                    Uint32 pixel = *reinterpret_cast<Uint32 *>(static_cast<Uint8 *>(surf->pixels) +
                                                              py * surf->pitch + px * 4);
                    Uint8 cr = 0, cg = 0, cb = 0, ca = 0;
                    SDL_GetRGBA(pixel, surf->format, &cr, &cg, &cb, &ca);
                    SDL_UnlockSurface(surf);
                    printf("[pip-hole] %s center_alpha=%u (expected 0)\n", name.c_str(), ca);
                    if (ca != 0) ret = 1;
                } else {
                    ret = 1;
                }
            }
        }

        screens::set_logo_mask(nullptr);
        screens::set_logo(nullptr);
        if (logo_mask && logo_mask != logo) SDL_DestroyTexture(logo_mask);
        if (logo) SDL_DestroyTexture(logo);
        if (avatar) SDL_DestroyTexture(avatar);
        for (SDL_Texture *t : owned) SDL_DestroyTexture(t);
    }

    SDL_DestroyRenderer(ren);
    SDL_FreeSurface(surf);
    return ret;
}
