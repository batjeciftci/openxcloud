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

#include "adapters/ui/sdl/screens.hpp"
#include "core/application/hud_format.hpp"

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
    bool small = getenv("XS_PREVIEW_720") != nullptr;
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
        if (argc > 3) {
            std::string bytes = read_file(argv[3]);
            if (!bytes.empty()) avatar = ui.load_image(bytes, true);
        }
        if (argc > 4) {
            std::string bytes = read_file(argv[4]);
            if (!bytes.empty()) logo = ui.load_image(bytes, false);
        }
        screens::set_logo(logo);

        std::vector<SDL_Texture *> art;
        if (argc > 5) {
            for (int i = 0; i < 10; i++) {
                std::string bytes = read_file(std::string(argv[5]) + "/art" + std::to_string(i) + ".png");
                art.push_back(bytes.empty() ? nullptr : ui.load_image(bytes, false));
            }
        }

        screens::Home home;
        home.gamertag = "Player#1234";
        home.real_name = "Alex Example";
        home.display_name = "Alex";
        home.avatar = avatar;
        home.consoles = {{"Living Room", "XboxSeriesX", ConsoleStatus::Online},
                         {"Bedroom", "XboxOneS", ConsoleStatus::Standby},
                         {"Example", "XboxSeriesX", ConsoleStatus::Offline}};
        home.titles.resize(10);
        for (int i = 0; i < 10; i++) {
            home.titles[i].game_id = "TITLE" + std::to_string(i);
            home.titles[i].name = "Sample Game " + std::to_string(i + 1);
            home.titles[i].meta_loaded = true;
            home.titles[i].art = i < static_cast<int>(art.size()) ? art[size_t(i)] : nullptr;
            home.titles[i].badges.game_pass = (i % 3) == 0;
            home.titles[i].badges.owned = (i % 3) == 1;
            home.titles[i].badges.free_to_play = (i % 4) == 3;
            home.titles[i].badges.early_access = (i == 5);
        }
        home.total_titles = 120;
        home.filter_counts[0] = 10;
        home.filter_counts[1] = 120;
        home.filter_counts[2] = 46;
        home.filter_counts[3] = 12;
        home.filter_counts[4] = 18;
        home.focus = 1;

        std::vector<screens::SettingRow> settings_rows = {
            {"Video quality", "Auto (1080p)", "Auto picks 1080p on newer TVs and 720p on webOS 4. 1080p HQ requests the Tizen profile; some Xbox 360 titles may not support it.", false, ui::Icon::Display},
            {"Frame rate", "Auto (60 fps)", "Auto uses this TV's maximum decoder rate: 60 fps on webOS 5+, 30 fps on webOS 4.", false, ui::Icon::Gauge},
            {"Maximum bitrate", "Auto", "Auto uses up to 20 Mbit/s for capable 1080p60 (Wi-Fi starts at 15 and ramps when clean; Ethernet starts at 20), keeps 15 Mbit/s Ethernet / 12 Mbit/s Wi-Fi on legacy 720p30, and adapts to loss or stalls. Explicit caps win; Ethernet is recommended if Wi-Fi stutters.", false, ui::Icon::Signal},
            {"Video codec", "Auto", "Auto offers H.264 Main for 60 fps with Baseline fallback. Compatibility forces Baseline.", false, ui::Icon::Display},
            {"Audio buffer", "40 ms", "Raise it if you hear crackles; lower means less audio delay.", false, ui::Icon::Audio},
            {"Stream language", "System", "Language hint sent to the game stream.", false, ui::Icon::Globe},
            {"Cloud region", "Auto (weu)", "Choose a cloud server region; Auto uses the closest region. Applies after refresh or next launch.", false, ui::Icon::Globe},
            {"Prefer IPv6", "Off", "Try IPv6 server candidates first; IPv4 candidates stay available as fallback.", false, ui::Icon::Globe},
            {"Performance HUD", "Off", "Shows live fps, bitrate, cap, ping, codec, backend, region, delivery gap, jitter, loss and module-reported video lag while streaming.", false, ui::Icon::PictureInPicture},
            {"Controllers", "Manage", "View connected controllers; pair new ones in the TV's Bluetooth settings.", true, ui::Icon::Controller},
            {"Controller layout", "Xbox standard", "Remap A/B or X/Y for streaming; PS4/PS5 controllers show PlayStation prompts automatically.", false, ui::Icon::Layout},
            {"Controller deadzone", "4%", "Ignore small stick movement near the center.", false, ui::Icon::Target},
            {"Restore defaults", "Reset", "Reset all settings to their recommended values.", true, ui::Icon::Reset},
            {"Sign out", "Sign out", "Remove your Microsoft account from this TV.", true, ui::Icon::SignOut}};

        screens::SearchState search;
        search.query = "sample";
        search.results = home.titles;
        search.key_focus = 3;
        screens::SearchState search_result = search;
        search_result.result_focus = 4;
        search_result.result_page = 0;
        screens::SearchState search_empty = search;
        search_empty.query = "xyz";
        search_empty.results.clear();

        screens::PairState pair;
        pair.devices = {{"DualSense Wireless Controller", "AA:BB:CC:DD:EE:FF", false, false, 0}};
        pair.paired = {{"Xbox Wireless Controller", "11:22:33:44:55:66", true, true, 0}};
        pair.connected = {"Xbox Wireless Controller"};
        pair.focus = 2;
        pair.status = "Select a controller and press OK / A to pair.";
        pair.info = "Bluetooth is on.";
        screens::PairState pair_confirm = pair;
        pair_confirm.confirm_unpair = true;
        pair_confirm.confirm_name = "Xbox Wireless Controller";
        pair_confirm.confirm_focus = 1;
        screens::PairState pair_tv = pair;
        pair_tv.can_pair = false;
        pair_tv.status.clear();

        const std::vector<std::string> logs = {
            "Connecting to Xbox Cloud Gaming\xE2\x80\xA6",
            "Region            west-europe",
            "Negotiated        H.264 1080p60",
            "ICE gathering     candidate pairs ready",
            "Waiting for hardware decoder keyframe",
        };

        std::vector<std::pair<std::string, std::function<void()>>> shots = {
            {"home", [&] { screens::home(ui, home); }},
            {"home-tabs-focus", [&] { auto h = home; h.focus = -2; h.tab_cursor = 1; h.filter = 2; screens::home(ui, h); }},
            {"home-search-focus", [&] { auto h = home; h.focus = -5; h.search_query = "sample"; screens::home(ui, h); }},
            {"home-hover", [&] {
                 auto h = home;
                 h.focus = 2;
                 ui.set_pointer(64 + 100, 428 + 100, true);
                 screens::home(ui, h);
                 ui.set_pointer(0, 0, false);
             }},
            {"home-exit-confirm", [&] { auto h = home; h.confirm_exit = true; h.dialog_focus = 1; screens::home(ui, h); }},
            {"home-console-focus", [&] { auto h = home; h.focus = -4; h.console_card_focus = 1; screens::home(ui, h); }},
            {"home-pad", [&] { auto h = home; h.pad_present = true; h.pad_name = "Xbox Wireless Controller"; h.hint_pad = true; screens::home(ui, h); }},
            {"home-ps", [&] {
                 auto h = home;
                 h.pad_present = true;
                 h.pad_name = "DualSense Wireless Controller";
                 h.hint_pad = true;
                 screens::set_controller_hints(true, 0);
                 screens::home(ui, h);
                 screens::set_controller_hints(false, 0);
             }},
            {"home-noconsoles", [&] { auto h = home; h.consoles.clear(); screens::home(ui, h); }},
            {"consoles", [&] { auto h = home; h.tab = 1; h.tab_cursor = 1; h.focus = 1; screens::home(ui, h); }},
            {"home-pip", [&] {
                 auto h = home;
                 h.session_active = true;
                 screens::home(ui, h, true);
                 screens::pip_overlay(ui, "Sample Game 1", true, false);
             }},
            {"home-pip-paused", [&] {
                 auto h = home;
                 h.session_active = true;
                 screens::home(ui, h, true);
                 screens::pip_overlay(ui, "Sample Game 1", false, true);
             }},
            {"home-exit-session-confirm", [&] {
                 auto h = home;
                 h.session_active = true;
                 h.confirm_exit = true;
                 h.confirm_exit_session = true;
                 screens::home(ui, h);
             }},
            {"settings", [&] { screens::settings(ui, settings_rows, 2); }},
            {"settings-pip", [&] {
                 screens::settings(ui, settings_rows, 2, false, 1, true);
                 screens::pip_overlay(ui, "Sample Game 1", true, false);
             }},
            {"settings-action", [&] { screens::settings(ui, settings_rows, 9); }},
            {"settings-codec-region", [&] { screens::settings(ui, settings_rows, 6); }},
            {"settings-confirm", [&] { screens::settings(ui, settings_rows, 13, true, 1); }},
            {"search", [&] { screens::search(ui, search); }},
            {"search-result", [&] { screens::search(ui, search_result); }},
            {"search-empty", [&] { screens::search(ui, search_empty); }},
            {"search-pip", [&] {
                 screens::search(ui, search, true);
                 screens::pip_overlay(ui, "Sample Game 1", true, false);
             }},
            {"pairing", [&] { screens::pairing(ui, pair); }},
            {"pairing-pip", [&] {
                 screens::pairing(ui, pair, true);
                 screens::pip_overlay(ui, "Sample Game 1", true, false);
             }},
            {"pairing-confirm", [&] { screens::pairing(ui, pair_confirm); }},
            {"pairing-tvsettings", [&] { screens::pairing(ui, pair_tv); }},
            {"signin", [&] { screens::sign_in(ui, {"https://www.microsoft.com/link", "ABCD1234", 872, ""}, 0.3); }},
            {"signin-wait", [&] { screens::sign_in(ui, {"", "", 0, ""}, 0.3); }},
            {"connecting", [&] { screens::busy(ui, "Connecting", "Starting the stream", 0.5); }},
            {"connecting-logs", [&] { screens::busy(ui, "Connecting", "Negotiating the session", 0.5, logs); }},
            {"error", [&] {
                 screens::error(ui, "Couldn\xE2\x80\x99t connect",
                                "Check that your console is on and connected to the internet, then try again.");
             }},
            {"error-logs", [&] {
                 screens::error(ui, "Couldn\xE2\x80\x99t connect",
                                "Check that your console is on and connected to the internet, then try again.", logs);
             }},
            {"idle", [&] { screens::idle_warning(ui, 117); }},
            {"stream-menu", [&] { screens::stream_menu(ui, 1, true, false, "Sample Game 1", true); }},
            {"stream-menu-confirm", [&] { screens::stream_menu(ui, 4, true, false, "Sample Game 1", true, 1, 1); }},
            {"stream-menu-quit-confirm", [&] { screens::stream_menu(ui, 5, true, false, "Sample Game 1", true, 2, 1); }},
            {"stream-menu-remote", [&] { screens::stream_menu(ui, 5, true, false, "Sample Game 1", false); }},
            {"stream-menu-restart-confirm", [&] {
                 screens::stream_menu(ui, 5, true, false, "Sample Game 1", false, 3, 1);
             }},
            {"stream-hint", [&] {
                 clear_transparent(ui);
                 screens::stream_hint(ui, "EXIT / hold Guide: menu");
             }},
            {"hud", [&] {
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
                 in.video_latency_us = 42000;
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
             }},
            {"log-overlay", [&] {
                 clear_transparent(ui);
                 screens::log_overlay(ui, logs);
             }},
        };

        for (auto &[name, draw] : shots) {
            SDL_SetRenderDrawColor(ren, 5, 7, 12, 255);
            SDL_RenderClear(ren);
            draw();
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

        screens::set_logo(nullptr);
        if (logo) SDL_DestroyTexture(logo);
        if (avatar) SDL_DestroyTexture(avatar);
        for (SDL_Texture *t : art)
            if (t) SDL_DestroyTexture(t);
    }

    SDL_DestroyRenderer(ren);
    SDL_FreeSurface(surf);
    return ret;
}
