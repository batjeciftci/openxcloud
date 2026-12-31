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

#include "i18n.hpp"
#include "screens.hpp"
#include "viewport_policy.hpp"
#include "adapters/android_touch_gamepad.hpp"
#include "adapters/android_touch_overlay.hpp"
#include "application/preview_identity.hpp"
#include "application/settings.hpp"
#include "application/shell_focus.hpp"
#include "domain/companion.hpp"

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
    bool portable = false;
    ports::FormFactor form_factor = ports::FormFactor::Tv;
    bool ff_explicit = false;
    int opt_width = 0;
    int opt_height = 0;
    int safe_top = 0;
    int safe_right = 0;
    int safe_bottom = 0;
    int safe_left = 0;
    std::vector<std::string> only_shots;
    std::vector<const char *> pos;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--portable") {
            portable = true;
            if (!ff_explicit) form_factor = ports::FormFactor::Phone;
        } else if (a == "--form-factor" && i + 1 < argc) {
            const std::string val = argv[++i];
            ff_explicit = true;
            if (val == "phone") {
                form_factor = ports::FormFactor::Phone;
                portable = true;
            } else if (val == "tablet") {
                form_factor = ports::FormFactor::Tablet;
                portable = true;
            } else {
                form_factor = ports::FormFactor::Tv;
                portable = false;
            }
        } else if (a == "--width" && i + 1 < argc) {
            opt_width = std::atoi(argv[++i]);
        } else if (a == "--height" && i + 1 < argc) {
            opt_height = std::atoi(argv[++i]);
        } else if (a == "--safe-left" && i + 1 < argc) {
            safe_left = std::max(0, std::atoi(argv[++i]));
        } else if (a == "--safe-right" && i + 1 < argc) {
            safe_right = std::max(0, std::atoi(argv[++i]));
        } else if (a == "--safe-insets" && i + 1 < argc) {
            int t = 0, r = 0, b = 0, l = 0;
            if (std::sscanf(argv[++i], "%d,%d,%d,%d", &t, &r, &b, &l) == 4) {
                safe_top = std::max(0, t);
                safe_right = std::max(0, r);
                safe_bottom = std::max(0, b);
                safe_left = std::max(0, l);
            }
        } else if (a == "--only" && i + 1 < argc) {
            std::string list = argv[++i];
            size_t start = 0;
            while (start <= list.size()) {
                const size_t comma = list.find(',', start);
                const std::string tok = comma == std::string::npos ? list.substr(start)
                                                                   : list.substr(start, comma - start);
                if (!tok.empty()) only_shots.push_back(tok);
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
        } else {
            pos.push_back(argv[i]);
        }
    }
    if (pos.size() < 2) {
        fprintf(stderr,
                "usage: %s [--form-factor phone|tablet|tv] [--width W] [--height H] [--portable] "
                "[--safe-insets T,R,B,L] [--safe-left L] [--safe-right R] [--only a,b] "
                "<font dir> <output dir> [avatar] [logo] [art dir] [logo mask]\n",
                argv[0]);
        return 2;
    }
    const bool small = getenv("XS_PREVIEW_720") != nullptr;
    const int out_w = opt_width > 0 ? opt_width : (small ? 1280 : 1920);
    const int out_h = opt_height > 0 ? opt_height : (small ? 720 : 1080);
    const ui::LogicalViewport vp = ui::compute_logical_viewport(form_factor, out_w, out_h);
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, out_w, out_h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surf) return 1;
    SDL_Renderer *ren = SDL_CreateSoftwareRenderer(surf);
    if (!ren) {
        SDL_FreeSurface(surf);
        return 1;
    }
    SDL_RenderSetLogicalSize(ren, vp.width, vp.height);

    int ret = 0;
    {
        ui::Ui ui(ren, {pos[0], "/usr/share/fonts/truetype/dejavu"});
        ui.set_form_factor(form_factor);
        ui.set_safe_insets_logical({safe_top, safe_right, safe_bottom, safe_left});

        SDL_Texture *avatar = nullptr;
        SDL_Texture *logo = nullptr;
        SDL_Texture *logo_mask = nullptr;
        if (pos.size() > 2 && pos[2][0]) {
            std::string bytes = read_file(pos[2]);
            if (!bytes.empty()) avatar = ui.load_image(bytes, true);
        }
        if (pos.size() > 3 && pos[3][0]) {
            std::string bytes = read_file(pos[3]);
            if (!bytes.empty()) {
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
                logo = ui.load_image(bytes, false);
#else
                logo = ui.load_image_white(bytes, false);
#endif
            }
        }
        if (pos.size() > 5 && pos[5][0]) {
            std::string bytes = read_file(pos[5]);
            if (!bytes.empty()) logo_mask = ui.load_image_white(bytes, false);
        }
        screens::set_logo(logo);
        screens::set_logo_mask(logo_mask ? logo_mask : logo);

        std::vector<SDL_Texture *> art;
        std::vector<SDL_Texture *> hero;
        std::vector<SDL_Texture *> owned;
        if (pos.size() > 4 && pos[4][0]) {
            for (int i = 0; i < 28; i++) {
                std::string bytes = read_file(std::string(pos[4]) + "/art" + std::to_string(i) + ".png");
                if (bytes.empty()) continue;
                SDL_Texture *t = ui.load_image(bytes, false);
                if (t) owned.push_back(t);
                art.push_back(t);
            }
            for (int i = 0; i < static_cast<int>(art.size()); i++) {
                std::string bytes = read_file(std::string(pos[4]) + "/hero" + std::to_string(i) + ".png");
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
            t.favorite = (i == 0 || i == 2 || i == 12);
            return t;
        };

        std::vector<screens::TitleTile> all_tiles;
        for (int i = 0; i < 24; i++) all_tiles.push_back(make_tile(i, i < 12));
        auto refresh_facet_counts = [](screens::LibraryState &l) {
            int recent = 0, game_pass = 0, cloud = 0, free_to_play = 0, owned = 0, favorites = 0;
            for (size_t i = 0; i < l.titles.size(); i++) {
                if (i < static_cast<size_t>(12)) recent++;
                const auto &b = l.titles[i].badges;
                if (b.game_pass) game_pass++;
                if (b.cloud_playable) cloud++;
                if (b.free_to_play) free_to_play++;
                if (b.owned) owned++;
                if (l.titles[i].favorite) favorites++;
            }
            l.facet_counts[0] = recent;
            l.facet_counts[1] = static_cast<int>(l.titles.size());
            l.facet_counts[2] = game_pass;
            l.facet_counts[3] = cloud;
            l.facet_counts[4] = free_to_play;
            l.facet_counts[5] = owned;
            l.facet_counts[6] = favorites;
        };

        const PlayerProfile preview_profile = application::preview_identity_profile();
        screens::Shell base_shell;
        base_shell.gamertag = preview_profile.gamertag;
        base_shell.display_name = preview_profile.display_name;
        base_shell.real_name = preview_profile.real_name;
        base_shell.avatar = avatar;
        base_shell.own_presence = OwnPresenceStatus::Online;
        base_shell.pad_present = true;
        base_shell.pad_name = "Xbox Wireless Controller";
        base_shell.last_played = all_tiles[0];
        base_shell.has_last_played = true;
        base_shell.cloud_count = 120;
        base_shell.console_count = 3;
        base_shell.portable_shell = portable;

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
             false, ui::Icon::Signal, screens::kGroupAudioVideo, 0, SettingsState::kBitrateCount},
            {"Video codec", "Compatibility",
             "Auto and Higher quality negotiate H.264 High or Main on modern hardware with Baseline fallback. Compatibility forces Baseline.", false,
             ui::Icon::Display, screens::kGroupAudioVideo, 0, 3},
            {"Aspect ratio", "Fit (16:9)",
             "Fit (16:9) preserves the original aspect ratio with black bars on ultrawide phones and tablets. Stretch fills the entire display.", false,
             ui::Icon::Display, screens::kGroupAudioVideo, -1, 0},
            {"Audio buffer", "100 ms", "Raise it if you hear crackles; lower means less audio delay.", false,
             ui::Icon::Audio, screens::kGroupAudioVideo, 1, 5},
            {"Stream language", "System", "Language hint sent to the game stream.", false, ui::Icon::Globe,
             screens::kGroupStreaming, 0, 11},
            {"Performance overlay", "Compact",
             "Shows live frame rate, ping, bitrate and packet loss during gameplay. Compact shows a single strip; Detailed adds decode latency, jitter, codec and region.",
             false, ui::Icon::Gauge, screens::kGroupStreaming, 1, 3},
            {"Cloud region", "Auto (weu)",
             "Choose a cloud server region; Auto uses the closest region. Applies after refresh or next launch.",
             false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0},
            {"Bypass region lock", "Off",
             "Spoofs the Xbox Cloud Gaming login location with a supported country's IP address. Use at your own risk, like a VPN. Applies after refresh or next launch.",
             false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0},
            {"Prefer IPv6", "Off", "Try IPv6 server candidates first; IPv4 candidates stay available as fallback.",
             false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0, true},
            {"UI animations", "Auto (Full)",
             "Auto uses Full XDS spring curves on modern TVs and Reduced motion on legacy TVs.", false,
             ui::Icon::Display, screens::kGroupStreaming, 0, 4},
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
            {"Previous versions", "Open",
             "Browse older releases if a newer version has issues on your device. OpenXCloud never downloads or installs packages automatically.",
             true, ui::Icon::Reset, screens::kGroupAccount, -1, 0},
            {"Language", "Auto",
             "Language used for the app interface. Auto follows your TV system language.",
             false, ui::Icon::Globe, screens::kGroupAccount, 0, 10},
            {"High contrast", "Off",
             "Increases border, muted text and focus ring contrast.",
             false, ui::Icon::Display, screens::kGroupAccount, -1, 0, true},
            {"Text size", "Normal",
             "Increases UI text size for easier reading from the couch.",
             false, ui::Icon::Display, screens::kGroupAccount, 0, 3},
            {"Diagnostics", "Open",
             "Show sanitized device, version and last error details for troubleshooting. No personal or account data is included.",
             true, ui::Icon::Info, screens::kGroupAccount, -1, 0},
            {"Restore defaults", "Reset", "Reset all settings to their recommended values.", true, ui::Icon::Reset,
             screens::kGroupAccount, -1, 0},
            {"Sign out", "Sign out", "Remove your Microsoft account from this TV.", true, ui::Icon::SignOut,
             screens::kGroupAccount, -1, 0}};

        screens::PairState base_pair;
        base_pair.devices = {{"DualSense Wireless Controller", "AA:BB:CC:DD:EE:FF", false, false, 0}};
        base_pair.paired = {{"Xbox Wireless Controller", "11:22:33:44:55:66", true, true, 0}};
        base_pair.show_back_button = portable;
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
        shots.push_back({"home-loading", [&] {
            screens::Home h = base_home;
            h.loading = true;
            screens::home(ui, h, base_shell, false, nullptr, 0.35);
        }});
        shots.push_back({"library-loading", [&] {
            screens::LibraryState l = base_library;
            l.loading = true;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh, false, nullptr, 0.35);
        }});
        shots.push_back({"search-loading", [&] {
            screens::LibraryState l = base_library;
            l.search_mode = true;
            l.loading = true;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kSearch;
            screens::library(ui, l, sh, false, nullptr, 0.35);
        }});
        shots.push_back({"consoles-loading", [&] {
            screens::ConsolesState c = base_consoles;
            c.loading = true;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kConsoles;
            screens::consoles(ui, c, sh, false, nullptr, 0.35);
        }});
        shots.push_back({"game-detail-loading", [&] {
            screens::GameDetailState d;
            d.loading = true;
            screens::game_detail(ui, d, nullptr, 0.35, &base_shell);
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
            sh.overlay_focus = 3;  // Settings when single account + Add account
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-profile-appear-offline", [&] {
            screens::Shell sh = base_shell;
            sh.own_presence = OwnPresenceStatus::AppearOffline;
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = 3;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-profile-appear-offline-de", [&] {
            i18n::set_language("de");
            screens::Shell sh = base_shell;
            sh.own_presence = OwnPresenceStatus::AppearOffline;
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = 3;
            screens::home(ui, base_home, sh);
            i18n::set_language("en");
        }});
        shots.push_back({"home-profile-appear-offline-ru", [&] {
            i18n::set_language("ru");
            screens::Shell sh = base_shell;
            sh.own_presence = OwnPresenceStatus::AppearOffline;
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = 3;
            screens::home(ui, base_home, sh);
            i18n::set_language("en");
        }});
        shots.push_back({"home-profile-unknown", [&] {
            screens::Shell sh = base_shell;
            sh.own_presence = OwnPresenceStatus::Unknown;
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = 3;
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-guide-appear-offline-de", [&] {
            i18n::set_language("de");
            screens::Shell sh = base_shell;
            sh.own_presence = OwnPresenceStatus::AppearOffline;
            sh.overlay = screens::Overlay::Guide;
            sh.overlay_focus = screens::guide_focus::kProfile;
            screens::home(ui, base_home, sh);
            i18n::set_language("en");
        }});
        shots.push_back({"home-profile-multi", [&] {
            screens::Shell sh = base_shell;
            sh.other_accounts = {
                {"player-two", "AlexRiver", "Alex River"},
                {"player-three", "SamK#4821", "Sam K"},
                {"player-four", "GuestPlayer", "Guest Player"},
            };
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = 0;  // First switchable household account
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-profile-multi-scroll-de", [&] {
            i18n::set_language("de");
            screens::Shell sh = base_shell;
            sh.other_accounts = {
                {"acct-1", "HouseholdMemberOne#1001", "Household Member One"},
                {"acct-2", "PlayerTwoLongGamertag#2002", "Player Two"},
                {"acct-3", "LivingRoomGuest#3003", "Living Room Guest"},
                {"acct-4", "FamilyProfileFour", "Family Profile Four"},
                {"acct-5", "KidsAccountFive", "Kids Account Five"},
            };
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = 0;
            screens::home(ui, base_home, sh);
            i18n::set_language("en");
        }});
        shots.push_back({"home-profile-multi-ru", [&] {
            i18n::set_language("ru");
            screens::Shell sh = base_shell;
            sh.other_accounts = {
                {"acct-1", "PlayerTwo", "Player Two"},
                {"acct-2", "PlayerThree", "Player Three"},
            };
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = 2;  // Add account
            screens::home(ui, base_home, sh);
            i18n::set_language("en");
        }});
        shots.push_back({"signin-add-account", [&] {
            screens::SignIn s;
            s.uri = "https://www.microsoft.com/link";
            s.code = "ABCD-EFGH";
            s.seconds_left = 742;
            s.can_cancel = true;
            screens::sign_in(ui, s, 0.25);
        }});
        shots.push_back({"home-profile-long", [&] {
            screens::Shell sh = base_shell;
            sh.gamertag = "VeryLongGamertagThatNeedsEllipsis#123456";
            sh.display_name = "A Very Long Display Name That Must Fit Without Overflow";
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = 4;  // Search
            screens::home(ui, base_home, sh);
        }});
        shots.push_back({"home-profile-signout", [&] {
            screens::Shell sh = base_shell;
            sh.overlay = screens::Overlay::Profile;
            sh.overlay_focus = 5;  // Sign out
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
            sh.show_back_button = portable;
            screens::library(ui, base_library, sh);
        }});
        shots.push_back({"library-de", [&] {
            i18n::set_language("de");
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            sh.show_back_button = portable;
            auto l = base_library;
            l.filters = catalog_filter::kGamePass | catalog_filter::kCloudPlayable | catalog_filter::kFavorites;
            screens::library(ui, l, sh);
            i18n::set_language("en");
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
        shots.push_back({"library-favorites", [&] {
            auto l = base_library;
            l.filters = catalog_filter::kFavorites;
            l.sort = LibrarySort::FavoritesFirst;
            l.titles = {all_tiles[0], all_tiles[2], all_tiles[12]};
            refresh_facet_counts(l);
            l.filter_cursor = 6;
            l.focus = screens::kLibraryFocusFilters;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-favorites-empty", [&] {
            auto l = base_library;
            l.filters = catalog_filter::kFavorites;
            l.titles.clear();
            refresh_facet_counts(l);
            l.filter_cursor = 6;
            l.focus = screens::kLibraryFocusFilters;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-sort-de", [&] {
            i18n::set_language("de");
            auto l = base_library;
            l.filters = catalog_filter::kGamePass | catalog_filter::kFavorites;
            l.sort = LibrarySort::FavoritesFirst;
            l.filter_cursor = 7;
            l.focus = screens::kLibraryFocusFilters;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
            i18n::set_language("en");
        }});
        shots.push_back({"library-sort-ru-large", [&] {
            i18n::set_language("ru");
            ui.set_accessibility(false, 1);
            auto l = base_library;
            l.filters = catalog_filter::kFavorites;
            l.sort = LibrarySort::FavoritesFirst;
            l.filter_cursor = 7;
            l.focus = screens::kLibraryFocusFilters;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
            ui.set_accessibility(false, 0);
            i18n::set_language("en");
        }});
        shots.push_back({"library-focus", [&] {
            auto l = base_library;
            l.focus = 10;
            l.saved_focus = 10;
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"library-recent-grouped-scroll", [&] {
            screens::LibraryState l = base_library;
            l.filters = catalog_filter::kRecent;
            l.now_epoch = 1735170000;
            l.titles.assign(all_tiles.begin(), all_tiles.begin() + 12);
            for (int i = 0; i < 7; i++) l.titles[static_cast<size_t>(i)].last_played_epoch = l.now_epoch - 3600 - i * 600;
            for (int i = 7; i < 12; i++) l.titles[static_cast<size_t>(i)].last_played_epoch = l.now_epoch - 90000 - i * 600;
            refresh_facet_counts(l);
            l.focus = 8;  // idx 7 (first Yesterday tile)
            l.saved_focus = 8;
            l.scroll_row = 1;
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
        shots.push_back({"settings-de", [&] {
            i18n::set_language("de");
            screens::SettingsState v;
            v.focus = 0;
            v.category = screens::kGroupAudioVideo;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
            i18n::set_language("en");
        }});
        shots.push_back({"settings-slider", [&] {
            screens::SettingsState v;
            v.focus = 2;
            v.category = screens::kGroupAudioVideo;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-slider-editing", [&] {
            screens::SettingsState v;
            v.focus = 2;
            v.category = screens::kGroupAudioVideo;
            v.editing = true;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-aspect-ratio", [&] {
            screens::SettingsState v;
            v.focus = 4;
            v.category = screens::kGroupAudioVideo;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-toggle", [&] {
            screens::SettingsState v;
            v.focus = 10;
            v.category = screens::kGroupStreaming;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-streaming-hud", [&] {
            screens::SettingsState v;
            v.focus = 7;
            v.category = screens::kGroupStreaming;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-categories", [&] {
            screens::SettingsState v;
            v.focus = 6;
            v.category = screens::kGroupStreaming;
            v.category_focus = true;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-input", [&] {
            screens::SettingsState v;
            v.focus = 13;
            v.category = screens::kGroupInput;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-deadzone-4pct", [&] {
            auto rows = settings_rows;
            rows[17].value = "4%";
            rows[17].value_index = 1;
            screens::SettingsState v;
            v.focus = 17;
            v.category = screens::kGroupInput;
            screens::settings(ui, rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-account", [&] {
            screens::SettingsState v;
            v.focus = 18;
            v.category = screens::kGroupAccount;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-auto", [&] {
            auto rows = settings_rows;
            rows[21].value = "On";
            screens::SettingsState v;
            v.focus = 21;
            v.category = screens::kGroupAccount;
            screens::settings(ui, rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-confirm", [&] {
            screens::SettingsState v;
            v.focus = 24;
            v.category = screens::kGroupAccount;
            v.confirm_action = 2;
            v.dialog_focus = 1;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-checking", [&] {
            screens::SettingsState v;
            v.focus = 18;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kChecking;
            v.update_dialog_focus = 0;
            v.update_latest_version = "0.2.10";
            screens::settings(ui, settings_rows, v, &base_home, &base_shell, 0.3);
        }});
        shots.push_back({"settings-update-up-to-date", [&] {
            screens::SettingsState v;
            v.focus = 18;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kUpToDate;
            v.update_dialog_focus = 0;
            v.update_latest_version = "0.2.1";
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-available", [&] {
            screens::SettingsState v;
            v.focus = 18;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kAvailable;
            v.update_dialog_focus = 0;
            v.update_latest_version = "0.2.10";
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-error", [&] {
            screens::SettingsState v;
            v.focus = 18;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kNetworkError;
            v.update_dialog_focus = 1;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-browser-error", [&] {
            screens::SettingsState v;
            v.focus = 18;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kBrowserError;
            v.update_dialog_focus = 0;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-update-server-error", [&] {
            screens::SettingsState v;
            v.focus = 18;
            v.category = screens::kGroupAccount;
            v.update_dialog = screens::update_dialog::kServerError;
            v.update_dialog_focus = 0;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"settings-toast", [&] {
            std::vector<std::string> toasts = {i18n::tr_format("Update {version} available", "0.2.10")};
            screens::SettingsState v;
            v.focus = 18;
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
            v.focus = 18;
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
            static const int cat_focus[] = {4, 7, 13, 18};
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
                                         rows[8].value = auto_label + " (weu)";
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
                                     rows[21].value = i18n::tr("On");
                                     screens::SettingsState v;
                                     v.focus = 21;
                                     v.category = screens::kGroupAccount;
                                     screens::settings(ui, rows, v, &base_home, &base_shell);
                                     i18n::set_language("en");
                                 }});
                shots.push_back({std::string("settings-update-available-") + locale, [&, locale] {
                                     i18n::set_language(locale);
                                     screens::SettingsState v;
                                     v.focus = 18;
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
            p.connected = {"Xbox Wireless Controller", "Xbox Wireless Controller",
                           "DualSense Wireless Controller"};
            p.last_button = "Cross";
            p.last_button_row = 2;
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
            screens::Shell sh = base_shell;
            sh.show_back_button = portable;
            screens::game_detail(ui, d, nullptr, 0.0, &sh);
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
            screens::game_detail(ui, d, nullptr, 0.0, &base_shell);
        }});
        shots.push_back({"game-detail-favorited", [&] {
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
            d.tile.favorite = true;
            d.focus = screens::detail_focus::kFavorite;
            d.pad_present = true;
            d.hint_pad = true;
            screens::game_detail(ui, d, nullptr, 0.0, &base_shell);
            screens::toast_overlay(ui, {i18n::tr("Added to Favorites")});
        }});
        shots.push_back({"game-detail-favorited-de", [&] {
            i18n::set_language("de");
            screens::GameDetailState d;
            d.tile = all_tiles[0];
            d.tile.name = "Sea of Thieves";
            d.tile.publisher = "Xbox Game Studios";
            d.tile.genre = "Action & Adventure";
            d.tile.age_rating = "USK 12";
            d.tile.supported_language_count = 14;
            d.tile.badges.game_pass = true;
            d.tile.badges.cloud_playable = true;
            d.tile.favorite = true;
            d.focus = screens::detail_focus::kFavorite;
            screens::game_detail(ui, d, nullptr, 0.0, &base_shell);
            i18n::set_language("en");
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
            ctx.progress = 0.62f;
            ctx.step_index = 3;
            ctx.step_count = 5;
            ctx.guide_focused = true;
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
            ctx.remaining_playtime_seconds = 300;
            ctx.guide_focused = true;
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
            ctx.guide_focused = true;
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
            screens::SignIn s{"https://www.microsoft.com/link", "ABCD1234", 872, ""};
            s.portable_form_factor = portable;
            s.can_cancel = portable;
            s.can_open_browser = portable;
            screens::sign_in(ui, s, 0.3);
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

        shots.push_back({"home-guide-achievements-loading", [&] {
            screens::Shell sh = base_shell;
            sh.overlay = screens::Overlay::Guide;
            sh.guide_tab = screens::guide_tab::kAchievements;
            sh.social.achievements_loading = true;
            screens::home(ui, base_home, sh, false, nullptr, 0.35);
        }});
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
            screens::stream_menu(ui, 1, false, false, "Sea of Thieves", true, 0, 1, 2640,
                                 screens::guide_tab::kPrimary, &base_social, &base_social.achievements[0]);
        }});
        shots.push_back({"update-available-qr", [&] {
            screens::SettingsState v;
            v.focus = 18;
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
            screens::Shell sh = base_shell;
            sh.show_back_button = portable;
            screens::game_detail(ui, d, nullptr, 0.0, &sh);
        }});

        shots.push_back({"stream-menu", [&] {
            screens::stream_menu(ui, 1, false, false, "Sea of Thieves", true, 0, 1, 0,
                                 screens::guide_tab::kPrimary, nullptr, nullptr, 2);
        }});
        shots.push_back({"stream-menu-coop-pending", [&] {
            screens::stream_menu(ui, 5, true, true, "Sea of Thieves", true, 0, 1, 0,
                                 screens::guide_tab::kPrimary, nullptr, nullptr, 1);
        }});
        shots.push_back({"stream-menu-confirm", [&] {
            screens::stream_menu(ui, 2, false, false, "Sea of Thieves", true, 1, 1);
        }});
        shots.push_back({"stream-menu-quit-confirm", [&] {
            screens::stream_menu(ui, 6, false, false, "Sea of Thieves", true, 2, 1);
        }});
        shots.push_back({"stream-menu-remote", [&] {
            screens::stream_menu(ui, 1, false, false, "Living Room", false, 0, 1, 0,
                                 screens::guide_tab::kPrimary, nullptr, &base_social.achievements[0], 1);
        }});
        shots.push_back({"stream-menu-remote-disconnect-confirm", [&] {
            screens::stream_menu(ui, 2, false, false, "Living Room", false, 1, 1);
        }});
        shots.push_back({"stream-menu-restart-confirm", [&] {
            screens::stream_menu(ui, 6, false, false, "Living Room", false, 3, 1);
        }});
        shots.push_back({"stream-hint", [&] {
            clear_transparent(ui);
            screens::stream_hint(ui, "Hold View + Menu for Guide");
        }});
        shots.push_back({"home-xlarge", [&] {
            ui.set_accessibility(false, 2);
            screens::home(ui, base_home, base_shell);
            ui.set_accessibility(false, 0);
        }});
        shots.push_back({"library-xlarge-de", [&] {
            i18n::set_language("de");
            ui.set_accessibility(false, 2);
            screens::Shell sh = base_shell;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, base_library, sh);
            ui.set_accessibility(false, 0);
            i18n::set_language("en");
        }});
        shots.push_back({"detail-xlarge", [&] {
            ui.set_accessibility(false, 2);
            screens::GameDetailState d;
            d.tile = all_tiles[0];
            d.tile.name = "Sea of Thieves";
            d.tile.publisher = "Xbox Game Studios";
            d.tile.genre = "Action & Adventure";
            d.tile.age_rating = "PEGI 12";
            d.tile.description =
                "Set sail in a shared-world pirate adventure filled with treasure voyages and naval battles.";
            d.tile.badges.game_pass = true;
            d.tile.badges.cloud_playable = true;
            d.total_playtime_minutes = 750;
            d.now_epoch = 1735170000;
            d.focus = screens::detail_focus::kPlay;
            d.pad_present = true;
            d.hint_pad = true;
            screens::game_detail(ui, d, nullptr, 0.0, &base_shell);
            ui.set_accessibility(false, 0);
        }});
        shots.push_back({"settings-xlarge-ru", [&] {
            i18n::set_language("ru");
            ui.set_accessibility(false, 2);
            auto rows = settings_rows;
            rows[22].value = "Extra large";
            rows[22].value_index = 2;
            screens::SettingsState v;
            v.focus = 22;
            v.category = screens::kGroupAccount;
            screens::settings(ui, rows, v, &base_home, &base_shell);
            ui.set_accessibility(false, 0);
            i18n::set_language("en");
        }});
        shots.push_back({"stream-menu-remote-xlarge-de", [&] {
            i18n::set_language("de");
            ui.set_accessibility(false, 2);
            screens::stream_menu(ui, 1, true, true, "Wohnzimmer Xbox", false, 0, 1, 0,
                                 screens::guide_tab::kPrimary, nullptr, &base_social.achievements[0], 2);
            ui.set_accessibility(false, 0);
            i18n::set_language("en");
        }});
        shots.push_back({"stream-hud-compact", [&] {
            ui.image_cover(all_tiles[0].hero_art, 0, 0, ui.width(), ui.height());
            StreamStats st;
            st.delivered_resolution_valid = true;
            st.delivered_width = 1920;
            st.delivered_height = 1080;
            st.rtt_valid = true;
            st.rtt_ms = 22;
            st.window.packets = 600;
            st.window.arrival_packets = 600;
            st.window.loss_permille = 2;
            st.window.jitter_ms = 3;
            const auto hud = application::format_stream_hud(st, 10.0, 60.0, 1, 14800.0);
            screens::stream_hud(ui, hud);
        }});
        shots.push_back({"stream-hud-detailed", [&] {
            ui.image_cover(all_tiles[0].hero_art, 0, 0, ui.width(), ui.height());
            StreamStats st;
            st.delivered_resolution_valid = true;
            st.delivered_width = 1920;
            st.delivered_height = 1080;
            st.rtt_valid = true;
            st.rtt_ms = 24;
            st.window.packets = 600;
            st.window.arrival_packets = 600;
            st.window.loss_permille = 15;  // 1.5% warning highlight
            st.window.jitter_ms = 4;
            st.video_feed.last_us = 3400;
            st.video_codec = "H.264 Main";
            st.region = "weu";
            st.backend = "ndl-webos5";
            const auto hud = application::format_stream_hud(st, 10.0, 59.8, 2, 15200.0);
            screens::stream_hud(ui, hud);
        }});

        // ---- Wireless Phone Controller previews (TV receiver + Phone portrait/landscape sender) ---
        auto make_tv_companion_settings_rows = [&]() {
            auto rows = settings_rows;
            // Insert Allow phone controllers + Pair phone controller in kGroupInput right after Controllers.
            size_t insert_at = rows.size();
            for (size_t i = 0; i < rows.size(); ++i) {
                if (rows[i].group == screens::kGroupInput) {
                    insert_at = i + 1;
                    break;
                }
            }
            rows.insert(
                rows.begin() + static_cast<std::ptrdiff_t>(insert_at),
                {{"Allow phone controllers", "On",
                  "Allow paired phones and tablets on your local network to connect as wireless controllers.",
                  false, ui::Icon::Controller, screens::kGroupInput, -1, 0, true},
                 {"Pair phone controller", i18n::tr_count("{n} paired", 2),
                  "Show a pairing PIN and QR code to link a phone or tablet as a wireless controller.",
                  true, ui::Icon::Controller, screens::kGroupInput, -1, 0}});
            return rows;
        };
        auto make_tv_pair_state = [&]() {
            screens::TvCompanionPairState p;
            p.open = true;
            p.receiver_active = true;
            p.tv_label = "OpenXCloud TV (webOS)";
            p.host = "192.168.1.42";
            p.tcp_port = 47961;
            p.pin = "482917";
            p.qr_uri = "openxcloud-cast://v1?h=192.168.1.42&p=47961&id=0123456789abcdef&"
                       "pin=482917&fp=a1b2c3d4e5f60718";
            p.expires_in_s = 174;
            p.paired_count = 2;
            p.focus = 2;
            return p;
        };
        auto make_cast_modal_picker = [&]() {
            screens::CastModalState c;
            c.open = true;
            c.view = screens::CastModalView::Picker;
            c.paired = {
                {"0123456789abcdef", "OpenXCloud TV (webOS)", "192.168.1.42", 47961, true, false,
                 companion::caps::kController},
            };
            c.discovered = {
                {"fedcba9876543210", "OpenXCloud TV (Android TV)", "192.168.1.58", 47961, true,
                 true, companion::caps::kController},
                {"1122334455667788", "Bedroom TV (webOS)", "192.168.1.73", 47961, true, false,
                 companion::caps::kController},
            };
            c.focus = 0;
            c.peer_subfocus = 0;
            return c;
        };

        auto find_row_index = [](const std::vector<screens::SettingRow> &rows, const char *label) {
            for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
                if (rows[static_cast<size_t>(i)].label == label) return i;
            }
            return 0;
        };

        shots.push_back({"settings-companion-tv", [&] {
            auto rows = make_tv_companion_settings_rows();
            screens::SettingsState v;
            v.category = screens::kGroupInput;
            v.focus = find_row_index(rows, "Allow phone controllers");
            screens::settings(ui, rows, v, &base_home, &base_shell);
        }});
        shots.push_back({"tv-companion-pair-modal", [&] {
            auto rows = make_tv_companion_settings_rows();
            screens::SettingsState v;
            v.category = screens::kGroupInput;
            v.focus = find_row_index(rows, "Pair phone controller");
            screens::settings(ui, rows, v, &base_home, &base_shell);
            screens::companion_tv_pair_modal(ui, make_tv_pair_state(), 0.2);
        }});
        shots.push_back({"tv-companion-pair-modal-de", [&] {
            i18n::set_language("de");
            auto rows = make_tv_companion_settings_rows();
            screens::SettingsState v;
            v.category = screens::kGroupInput;
            v.focus = find_row_index(rows, "Pair phone controller");
            screens::settings(ui, rows, v, &base_home, &base_shell);
            screens::companion_tv_pair_modal(ui, make_tv_pair_state(), 0.2);
            i18n::set_language("en");
        }});
        shots.push_back({"tv-companion-pair-modal-ru-large", [&] {
            i18n::set_language("ru");
            ui.set_accessibility(false, 1);
            auto rows = make_tv_companion_settings_rows();
            screens::SettingsState v;
            v.category = screens::kGroupInput;
            v.focus = find_row_index(rows, "Pair phone controller");
            screens::settings(ui, rows, v, &base_home, &base_shell);
            screens::companion_tv_pair_modal(ui, make_tv_pair_state(), 0.2);
            ui.set_accessibility(false, 0);
            i18n::set_language("en");
        }});
        shots.push_back({"pair-phone-controller", [&] {
            screens::PairState p;
            p.can_pair = false;
            p.pad_present = true;
            p.pad_name = "Xbox Wireless Controller";
            p.show_back_button = portable;
            p.supports_phone_controller = true;
            p.phone_controller_paired_count = 1;
            screens::pairing(ui, p, false);
        }});
        shots.push_back({"cast-modal-discovered", [&] {
            screens::Shell sh = base_shell;
            sh.portable_shell = portable;
            screens::home(ui, base_home, sh);
            screens::companion_cast_modal(ui, make_cast_modal_picker(), 0.4);
        }});
        shots.push_back({"cast-picker-controller", [&] {
            screens::Shell sh = base_shell;
            sh.portable_shell = portable;
            screens::home(ui, base_home, sh);
            screens::CastModalState c = make_cast_modal_picker();
            c.peer_subfocus = 0;  // Highlight [Use as controller] in the 2-button paired card bar.
            screens::companion_cast_modal(ui, c, 0.4);
        }});
        shots.push_back({"companion-controller-mode", [&] {
            screens::CompanionControllerView cv;
            cv.tv_label = "OpenXCloud TV (webOS)";
            cv.confirm_open = false;
            screens::companion_controller_surface(ui, cv);
            android::AndroidTouchGamepad pad(static_cast<float>(out_w) / static_cast<float>(out_h));
            pad.set_collapse_enabled(false);
            pad.set_visibility(android::TouchVisibility::Visible);
            android::AndroidTouchOverlay overlay;
            overlay.render(ren, pad);
        }});
        shots.push_back({"external-display-controller", [&] {
            screens::ExternalDisplayControllerView ev;
            ev.title = "Halo Infinite";
            screens::external_display_controller_surface(ui, ev);
            android::AndroidTouchGamepad pad(static_cast<float>(out_w) / static_cast<float>(out_h));
            pad.set_collapse_enabled(false);
            pad.set_visibility(android::TouchVisibility::Visible);
            android::AndroidTouchOverlay overlay;
            overlay.render(ren, pad);
        }});
        shots.push_back({"google-cast-picker", [&] {
            screens::Shell sh = base_shell;
            sh.portable_shell = portable;
            sh.show_back_button = portable;
            screens::GameDetailState d;
            d.tile = all_tiles[2];
            d.tile.name = "Halo Infinite";
            d.tile.publisher = "Xbox Game Studios";
            d.tile.genre = "Shooter";
            d.tile.age_rating = "PEGI 16";
            d.tile.badges.game_pass = true;
            d.tile.badges.cloud_playable = true;
            d.supports_google_cast = portable;
            d.focus = screens::detail_focus::kCast;
            screens::game_detail(ui, d, nullptr, 0.0, &sh);

            screens::GoogleCastModalState m;
            m.open = true;
            m.scanning = false;
            m.app_id_configured = true;
            m.supports_external_display_settings = true;
            m.target_title = "Halo Infinite";
            cast::CastDevice d1;
            d1.id = "nest-hub-1";
            d1.friendly_name = "Nest Hub";
            d1.model_name = "Google Nest Hub";
            d1.ip = "192.168.1.42";
            d1.port = 8009;
            d1.capabilities = cast::caps::kVideoOut;
            cast::CastDevice d2;
            d2.id = "living-room-tv";
            d2.friendly_name = "Living Room TV";
            d2.model_name = "Chromecast with Google TV";
            d2.ip = "192.168.1.55";
            d2.port = 8009;
            d2.capabilities = cast::caps::kVideoOut;
            m.devices = {d1, d2};
            m.focus = 0;
            screens::google_cast_picker_modal(ui, m, 0.4);
        }});
        shots.push_back({"google-cast-controller", [&] {
            screens::GoogleCastControllerView gv;
            gv.device_name = "Nest Hub";
            gv.title = "Halo Infinite";
            gv.input_route = cast::CastInputRoute::LocalUdp;
            gv.confirm_open = false;
            screens::google_cast_controller_surface(ui, gv);
            android::AndroidTouchGamepad pad(static_cast<float>(out_w) / static_cast<float>(out_h));
            pad.set_collapse_enabled(false);
            pad.set_visibility(android::TouchVisibility::Visible);
            android::AndroidTouchOverlay overlay;
            overlay.render(ren, pad);
        }});
        shots.push_back({"cast-allow-popup", [&] {
            screens::home(ui, base_home, base_shell);
            screens::TvApprovalModalState a;
            a.open = true;
            a.request_id = "0123456789abcdef0123456789abcdef";
            a.device_name = "Pixel 9";
            a.match_code = "4821";
            a.expires_in_s = 28;
            a.focus = 0;
            screens::companion_tv_approval_modal(ui, a, 0.2);
        }});
        shots.push_back({"cast-waiting-tv", [&] {
            screens::Shell sh = base_shell;
            sh.portable_shell = portable;
            screens::home(ui, base_home, sh);
            screens::CastModalState c;
            c.open = true;
            c.view = screens::CastModalView::WaitingApproval;
            c.busy = true;
            c.target_tv_id = "0123456789abcdef";
            c.target_label = "OpenXCloud TV (webOS)";
            c.host_input = "192.168.1.42:47961";
            c.approval_code = "4821";
            c.approval_expires_in_s = 28;
            c.approval_focus = 0;
            screens::companion_cast_modal(ui, c, 0.4);
        }});
        shots.push_back({"cast-modal-pin-entry", [&] {
            screens::Shell sh = base_shell;
            sh.portable_shell = portable;
            screens::home(ui, base_home, sh);
            screens::CastModalState c;
            c.open = true;
            c.view = screens::CastModalView::PinEntry;
            c.target_tv_id = "0123456789abcdef";
            c.target_label = "OpenXCloud TV (webOS)";
            c.host_input = "192.168.1.42:47961";
            c.pin_input = "4829";
            c.key_focus = 0;
            screens::companion_cast_modal(ui, c, 0.4);
        }});
        shots.push_back({"cast-modal-manual-ip", [&] {
            screens::Shell sh = base_shell;
            sh.portable_shell = portable;
            screens::home(ui, base_home, sh);
            screens::CastModalState c;
            c.open = true;
            c.view = screens::CastModalView::ManualIp;
            c.host_input = "192.168.1.42:47961";
            c.pin_input = "482";
            c.editing_host = true;
            c.key_focus = 1;
            screens::companion_cast_modal(ui, c, 0.4);
        }});
        shots.push_back({"library-touch-scrolled", [&] {
            screens::LibraryState l = base_library;
            l.filters = catalog_filter::kAll;
            l.focus = 1;
            l.scroll_px = 420;
            l.scroll_row = 1;
            l.touch_scroll_active = true;
            screens::Shell sh = base_shell;
            sh.portable_shell = portable;
            sh.show_back_button = portable;
            sh.header_cursor = screens::shell_focus::kLibrary;
            screens::library(ui, l, sh);
        }});
        shots.push_back({"detail-touch-scrolled", [&] {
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
                "and legendary tales across an expansive ocean sandbox. Team up with friends or venture "
                "solo through cursed fortresses, dynamic storms, sunken shrines, and high-stakes voyages "
                "where every horizon holds another unforgettable encounter on the open seas. "
                "Customize your ship, build your reputation with trading companies, uncover ancient vaults, "
                "and battle rival crews, skeleton fleets, and the fearsome Kraken across seasonal story "
                "campaigns with cross-play and cloud saves across console, PC, and portable devices.";
            d.tile.badges.game_pass = true;
            d.tile.badges.owned = true;
            d.tile.badges.cloud_playable = true;
            d.tile.capabilities.optimized_nextgen = true;
            d.tile.capabilities.smart_delivery = true;
            d.tile.capabilities.achievements = true;
            d.tile.capabilities.cloud_saves = true;
            d.tile.capabilities.mouse_keyboard = true;
            d.tile.capabilities.touch_controls = true;
            d.total_playtime_minutes = 750;
            d.now_epoch = 1735170000;
            d.focus = screens::detail_focus::kPlay;
            const auto dm = screens::detail_scroll_metrics(ui, d);
            d.scroll_px = dm.max_scroll_px > 0 ? dm.max_scroll_px : 0;
            screens::Shell sh = base_shell;
            sh.portable_shell = portable;
            sh.show_back_button = portable;
            screens::game_detail(ui, d, nullptr, 0.0, &sh);
        }});
        shots.push_back({"settings-account-touch-scrolled", [&] {
            screens::SettingsState v;
            v.category = screens::kGroupAccount;
            v.category_focus = true;
            v.focus = 0;
            for (int i = 0; i < static_cast<int>(settings_rows.size()); ++i) {
                if (settings_rows[static_cast<size_t>(i)].group == screens::kGroupAccount) {
                    v.focus = i;
                    break;
                }
            }
            const auto sm = screens::settings_scroll_metrics(ui, settings_rows, v.category, v.focus);
            v.scroll_px = sm.max_scroll_px;
            v.touch_scroll_active = true;
            screens::settings(ui, settings_rows, v, &base_home, &base_shell);
        }});

        for (auto &[name, draw] : shots) {
            if (!only_shots.empty() &&
                std::find(only_shots.begin(), only_shots.end(), name) == only_shots.end()) {
                continue;
            }
            SDL_SetRenderDrawColor(ren, 5, 7, 12, 255);
            SDL_RenderClear(ren);
            draw();
            if (name.rfind("boot-intro-", 0) != 0) screens::preview_watermark(ui);
            SDL_RenderPresent(ren);
            std::string path = std::string(pos[1]) + "/" + name + ".bmp";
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
