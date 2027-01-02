// Host tests for pure application/domain behavior and deterministic fake ports.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "cast_config.hpp"
#include "detail_layout.hpp"
#include "fake_ports.hpp"
#include "settings_store.hpp"
#include "shell_settings.hpp"
#include "boot_intro.hpp"
#include "i18n.hpp"
#include "launch_guards.hpp"
#include "viewport_policy.hpp"
#include "application/update_check.hpp"
#include "account_switch_state.hpp"
#include "app_worker.hpp"
#include "background_write_gate.hpp"
#include "application/art_lookahead.hpp"
#include "application/background_policy.hpp"
#include "application/companion_protocol.hpp"
#include "application/catalog_use_case.hpp"
#include "application/connected_controllers.hpp"
#include "application/control_bootstrap.hpp"
#include "application/controller_input.hpp"
#include "application/diagnostic_card.hpp"
#include "application/frame_policy.hpp"
#include "application/google_cast_policy.hpp"
#include "application/guide_chord.hpp"
#include "application/stream_menu.hpp"
#include "application/stream_hud.hpp"
#include "application/library_grid_layout.hpp"
#include "application/media_policy.hpp"
#include "application/network_policy.hpp"
#include "application/account_roster_policy.hpp"
#include "application/screenshot_policy.hpp"
#include "application/runtime_events.hpp"
#include "application/navigation.hpp"
#include "application/reconnect_policy.hpp"
#include "application/spatial_navigation.hpp"
#include "domain/console.hpp"
#include "domain/feature_flags.hpp"
#include "application/preview_identity.hpp"
#include "application/session_use_case.hpp"
#include "application/settings.hpp"
#include "application/shell_focus.hpp"
#include "application/sign_in_use_case.hpp"
#include "application/social_enrichment.hpp"
#include "application/stream_profile.hpp"
#include "application/text_wrap.hpp"
#include "domain/input.hpp"
#include "ports/platform_port.hpp"

using namespace xs;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        g_checks++;                                                              \
        auto _a = (a);                                                           \
        auto _b = (b);                                                           \
        if (!(_a == _b)) {                                                       \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                        \
    } while (0)

static Game game(const char *id, const char *name, bool gp = false, bool owned = false) {
    Game g;
    g.id = id;
    g.product_id = std::string("P-") + id;
    g.name = name;
    g.entitlement.game_pass = gp;
    g.entitlement.owned = owned;
    g.cloud_playable = true;
    return g;
}

static void test_merge_and_recent() {
    Game first_a = game("A", "Alpha", true);
    first_a.cloud_playable = false;
    first_a.product_id.clear();
    Game second_a = game("B", "B", false, true);
    second_a.id = "A";
    second_a.name = "A";  // opaque fallback must not replace the descriptive first name
    second_a.product_id = "P-A";
    second_a.entitlement.free_to_play = true;
    second_a.cloud_playable = true;
    second_a.programs = {"GPULTIMATE"};
    auto merged = application::merge_games({
        {game("B", "beta"), first_a},
        {second_a, game("C", "charlie", true, true)},
    });
    CHECK_EQ(merged.size(), 3u);
    CHECK_EQ(merged[0].id, std::string("A"));
    CHECK_EQ(merged[0].name, std::string("Alpha"));
    CHECK_EQ(merged[0].product_id, std::string("P-A"));
    CHECK(merged[0].entitlement.owned);
    CHECK(merged[0].entitlement.free_to_play);
    CHECK(merged[0].entitlement.game_pass);
    CHECK(merged[0].cloud_playable);
    CHECK_EQ(merged[0].programs.size(), 1u);
    CHECK_EQ(merged[1].id, std::string("B"));
    CHECK_EQ(merged[2].id, std::string("C"));

    Game opaque = game("DUP", "DUP");
    opaque.name = "DUP";
    opaque.cloud_playable = false;
    Game named = game("DUP", "Descriptive Title", true, true);
    named.cloud_playable = true;
    auto named_merge = application::merge_games({{opaque}, {named}});
    CHECK_EQ(named_merge.size(), 1u);
    CHECK_EQ(named_merge[0].name, std::string("Descriptive Title"));
    CHECK(named_merge[0].entitlement.owned);
    CHECK(named_merge[0].entitlement.game_pass);
    CHECK(named_merge[0].cloud_playable);

    application::mark_recent(merged, {"C", "A", "missing"});
    CHECK(merged[0].recent);
    CHECK_EQ(merged[0].recent_rank, 1);
    CHECK(!merged[1].recent);
    CHECK(merged[2].recent);
    CHECK_EQ(merged[2].recent_rank, 0);
}

static void test_catalog_use_case_with_fake() {
    fake::CatalogPort port;
    port.game_pass = {game("G1", "Game One", true), game("DUP", "Duplicate from GP")};
    port.owned_and_free = {game("G2", "Game Two", false, true), game("DUP", "Duplicate from owned")};
    port.recent = {{"G2", 0}, {"G1", 1}};
    port.wait = 42;
    application::CatalogUseCase use_case(port);
    auto loaded = use_case.load_with_recent(CatalogOffering::GamePass, 10);
    CHECK(loaded.ok());
    CHECK_EQ(loaded->size(), 3u);
    // merge order sorts by name; the first scope (Game Pass) wins the duplicate.
    for (const auto &g : *loaded) {
        if (g.id == "G2") CHECK_EQ(g.recent_rank, 0);
        if (g.id == "G1") CHECK_EQ(g.recent_rank, 1);
        if (g.id == "DUP") CHECK_EQ(g.name, std::string("Duplicate from GP"));
    }
    CatalogQuery q;
    q.filters = catalog_filter::kRecent;
    auto recent = use_case.query(*loaded, q);
    CHECK_EQ(recent.size(), 2u);
    CHECK_EQ(recent[0].id, std::string("G2"));
    q.filters = catalog_filter::kGamePass;
    q.text = "game one";
    auto found = use_case.query(*loaded, q);
    CHECK_EQ(found.size(), 1u);
    CHECK_EQ(found[0].id, std::string("G1"));

    auto home_loaded = use_case.load_home(10);
    CHECK(home_loaded.ok());
    CHECK_EQ(home_loaded->size(), 3u);
    for (const auto &g : *home_loaded) {
        if (g.id == "G2") CHECK_EQ(g.recent_rank, 0);
        if (g.id == "G1") CHECK_EQ(g.recent_rank, 1);
    }

    // Owned-only account (game_pass fails, owned_and_free succeeds) keeps owned/F2P + recents.
    struct PartialCatalogPort : fake::CatalogPort {
        bool fail_gp = false;
        bool fail_owned = false;
        ports::HomeCatalogData home_catalog(int) override {
            ports::HomeCatalogData data;
            if (fail_gp) {
                data.game_pass_error = DomainError{"catalog.failed", "denied"};
            } else {
                data.game_pass_ok = true;
                data.game_pass = game_pass;
            }
            if (!fail_owned) {
                data.owned_and_free_ok = true;
                data.owned_and_free = owned_and_free;
            }
            data.recent = recent;
            return data;
        }
    };
    PartialCatalogPort partial;
    partial.game_pass = port.game_pass;
    partial.owned_and_free = port.owned_and_free;
    partial.recent = port.recent;
    partial.fail_gp = true;
    application::CatalogUseCase partial_uc(partial);
    auto f2p_home = partial_uc.load_home(10);
    CHECK(f2p_home.ok());
    CHECK_EQ(f2p_home->size(), 2u);
    for (const auto &g : *f2p_home) {
        if (g.id == "G2") CHECK_EQ(g.recent_rank, 0);
    }
    // Both offerings failing still returns failure.
    partial.fail_owned = true;
    auto both_failed = partial_uc.load_home(10);
    CHECK(!both_failed.ok());
}

static void test_filter_games_rebuilds_when_names_arrive() {
    using namespace application;
    Game g;
    g.id = "TITLE1";
    g.product_id = "PROD1";
    g.name = "TITLE1";
    std::vector<Game> titles = {g};
    CatalogQuery q;
    q.text = "halo";
    CHECK(filter_games(titles, q).empty());  // only opaque id is searchable before metadata
    titles[0].name = "Halo Infinite";
    titles[0].meta_loaded = true;
    auto found = filter_games(titles, q);
    CHECK_EQ(found.size(), 1u);
    CHECK_EQ(found[0].name, std::string("Halo Infinite"));
    q.filters = catalog_filter::kGamePass;
    CHECK(filter_games(titles, q).empty());
    titles[0].entitlement.game_pass = true;
    titles[0].cloud_playable = true;
    CHECK_EQ(filter_games(titles, q).size(), 1u);
    CHECK_EQ(std::string(console_type_display_name("UnknownConsole")), std::string("Xbox console"));
    CHECK_EQ(std::string(console_type_display_name("")), std::string("Xbox console"));
    CHECK_EQ(std::string(console_type_display_name("XboxSeriesX")), std::string("Xbox Series X"));
    CHECK_EQ(std::string(console_type_display_name("XboxOneS")), std::string("Xbox One S"));
}

static void test_filters_and_counts() {
    using namespace application;
    using namespace catalog_filter;
    std::vector<Game> games = {
        game("GPCLOUD", "Alpha", true, false),
        game("GPNOCLOUD", "Beta", true, false),
        game("FREEOWNED", "Charlie", false, true),
        game("RECENTGP", "Delta", true, false),
        game("MISSINGCLOUD", "Echo", false, false),
    };
    games[1].cloud_playable = false;
    games[2].entitlement.free_to_play = true;
    games[3].recent = true;
    games[3].recent_rank = 0;
    games[4].cloud_playable = false;
    CHECK(matches_filters(games[0], kGamePass | kCloudPlayable));
    CHECK(!matches_filters(games[1], kGamePass | kCloudPlayable));
    CHECK(!matches_filters(games[1], kCloudPlayable));
    CHECK(matches_filters(games[2], kFreeToPlay | kOwned | kCloudPlayable));
    CHECK(matches_filters(games[3], kRecent | kGamePass | kCloudPlayable));
    CHECK(matches_filters(games[0], kAll));
    CHECK(matches_filters(games[1], kAll));
    CHECK(!matches_filters(games[4], kCloudPlayable));
    CHECK(!matches_filters(games[4], kRecent));

    auto counts = filter_facet_counts(games);
    CHECK_EQ(counts.recent, 1);
    CHECK_EQ(counts.all, 5);
    CHECK_EQ(counts.game_pass, 3);
    CHECK_EQ(counts.cloud_playable, 3);
    CHECK_EQ(counts.free_to_play, 1);
    CHECK_EQ(counts.owned, 1);
    auto queried = filter_facet_counts(games, "beta");
    CHECK_EQ(queried.all, 1);
    CHECK_EQ(queried.game_pass, 1);
    CHECK_EQ(queried.cloud_playable, 0);
}

static void test_lookahead_windows() {
    auto empty = application::lookahead_window(0, 0, 6);
    CHECK(!empty.prefetch_next);
    auto first = application::lookahead_window(0, 14, 6, 2, 4);
    CHECK_EQ(first.page, 0);
    CHECK_EQ(first.current_start, 0);
    CHECK_EQ(first.current_count, 6);
    CHECK(!first.prefetch_next);
    auto near = application::lookahead_window(4, 14, 6, 2, 4);
    CHECK(near.prefetch_next);
    CHECK_EQ(near.next_start, 6);
    CHECK_EQ(near.next_count, 4);
    auto next_page = application::lookahead_window(12, 14, 6, 2, 4);
    CHECK_EQ(next_page.page, 2);
    CHECK_EQ(next_page.current_count, 2);
    CHECK_EQ(next_page.next_count, 0);
    CHECK(!next_page.prefetch_next);
    auto grid = application::lookahead_window(6, 26, 12, 6, 4);
    CHECK(grid.prefetch_next);
    CHECK_EQ(grid.next_start, 12);
    CHECK_EQ(grid.next_count, 4);
    auto grid_early = application::lookahead_window(5, 26, 12, 6, 4);
    CHECK(!grid_early.prefetch_next);
    auto tail = application::lookahead_window(24, 26, 12, 6, 4);
    CHECK_EQ(tail.next_count, 0);
    CHECK(!tail.prefetch_next);
}

static void test_vertical_grid_scroll_and_prefetch() {
    using namespace application;
    CHECK_EQ(grid_row_count(24, 6), 4);
    CHECK_EQ(grid_max_scroll_row(24, 6, 2), 2);
    CHECK_EQ(grid_scroll_row_for_focus(0, 0, 24, 6, 2), 0);
    CHECK_EQ(grid_scroll_row_for_focus(0, 6, 24, 6, 2), 0);
    CHECK_EQ(grid_scroll_row_for_focus(0, 12, 24, 6, 2), 1);
    CHECK_EQ(grid_scroll_row_for_focus(0, 18, 24, 6, 2), 2);
    CHECK_EQ(grid_scroll_row_for_focus(2, 0, 24, 6, 2), 0);
    CHECK_EQ(grid_scroll_row_for_focus(2, 23, 24, 6, 2), 2);
    CHECK_EQ(grid_vertical_focus(0, 24, 6, -1), -1);
    CHECK_EQ(grid_vertical_focus(2, 24, 6, 1), 8);
    CHECK_EQ(grid_vertical_focus(22, 26, 6, 1), 25);
    CHECK_EQ(grid_vertical_focus(23, 24, 6, 1), 23);
    auto page_down = grid_page_step(2, 24, 6, 2, 0, 1);
    CHECK_EQ(page_down.focus_index, 14);
    CHECK_EQ(page_down.scroll_row, 2);
    auto page_up = grid_page_step(14, 24, 6, 2, 2, -1);
    CHECK_EQ(page_up.focus_index, 2);
    CHECK_EQ(page_up.scroll_row, 0);
    auto top = grid_window(0, 24, 6, 2, 0, 1, 1);
    CHECK_EQ(top.first_row, 0);
    CHECK_EQ(top.start_index, 0);
    CHECK_EQ(top.end_index, 12);
    CHECK(!top.prefetch_next);
    auto near_bottom = grid_window(6, 24, 6, 2, 0, 1, 1);
    CHECK_EQ(near_bottom.first_row, 0);
    CHECK(near_bottom.prefetch_next);
    CHECK_EQ(near_bottom.next_row_start, 12);
    CHECK_EQ(near_bottom.next_row_count, 6);
    auto deep = grid_window(18, 24, 6, 2, 2, 1, 1);
    CHECK_EQ(deep.first_row, 2);
    CHECK_EQ(deep.start_index, 12);
    CHECK_EQ(deep.end_index, 24);
    CHECK(!deep.prefetch_next);
    auto keyboard = grid_window(0, 24, 6, 1, 0, 1, 1);
    CHECK(keyboard.prefetch_next);
    CHECK_EQ(keyboard.end_index, 6);
}

static void test_navigation_and_fakes() {
    CHECK_EQ(application::navigate_focus(0, 10, UiAction::Right, 5), 1);
    CHECK_EQ(application::navigate_focus(4, 10, UiAction::Down, 5), 9);
    CHECK_EQ(application::navigate_focus(0, 10, UiAction::Down, 5), 5);
    CHECK_EQ(application::navigate_focus(9, 10, UiAction::Down, 5), 9);
    CHECK_EQ(application::navigate_focus(-1, 0, UiAction::Right, 5), -1);

    fake::StoragePort storage;
    CHECK(storage.save("settings", "{}").ok());
    CHECK_EQ(*storage.load("settings"), std::optional<std::string>{"{}"});
    CHECK(storage.remove("settings").ok());
    CHECK(!storage.load("settings")->has_value());

    fake::ClockPort clock;
    clock.sleep_ms(25);
    CHECK_EQ(clock.monotonic_ms(), int64_t(25));

    fake::WindowPort window;
    CHECK(window.open({}).ok());
    window.set_gamepad_exclusive(true);
    CHECK(window.exclusive);
    window.close();
    CHECK(!window.opened);

    fake::SessionPort session;
    auto started = session.start_cloud("G1");
    CHECK(started.ok());
    CHECK_EQ(*started->game_id, std::string("G1"));
    CHECK_EQ(started->source, PlaySource::Cloud);
    CHECK(session.stop("s1").ok());
    CHECK(session.stopped);

    fake::AuthPort auth;
    CHECK(!auth.has_session());
    CHECK(!auth.restore_session().ok());
    auth.pending = {"https://example/link", "CODE", 900};
    bool shown = false;
    auto signed_in = auth.sign_in([&](const SignInRequest &r) { shown = r.code == "CODE"; }, {});
    CHECK(signed_in.ok());
    CHECK(shown);
    CHECK(auth.has_session());
    auth.sign_out();
    CHECK(!auth.has_session());
}


static void test_sign_in_and_session_use_cases() {
    fake::AuthPort auth;
    auth.pending = {"https://example/link", "CODE", 900};
    application::SignInUseCase sign_in(auth);
    CHECK(!sign_in.signed_in());
    auto restored = sign_in.restore();
    CHECK(!restored.ok());
    bool code_shown = false;
    auto profile = sign_in.sign_in([&](const SignInRequest &r) { code_shown = r.code == "CODE" && r.uri == "https://example/link"; }, {});
    CHECK(profile.ok());
    CHECK(code_shown);
    CHECK(sign_in.signed_in());
    CHECK(sign_in.has_session());
    sign_in.sign_out();
    CHECK(!sign_in.signed_in());
    CHECK(!auth.has_session());

    fake::AuthPort restored_auth;
    restored_auth.signed_in = true;
    restored_auth.user = {"Tag#1", "Tag", "Real", "pic"};
    application::SignInUseCase restore_use_case(restored_auth);
    auto session = restore_use_case.restore_session();
    CHECK(session.ok());
    CHECK(restore_use_case.signed_in());
    auto refreshed = restore_use_case.refresh_profile();
    CHECK(refreshed.ok());
    CHECK_EQ(restore_use_case.profile().gamertag, std::string("Tag#1"));
    restore_use_case.sign_out();

    fake::SessionPort sessions;
    fake::SignalingPort signaling;
    fake::TransportPort transport;
    application::SessionUseCase use_case(sessions, signaling, transport);
    ports::TransportConfig config;
    config.prefer_ipv6 = true;
    auto cloud = use_case.start_cloud("G1", config);
    CHECK(cloud.ok());
    CHECK_EQ(cloud->source, PlaySource::Cloud);
    CHECK_EQ(*cloud->game_id, std::string("G1"));
    CHECK(use_case.active());
    CHECK(transport.connected);
    auto answer = use_case.negotiate("offer");
    CHECK(answer.ok());
    CHECK_EQ(use_case.session().state, SessionState::Streaming);
    CHECK_EQ(transport.controls.size(), 1u);
    CHECK_EQ(transport.controls[0], std::string("fake-answer"));
    use_case.set_background(true);
    use_case.set_picture_in_picture(true);
    CHECK(use_case.background());
    CHECK(use_case.picture_in_picture());
    CHECK(transport.background);
    CHECK(transport.picture_in_picture);
    use_case.set_background(false);
    CHECK(!transport.background);
    use_case.set_background(true);
    CHECK(use_case.keep_alive().ok());
    CHECK(use_case.stop().ok());
    CHECK(!use_case.active());
    CHECK(!use_case.background());
    CHECK(!use_case.picture_in_picture());
    CHECK(!transport.background);
    CHECK(!transport.picture_in_picture);
    CHECK(sessions.stopped);
    CHECK(!transport.connected);

    use_case.set_background(true);
    use_case.set_picture_in_picture(true);
    auto console = use_case.start_console("C1", config);
    CHECK(console.ok());
    CHECK(!transport.background);
    CHECK(!transport.picture_in_picture);
    CHECK_EQ(console->source, PlaySource::Console);
    CHECK_EQ(*console->console_id, std::string("C1"));
}

namespace {

class RecordingSessionPort : public ports::SessionPort {
public:
    explicit RecordingSessionPort(std::vector<std::string> &events) : events_(events) {}
    std::vector<std::string> stopped_ids;
    std::vector<bool> stopped_delete_flags;
    int start_calls = 0;
    std::optional<DomainError> start_error;
    std::optional<DomainError> stop_error;

    Result<Session> start_cloud(const GameId &game_id) override {
        events_.push_back("session.start_cloud:" + game_id);
        start_calls++;
        if (start_error) return Result<Session>::failure(*start_error);
        return Session{"cloud-" + game_id, "fake-host", PlaySource::Cloud, game_id,
                       std::nullopt, SessionState::Starting, {}};
    }
    Result<Session> start_console(const ConsoleId &console_id) override {
        events_.push_back("session.start_console:" + console_id);
        start_calls++;
        if (start_error) return Result<Session>::failure(*start_error);
        return Session{"console-" + console_id, "fake-host", PlaySource::Console, std::nullopt,
                       console_id, SessionState::Starting, {}};
    }
    Result<Session> poll_state(const SessionId &) override { return Session{}; }
    Result<void> authorize_transfer(const SessionId &, const AuthToken &) override { return Result<void>{}; }
    Result<void> keep_alive(const SessionId &) override { return Result<void>{}; }
    Result<void> stop(const SessionId &id, bool delete_session = true) override {
        events_.push_back("session.stop:" + id);
        stopped_ids.push_back(id);
        stopped_delete_flags.push_back(delete_session);
        if (stop_error) return Result<void>::failure(*stop_error);
        return Result<void>{};
    }

private:
    std::vector<std::string> &events_;
};

class RecordingTransportPort : public ports::TransportPort {
public:
    explicit RecordingTransportPort(std::vector<std::string> &events) : events_(events) {}
    int connect_calls = 0;
    bool connected = false;
    bool background = false;
    bool picture_in_picture = false;
    std::optional<DomainError> connect_error;

    Result<void> connect(const ports::TransportConfig &) override {
        events_.push_back("transport.connect");
        connect_calls++;
        if (connect_error) return Result<void>::failure(*connect_error);
        connected = true;
        return Result<void>{};
    }
    void disconnect() override {
        events_.push_back("transport.disconnect");
        connected = false;
    }
    bool send_control(const std::string &) override {
        events_.push_back("transport.send_control");
        return connected;
    }
    bool send_input(const std::vector<std::byte> &) override { return connected; }
    void request_keyframe() override {}
    void set_background(bool enabled) override {
        events_.push_back(enabled ? "transport.background:1" : "transport.background:0");
        background = enabled;
    }
    void set_picture_in_picture(bool enabled) override {
        events_.push_back(enabled ? "transport.picture_in_picture:1" : "transport.picture_in_picture:0");
        picture_in_picture = enabled;
    }
    StreamStats stats_snapshot() const override { return StreamStats{}; }

private:
    std::vector<std::string> &events_;
};

}  // namespace

static void test_auth_error_messages_and_remote_play_only() {
    using namespace application;
    CHECK(is_internal_error_key(""));
    CHECK(is_internal_error_key("auth.failed"));
    CHECK(is_internal_error_key("profile.failed"));
    CHECK(is_internal_error_key("catalog.consoles_failed"));
    CHECK(!is_internal_error_key("Xbox Live isn't available in this account's region."));
    CHECK(!is_internal_error_key("Couldn't load your profile. Check your connection and try again."));

    const std::string fallback = "Couldn't load your profile. Check your connection and try again.";
    const DomainError specific{"no_xbox_profile",
                               "This Microsoft account doesn't have an Xbox profile yet."};
    CHECK_EQ(user_facing_error_message(specific, fallback), specific.message_key);
    const DomainError internal{"failed", "auth.failed"};
    CHECK_EQ(user_facing_error_message(internal, fallback), fallback);
    const DomainError empty{"x", ""};
    CHECK_EQ(user_facing_error_message(empty, fallback), fallback);

    CHECK(remote_play_only_notice(true, false, false) == nullptr);
    CHECK(remote_play_only_notice(false, true, true) == nullptr);
    CHECK(remote_play_only_notice(false, false, true) == nullptr);
    CHECK_EQ(std::string(remote_play_only_notice(false, true, false)),
             std::string("Xbox Cloud Gaming isn't available in your region. Remote Play is ready."));
    CHECK_EQ(std::string(remote_play_only_notice(false, false, false)),
             std::string("Xbox Cloud Gaming is temporarily unavailable. Remote Play is ready."));
    CHECK(should_show_cloud_unavailable_notice(false, false, false));
    CHECK(!should_show_cloud_unavailable_notice(false, false, true));
    CHECK(should_show_cloud_unavailable_notice(false, true, true));
    CHECK(!should_show_cloud_unavailable_notice(true, false, false));
    CHECK(cloud_unavailable_notice_for_home(true, false, false, false) == nullptr);
    CHECK(cloud_unavailable_notice_for_home(false, true, true, false) == nullptr);
    CHECK_EQ(std::string(cloud_unavailable_notice_for_home(false, true, false, false)),
             std::string("Xbox Cloud Gaming isn't available in your region. Try Settings -> Bypass region lock."));
    CHECK_EQ(std::string(cloud_unavailable_notice_for_home(false, true, false, true)),
             std::string("Xbox Cloud Gaming isn't available in your region. Remote Play is ready."));
    CHECK_EQ(std::string(cloud_unavailable_notice_for_home(false, false, false, false)),
             std::string("Xbox Cloud Gaming is temporarily unavailable. Remote Play is ready."));
    CHECK(startup_catalog_failure_degradable(true));
    CHECK(!startup_catalog_failure_degradable(false));

    fake::AuthPort auth;
    auth.pending = {"https://example/link", "CODE", 900};
    auth.profile_error = DomainError{
        "child_account",
        "This is a child account and needs to be added to a Microsoft family group before signing in."};
    SignInUseCase sign_in(auth);
    auto signed_in = sign_in.sign_in([&](const SignInRequest &) {}, {});
    CHECK(!signed_in.ok());
    CHECK_EQ(signed_in.error().code, std::string("child_account"));
    CHECK_EQ(user_facing_error_message(signed_in.error(), fallback), auth.profile_error->message_key);

    fake::AuthPort restore_auth;
    restore_auth.signed_in = true;
    restore_auth.restore_error = DomainError{"xbox_region_unavailable",
                                             "Xbox Live isn't available in this account's region."};
    SignInUseCase restore_use_case(restore_auth);
    auto restored = restore_use_case.restore();
    CHECK(!restored.ok());
    CHECK_EQ(restored.error().code, std::string("xbox_region_unavailable"));
    CHECK_EQ(user_facing_error_message(restored.error(), fallback), restore_auth.restore_error->message_key);

    restore_auth.restore_error = DomainError{"failed", "auth.failed"};
    restored = restore_use_case.restore();
    CHECK(!restored.ok());
    CHECK_EQ(user_facing_error_message(restored.error(), fallback), fallback);

    // Confirmed region denial: Cloud Gaming is unavailable for this account's region.
    fake::AuthPort denied_auth;
    denied_auth.signed_in = true;
    denied_auth.cloud_available_value = false;
    denied_auth.cloud_region_unavailable_value = true;
    denied_auth.user = {"Tag#1", "Tag", "Real", "pic"};
    SignInUseCase denied_use_case(denied_auth);
    CHECK(!denied_use_case.cloud_available());
    CHECK(denied_use_case.cloud_region_unavailable());
    auto denied_profile = denied_use_case.restore();
    CHECK(denied_profile.ok());
    CHECK_EQ(denied_use_case.profile().gamertag, std::string("Tag#1"));
    CHECK_EQ(std::string(remote_play_only_notice(denied_use_case.cloud_available(),
                                                denied_use_case.cloud_region_unavailable(), false)),
             std::string("Xbox Cloud Gaming isn't available in your region. Remote Play is ready."));

    // Transient cloud failure with valid xHome: restore still succeeds and Home degrades to
    // Remote Play consoles with the temporary-unavailable toast instead of failing startup.
    fake::AuthPort transient_auth;
    transient_auth.signed_in = true;
    transient_auth.cloud_available_value = false;
    transient_auth.cloud_region_unavailable_value = false;
    transient_auth.user = {"Tag#2", "Tag", "Real", "pic"};
    SignInUseCase transient_use_case(transient_auth);
    CHECK(!transient_use_case.cloud_available());
    CHECK(!transient_use_case.cloud_region_unavailable());
    auto transient_profile = transient_use_case.restore();
    CHECK(transient_profile.ok());
    CHECK_EQ(transient_use_case.profile().gamertag, std::string("Tag#2"));
    CHECK_EQ(std::string(remote_play_only_notice(transient_use_case.cloud_available(),
                                                transient_use_case.cloud_region_unavailable(), false)),
             std::string("Xbox Cloud Gaming is temporarily unavailable. Remote Play is ready."));

    const char *const new_keys[] = {
        "This Microsoft account doesn't have an Xbox profile yet. Sign in once at xbox.com to create a "
        "Gamertag, then try again.",
        "Xbox Live isn't available in this account's region.",
        "This account needs adult verification on xbox.com before signing in.",
        "This is a child account and needs to be added to a Microsoft family group before signing in.",
        "This Xbox account is restricted or suspended.",
        "Couldn't verify a secure connection to Xbox. Check the TV's date, time and network, then try again.",
        "Couldn't reach Xbox Live. Check your connection and try again.",
        "Xbox Live authorization failed. Check your account and try again.",
        "Xbox Cloud Gaming isn't available in your region. Remote Play is ready.",
        "Xbox Cloud Gaming is temporarily unavailable. Remote Play is ready.",
        "Xbox Cloud Gaming isn't available in this account's region and Remote Play couldn't be set up. "
        "Check your connection and try again.",
        "Couldn't set up Xbox Cloud Gaming or Remote Play. Check your connection and try again.",
        "Couldn't reach Xbox Cloud Gaming. Check your connection and try again.",
        "Couldn\xE2\x80\x99t load your profile. Check your connection and try again.",
        "Sign-in failed. Check the code and your connection, then try again.",
    };
    for (int i = 1; i < SettingsState::kLocaleCount; i++) {
        const std::string code = SettingsState::kLocaleCodes[i];
        if (code.rfind("en", 0) == 0) continue;
        i18n::set_language(code);
        for (const char *key : new_keys) CHECK(std::strcmp(i18n::tr(key), key) != 0);
    }
    i18n::set_language("en-US");
}

static void test_session_intent_resolution() {
    using application::SessionAction;
    using application::SessionTarget;
    using application::resolve_session_intent;
    const SessionTarget cloud_a{PlaySource::Cloud, "A"};
    const SessionTarget cloud_b{PlaySource::Cloud, "B"};
    const SessionTarget console_a{PlaySource::Console, "A"};
    const SessionTarget console_c{PlaySource::Console, "C"};
    CHECK(resolve_session_intent(std::nullopt, cloud_a) == SessionAction::StartNew);
    CHECK(resolve_session_intent(std::optional<SessionTarget>{cloud_a}, cloud_a) ==
          SessionAction::ResumeExisting);
    CHECK(resolve_session_intent(std::optional<SessionTarget>{cloud_a}, cloud_b) ==
          SessionAction::ReplaceExisting);
    // Same opaque id on another source is a different target.
    CHECK(resolve_session_intent(std::optional<SessionTarget>{cloud_a}, console_a) ==
          SessionAction::ReplaceExisting);
    CHECK(resolve_session_intent(std::optional<SessionTarget>{console_a}, console_a) ==
          SessionAction::ResumeExisting);
    CHECK(resolve_session_intent(std::optional<SessionTarget>{console_a}, console_c) ==
          SessionAction::ReplaceExisting);
    CHECK(resolve_session_intent(std::optional<SessionTarget>{console_a}, cloud_a) ==
          SessionAction::ReplaceExisting);
    const SessionTarget invalid{PlaySource::Cloud, ""};
    CHECK(resolve_session_intent(std::optional<SessionTarget>{cloud_a}, invalid) == SessionAction::StartNew);
    CHECK(resolve_session_intent(std::optional<SessionTarget>{invalid}, cloud_a) == SessionAction::StartNew);
}

static void test_session_use_case_lifecycle() {
    std::vector<std::string> events;
    RecordingSessionPort sessions(events);
    fake::SignalingPort signaling;
    RecordingTransportPort transport(events);
    application::SessionUseCase use_case(sessions, signaling, transport);
    ports::TransportConfig config;

    const std::optional<application::SessionTarget> cloud_target =
        application::SessionTarget{PlaySource::Cloud, "G1"};
    const std::optional<application::SessionTarget> console_target =
        application::SessionTarget{PlaySource::Console, "C1"};
    auto cloud = use_case.start_cloud("G1", config);
    CHECK(cloud.ok());
    CHECK(use_case.active());
    CHECK(use_case.target() == cloud_target);
    CHECK_EQ(use_case.session().id, std::string("cloud-G1"));
    CHECK(events == (std::vector<std::string>{"session.start_cloud:G1", "transport.connect",
                                               "transport.background:0", "transport.picture_in_picture:0"}));

    use_case.set_background(true);
    use_case.set_picture_in_picture(true);
    CHECK(transport.background);
    CHECK(transport.picture_in_picture);
    events.clear();

    auto console = use_case.start_console("C1", config);
    CHECK(console.ok());
    CHECK_EQ(sessions.start_calls, 2);
    CHECK_EQ(sessions.stopped_ids.size(), 1u);
    CHECK_EQ(sessions.stopped_ids[0], std::string("cloud-G1"));
    CHECK(use_case.active());
    CHECK(use_case.target() == console_target);
    CHECK_EQ(use_case.session().id, std::string("console-C1"));
    CHECK(!transport.background);
    CHECK(!transport.picture_in_picture);
    // The old session is disconnected and stopped before the replacement starts and connects.
    CHECK(events == (std::vector<std::string>{
                        "transport.disconnect", "transport.background:0", "transport.picture_in_picture:0",
                        "session.stop:cloud-G1", "session.start_console:C1", "transport.connect",
                        "transport.background:0", "transport.picture_in_picture:0"}));

    use_case.set_background(true);
    use_case.set_picture_in_picture(true);
    sessions.stop_error = DomainError{"session.stop", "stop.failed"};
    auto stop_failed = use_case.stop();
    CHECK(!stop_failed.ok());
    CHECK_EQ(stop_failed.error().code, std::string("session.stop"));
    CHECK(!use_case.active());
    CHECK(!use_case.target().has_value());
    CHECK(use_case.session().id.empty());
    CHECK(!use_case.background());
    CHECK(!use_case.picture_in_picture());
    CHECK(!transport.connected);
    CHECK(!transport.background);
    CHECK(!transport.picture_in_picture);
    CHECK_EQ(sessions.stopped_ids.size(), 2u);
    CHECK_EQ(sessions.stopped_ids[1], std::string("console-C1"));
    // A repeated stop is a no-op and never reuses the cleared session id.
    CHECK(use_case.stop().ok());
    CHECK_EQ(sessions.stopped_ids.size(), 2u);

    sessions.stop_error.reset();
    CHECK(use_case.start_console("C2", config).ok());
    events.clear();
    sessions.stop_error = DomainError{"session.stop", "stop.failed"};
    int starts_before = sessions.start_calls;
    auto rejected = use_case.start_cloud("G2", config);
    CHECK(!rejected.ok());
    CHECK_EQ(rejected.error().code, std::string("session.stop"));
    CHECK_EQ(sessions.start_calls, starts_before);
    CHECK(!use_case.active());
    CHECK(!use_case.target().has_value());
    CHECK(use_case.session().id.empty());
    CHECK(!transport.connected);
    CHECK_EQ(sessions.stopped_ids.size(), 3u);
    CHECK_EQ(sessions.stopped_ids.back(), std::string("console-C2"));

    sessions.stop_error.reset();
    events.clear();
    transport.connect_error = DomainError{"transport.connect", "transport.failed"};
    auto rollback = use_case.start_cloud("G3", config);
    CHECK(!rollback.ok());
    CHECK_EQ(rollback.error().code, std::string("transport.connect"));
    CHECK(!use_case.active());
    CHECK(!use_case.target().has_value());
    CHECK(use_case.session().id.empty());
    CHECK(!use_case.background());
    CHECK(!use_case.picture_in_picture());
    CHECK(!transport.connected);
    CHECK(!transport.background);
    CHECK(!transport.picture_in_picture);
    CHECK_EQ(sessions.stopped_ids.size(), 4u);
    CHECK_EQ(sessions.stopped_ids.back(), std::string("cloud-G3"));
    CHECK(events == (std::vector<std::string>{
                        "session.start_cloud:G3", "transport.connect", "transport.disconnect",
                        "transport.background:0", "transport.picture_in_picture:0", "session.stop:cloud-G3"}));

    // A failing rollback still returns the connect error and leaves no active state.
    events.clear();
    sessions.stop_error = DomainError{"session.stop", "stop.failed"};
    auto rollback_failed_stop = use_case.start_console("C3", config);
    CHECK(!rollback_failed_stop.ok());
    CHECK_EQ(rollback_failed_stop.error().code, std::string("transport.connect"));
    CHECK(!use_case.active());
    CHECK(use_case.session().id.empty());
    CHECK(!transport.connected);
    CHECK(!sessions.stopped_ids.empty());
    CHECK_EQ(sessions.stopped_ids.back(), std::string("console-C3"));

    sessions.stop_error.reset();
    transport.connect_error.reset();
    events.clear();
    size_t stops_before = sessions.stopped_ids.size();
    sessions.start_error = DomainError{"session.start", "start.failed"};
    auto start_failed = use_case.start_cloud("G4", config);
    CHECK(!start_failed.ok());
    CHECK_EQ(start_failed.error().code, std::string("session.start"));
    CHECK(!use_case.active());
    CHECK(!use_case.target().has_value());
    CHECK(use_case.session().id.empty());
    CHECK(!transport.connected);
    CHECK_EQ(sessions.stopped_ids.size(), stops_before);
    CHECK(events == (std::vector<std::string>{"session.start_cloud:G4"}));
}

static void test_paused_pip_and_audio_fallback_policy() {
    CHECK(!application::keyframe_request_allowed(true));
    CHECK(application::keyframe_request_allowed(false));
    CHECK(!application::background_frame_sets_keyframe_request(true));
    CHECK(application::background_frame_sets_keyframe_request(false));
    CHECK(!application::media_pipeline_allowed(true));
    CHECK(application::media_pipeline_allowed(false));
    using application::AudioWaitAction;
    CHECK(application::audio_wait_step(0, false, false, false) == AudioWaitAction::Wait);
    CHECK(application::audio_wait_step(1600, false, false, false) == AudioWaitAction::OpenAudioNow);
    CHECK(application::audio_wait_step(1600, false, true, false) == AudioWaitAction::LoadVideoOnly);
    CHECK(application::audio_wait_step(6000, false, false, true) == AudioWaitAction::FailVideo);
    CHECK(application::audio_wait_step(6000, true, false, false) == AudioWaitAction::FailVideo);
}

static void test_localization_selector_and_fallback() {
    CHECK_EQ(std::string(SettingsState::kLocales[0]), std::string("System"));
    for (int i = 1; i < SettingsState::kLocaleCount; i++) {
        i18n::set_language(SettingsState::kLocaleCodes[i]);
        std::string code = SettingsState::kLocaleCodes[i];
        bool english = code.rfind("en", 0) == 0;
        bool translated = std::strcmp(i18n::tr("Settings"), "Settings") != 0;
        CHECK(translated != english);
        if (!english) {
            CHECK(std::strcmp(i18n::tr("Library"), "Library") != 0);
            CHECK(std::strcmp(i18n::tr("My consoles"), "My consoles") != 0);
            CHECK(std::strcmp(i18n::tr("Scroll"), "Scroll") != 0);
            CHECK(std::strcmp(i18n::tr("No matches"), "No matches") != 0);
            CHECK(std::strcmp(i18n::tr("Clear"), "Clear") != 0);
            CHECK(std::strcmp(i18n::tr("Space"), "Space") != 0);
            CHECK(std::strcmp(i18n::tr("Del"), "Del") != 0);
            CHECK(std::strcmp(i18n::tr("Local co-op"), "Local co-op") != 0);
            const char *coop_share =
                "Controllers share Player 1 because Local co-op is off. Turn on Local co-op in Settings and restart "
                "the session for separate players.";
            CHECK(std::strcmp(i18n::tr(coop_share), coop_share) != 0);
            const char *coop_restart =
                "Local co-op changed. Restart the session to apply the new input mode.";
            CHECK(std::strcmp(i18n::tr(coop_restart), coop_restart) != 0);
            const char *coop_unavailable =
                "Local co-op is unavailable because this service only offers V2 input. Controllers share Player 1 "
                "for this session; restart when legacy input is available.";
            CHECK(std::strcmp(i18n::tr(coop_unavailable), coop_unavailable) != 0);
            CHECK(std::strcmp(i18n::tr("Restart the session to apply Local co-op."),
                              "Restart the session to apply Local co-op.") != 0);
            CHECK(std::strcmp(i18n::tr("Local co-op applies on the next session."),
                              "Local co-op applies on the next session.") != 0);
            const char *coop_help =
                "Off shares Player 1 across controllers over low-latency V2 input. On gives each controller its own "
                "slot on ordered legacy input. Applies on the next session.";
            CHECK(std::strcmp(i18n::tr(coop_help), coop_help) != 0);
        }
    }
    struct CategoryExpectation {
        const char *code;
        const char *labels[4];
    };
    const CategoryExpectation category_expectations[] = {
        {"en-US", {"Audio & video", "Streaming", "Input", "Account"}},
        {"nl-NL", {"Audio en video", "Streamen", "Invoer", "Account"}},
        {"de-DE", {"Audio & Video", "Streaming", "Eingabe", "Konto"}},
        {"fr-FR", {"Audio et vidéo", "Diffusion", "Entrée", "Compte"}},
        {"es-ES", {"Audio y vídeo", "Transmisión", "Entrada", "Cuenta"}},
        {"it-IT", {"Audio e video", "Streaming", "Ingresso", "Account"}},
        {"tr-TR", {"Ses ve video", "Yayın", "Giriş", "Hesap"}},
        {"pt-PT", {"Áudio e vídeo", "Transmissão", "Entrada", "Conta"}},
        {"pl-PL", {"Audio i wideo", "Transmisja", "Wejście", "Konto"}},
        {"ru-RU", {"Аудио и видео", "Трансляция", "Ввод", "Аккаунт"}},
    };
    CHECK_EQ(sizeof(category_expectations) / sizeof(category_expectations[0]),
             static_cast<size_t>(SettingsState::kLocaleCount - 1));
    const char *const category_keys[] = {"Audio & video", "Streaming", "Input", "Account"};
    for (int i = 1; i < SettingsState::kLocaleCount; i++) {
        const auto &expected = category_expectations[i - 1];
        CHECK_EQ(std::string(SettingsState::kLocaleCodes[i]), std::string(expected.code));
        i18n::set_language(SettingsState::kLocaleCodes[i]);
        for (size_t j = 0; j < 4; j++) {
            CHECK_EQ(std::string(i18n::tr(category_keys[j])), std::string(expected.labels[j]));
        }
    }
    i18n::set_language("es-ES");
    CHECK_EQ(std::string(i18n::tr("Settings")), std::string("Ajustes"));
    CHECK_EQ(std::string(i18n::tr("Consoles")), std::string("Consolas"));
    i18n::set_language("ru-RU");
    CHECK_EQ(std::string(i18n::tr("Settings")), std::string("Настройки"));
    i18n::set_language("en-US");
    CHECK_EQ(std::string(i18n::tr("Settings")), std::string("Settings"));
    i18n::set_language("xx-YY");
    CHECK_EQ(std::string(i18n::tr("Settings")), std::string("Settings"));
    CHECK_EQ(std::string(i18n::tr("No such translation key")), std::string("No such translation key"));
}

static void test_ui_locale_persistence_and_migration() {
    CHECK_EQ(SettingsState::kUiLocaleCount, SettingsState::kLocaleCount);
    CHECK_EQ(std::string(SettingsState::kUiLocaleCodes[0]), std::string("auto"));
    CHECK_EQ(std::string(SettingsState::kUiLocales[0]), std::string("Auto"));

    // Legacy migration: missing ui_locale inherits non-system locale.
    {
        SettingsState s;
        storage::load_settings_text(R"({"locale":"de-DE"})", s);
        CHECK_EQ(std::string(SettingsState::kLocaleCodes[s.locale]), std::string("de-DE"));
        CHECK_EQ(std::string(SettingsState::kUiLocaleCodes[s.ui_locale]), std::string("de-DE"));
    }
    // Legacy migration: missing ui_locale with system locale stays Auto.
    {
        SettingsState s;
        storage::load_settings_text(R"({"locale":"system"})", s);
        CHECK_EQ(s.locale, 0);
        CHECK_EQ(s.ui_locale, 0);
    }
    // Explicit ui_locale stays independent from Stream language (round-trip).
    {
        SettingsState s;
        s.locale = 3;     // de-DE stream language
        s.ui_locale = 7;  // tr-TR UI language
        const std::string saved = storage::save_settings_text(s);
        SettingsState reloaded;
        storage::load_settings_text(saved, reloaded);
        CHECK_EQ(std::string(SettingsState::kLocaleCodes[reloaded.locale]), std::string("de-DE"));
        CHECK_EQ(std::string(SettingsState::kUiLocaleCodes[reloaded.ui_locale]), std::string("tr-TR"));
    }
    // Changing Stream language in JSON does not overwrite explicit ui_locale.
    {
        SettingsState s;
        storage::load_settings_text(R"({"locale":"fr-FR","ui_locale":"nl-NL"})", s);
        CHECK_EQ(std::string(SettingsState::kLocaleCodes[s.locale]), std::string("fr-FR"));
        CHECK_EQ(std::string(SettingsState::kUiLocaleCodes[s.ui_locale]), std::string("nl-NL"));
    }
}

static void test_shell_focus_normalization() {
    using namespace application;
    auto base = [] {
        ShellFocusState s;
        s.screen = ShellFocusScreen::Home;
        s.home_header_cursor = 1;
        s.consoles_header_cursor = 2;
        return s;
    };
    // Empty Home always exposes the header focus target after overlays/settings/pair/rebuild.
    auto empty_home = base();
    empty_home.home_focus = -2;
    empty_home.header_focused = false;
    normalize_shell_focus(empty_home);
    CHECK(empty_home.header_focused);
    CHECK_EQ(empty_home.header_cursor, 1);
    CHECK_EQ(empty_home.home_focus, -2);
    // An open Guide/Profile/confirm owns focus; closing it restores Header on empty Home.
    auto empty_modal = empty_home;
    empty_modal.header_focused = false;
    empty_modal.modal_open = true;
    normalize_shell_focus(empty_modal);
    CHECK(!empty_modal.header_focused);
    empty_modal.modal_open = false;
    normalize_shell_focus(empty_modal);
    CHECK(empty_modal.header_focused);
    // Non-empty Home keeps valid content focus and repairs stale lower focus.
    auto content_home = base();
    content_home.home_focus = 2;
    content_home.home_saved_focus = 2;
    content_home.home_jump_count = 5;
    normalize_shell_focus(content_home);
    CHECK_EQ(content_home.home_focus, 2);
    CHECK(!content_home.header_focused);
    content_home.home_focus = -4;
    content_home.home_lower_count = 0;
    normalize_shell_focus(content_home);
    CHECK_EQ(content_home.home_focus, 2);
    content_home.home_focus = -4;
    content_home.home_lower_count = 3;
    content_home.home_lower_focus = 9;
    normalize_shell_focus(content_home);
    CHECK_EQ(content_home.home_focus, -4);
    CHECK_EQ(content_home.home_lower_focus, 2);
    content_home.home_jump_count = 0;
    content_home.home_lower_count = 0;
    content_home.header_focused = false;
    normalize_shell_focus(content_home);
    CHECK_EQ(content_home.home_focus, -2);
    CHECK(content_home.header_focused);

    // Empty Consoles opens and closes overlays with a visible header focus target.
    ShellFocusState empty_consoles;
    empty_consoles.screen = ShellFocusScreen::Consoles;
    empty_consoles.consoles_header_cursor = 2;
    empty_consoles.consoles_focus = 3;
    empty_consoles.consoles_saved_focus = 3;
    normalize_shell_focus(empty_consoles);
    CHECK(empty_consoles.header_focused);
    CHECK_EQ(empty_consoles.header_cursor, 2);
    CHECK_EQ(empty_consoles.consoles_focus, 0);
    CHECK_EQ(empty_consoles.consoles_saved_focus, 0);
    empty_consoles.modal_open = true;
    empty_consoles.header_focused = false;
    normalize_shell_focus(empty_consoles);
    CHECK(!empty_consoles.header_focused);
    empty_consoles.modal_open = false;
    normalize_shell_focus(empty_consoles);
    CHECK(empty_consoles.header_focused);
    // Empty Consoles onboarding Refresh button keeps content focus when explicitly selected.
    empty_consoles.header_focused = false;
    empty_consoles.consoles_focus = kConsolesFocusRefresh;
    normalize_shell_focus(empty_consoles);
    CHECK(!empty_consoles.header_focused);
    CHECK_EQ(empty_consoles.consoles_focus, kConsolesFocusRefresh);
    CHECK_EQ(empty_consoles.consoles_saved_focus, 0);
    // Social scroll clamping never advances when list fits inside visible rows.
    CHECK_EQ(social_visible_rows(400, 98, 10), 3);
    CHECK_EQ(clamp_social_scroll(0, 2, 3), 0);
    CHECK_EQ(clamp_social_scroll(1, 3, 3), 0);
    CHECK_EQ(clamp_social_scroll(5, 5, 3), 2);
    CHECK_EQ(clamp_social_scroll(-2, 5, 3), 0);
    // Non-empty Consoles clamps card focus and keeps content focus.
    ShellFocusState consoles;
    consoles.screen = ShellFocusScreen::Consoles;
    consoles.consoles_count = 2;
    consoles.consoles_focus = 5;
    consoles.consoles_saved_focus = 5;
    consoles.consoles_per_page = 6;
    normalize_shell_focus(consoles);
    CHECK_EQ(consoles.consoles_focus, 1);
    CHECK_EQ(consoles.consoles_saved_focus, 1);
    CHECK(!consoles.header_focused);
    // Non-empty Consoles keeps kConsolesFocusRefresh for the "Connect a console" card when visible.
    consoles.consoles_focus = kConsolesFocusRefresh;
    normalize_shell_focus(consoles);
    CHECK_EQ(consoles.consoles_focus, kConsolesFocusRefresh);
    CHECK_EQ(consoles.consoles_saved_focus, 1);
    CHECK(!consoles.header_focused);
    // Multi-page Consoles (n=7, per_page=6): page 0 is full [0..6) with no Connect card;
    // page 1 is partial [6..7) with Connect card reachable via Right from console 6 and Left back.
    {
        const auto p0 = consoles_page_window(7, 5, 5, 6);
        CHECK_EQ(p0.page, 0);
        CHECK_EQ(p0.start, 0);
        CHECK_EQ(p0.end, 6);
        CHECK_EQ(p0.shown, 6);
        CHECK(!p0.connect_card_visible);

        const auto to_p1 = consoles_step_focus(7, 5, 5, 6, 1);
        CHECK_EQ(to_p1.focus, 6);
        CHECK_EQ(to_p1.saved_focus, 6);

        const auto p1 = consoles_page_window(7, to_p1.focus, to_p1.saved_focus, 6);
        CHECK_EQ(p1.page, 1);
        CHECK_EQ(p1.start, 6);
        CHECK_EQ(p1.end, 7);
        CHECK_EQ(p1.shown, 1);
        CHECK(p1.connect_card_visible);

        const auto to_connect = consoles_step_focus(7, 6, 6, 6, 1);
        CHECK_EQ(to_connect.focus, kConsolesFocusRefresh);
        CHECK_EQ(to_connect.saved_focus, 6);

        const auto p1_connect = consoles_page_window(7, to_connect.focus, to_connect.saved_focus, 6);
        CHECK_EQ(p1_connect.page, 1);
        CHECK_EQ(p1_connect.start, 6);
        CHECK_EQ(p1_connect.end, 7);
        CHECK(p1_connect.connect_card_visible);

        ShellFocusState multi = consoles;
        multi.consoles_count = 7;
        multi.consoles_focus = kConsolesFocusRefresh;
        multi.consoles_saved_focus = 6;
        normalize_shell_focus(multi);
        CHECK_EQ(multi.consoles_focus, kConsolesFocusRefresh);
        CHECK_EQ(multi.consoles_saved_focus, 6);

        const auto back_last = consoles_step_focus(7, kConsolesFocusRefresh, 6, 6, -1);
        CHECK_EQ(back_last.focus, 6);
        CHECK_EQ(back_last.saved_focus, 6);

        const auto back_p0 = consoles_step_focus(7, 6, 6, 6, -1);
        CHECK_EQ(back_p0.focus, 5);
        CHECK_EQ(back_p0.saved_focus, 5);

        // Full page (n=6 or n=12): Connect card is not rendered and Right never leaves last console.
        CHECK(!consoles_page_window(6, 5, 5, 6).connect_card_visible);
        const auto stay6 = consoles_step_focus(6, 5, 5, 6, 1);
        CHECK_EQ(stay6.focus, 5);
        CHECK(!consoles_page_window(12, 11, 11, 6).connect_card_visible);
        const auto stay12 = consoles_step_focus(12, 11, 11, 6, 1);
        CHECK_EQ(stay12.focus, 11);

        ShellFocusState full = consoles;
        full.consoles_count = 6;
        full.consoles_focus = kConsolesFocusRefresh;
        full.consoles_saved_focus = 5;
        normalize_shell_focus(full);
        CHECK_EQ(full.consoles_focus, 5);
        CHECK_EQ(full.consoles_saved_focus, 5);
    }
    // Library focus model is independent of the empty Home/Consoles header rule.
    ShellFocusState library = base();
    library.screen = ShellFocusScreen::Library;
    library.home_focus = -2;
    library.header_focused = false;
    normalize_shell_focus(library);
    CHECK(!library.header_focused);
    CHECK_EQ(library.home_focus, -2);
}

static void test_text_wrap_edge_cases() {
    using application::wrap_text_lines;
    using application::wrapped_text_height;
    const auto measure = [](const std::string &s) {
        int cps = 0;
        for (unsigned char c : s)
            if ((c & 0xC0) != 0x80) ++cps;
        return cps * 10;
    };
    const auto valid_utf8 = [](const std::string &s) {
        for (size_t i = 0; i < s.size();) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            size_t len = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
            if (len == 0 || i + len > s.size()) return false;
            for (size_t k = 1; k < len; k++)
                if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
            i += len;
        }
        return true;
    };
    const auto join = [](const std::vector<std::string> &lines) {
        std::string out;
        for (const auto &line : lines) out += line;
        return out;
    };
    using Lines = std::vector<std::string>;

    CHECK(wrap_text_lines(std::string(), 100, measure).empty());
    CHECK(wrap_text_lines("hello world", 60, measure) == (Lines{"hello", "world"}));
    CHECK(wrap_text_lines("  hello   world   ", 200, measure) == (Lines{"hello world"}));
    CHECK(wrap_text_lines("   ", 60, measure) == (Lines{""}));
    CHECK(wrap_text_lines("a\n\nb", 100, measure) == (Lines{"a", "", "b"}));
    CHECK(wrap_text_lines("a\n", 100, measure) == (Lines{"a", ""}));
    CHECK(wrap_text_lines("\n", 100, measure) == (Lines{"", ""}));
    CHECK(wrap_text_lines("raw text", 0, measure) == (Lines{"raw text"}));

    auto ascii = wrap_text_lines("abcdefghij", 40, measure);
    size_t probes = 0;
    const std::string long_token(1024, 'x');
    const auto counted_measure = [&probes](const std::string &s) {
        ++probes;
        return static_cast<int>(s.size());
    };
    const auto long_lines = wrap_text_lines(long_token, 100, counted_measure);
    CHECK_EQ(long_lines.size(), size_t(11));
    CHECK(probes < 240);
    CHECK(ascii == (Lines{"abcd", "efgh", "ij"}));
    CHECK_EQ(join(ascii), std::string("abcdefghij"));

    auto utf8 = wrap_text_lines("абвгде", 30, measure);
    CHECK(utf8 == (Lines{"абв", "где"}));
    CHECK_EQ(join(utf8), std::string("абвгде"));
    for (const auto &line : utf8) {
        CHECK(valid_utf8(line));
        CHECK(measure(line) <= 30);
    }

    auto emoji = wrap_text_lines("a😀b", 20, measure);
    CHECK(emoji == (Lines{"a😀", "b"}));
    for (const auto &line : emoji) CHECK(valid_utf8(line));

    auto wide_cp = wrap_text_lines("😀😀", 5, measure);
    CHECK(wide_cp == (Lines{"😀", "😀"}));
    for (const auto &line : wide_cp) CHECK(valid_utf8(line));

    bool truncated = true;
    auto exact = wrap_text_lines("aa bb cc dd", 60, measure, 2, &truncated);
    CHECK(exact == (Lines{"aa bb", "cc dd"}));
    CHECK(!truncated);
    truncated = false;
    auto capped = wrap_text_lines("aa bb cc dd", 60, measure, 1, &truncated);
    CHECK(capped == (Lines{"aa bb"}));
    CHECK(truncated);
    truncated = true;
    auto trailing_newline = wrap_text_lines("aa bb\n", 60, measure, 1, &truncated);
    CHECK(trailing_newline == (Lines{"aa bb"}));
    CHECK(!truncated);
    truncated = true;
    auto trailing_newline_tail = wrap_text_lines("aa bb\n", 100, measure, 2, &truncated);
    CHECK(trailing_newline_tail == (Lines{"aa bb", ""}));
    CHECK(!truncated);
    truncated = true;
    auto trailing_newline_fits = wrap_text_lines("aa bb\ncc\n", 60, measure, 2, &truncated);
    CHECK(trailing_newline_fits == (Lines{"aa bb", "cc"}));
    CHECK(!truncated);
    truncated = true;
    auto blank_line_capped = wrap_text_lines("aa\n\n", 60, measure, 1, &truncated);
    CHECK(blank_line_capped == (Lines{"aa"}));
    CHECK(truncated);
    CHECK_EQ(wrapped_text_height(0, 26, 3), 0);
    CHECK_EQ(wrapped_text_height(1, 26, 3), 26);
    CHECK_EQ(wrapped_text_height(3, 26, 3), 84);
}

static void test_connected_controllers_merge() {
    using application::merge_connected_controllers;
    auto merged = merge_connected_controllers(
        {"Xbox Wireless Controller"},
        {"xbox wireless controller", "DualSense Wireless Controller", "DUALSENSE WIRELESS CONTROLLER", ""});
    CHECK_EQ(merged.size(), 2u);
    CHECK_EQ(merged[0], std::string("Xbox Wireless Controller"));
    CHECK_EQ(merged[1], std::string("DualSense Wireless Controller"));

    auto bt_only = merge_connected_controllers({}, {"DualSense Wireless Controller", "DualSense Wireless Controller"});
    CHECK_EQ(bt_only.size(), 1u);
    CHECK_EQ(bt_only[0], std::string("DualSense Wireless Controller"));

    // Two open controllers of the same model are two rows, and rows keep the slot order.
    const std::vector<std::string> open_pads = {"Xbox Wireless Controller", "DualSense Wireless Controller",
                                                "Xbox Wireless Controller"};
    CHECK(merge_connected_controllers(open_pads, {"Xbox Wireless Controller", "DualSense Wireless Controller"}) ==
          open_pads);

    // A paired twin that is switched off must not appear next to the one that is open.
    auto one_open = merge_connected_controllers({"Xbox Wireless Controller"},
                                                {"Xbox Wireless Controller", "Xbox Wireless Controller"});
    CHECK_EQ(one_open.size(), 1u);

    auto none = merge_connected_controllers({}, {});
    CHECK(none.empty());
}

static void test_settings_resolution_and_stream_profiles() {
    SettingsState s;
    CHECK_EQ(s.local_coop, 0);  // default Off: V2 single-player aggregation
    CHECK_EQ(SettingsState::kResolutionCount, 5);
    CHECK_EQ(std::string(SettingsState::kResolutionCodes[4]), std::string("1440p"));
    CHECK_EQ(s.effective_resolution(true), 0);
    s.resolution = 4;
    CHECK_EQ(s.effective_resolution(true), 4);
    CHECK_EQ(s.effective_resolution(false), 2);
    CHECK(s.effective_1440p(true));
    CHECK(!s.effective_1440p(false));
    CHECK_EQ(std::string(s.resolution_alias()), std::string("1440"));

    // Existing Auto/720p/1080p/1080p HQ profiles stay byte-for-byte equivalent.
    application::StreamProfile p = application::stream_profile_for(false, false, 0);
    CHECK_EQ(std::string(p.os_name), std::string("android"));
    CHECK_EQ(p.width, 1280);
    CHECK_EQ(p.height, 720);
    CHECK(!p.modern_web);
    p = application::stream_profile_for(true, false, 0);
    CHECK_EQ(std::string(p.os_name), std::string("windows"));
    CHECK_EQ(p.width, 1920);
    CHECK_EQ(p.height, 1080);
    CHECK(!p.modern_web);
    p = application::stream_profile_for(true, false, 1);
    CHECK_EQ(std::string(p.os_name), std::string("android"));
    CHECK_EQ(p.width, 1280);
    CHECK_EQ(p.height, 720);
    p = application::stream_profile_for(true, false, 2);
    CHECK_EQ(std::string(p.os_name), std::string("windows"));
    CHECK_EQ(p.width, 1920);
    CHECK_EQ(p.height, 1080);
    p = application::stream_profile_for(true, false, 3);
    CHECK_EQ(std::string(p.os_name), std::string("tizen"));
    CHECK_EQ(p.width, 1920);
    CHECK_EQ(p.height, 1080);
    CHECK(!p.modern_web);
    CHECK_EQ(std::string(p.resolution_alias), std::string(""));

    // Console profiles follow the existing HD suppression rules.
    p = application::stream_profile_for(false, true, 2);
    CHECK_EQ(std::string(p.os_name), std::string("android"));
    CHECK_EQ(p.width, 1280);
    CHECK_EQ(p.height, 720);
    p = application::stream_profile_for(true, true, 3);
    CHECK_EQ(std::string(p.os_name), std::string("tizen"));
    CHECK_EQ(p.width, 1920);
    CHECK_EQ(p.height, 1080);

    // 1440p uses the modern web profile only when the platform supports 2560x1440.
    p = application::stream_profile_for(true, false, 4, true);
    CHECK_EQ(std::string(p.os_name), std::string("macOS"));
    CHECK_EQ(p.width, 2560);
    CHECK_EQ(p.height, 1440);
    CHECK(p.modern_web);
    CHECK_EQ(std::string(p.resolution_alias), std::string("1440"));
    p = application::stream_profile_for(true, true, 4, true);
    CHECK_EQ(std::string(p.os_name), std::string("macOS"));
    CHECK_EQ(p.width, 2560);
    CHECK_EQ(p.height, 1440);
    CHECK(p.modern_web);

    p = application::stream_profile_for(true, false, 4, false);
    CHECK_EQ(std::string(p.os_name), std::string("windows"));
    CHECK_EQ(p.width, 1920);
    CHECK_EQ(p.height, 1080);
    CHECK(!p.modern_web);
    CHECK_EQ(std::string(p.resolution_alias), std::string("1080"));
    // 1080p-capped Cloud sinks (e.g. Tizen 5.5) always populate resolution_alias so the service
    // receives userRequestedResolutionUpdate before authorizationRequest; Remote Play stays empty.
    p = application::stream_profile_for(true, false, 0, false);
    CHECK_EQ(std::string(p.resolution_alias), std::string("1080"));
    p = application::stream_profile_for(true, false, 1, false);
    CHECK_EQ(std::string(p.resolution_alias), std::string("720"));
    p = application::stream_profile_for(true, false, 2, false);
    CHECK_EQ(std::string(p.resolution_alias), std::string("1080"));
    p = application::stream_profile_for(true, false, 3, false);
    CHECK_EQ(std::string(p.os_name), std::string("tizen"));
    CHECK_EQ(std::string(p.resolution_alias), std::string("1080HQ"));
    p = application::stream_profile_for(false, false, 0, false);
    CHECK_EQ(std::string(p.resolution_alias), std::string("720"));
    p = application::stream_profile_for(true, true, 2, false);
    CHECK_EQ(std::string(p.resolution_alias), std::string(""));
    p = application::stream_profile_for(false, false, 4, true);
    CHECK_EQ(std::string(p.os_name), std::string("windows"));
    CHECK_EQ(p.width, 1920);
    CHECK_EQ(p.height, 1080);
    CHECK(!p.modern_web);
    CHECK_EQ(std::string(p.resolution_alias), std::string(""));
    p = application::stream_profile_for(false, true, 4, true);
    CHECK_EQ(std::string(p.os_name), std::string("android"));
    CHECK_EQ(p.width, 1280);
    CHECK_EQ(p.height, 720);
    CHECK(!p.modern_web);

    // 1440p is selectable only when modern && supports_1440p; 1080p-capped modern sinks hide index 4.
    s.resolution = 4;
    CHECK_EQ(s.effective_resolution(true, true), 4);
    CHECK_EQ(s.effective_resolution(true, false), 2);
    CHECK(s.effective_1440p(true, true));
    CHECK(!s.effective_1440p(true, false));
    CHECK_EQ(s.cycle_resolution(1, true), 0);
    CHECK_EQ(s.cycle_resolution(-1, true), 3);
    CHECK_EQ(s.cycle_resolution(1, true, false), 3);
    CHECK_EQ(s.cycle_resolution(-1, true, false), 1);
    CHECK_EQ(s.cycle_resolution(1, false), 3);
    CHECK_EQ(s.cycle_resolution(-1, false), 1);
    s.resolution = 3;
    CHECK_EQ(s.cycle_resolution(1, true, false), 0);
    CHECK_EQ(s.cycle_resolution(-1, true, false), 2);
    CHECK_EQ(s.cycle_resolution(1, false), 0);
    CHECK_EQ(s.cycle_resolution(-1, false), 2);
    s.resolution = 0;
    CHECK_EQ(s.cycle_resolution(-1, true, false), 3);
    CHECK_EQ(s.cycle_resolution(-1, false), 3);

    // Shell Settings projection must never display "1440p" on 1080p-capped modern sinks even if
    // resolution == 4 was previously saved.
    i18n::set_language("en-US");
    tv::app_detail::Settings ui_settings;
    ui_settings.resolution = 4;
    CHECK_EQ(ui_settings.resolution_label(true, true), std::string("1440p"));
    CHECK_EQ(ui_settings.resolution_label(true, false), std::string("1080p"));
    const auto capped_rows = ui_settings.rows(/*modern=*/true, /*bluetooth_pairing=*/false, "", {}, "",
                                              /*supports_fluid_motion=*/true, false, false, 0, false, false,
                                              /*supports_1440p=*/false);
    CHECK(!capped_rows.empty());
    CHECK_EQ(capped_rows[0].label, std::string("Video quality"));
    CHECK_EQ(capped_rows[0].value, std::string("1080p"));
    CHECK_EQ(capped_rows[0].value_index, 2);
    CHECK_EQ(capped_rows[0].value_count, SettingsState::kResolutionCount - 1);
    const auto full_rows = ui_settings.rows(/*modern=*/true, /*bluetooth_pairing=*/false, "", {}, "",
                                            /*supports_fluid_motion=*/true, false, false, 0, false, false,
                                            /*supports_1440p=*/true);
    CHECK_EQ(full_rows[0].value, std::string("1440p"));
    CHECK_EQ(full_rows[0].value_index, 4);
    CHECK_EQ(full_rows[0].value_count, SettingsState::kResolutionCount);
}

static void test_control_bootstrap_ordering() {
    application::ControlBootstrapState b;
    CHECK(!b.should_send_resolution());
    CHECK(b.should_send_authorization());
    CHECK(!b.should_send_video_preference());
    CHECK(!b.should_send_preferred_resolution());
    b.configure(true);
    CHECK(b.should_send_resolution());
    CHECK(!b.should_send_authorization());
    b.mark_authorization_sent();
    CHECK(!b.should_send_authorization());
    CHECK(b.should_send_resolution());
    b.mark_resolution_sent();
    CHECK(!b.should_send_resolution());
    CHECK(b.should_send_authorization());
    b.mark_resolution_sent();
    b.mark_authorization_sent();
    CHECK(!b.should_send_resolution());
    CHECK(!b.should_send_authorization());

    // Reopening the control channel must resend both in the same order.
    b.channel_closed();
    CHECK(b.should_send_resolution());
    CHECK(!b.should_send_authorization());
    b.configure(false);
    CHECK(!b.should_send_resolution());
    CHECK(b.should_send_authorization());
    b.mark_resolution_sent();
    CHECK(!b.should_send_resolution());
    b.mark_authorization_sent();
    CHECK(!b.should_send_authorization());

    // Remote Play requests VideoPreference then its resolution only after authorization.
    b.channel_closed();
    b.configure(false, true);
    CHECK(b.should_send_authorization());
    CHECK(!b.should_send_video_preference());
    CHECK(!b.should_send_preferred_resolution());
    b.mark_video_preference_sent();
    b.mark_preferred_resolution_sent();
    CHECK(!b.should_send_video_preference());
    CHECK(!b.should_send_preferred_resolution());
    b.mark_authorization_sent();
    CHECK(b.should_send_video_preference());
    CHECK(!b.should_send_preferred_resolution());
    b.mark_preferred_resolution_sent();
    CHECK(!b.should_send_preferred_resolution());
    b.mark_video_preference_sent();
    CHECK(!b.should_send_video_preference());
    CHECK(b.should_send_preferred_resolution());
    b.mark_preferred_resolution_sent();
    CHECK(!b.should_send_preferred_resolution());
    b.channel_closed();
    CHECK(!b.should_send_video_preference());
    CHECK(!b.should_send_preferred_resolution());
}

static void test_preview_identity() {
    PlayerProfile profile;
    profile.gamertag = "RealPlayer";
    profile.display_name = "Real Name";
    profile.real_name = "Real Legal Name";
    profile.picture_url = "https://example.test/avatar.png";
    application::apply_preview_identity(profile);
    CHECK_EQ(profile.gamertag, std::string("Player#1234"));
    CHECK_EQ(profile.display_name, std::string("Alex Example"));
    CHECK(profile.real_name.empty());
    CHECK_EQ(profile.picture_url, std::string("https://example.test/avatar.png"));
    auto fixture = application::preview_identity_profile("https://example.test/avatar.png");
    CHECK_EQ(fixture.picture_url, std::string("https://example.test/avatar.png"));

    std::vector<Console> consoles = {
        {"id-1", "Real Console One", "XboxSeriesX", ConsoleStatus::Online},
        {"id-2", "Real Console Two", "XboxOneS", ConsoleStatus::Standby},
        {"id-3", "Real Console Three", "XboxSeriesS", ConsoleStatus::Offline},
        {"id-4", "Real Console Four", "XboxOneX", ConsoleStatus::Unavailable},
    };
    application::apply_preview_identity(consoles);
    CHECK_EQ(consoles.size(), 4u);
    CHECK_EQ(consoles[0].name, std::string("Living Room"));
    CHECK_EQ(consoles[1].name, std::string("Bedroom"));
    CHECK_EQ(consoles[2].name, std::string("Studio"));
    CHECK_EQ(consoles[3].name, std::string("Living Room"));
    CHECK_EQ(consoles[0].id, std::string("id-1"));
    CHECK_EQ(consoles[0].type, std::string("XboxSeriesX"));
    CHECK(consoles[0].status == ConsoleStatus::Online);
    CHECK(consoles[1].status == ConsoleStatus::Standby);
    CHECK(consoles[2].status == ConsoleStatus::Offline);
    CHECK(consoles[3].status == ConsoleStatus::Unavailable);

    std::vector<Console> none;
    application::apply_preview_identity(none);
    CHECK(none.empty());
    Console single{"id-9", "User Name", "XboxSeriesS", ConsoleStatus::Standby};
    application::apply_preview_identity(single, 2);
    CHECK_EQ(single.name, std::string("Studio"));
    CHECK_EQ(single.id, std::string("id-9"));
    CHECK_EQ(single.type, std::string("XboxSeriesS"));
    CHECK(single.status == ConsoleStatus::Standby);

    std::vector<FriendPresence> friends = {
        {"xuid-1", "RealFriendOne", "Real Name One", "https://img.example/one.png", true, true,
         "Sea of Thieves", "Sailing"},
        {"xuid-2", "RealFriendTwo", "Real Name Two", "https://img.example/two.png", false, false, "",
         "Last seen 2h ago"},
    };
    const std::vector<FriendPresence> original = friends;
    application::apply_preview_identity(friends);
    CHECK_EQ(friends.size(), 2u);
    for (size_t i = 0; i < friends.size(); i++) {
        CHECK_EQ(friends[i].gamertag, "Friend " + std::to_string(i + 1));
        CHECK(friends[i].display_name.empty());
        CHECK(friends[i].avatar_url.empty());
        CHECK_EQ(friends[i].id, original[i].id);
        CHECK_EQ(friends[i].online, original[i].online);
        CHECK_EQ(friends[i].in_game, original[i].in_game);
        CHECK_EQ(friends[i].current_title, original[i].current_title);
        CHECK_EQ(friends[i].presence_text, original[i].presence_text);
    }
    std::vector<FriendPresence> no_friends;
    application::apply_preview_identity(no_friends);
    CHECK(no_friends.empty());
}

static void test_social_enrichment() {
    Game numeric = game("123", "Sea of Thieves");
    numeric.last_played_epoch = 1000;
    Game slug = game("SEAOFTHIEVES", "Forza Horizon 5");
    slug.name = "Forza Horizon 5";
    Game unmatched = game("HALO", "Halo Infinite");
    unmatched.last_played_epoch = 5000;
    std::vector<Game> games = {numeric, slug, unmatched};
    std::vector<AchievementSummary> achievements = {
        {"123", "Sea of Thieves", 10, 20, 0, 0, 0, 4000},
        {"9999", "FORZA: HORIZON 5", 5, 10, 0, 0, 0, 3000},
        {"8888", "Not In Catalog", 0, 5, 0, 0, 0, 9000},
        {"7777", "Halo Infinite", 1, 2, 0, 0, 0, 2000},
    };
    CHECK(application::apply_social_recency(games, achievements));
    CHECK_EQ(games[0].last_played_epoch, int64_t{4000});
    CHECK_EQ(games[1].last_played_epoch, int64_t{3000});
    CHECK_EQ(games[2].last_played_epoch, int64_t{5000});  // older achievement never regresses recency
    CHECK(!application::apply_social_recency(games, achievements));

    CHECK_EQ(application::resolve_social_title_id(game("456", "Numeric Id"), achievements),
             std::string("456"));
    CHECK_EQ(application::resolve_social_title_id(game("SEAOFTHIEVES", "Sea of Thieves"), achievements),
             std::string("123"));
    CHECK_EQ(application::resolve_social_title_id(game("FORZA", "Forza Horizon 5"), achievements),
             std::string("9999"));
    CHECK(application::resolve_social_title_id(game("MISSING", "Unknown Game"), achievements).empty());

    // Numeric id also resolves through a matching achievement title id, never a slug id.
    std::vector<AchievementSummary> non_numeric_id = {{"slug-id", "Slug Game", 0, 1, 0, 0, 0, 0}};
    CHECK(application::resolve_social_title_id(game("SLUG", "Slug Game"), non_numeric_id).empty());
}

static void test_frame_wait_policy() {
    using application::FrameWaitInputs;
    using application::frame_wait_ms;
    FrameWaitInputs in;
    // Static shell screen: 10 Hz housekeeping.
    CHECK_EQ(frame_wait_ms(in), 100);
    // Dirty input/state renders immediately; backgrounded stays low-rate.
    in.dirty = true;
    CHECK_EQ(frame_wait_ms(in), 0);
    in.backgrounded = true;
    CHECK_EQ(frame_wait_ms(in), 100);
    in = FrameWaitInputs{};
    // Pure gameplay with the shell closed is event-driven: no periodic shell wake even with a
    // physical controller present during gameplay.
    in.streaming = true;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitDormantMs);
    in.controller_present = true;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitDormantMs);
    // Single-surface desktop video frame wakes immediately while foregrounded, never in background.
    in.video_frame_dirty = true;
    CHECK_EQ(frame_wait_ms(in), 0);
    in.backgrounded = true;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitIdleMs);
    in.backgrounded = false;
    in.video_frame_dirty = false;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitDormantMs);
    // Live PiP on a shell screen wakes immediately on video_frame_dirty, stays idle otherwise.
    {
        FrameWaitInputs pip;
        pip.streaming = false;
        pip.session_overlay = true;
        CHECK_EQ(frame_wait_ms(pip), application::kFrameWaitIdleMs);
        pip.video_frame_dirty = true;
        CHECK_EQ(frame_wait_ms(pip), 0);
        pip.backgrounded = true;
        CHECK_EQ(frame_wait_ms(pip), application::kFrameWaitIdleMs);
    }
    // Game-critical synthetic remote release still wakes at its 150 ms deadline.
    in.release_remaining_ms = 150;
    CHECK_EQ(frame_wait_ms(in), 150);
    in.release_remaining_ms = 0;
    CHECK_EQ(frame_wait_ms(in), 1);
    in.release_remaining_ms = -1;
    // Guide hold / hint deadlines clamp dormant play only when supplied.
    in.guide_remaining_ms = 649;
    CHECK_EQ(frame_wait_ms(in), 649);
    in.guide_remaining_ms = -1;
    in.stream_hint_remaining_ms = 5;
    CHECK_EQ(frame_wait_ms(in), 5);
    in = FrameWaitInputs{};
    // Stream menu remains event-driven; controller wakes use a coalesced SDL user event.
    in.streaming = true;
    in.shell_active = true;
    in.stream_menu_open = true;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitDormantMs);
    in.controller_present = true;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitDormantMs);
    in.animating = true;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitDormantMs);
    in = FrameWaitInputs{};
    // Visible stream overlays clamp to their explicit deadlines; gameplay input never polls.
    in.streaming = true;
    in.shell_active = true;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitDormantMs);
    in.controller_present = true;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitDormantMs);
    in.hud_remaining_ms = 400;
    CHECK_EQ(frame_wait_ms(in), 400);
    in.hud_remaining_ms = 120;
    CHECK_EQ(frame_wait_ms(in), 120);
    in.hud_remaining_ms = -1;
    in.logs_remaining_ms = 200;
    CHECK_EQ(frame_wait_ms(in), 200);
    in.logs_remaining_ms = 0;
    CHECK_EQ(frame_wait_ms(in), 1);
    in.hud_remaining_ms = 0;
    CHECK_EQ(frame_wait_ms(in), 1);
    in.hud_remaining_ms = -1;
    in.logs_remaining_ms = -1;
    in.idle_warning_remaining_ms = application::kFrameWaitStreamMs;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitStreamMs);
    // Active in-stream Cast modal spinner clamps stream wait to kFrameWaitAnimatedMs.
    in.idle_warning_remaining_ms = -1;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitDormantMs);
    in.overlay_anim_remaining_ms = application::kFrameWaitAnimatedMs;
    CHECK_EQ(frame_wait_ms(in), application::kFrameWaitAnimatedMs);
    in.overlay_anim_remaining_ms = -1;
    // Opaque overlays never request a transparent clear, so an idle warning cannot leave the
    // main loop spinning with HUD/log deadlines while it owns the screen.
    CHECK(application::stream_shell_needs_transparent_clear(false, false, false));
    CHECK(!application::stream_shell_needs_transparent_clear(false, true, false));
    CHECK(!application::stream_shell_needs_transparent_clear(true, false, false));
    CHECK(!application::stream_shell_needs_transparent_clear(false, false, true));
    in = FrameWaitInputs{};
    // Shell screens including paused/live PiP browsing are demand-driven (100 ms), not 16 ms,
    // unless an animation or visible overlay deadline asks for it.
    in.session_overlay = true;
    CHECK_EQ(frame_wait_ms(in), 100);
    in.controller_present = true;
    CHECK_EQ(frame_wait_ms(in), 100);
    in.controller_present = false;
    in.animating = true;
    CHECK_EQ(frame_wait_ms(in), 16);
    in.animating = false;
    // Queued controller/virtual input drains immediately.
    in.pending_input = true;
    CHECK_EQ(frame_wait_ms(in), 0);
    in.pending_input = false;
    in.backgrounded = true;
    in.pending_input = true;
    CHECK_EQ(frame_wait_ms(in), 100);
    // Visible toast deadline shortens the wait, never below 1 ms.
    in = FrameWaitInputs{};
    in.toast_remaining_ms = 30;
    CHECK_EQ(frame_wait_ms(in), 30);
    in.toast_remaining_ms = 5000;
    CHECK_EQ(frame_wait_ms(in), 100);
    in.toast_remaining_ms = 0;
    CHECK_EQ(frame_wait_ms(in), 1);
    in.animating = true;
    in.toast_remaining_ms = 5;
    CHECK_EQ(frame_wait_ms(in), 5);
    in = FrameWaitInputs{};
    in.release_remaining_ms = 100;
    CHECK_EQ(frame_wait_ms(in), 100);
    in.streaming = true;
    in.shell_active = true;
    in.release_remaining_ms = 100;
    CHECK_EQ(frame_wait_ms(in), 100);
    in.release_remaining_ms = 7;
    CHECK_EQ(frame_wait_ms(in), 7);
    in = FrameWaitInputs{};
    in.streaming = true;
    in.shell_active = true;
    in.toast_remaining_ms = 20;
    CHECK_EQ(frame_wait_ms(in), 20);
    in.dirty = true;
    CHECK_EQ(frame_wait_ms(in), 0);
}

static void test_frame_turn_quit_ordering() {
    using application::service_frame_turn;
    struct Trace {
        int drains = 0;
        int frames = 0;
        bool quit = false;
    };
    // Already quitting: neither queued input nor the frame runs.
    Trace trace{};
    trace.quit = true;
    CHECK(!service_frame_turn([&] { return trace.quit; }, [&] { trace.drains++; },
                              [&] { trace.frames++; return true; }));
    CHECK_EQ(trace.drains, 0);
    CHECK_EQ(trace.frames, 0);
    // Controller UI action confirming Quit app during drain ends the turn before frame work
    // and the next dormant stream wait.
    trace = Trace{};
    CHECK(!service_frame_turn([&] { return trace.quit; },
                              [&] {
                                  trace.drains++;
                                  trace.quit = true;
                              },
                              [&] { trace.frames++; return true; }));
    CHECK_EQ(trace.drains, 1);
    CHECK_EQ(trace.frames, 0);
    // Drawing or frame servicing can set quit even while reporting keep-running.
    trace = Trace{};
    CHECK(!service_frame_turn([&] { return trace.quit; }, [&] { trace.drains++; },
                              [&] {
                                  trace.frames++;
                                  trace.quit = true;
                                  return true;
                              }));
    CHECK_EQ(trace.drains, 1);
    CHECK_EQ(trace.frames, 1);
    // Normal turns continue, and a frame that stops the loop still returns false.
    trace = Trace{};
    CHECK(service_frame_turn([&] { return trace.quit; }, [&] { trace.drains++; },
                             [&] { trace.frames++; return true; }));
    CHECK_EQ(trace.drains, 1);
    CHECK_EQ(trace.frames, 1);
    trace = Trace{};
    CHECK(!service_frame_turn([&] { return trace.quit; }, [&] { trace.drains++; },
                              [&] { trace.frames++; return false; }));
    CHECK_EQ(trace.drains, 1);
    CHECK_EQ(trace.frames, 1);
}

static void test_runtime_events_and_shell_dormancy() {
    using application::ShellEvent;
    using application::has_shell_event;
    using application::merge_shell_events;
    using application::shell_event_bit;
    using application::StreamShellOverlayState;
    using application::stream_shell_active;
    using application::take_shell_events;
    // Distinct typed event bits cross the game -> shell mailbox and coalesce without loss.
    CHECK(shell_event_bit(ShellEvent::SessionEvent) != shell_event_bit(ShellEvent::ShellOpenRequest));
    CHECK(shell_event_bit(ShellEvent::ShellOpenRequest) != shell_event_bit(ShellEvent::CoopEvent));
    CHECK(shell_event_bit(ShellEvent::CoopEvent) != shell_event_bit(ShellEvent::StreamStarted));
    uint32_t pending = 0;
    CHECK(!has_shell_event(pending, ShellEvent::SessionEvent));
    pending = merge_shell_events(pending, ShellEvent::SessionEvent);
    pending = merge_shell_events(pending, ShellEvent::CoopEvent);
    pending = merge_shell_events(pending, ShellEvent::CoopEvent);
    CHECK(has_shell_event(pending, ShellEvent::SessionEvent));
    CHECK(has_shell_event(pending, ShellEvent::CoopEvent));
    CHECK(!has_shell_event(pending, ShellEvent::ShellOpenRequest));
    const uint32_t taken = take_shell_events(pending);
    CHECK_EQ(pending, uint32_t(0));
    CHECK(has_shell_event(taken, ShellEvent::SessionEvent));
    CHECK(has_shell_event(taken, ShellEvent::CoopEvent));
    // Idle transparent gameplay with no events/overlays leaves the shell fully dormant.
    StreamShellOverlayState state;
    CHECK(!stream_shell_active(state));
    state.video_frame_dirty = true;
    CHECK(stream_shell_active(state));
    state.video_frame_dirty = false;
    CHECK(!stream_shell_active(state));
    state.shell_events_pending = true;
    CHECK(stream_shell_active(state));
    state = StreamShellOverlayState{};
    state.menu_open = true;
    CHECK(stream_shell_active(state));
    state = StreamShellOverlayState{};
    state.stream_confirm = true;
    CHECK(stream_shell_active(state));
    state = StreamShellOverlayState{};
    state.hud = true;
    CHECK(stream_shell_active(state));
    state = StreamShellOverlayState{};
    state.logs = true;
    CHECK(stream_shell_active(state));
    state = StreamShellOverlayState{};
    state.idle_warning = true;
    CHECK(stream_shell_active(state));
    state = StreamShellOverlayState{};
    state.hint_active = true;
    CHECK(stream_shell_active(state));
    state = StreamShellOverlayState{};
    state.toasts = true;
    CHECK(stream_shell_active(state));
    state = StreamShellOverlayState{};
    state.pending_screenshot = true;
    CHECK(stream_shell_active(state));
    state = StreamShellOverlayState{};
    state.dirty = true;
    CHECK(stream_shell_active(state));
    state = StreamShellOverlayState{};
    state.drew_transparent = false;
    CHECK(stream_shell_active(state));
}

static void test_guide_hold_detector() {
    using application::GuideHoldDetector;
    GuideHoldDetector d;
    int64_t t = 10000;
    CHECK(!d.update(0, t));
    CHECK_EQ(d.next_deadline_ms(), int64_t(-1));
    // Short press and release never fires.
    CHECK(!d.update(1, t));
    CHECK_EQ(d.next_deadline_ms(), t + GuideHoldDetector::kHoldMs);
    CHECK(!d.update(1, t + 649));
    CHECK_EQ(d.next_deadline_ms(), t + 650);
    CHECK(!d.update(0, t + 660));
    CHECK_EQ(d.next_deadline_ms(), int64_t(-1));
    // Exactly at the threshold fires once, then stays latched until release.
    CHECK(!d.update(1, t + 1000));
    CHECK_EQ(d.next_deadline_ms(), t + 1650);
    CHECK(!d.update(1, t + 1649));
    CHECK(d.update(1, t + 1650));
    CHECK_EQ(d.next_deadline_ms(), int64_t(-1));
    CHECK(!d.update(1, t + 1700));
    CHECK(!d.update(1, t + 5000));
    CHECK(!d.update(0, t + 5100));
    // Per-pad holds are independent.
    CHECK(!d.update(1u << 1, t + 6000));
    CHECK(!d.update((1u << 1) | (1u << 2), t + 6100));  // pad 2 starts here
    CHECK_EQ(d.next_deadline_ms(), t + 6650);            // pad 1 first
    CHECK(d.update((1u << 1) | (1u << 2), t + 6650));    // pad 1 fires
    CHECK_EQ(d.next_deadline_ms(), t + 6750);            // pad 2 pending
    CHECK(!d.update((1u << 1) | (1u << 2), t + 6749));
    CHECK(d.update((1u << 1) | (1u << 2), t + 6750));    // pad 2 fires once
    CHECK(!d.update((1u << 1) | (1u << 2), t + 6751));
    d.reset();
    CHECK_EQ(d.next_deadline_ms(), int64_t(-1));
}

static void test_background_work_policy() {
    using namespace application;
    SessionActivity idle;
    CHECK(!session_is_active(idle));
    BackgroundWorkGate gate;
    gate.session = idle;
    CHECK(background_work_allowed(gate));
    CHECK(background_resume_allowed(gate, true));
    CHECK(!background_resume_allowed(gate, false));

    BackgroundWorkGate hidden = gate;
    hidden.app_backgrounded = true;
    CHECK(!background_work_allowed(hidden));
    CHECK(!background_resume_allowed(hidden, true));

    SessionActivity cloud;
    cloud.stream_present = true;
    SessionActivity pip = cloud;
    pip.session_overlay = true;
    pip.pip_live = true;
    SessionActivity pip_paused = pip;
    pip_paused.pip_live = false;
    pip_paused.pip_paused = true;
    SessionActivity connecting;
    connecting.session_use_case_active = true;
    for (const SessionActivity &activity : {cloud, pip, pip_paused, connecting}) {
        CHECK(session_is_active(activity));
        BackgroundWorkGate active = gate;
        active.session = activity;
        CHECK(!background_work_allowed(active));
        CHECK(!background_resume_allowed(active, true));  // active session blocks even on Home/PiP UI
    }

    CHECK(background_task_may_publish(false, true));
    CHECK(!background_task_may_publish(true, true));
    CHECK(!background_task_may_publish(false, false));

    const auto idle_refresh = defer_startup_refresh_state(false, false);
    CHECK(!idle_refresh.changed);
    CHECK(!idle_refresh.dismiss_toast);
    const auto deferred_refresh = defer_startup_refresh_state(false, true);
    CHECK(!deferred_refresh.changed);
    CHECK(deferred_refresh.deferred);
    const auto cancelled_refresh = defer_startup_refresh_state(true, false);
    CHECK(cancelled_refresh.changed);
    CHECK(!cancelled_refresh.refreshing);
    CHECK(cancelled_refresh.deferred);
    CHECK(cancelled_refresh.dismiss_toast);

    std::vector<std::string> events;
    cancel_background_and_join(
        [&] { events.push_back("cancel"); },
        [&] { events.push_back("join"); },
        [&] { events.push_back("unblock"); });
    CHECK(events.size() == 3u);
    if (events.size() == 3u) {
        CHECK(events[0] == "cancel");
        CHECK(events[1] == "join");
        CHECK(events[2] == "unblock");
    }
}

static void test_background_write_admission_interleaving() {
    using namespace tv::app_detail;
    BackgroundWriteTracker tracker;
    bool gate_open = true;
    auto admitted = try_admit_background_write(tracker, [&] { return gate_open; });
    CHECK(static_cast<bool>(admitted));
    CHECK_EQ(tracker.in_flight(), 1u);

    std::atomic<int> phase{0};
    std::thread joiner([&] {
        phase.store(1, std::memory_order_release);
        tracker.drain();
        phase.store(3, std::memory_order_release);
    });
    while (phase.load(std::memory_order_acquire) != 1) std::this_thread::yield();
    while (tracker.waiting_drainers() == 0 && phase.load(std::memory_order_acquire) != 3) std::this_thread::yield();
    CHECK_EQ(tracker.waiting_drainers(), 1u);
    CHECK_EQ(phase.load(std::memory_order_acquire), 1);

    // Suspend/join closes admission, but the already admitted writer must finish before drain returns.
    gate_open = false;
    auto rejected = try_admit_background_write(tracker, [&] { return gate_open; });
    CHECK(!static_cast<bool>(rejected));
    int mutations = 0;
    ++mutations;
    admitted.reset();
    while (phase.load(std::memory_order_acquire) != 3) std::this_thread::yield();
    CHECK_EQ(mutations, 1);
    CHECK_EQ(tracker.in_flight(), 0u);

    // Once drain returns, no new mutation can be admitted.
    auto after_join = try_admit_background_write(tracker, [&] { return gate_open; });
    CHECK(!static_cast<bool>(after_join));
    CHECK_EQ(mutations, 1);
    joiner.join();
}

static void test_library_grid_layout() {
    using application::LibraryGridLayout;
    using application::LibraryGridMetrics;
    using application::RecencyBucket;
    using application::build_library_grid_layout;

    // 7 Today + 5 Yesterday (n=12, 6 columns, 1080p viewport):
    // Row 0 = Today [0..5], Row 1 = Today [6], Row 2 = Yesterday [7..11].
    const int64_t now = 1735170000;
    std::vector<int64_t> epochs;
    for (int i = 0; i < 7; ++i) epochs.push_back(now - 3600 - i * 600);
    for (int i = 0; i < 5; ++i) epochs.push_back(now - 90000 - i * 600);

    LibraryGridMetrics m;
    m.grouped = true;
    m.columns = 6;
    m.origin_x = 80;
    m.section_y = 355;
    m.header_h = 48;
    m.card_w = 280;
    m.card_h = 280;
    m.gap_x = 16;
    m.gap_y = 16;
    m.group_gap_y = 20;
    m.viewport_bottom = 1032;

    const LibraryGridLayout layout = build_library_grid_layout(epochs, now, m);
    CHECK_EQ(layout.item_count, 12);
    CHECK_EQ(static_cast<int>(layout.groups.size()), 2);
    CHECK(layout.groups[0].bucket == RecencyBucket::Today);
    CHECK_EQ(layout.groups[0].start_index, 0);
    CHECK_EQ(layout.groups[0].count, 7);
    CHECK_EQ(layout.groups[0].row_count, 2);
    CHECK(layout.groups[1].bucket == RecencyBucket::Yesterday);
    CHECK_EQ(layout.groups[1].start_index, 7);
    CHECK_EQ(layout.groups[1].count, 5);
    CHECK_EQ(layout.groups[1].row_count, 1);
    CHECK_EQ(layout.row_count(), 3);

    // Visual row/col mapping keeps Yesterday on its own visual row (row 2, cols 0..4).
    for (int i = 0; i < 6; ++i) {
        CHECK_EQ(layout.item_visual_row[static_cast<size_t>(i)], 0);
        CHECK_EQ(layout.item_col[static_cast<size_t>(i)], i);
    }
    CHECK_EQ(layout.item_visual_row[6], 1);
    CHECK_EQ(layout.item_col[6], 0);
    for (int i = 7; i < 12; ++i) {
        CHECK_EQ(layout.item_visual_row[static_cast<size_t>(i)], 2);
        CHECK_EQ(layout.item_col[static_cast<size_t>(i)], i - 7);
    }

    // D-pad Down: idx0 -> idx6 -> idx7 (Yesterday, no dead-end).
    CHECK_EQ(layout.vertical_focus(0, 1), 6);
    CHECK_EQ(layout.vertical_focus(2, 1), 6);
    CHECK_EQ(layout.vertical_focus(6, 1), 7);
    CHECK_EQ(layout.vertical_focus(7, 1), 7);

    // Right from idx6 -> idx7 scrolls cleanly into view and preserves grouped layout (scroll_row > 0).
    int scroll = 0;
    scroll = layout.scroll_row_for_focus(scroll, 6);
    CHECK_EQ(scroll, 0);
    const int scroll_for_7 = layout.scroll_row_for_focus(scroll, 7);
    CHECK(scroll_for_7 > 0);
    const auto cell7 = layout.cell_for_index(7, scroll_for_7);
    CHECK_EQ(cell7.group_index, 1);
    CHECK_EQ(cell7.visual_row, 2);
    CHECK_EQ(cell7.col, 0);
    CHECK_EQ(cell7.x, m.origin_x);
    CHECK(cell7.y >= m.section_y);
    CHECK(cell7.y + cell7.h <= m.viewport_bottom);
    CHECK_EQ(layout.row_header_y(2, scroll_for_7) + m.header_h, cell7.y);

    // D-pad Up returns cleanly from Yesterday -> Today row 1 -> Today row 0, resetting scroll to 0.
    CHECK_EQ(layout.vertical_focus(7, -1), 6);
    CHECK_EQ(layout.vertical_focus(9, -1), 6);
    CHECK_EQ(layout.vertical_focus(6, -1), 0);
    CHECK_EQ(layout.vertical_focus(0, -1), -1);
    CHECK_EQ(layout.scroll_row_for_focus(scroll_for_7, 0), 0);

    // Visible range and next-row prefetch agree with exact grouped rows.
    const auto vis0 = layout.visible_index_range(0);
    CHECK_EQ(vis0.start, 0);
    CHECK_EQ(vis0.end, 7);
    const auto next0 = layout.next_row_index_range(0);
    CHECK_EQ(next0.start, 7);
    CHECK_EQ(next0.end, 12);
    const auto vis_scrolled = layout.visible_index_range(scroll_for_7);
    CHECK(vis_scrolled.start <= 7 && vis_scrolled.end == 12);

    // Flat mode (My games) collapses into one group with 2 rows of 6.
    LibraryGridMetrics flat_m = m;
    flat_m.grouped = false;
    const LibraryGridLayout flat = build_library_grid_layout(epochs, now, flat_m);
    CHECK_EQ(static_cast<int>(flat.groups.size()), 1);
    CHECK_EQ(flat.row_count(), 2);
    CHECK_EQ(flat.vertical_focus(0, 1), 6);
    CHECK_EQ(flat.vertical_focus(1, 1), 7);

    // Row-edge horizontal clamping in both grouped and flat 6-column grids.
    CHECK_EQ(layout.horizontal_focus(0, -1), 0);
    CHECK_EQ(layout.horizontal_focus(5, 1), 5);
    CHECK_EQ(layout.horizontal_focus(6, -1), 6);
    CHECK_EQ(layout.horizontal_focus(6, 1), 6);
    CHECK_EQ(layout.horizontal_focus(7, -1), 7);
    CHECK_EQ(layout.horizontal_focus(11, 1), 11);
    CHECK_EQ(flat.horizontal_focus(0, -1), 0);
    CHECK_EQ(flat.horizontal_focus(5, 1), 5);
    CHECK_EQ(flat.horizontal_focus(6, -1), 6);
    CHECK_EQ(flat.horizontal_focus(6, 1), 7);
    CHECK_EQ(flat.horizontal_focus(11, 1), 11);

    // Issue #132: 1920x1080 TV Search (keyboard closed) must scroll the focused last row
    // completely inside the viewport with 0 px clipped (2 rows = 10 items, 3 rows = 18 items, 4 rows = 20 items).
    {
        LibraryGridMetrics sm;
        sm.origin_x = 80;
        sm.section_y = 224;
        sm.header_h = 68;  // kSearchGridY (292) - kSearchHeadingY (224)
        sm.card_w = 280;
        sm.card_h = 420;
        sm.gap_x = 16;
        sm.gap_y = 16;
        sm.group_gap_y = 0;
        sm.columns = 6;
        sm.grouped = false;
        sm.viewport_bottom = application::tv_search_viewport_bottom(1080, 0, 48, false, 560, 56, 420);
        CHECK_EQ(sm.viewport_bottom, 1032);
        CHECK_EQ(application::tv_search_viewport_bottom(1080, 0, 48, true, 560, 56, 420), 560 + 56 + 420);

        for (int count : {10, 18, 20}) {
            const std::vector<int64_t> search_epochs(static_cast<size_t>(count), 0);
            const LibraryGridLayout sl = build_library_grid_layout(search_epochs, 0, sm);
            const int last_idx = count - 1;
            const int scroll_for_last = sl.scroll_row_for_focus(0, last_idx);
            CHECK_EQ(scroll_for_last, sl.row_count() - 1);
            const auto cell = sl.cell_for_index(last_idx, scroll_for_last);
            CHECK(cell.y >= 292);
            CHECK(cell.y + cell.h <= sm.viewport_bottom);
            CHECK(cell.y + cell.h <= 1080);  // 0 px clipped on 1080p TV
        }
    }

    // Top-left status badge never collides with top-right favorite star or focused bottom title bar.
    {
        for (int card_h : {280, 420}) {
            const int cx = 80, cy = 292, cw = 280;
            const auto fav = application::tile_favorite_badge_rect(cx, cy, cw);
            const auto gp = application::tile_status_badge_rect(cx, cy, cw, 42, 26, true);
            const auto owned = application::tile_status_badge_rect(cx, cy, cw, 96, 26, true);
            const application::TileCornerRect focused_title_bar{cx, cy + card_h - 96, cw, 96};
            CHECK(!gp.overlaps(fav));
            CHECK(!owned.overlaps(fav));
            CHECK(!gp.overlaps(focused_title_bar));
            CHECK(!owned.overlaps(focused_title_bar));
            CHECK(gp.x == cx + 12 && gp.y == cy + 12);
            CHECK(fav.x == cx + cw - 12 - 30 && fav.y == cy + 12);
        }
        // Long localized Extra-Large badge on narrow/tablet favorited tile clamps cleanly before the star.
        for (int narrow_w : {160, 256, 280}) {
            const auto fav = application::tile_favorite_badge_rect(80, 292, narrow_w);
            const auto long_badge = application::tile_status_badge_rect(80, 292, narrow_w, 240, 26, true);
            CHECK(!long_badge.overlaps(fav));
            CHECK(long_badge.x + long_badge.w <= fav.x - 8);
        }
    }
}

static void test_spatial_navigation() {
    using namespace application;

    // 1. Settings two-state Xbox/PS5 control model.
    {
        const std::vector<SettingsRowMeta> rows = {
            {0, false, false},  // 0: Video quality (slider)
            {0, false, false},  // 1: Frame rate (slider)
            {1, false, true},   // 2: Prefer IPv6 (toggle)
            {1, false, false},  // 3: Cloud region (multi-value)
            {2, true, false},   // 4: Controllers (action)
            {2, false, true},   // 5: Controller rumble (toggle)
            {3, true, false},   // 6: Check for updates (action)
            {3, true, false},   // 7: Sign out (action)
        };
        SettingsNavState s{0, 0, false, false};

        // Up on row 0 stays clamped at row 0 (never jumps sideways to sidebar).
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Up) == SettingsNavOutcome::None);
        CHECK(!s.category_focus);
        CHECK_EQ(s.focus, 0);

        // Down moves vertically; Left from ANY right-pane row jumps straight to sidebar.
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Down) == SettingsNavOutcome::None);
        CHECK_EQ(s.focus, 1);
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Left) == SettingsNavOutcome::None);
        CHECK(s.category_focus);
        CHECK_EQ(s.category, 0);

        // Right from sidebar restores focus in the active category.
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Right) == SettingsNavOutcome::None);
        CHECK(!s.category_focus);
        CHECK_EQ(s.focus, 1);

        // Right on unfocused multi-value row is a no-op; Confirm enters inline edit mode.
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Right) == SettingsNavOutcome::None);
        CHECK(!s.editing);
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Confirm) == SettingsNavOutcome::None);
        CHECK(s.editing);
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Left) == SettingsNavOutcome::CyclePrev);
        CHECK(s.editing);
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Right) == SettingsNavOutcome::CycleNext);
        CHECK(s.editing);

        // Back unwinds: edit mode -> right pane -> left sidebar -> CloseSettings.
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Back) == SettingsNavOutcome::None);
        CHECK(!s.editing);
        CHECK(!s.category_focus);
        CHECK_EQ(s.focus, 1);
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Back) == SettingsNavOutcome::None);
        CHECK(s.category_focus);
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Back) == SettingsNavOutcome::CloseSettings);

        // Confirm exits edit mode cleanly; Up/Down exit edit mode and step rows.
        s = {0, 1, false, true};
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Confirm) == SettingsNavOutcome::None);
        CHECK(!s.editing);
        CHECK_EQ(s.focus, 1);
        s.editing = true;
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Up) == SettingsNavOutcome::None);
        CHECK(!s.editing);
        CHECK_EQ(s.focus, 0);

        // Exit/Menu close immediately even from inline edit mode.
        s = {0, 0, false, true};
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Exit) == SettingsNavOutcome::CloseSettings);
        CHECK(!s.editing);
        s = {0, 0, false, true};
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Menu) == SettingsNavOutcome::CloseSettings);
        CHECK(!s.editing);

        // LB/RB exits edit mode and switches categories immediately.
        s = {0, 1, false, true};
        CHECK(step_settings_navigation(s, rows, 4, UiAction::PageDown) == SettingsNavOutcome::None);
        CHECK(!s.editing);
        CHECK(!s.category_focus);
        CHECK_EQ(s.category, 1);
        CHECK_EQ(s.focus, 2);

        // 2-state boolean toggle flips immediately on Confirm (never enters edit mode).
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Confirm) ==
              SettingsNavOutcome::ToggleImmediate);
        CHECK(!s.editing);

        // Right on an action row is strictly a no-op; Confirm triggers the action.
        CHECK(step_settings_navigation(s, rows, 4, UiAction::PageDown) == SettingsNavOutcome::None);
        CHECK_EQ(s.category, 2);
        CHECK_EQ(s.focus, 4);
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Right) == SettingsNavOutcome::None);
        CHECK(!s.editing);
        CHECK(step_settings_navigation(s, rows, 4, UiAction::Confirm) ==
              SettingsNavOutcome::TriggerAction);
    }

    // 2. Guide Drawer strict 2D axis separation.
    {
        GuideNavState g;
        g.focus = guide_nav::kItemHome;

        // Left on vertical list is a no-op (never moves upward); Right closes Guide.
        CHECK(step_guide_navigation(g, UiAction::Left, false) == GuideNavOutcome::None);
        CHECK_EQ(g.focus, guide_nav::kItemHome);
        CHECK(step_guide_navigation(g, UiAction::Right, false) == GuideNavOutcome::CloseGuide);

        // Up from Home skips absent LastPlayed -> lands on Profile -> Up enters top tab bar.
        CHECK(step_guide_navigation(g, UiAction::Up, false) == GuideNavOutcome::None);
        CHECK_EQ(g.focus, guide_nav::kItemProfile);
        CHECK(step_guide_navigation(g, UiAction::Up, false) == GuideNavOutcome::None);
        CHECK(g.tab_bar_focused);

        // Top tab bar: Up clamped; Left/Right switches tabs clamped; Down enters Profile on Primary.
        CHECK(step_guide_navigation(g, UiAction::Up, true) == GuideNavOutcome::None);
        CHECK(g.tab_bar_focused);
        CHECK(step_guide_navigation(g, UiAction::Right, true) == GuideNavOutcome::SwitchTab);
        CHECK_EQ(g.tab, 1);
        CHECK(step_guide_navigation(g, UiAction::Right, true) == GuideNavOutcome::SwitchTab);
        CHECK_EQ(g.tab, 2);
        CHECK(step_guide_navigation(g, UiAction::Right, true) == GuideNavOutcome::None);
        CHECK_EQ(g.tab, 2);
        CHECK(step_guide_navigation(g, UiAction::Left, true) == GuideNavOutcome::SwitchTab);
        CHECK(step_guide_navigation(g, UiAction::Left, true) == GuideNavOutcome::SwitchTab);
        CHECK_EQ(g.tab, 0);
        g.focus = guide_nav::kItemSearch;
        CHECK(step_guide_navigation(g, UiAction::Down, true) == GuideNavOutcome::None);
        CHECK(!g.tab_bar_focused);
        CHECK_EQ(g.focus, guide_nav::kItemProfile);

        // Down from Search enters bottom 4-icon dock (Controllers); Left/Right clamped on dock;
        // Down stays clamped on dock; Up steps cleanly back to Search.
        g.focus = guide_nav::kItemSearch;
        g.saved_dock_index = 0;
        CHECK(step_guide_navigation(g, UiAction::Down, true) == GuideNavOutcome::None);
        CHECK_EQ(g.focus, guide_nav::kDockFirst);
        CHECK(step_guide_navigation(g, UiAction::Left, true) == GuideNavOutcome::None);
        CHECK_EQ(g.focus, guide_nav::kDockFirst);
        CHECK(step_guide_navigation(g, UiAction::Down, true) == GuideNavOutcome::None);
        CHECK_EQ(g.focus, guide_nav::kDockFirst);
        CHECK(step_guide_navigation(g, UiAction::Right, true) == GuideNavOutcome::None);
        CHECK_EQ(g.focus, guide_nav::kDockFirst + 1);  // Settings
        CHECK(step_guide_navigation(g, UiAction::Right, true) == GuideNavOutcome::None);
        CHECK(step_guide_navigation(g, UiAction::Right, true) == GuideNavOutcome::None);
        CHECK_EQ(g.focus, guide_nav::kDockLast);       // Quit
        CHECK(step_guide_navigation(g, UiAction::Right, true) == GuideNavOutcome::None);
        CHECK_EQ(g.focus, guide_nav::kDockLast);       // Clamped, no wrap
        CHECK(step_guide_navigation(g, UiAction::Up, true) == GuideNavOutcome::None);
        CHECK_EQ(g.focus, guide_nav::kItemSearch);
        CHECK(step_guide_navigation(g, UiAction::Down, true) == GuideNavOutcome::None);
        CHECK_EQ(g.focus, guide_nav::kDockLast);       // Restores saved dock slot

        // LB/RB switches Guide tabs from anywhere inside Guide.
        CHECK(step_guide_navigation(g, UiAction::PageDown, true) == GuideNavOutcome::SwitchTab);
        CHECK_EQ(g.tab, 1);
        CHECK(step_guide_navigation(g, UiAction::PageUp, true) == GuideNavOutcome::SwitchTab);
        CHECK_EQ(g.tab, 0);
    }

    // 3. Top shell LB/RB instant section switching and spatially aligned Up-into-Header.
    {
        CHECK(next_top_shell_section(TopShellSection::Home, 1) == TopShellSection::Library);
        CHECK(next_top_shell_section(TopShellSection::Library, 1) == TopShellSection::Search);
        CHECK(next_top_shell_section(TopShellSection::Search, 1) == TopShellSection::Consoles);
        CHECK(next_top_shell_section(TopShellSection::Consoles, 1) == TopShellSection::Home);
        CHECK(next_top_shell_section(TopShellSection::Home, -1) == TopShellSection::Consoles);

        CHECK_EQ(step_header_cursor(0, -1, 7), 0);
        CHECK_EQ(step_header_cursor(6, 1, 7), 6);
        CHECK_EQ(step_header_cursor(2, 1, 7), 3);

        for (int slot = 1; slot <= 6; ++slot) CHECK_EQ(header_cursor_for_home_jump(slot), slot);
        CHECK_EQ(header_cursor_for_home_lower(0), 1);
        CHECK_EQ(header_cursor_for_home_lower(1), 3);
        CHECK_EQ(header_cursor_for_home_lower(2), 4);
        CHECK_EQ(header_cursor_for_consoles_slot(0), 4);
        CHECK_EQ(header_cursor_for_consoles_slot(3), 4);
        CHECK_EQ(header_cursor_for_consoles_slot(4), 5);
        CHECK_EQ(header_cursor_for_consoles_slot(5), 6);
    }

    // 4. Search OSK seamless vertical entry/exit and row-edge clamping.
    {
        const std::vector<int> rows = {10, 10, 10, 10};
        // Row 0 edge clamping + Up exits to Search capsule.
        auto r = step_osk_navigation(0, rows, UiAction::Left, true);
        CHECK(r.outcome == OskNavOutcome::Stay && r.key_focus == 0);
        r = step_osk_navigation(9, rows, UiAction::Right, true);
        CHECK(r.outcome == OskNavOutcome::Stay && r.key_focus == 9);
        r = step_osk_navigation(4, rows, UiAction::Up, true);
        CHECK(r.outcome == OskNavOutcome::ExitToSearchCapsule);

        // Bottom row Down exits to result #1 when results exist; clamps when empty.
        r = step_osk_navigation(33, rows, UiAction::Down, true);
        CHECK(r.outcome == OskNavOutcome::ExitToFirstResult);
        r = step_osk_navigation(33, rows, UiAction::Down, false);
        CHECK(r.outcome == OskNavOutcome::Stay && r.key_focus == 33);

        // Row 1 Left/Right stays clamped on row 1.
        r = step_osk_navigation(10, rows, UiAction::Left, true);
        CHECK(r.outcome == OskNavOutcome::Stay && r.key_focus == 10);
        r = step_osk_navigation(19, rows, UiAction::Right, true);
        CHECK(r.outcome == OskNavOutcome::Stay && r.key_focus == 19);
    }
}

static void test_stream_hud_formatting_and_frame_deadline() {
    using application::FrameWaitInputs;
    using application::HudSeverity;
    using application::StreamHudSampler;
    using application::StreamHudView;
    using application::format_stream_hud;
    using application::frame_wait_ms;
    using application::hud_next_deadline_ms;

    // Off mode produces an empty hidden view.
    StreamStats stats;
    stats.delivered_resolution_valid = true;
    stats.delivered_width = 1920;
    stats.delivered_height = 1080;
    stats.rtt_valid = true;
    stats.rtt_ms = 24;
    stats.video_bytes = 15000000;  // 15 MB over 10 s -> 12.0 Mbps
    stats.video_frames = 600;
    stats.window.packets = 500;
    stats.window.arrival_packets = 500;
    stats.window.loss_permille = 2;  // 0.2%
    stats.window.jitter_ms = 3;
    stats.video_feed.last_us = 3400;
    stats.video_codec = "H.264 Main L4.2";
    stats.region = "weu";
    stats.backend = "ndl-webos5";

    const StreamHudView off = format_stream_hud(stats, 10.0, 60.0, 0);
    CHECK(!off.visible());
    CHECK(off.primary.empty());
    CHECK(off.secondary.empty());

    // Compact mode: single row (Res+FPS, PING, BR, LOSS) with Signal Lime healthy severities.
    const StreamHudView compact = format_stream_hud(stats, 10.0, 60.0, 1);
    CHECK(compact.visible());
    CHECK_EQ(compact.mode, 1);
    CHECK_EQ(compact.primary.size(), 4u);
    CHECK(compact.secondary.empty());
    CHECK_EQ(compact.primary[0].value, std::string("1080p 60 fps"));
    CHECK(compact.primary[0].severity == HudSeverity::Healthy);
    CHECK_EQ(compact.primary[1].label, std::string("PING"));
    CHECK_EQ(compact.primary[1].value, std::string("24 ms"));
    CHECK(compact.primary[1].severity == HudSeverity::Healthy);
    CHECK_EQ(compact.primary[2].label, std::string("BR"));
    CHECK_EQ(compact.primary[2].value, std::string("12.0 Mbps"));
    CHECK(compact.primary[2].severity == HudSeverity::Healthy);
    CHECK_EQ(compact.primary[3].label, std::string("LOSS"));
    CHECK_EQ(compact.primary[3].value, std::string("0.2%"));
    CHECK(compact.primary[3].severity == HudSeverity::Healthy);

    // Missing RTT, cap fallback bitrate, and >1% / >3% packet loss warning/critical severities.
    StreamStats degraded;
    degraded.requested_height = 720;
    degraded.rtt_valid = false;
    degraded.effective_cap_kbps = 8500;
    degraded.window.packets = 100;
    degraded.window.loss_permille = 15;  // 1.5% -> Warning
    const StreamHudView warn_view = format_stream_hud(degraded, 0.0, 30.0, 1);
    CHECK_EQ(warn_view.primary[0].value, std::string("720p 30 fps"));
    CHECK_EQ(warn_view.primary[1].value, std::string("--"));
    CHECK(warn_view.primary[1].severity == HudSeverity::Neutral);
    CHECK_EQ(warn_view.primary[2].value, std::string("8.5 Mbps"));
    CHECK(warn_view.primary[2].severity == HudSeverity::Neutral);
    CHECK_EQ(warn_view.primary[3].value, std::string("1.5%"));
    CHECK(warn_view.primary[3].severity == HudSeverity::Warning);

    degraded.window.loss_permille = 45;  // 4.5% -> Critical
    const StreamHudView crit_view = format_stream_hud(degraded, 0.0, 30.0, 1);
    CHECK_EQ(crit_view.primary[3].value, std::string("4.5%"));
    CHECK(crit_view.primary[3].severity == HudSeverity::Critical);

    // Detailed mode: two rows adding DT, JITTER, CODEC, REGION, BACKEND (PATH omitted when Unknown).
    const StreamHudView detailed = format_stream_hud(stats, 10.0, 60.0, 2, 14800.0);
    CHECK(detailed.visible());
    CHECK_EQ(detailed.mode, 2);
    CHECK_EQ(detailed.primary[2].value, std::string("14.8 Mbps"));
    CHECK_EQ(detailed.secondary.size(), 5u);
    CHECK_EQ(detailed.secondary[0].label, std::string("DT"));
    CHECK_EQ(detailed.secondary[0].value, std::string("3.4 ms"));
    CHECK(detailed.secondary[0].severity == HudSeverity::Healthy);
    CHECK_EQ(detailed.secondary[1].label, std::string("JITTER"));
    CHECK_EQ(detailed.secondary[1].value, std::string("3 ms"));
    CHECK_EQ(detailed.secondary[2].label, std::string("CODEC"));
    CHECK_EQ(detailed.secondary[2].value, std::string("H.264 Main L4.2"));
    CHECK_EQ(detailed.secondary[3].label, std::string("REGION"));
    CHECK_EQ(detailed.secondary[3].value, std::string("weu"));
    CHECK_EQ(detailed.secondary[4].label, std::string("BACKEND"));
    CHECK_EQ(detailed.secondary[4].value, std::string("ndl-webos5"));

    // Sanitized ICE path type (LAN / WAN / Relay) in Detailed HUD only; never in Compact mode.
    {
        StreamStats lan_stats = stats;
        lan_stats.region.clear();
        lan_stats.path_type = StreamPathType::Lan;
        const StreamHudView lan_compact = format_stream_hud(lan_stats, 10.0, 60.0, 1);
        CHECK_EQ(lan_compact.primary.size(), 4u);
        CHECK(lan_compact.secondary.empty());
        const StreamHudView lan_det = format_stream_hud(lan_stats, 10.0, 60.0, 2);
        CHECK_EQ(lan_det.secondary.size(), 5u);
        CHECK_EQ(lan_det.secondary[3].label, std::string("PATH"));
        CHECK_EQ(lan_det.secondary[3].value, std::string("LAN"));
        CHECK(lan_det.secondary[3].severity == HudSeverity::Healthy);
        CHECK_EQ(lan_det.secondary[4].label, std::string("BACKEND"));

        StreamStats wan_stats = stats;
        wan_stats.path_type = StreamPathType::Wan;
        const StreamHudView wan_det = format_stream_hud(wan_stats, 10.0, 60.0, 2);
        CHECK_EQ(wan_det.secondary.size(), 6u);
        CHECK_EQ(wan_det.secondary[3].label, std::string("PATH"));
        CHECK_EQ(wan_det.secondary[3].value, std::string("WAN"));
        CHECK(wan_det.secondary[3].severity == HudSeverity::Neutral);

        StreamStats relay_stats = stats;
        relay_stats.region.clear();
        relay_stats.backend.clear();
        relay_stats.path_type = StreamPathType::Relay;
        const StreamHudView relay_det = format_stream_hud(relay_stats, 10.0, 60.0, 2);
        CHECK_EQ(relay_det.secondary.size(), 4u);
        CHECK_EQ(relay_det.secondary[3].label, std::string("PATH"));
        CHECK_EQ(relay_det.secondary[3].value, std::string("Relay"));
        CHECK(relay_det.secondary[3].severity == HudSeverity::Warning);
    }

    // Security/redaction: hostnames, URLs, IPv4/IPv6, emails and tokens must NEVER leak.
    StreamStats hostile = stats;
    hostile.region = "weu.core.gssv-play-prod.xboxlive.com";
    hostile.backend = "192.168.1.42";
    hostile.video_codec = "https://evil.example.com/codec?token=secret";
    const StreamHudView redacted = format_stream_hud(hostile, 10.0, 60.0, 2);
    for (const auto &m : redacted.secondary) {
        CHECK(m.value.find("xboxlive") == std::string::npos);
        CHECK(m.value.find("192.168") == std::string::npos);
        CHECK(m.value.find("evil") == std::string::npos);
        CHECK(m.value.find("secret") == std::string::npos);
    }
    StreamStats hostile2 = stats;
    hostile2.video_codec = "server.internal.local";
    hostile2.region = "fe80::1";
    hostile2.backend = "user@example.org";
    const StreamHudView redacted2 = format_stream_hud(hostile2, 10.0, 60.0, 2);
    for (const auto &m : redacted2.secondary) {
        CHECK(m.value.find("internal") == std::string::npos);
        CHECK(m.value.find("fe80") == std::string::npos);
        CHECK(m.value.find("example") == std::string::npos);
    }

    // Rolling 1-second sampler computes recent_fps and recent_bitrate_kbps from deltas cleanly,
    // keeping unsampled state distinct from a genuine 0.0 fps / 0.0 kbps stall.
    StreamHudSampler sampler;
    CHECK(!sampler.has_sample);
    sampler.update(1000, 100, 1000000);
    CHECK(!sampler.has_sample);
    CHECK(sampler.recent_fps < 0.0);
    CHECK(sampler.recent_bitrate_kbps < 0.0);
    // Before first rolling window completes, HUD falls back cleanly to lifetime average.
    const StreamHudView pre_window =
        format_stream_hud(stats, 10.0, sampler.recent_fps, 1, sampler.recent_bitrate_kbps);
    CHECK_EQ(pre_window.primary[0].value, std::string("1080p 60 fps"));
    CHECK_EQ(pre_window.primary[2].value, std::string("12.0 Mbps"));

    sampler.update(1100, 106, 1100000);  // < 250ms: ignored
    CHECK(!sampler.has_sample);
    sampler.update(2000, 160, 2500000);  // +60 frames, +1.5 MB over 1.0 s -> 60 fps, 12000 kbps
    CHECK(sampler.has_sample);
    CHECK(std::fabs(sampler.recent_fps - 60.0) < 0.01);
    CHECK(std::fabs(sampler.recent_bitrate_kbps - 12000.0) < 1.0);

    // Genuine stream stall: 0 frames and 0 bytes over a completed 1.0 s window renders 0 fps / 0.0 Mbps
    // instead of masking the stall with lifetime averages or bitrate cap fallback.
    sampler.update(3000, 160, 2500000);
    CHECK(sampler.has_sample);
    CHECK_EQ(sampler.recent_fps, 0.0);
    CHECK_EQ(sampler.recent_bitrate_kbps, 0.0);
    const StreamHudView stalled =
        format_stream_hud(stats, 30.0, sampler.recent_fps, 1, sampler.recent_bitrate_kbps);
    CHECK_EQ(stalled.primary[0].value, std::string("1080p 0 fps"));
    CHECK(stalled.primary[0].severity == HudSeverity::Critical);
    CHECK_EQ(stalled.primary[2].value, std::string("0.0 Mbps"));
    CHECK(stalled.primary[2].severity == HudSeverity::Warning);

    // Frame policy HUD deadline: dormant when HUD off, 1000 ms periodic when HUD on.
    CHECK_EQ(hud_next_deadline_ms(false, 5000, 4500), int64_t(-1));
    CHECK_EQ(hud_next_deadline_ms(true, 5000, 0), int64_t(0));
    CHECK_EQ(hud_next_deadline_ms(true, 5000, 5000), int64_t(application::kFrameWaitHudMs));
    CHECK_EQ(hud_next_deadline_ms(true, 5400, 5000), int64_t(600));
    CHECK_EQ(hud_next_deadline_ms(true, 6000, 5000), int64_t(0));

    FrameWaitInputs wait_off;
    wait_off.streaming = true;
    wait_off.hud_remaining_ms = hud_next_deadline_ms(false, 5000, 5000);
    CHECK_EQ(frame_wait_ms(wait_off), application::kFrameWaitDormantMs);

    FrameWaitInputs wait_on;
    wait_on.streaming = true;
    wait_on.shell_active = true;
    wait_on.hud_remaining_ms = hud_next_deadline_ms(true, 5000, 5000);
    CHECK_EQ(frame_wait_ms(wait_on), application::kFrameWaitHudMs);
}

static void test_favorites_and_library_sort() {
    using namespace application;

    Game g1 = game("ID_Z", "Zelda", true, false);
    g1.added_rank = 0;
    g1.recent = true;
    g1.recent_rank = 2;

    Game g2 = game("ID_A2", "Alpha", true, true);
    g2.added_rank = 2;
    g2.recent = true;
    g2.recent_rank = 0;

    Game g3 = game("ID_A1", "alpha", false, true);  // case-insensitive tie with g2; ID_A1 < ID_A2
    g3.added_rank = 1;
    g3.recent = false;

    Game g4 = game("ID_M", "Minecraft", true, false);
    g4.added_rank = -1;  // unknown added_rank: sorts after known added_rank
    g4.recent = true;
    g4.recent_rank = 1;

    Game g5 = game("ID_B", "Beta", false, false);
    g5.added_rank = -1;
    g5.recent = false;

    const std::vector<Game> catalog = {g1, g2, g3, g4, g5};
    const std::unordered_set<GameId> favs = {"ID_Z", "ID_M"};

    // Facet counts include favorites independently of query.
    const auto counts = filter_facet_counts(catalog, "", favs);
    CHECK_EQ(counts.all, 5);
    CHECK_EQ(counts.favorites, 2);
    const auto qcounts = filter_facet_counts(catalog, "mine", favs);
    CHECK_EQ(qcounts.all, 1);
    CHECK_EQ(qcounts.favorites, 1);

    // favorites_only and kFavorites filter identically.
    {
        CatalogQuery q;
        q.favorites_only = true;
        auto out = filter_games(catalog, q, favs);
        CHECK_EQ(out.size(), 2u);
        CHECK_EQ(out[0].id, std::string("ID_M"));
        CHECK_EQ(out[1].id, std::string("ID_Z"));
    }
    {
        CatalogQuery q;
        q.filters = catalog_filter::kFavorites;
        auto out = filter_games(catalog, q, favs);
        CHECK_EQ(out.size(), 2u);
        CHECK_EQ(out[0].id, std::string("ID_M"));
        CHECK_EQ(out[1].id, std::string("ID_Z"));
    }
    // Empty favorites yields empty result when favorites_only is set.
    {
        CatalogQuery q;
        q.favorites_only = true;
        CHECK(filter_games(catalog, q, {}).empty());
    }

    // Sort: Default on My games (alphabetical, tie-broken case-insensitively by name then id).
    {
        CatalogQuery q;
        q.sort = LibrarySort::Default;
        auto out = filter_games(catalog, q, favs);
        CHECK_EQ(out.size(), 5u);
        CHECK_EQ(out[0].id, std::string("ID_A1"));
        CHECK_EQ(out[1].id, std::string("ID_A2"));
        CHECK_EQ(out[2].id, std::string("ID_B"));
        CHECK_EQ(out[3].id, std::string("ID_M"));
        CHECK_EQ(out[4].id, std::string("ID_Z"));
    }

    // Sort: Default on Recently played preserves recent_rank.
    {
        CatalogQuery q;
        q.filters = catalog_filter::kRecent;
        q.sort = LibrarySort::Default;
        auto out = filter_games(catalog, q, favs);
        CHECK_EQ(out.size(), 3u);
        CHECK_EQ(out[0].id, std::string("ID_A2"));  // rank 0
        CHECK_EQ(out[1].id, std::string("ID_M"));   // rank 1
        CHECK_EQ(out[2].id, std::string("ID_Z"));   // rank 2
    }

    // Sort: Alphabetical overrides recent_rank on Recently played tab too.
    {
        CatalogQuery q;
        q.filters = catalog_filter::kRecent;
        q.sort = LibrarySort::Alphabetical;
        auto out = filter_games(catalog, q, favs);
        CHECK_EQ(out.size(), 3u);
        CHECK_EQ(out[0].id, std::string("ID_A2"));
        CHECK_EQ(out[1].id, std::string("ID_M"));
        CHECK_EQ(out[2].id, std::string("ID_Z"));
    }

    // Sort: RecentlyAdded orders known added_rank ascending, then unknown added_rank A-Z.
    {
        CatalogQuery q;
        q.sort = LibrarySort::RecentlyAdded;
        auto out = filter_games(catalog, q, favs);
        CHECK_EQ(out.size(), 5u);
        CHECK_EQ(out[0].id, std::string("ID_Z"));   // added_rank 0
        CHECK_EQ(out[1].id, std::string("ID_A1"));  // added_rank 1
        CHECK_EQ(out[2].id, std::string("ID_A2"));  // added_rank 2
        CHECK_EQ(out[3].id, std::string("ID_B"));   // unknown -> A-Z
        CHECK_EQ(out[4].id, std::string("ID_M"));   // unknown -> A-Z
    }
    // RecentlyAdded fallback when all added_rank == -1 falls back cleanly to A-Z.
    {
        std::vector<Game> unranked = {game("Z", "Zebra"), game("A", "Ant"), game("M", "Moose")};
        CatalogQuery q;
        q.sort = LibrarySort::RecentlyAdded;
        auto out = filter_games(unranked, q);
        CHECK_EQ(out[0].id, std::string("A"));
        CHECK_EQ(out[1].id, std::string("M"));
        CHECK_EQ(out[2].id, std::string("Z"));
    }

    // Sort: FavoritesFirst pins favorites A-Z first, then non-favorites in default order.
    {
        CatalogQuery q;
        q.sort = LibrarySort::FavoritesFirst;
        auto out = filter_games(catalog, q, favs);
        CHECK_EQ(out.size(), 5u);
        CHECK_EQ(out[0].id, std::string("ID_M"));   // fav A-Z
        CHECK_EQ(out[1].id, std::string("ID_Z"));   // fav A-Z
        CHECK_EQ(out[2].id, std::string("ID_A1"));  // non-fav default
        CHECK_EQ(out[3].id, std::string("ID_A2"));
        CHECK_EQ(out[4].id, std::string("ID_B"));
    }
    // FavoritesFirst with empty favorites matches Default order cleanly.
    {
        CatalogQuery q;
        q.filters = catalog_filter::kRecent;
        q.sort = LibrarySort::FavoritesFirst;
        auto out = filter_games(catalog, q, {});
        CHECK_EQ(out.size(), 3u);
        CHECK_EQ(out[0].id, std::string("ID_A2"));
        CHECK_EQ(out[1].id, std::string("ID_M"));
        CHECK_EQ(out[2].id, std::string("ID_Z"));
    }

    // Owned-only filter and OwnedFirst sort (Reddit u/Few-Oil-6886).
    {
        std::vector<Game> owned_cat;
        Game gp = game("GP1", "Alpha Game Pass", true);
        gp.entitlement.game_pass = true;
        Game byog_z = game("BYOG_Z", "Zeta Owned BYOG", true);
        byog_z.entitlement.owned = true;
        Game byog_b = game("BYOG_B", "Beta Owned BYOG", true);
        byog_b.entitlement.owned = true;
        Game f2p = game("F2P1", "Free Battle Royale", true);
        f2p.entitlement.free_to_play = true;
        owned_cat = {gp, byog_z, byog_b, f2p};

        // Standalone Owned filter strictly excludes non-owned Game Pass and F2P titles.
        CatalogQuery q_owned;
        q_owned.filters = catalog_filter::kOwned;
        auto only_owned = filter_games(owned_cat, q_owned, {});
        CHECK_EQ(only_owned.size(), 2u);
        CHECK_EQ(only_owned[0].id, std::string("BYOG_B"));
        CHECK_EQ(only_owned[1].id, std::string("BYOG_Z"));

        // Sort: OwnedFirst pins owned titles A-Z first, then non-owned titles A-Z.
        CatalogQuery q_sort;
        q_sort.sort = LibrarySort::OwnedFirst;
        auto sorted = filter_games(owned_cat, q_sort, {});
        CHECK_EQ(sorted.size(), 4u);
        CHECK_EQ(sorted[0].id, std::string("BYOG_B"));
        CHECK_EQ(sorted[1].id, std::string("BYOG_Z"));
        CHECK_EQ(sorted[2].id, std::string("GP1"));
        CHECK_EQ(sorted[3].id, std::string("F2P1"));

        CHECK(next_library_sort(LibrarySort::FavoritesFirst) == LibrarySort::OwnedFirst);
        CHECK(next_library_sort(LibrarySort::OwnedFirst) == LibrarySort::Default);
    }

    // Home featured selection prioritizes pinned favorites not already in top-5 Jump Back In.
    {
        std::vector<Game> home_cat;
        for (int i = 0; i < 6; ++i) {
            Game r = game(("R" + std::to_string(i)).c_str(), ("Recent " + std::to_string(i)).c_str(), true);
            r.recent = true;
            r.recent_rank = i;
            home_cat.push_back(r);
        }
        Game non_rec_1 = game("N1", "Alpha Game", true);
        Game non_rec_fav = game("NF", "Zeta Favorite", true);
        home_cat.push_back(non_rec_1);
        home_cat.push_back(non_rec_fav);
        // R0 is in top-5 Jump Back In (excluded from featured boost); R5 is 6th recent & NF is non-recent.
        const std::unordered_set<GameId> home_favs = {"R0", "R5", "NF"};
        auto featured = select_home_featured(home_cat, home_favs, 3);
        CHECK_EQ(featured.size(), 3u);
        CHECK_EQ(featured[0].id, std::string("R5"));  // "Recent 5" < "Zeta Favorite"
        CHECK_EQ(featured[1].id, std::string("NF"));
        CHECK_EQ(featured[2].id, std::string("N1"));
    }

    // 2D Spatial navigation across Library tabs (Row 0) + filter pills + Favorites + Sort (Row 1).
    {
        using namespace library_filter_nav;
        // Row 0: {kRecent(0), kAll(1), kOwned(5)}
        auto r = step_library_filter_navigation(kRecent, UiAction::Left, false, true);
        CHECK_EQ(r.cursor, kRecent);
        r = step_library_filter_navigation(kRecent, UiAction::Right, false, true);
        CHECK_EQ(r.cursor, kAll);
        r = step_library_filter_navigation(r.cursor, UiAction::Right, false, true);
        CHECK_EQ(r.cursor, kOwned);
        r = step_library_filter_navigation(r.cursor, UiAction::Right, false, true);
        CHECK_EQ(r.cursor, kOwned);  // clamped
        r = step_library_filter_navigation(kAll, UiAction::Up, false, true);
        CHECK(r.outcome == LibraryFilterNavOutcome::FocusHeader);
        r = step_library_filter_navigation(kOwned, UiAction::Down, false, true);
        CHECK_EQ(r.cursor, kFreeToPlay);

        // Row 1: {kGamePass(2), kCloud(3), kFreeToPlay(4), kFavorites(6), kSort(7)}
        // Row 2: {kTouch(8), kMouseKeyboard(9), kGenre(10)}
        r = step_library_filter_navigation(kFreeToPlay, UiAction::Right, false, true);
        CHECK_EQ(r.cursor, kFavorites);
        r = step_library_filter_navigation(r.cursor, UiAction::Right, false, true);
        CHECK_EQ(r.cursor, kSort);
        r = step_library_filter_navigation(r.cursor, UiAction::Right, false, true);
        CHECK_EQ(r.cursor, kSort);  // clamped at Sort
        r = step_library_filter_navigation(kSort, UiAction::Confirm, false, true);
        CHECK(r.outcome == LibraryFilterNavOutcome::Activate);
        r = step_library_filter_navigation(kSort, UiAction::Up, false, true);
        CHECK_EQ(r.cursor, kOwned);  // col 4 clamps to col 2 on Row 0
        r = step_library_filter_navigation(kFavorites, UiAction::Down, false, true);
        CHECK_EQ(r.cursor, kGenre);  // col 3 clamps to col 2 on Row 2
        r = step_library_filter_navigation(kGamePass, UiAction::Down, false, true);
        CHECK_EQ(r.cursor, kTouch);
        r = step_library_filter_navigation(kTouch, UiAction::Left, false, true);
        CHECK_EQ(r.cursor, kTouch);  // clamped at Touch
        r = step_library_filter_navigation(kTouch, UiAction::Right, false, true);
        CHECK_EQ(r.cursor, kMouseKeyboard);
        r = step_library_filter_navigation(r.cursor, UiAction::Right, false, true);
        CHECK_EQ(r.cursor, kGenre);
        r = step_library_filter_navigation(r.cursor, UiAction::Right, false, true);
        CHECK_EQ(r.cursor, kGenre);  // clamped at Genre
        r = step_library_filter_navigation(kGenre, UiAction::Confirm, false, true);
        CHECK(r.outcome == LibraryFilterNavOutcome::Activate);
        r = step_library_filter_navigation(kMouseKeyboard, UiAction::Up, false, true);
        CHECK_EQ(r.cursor, kCloud);
        r = step_library_filter_navigation(kGenre, UiAction::Down, false, true);
        CHECK(r.outcome == LibraryFilterNavOutcome::FocusGrid);
        r = step_library_filter_navigation(kGenre, UiAction::Down, false, false);
        CHECK(r.outcome == LibraryFilterNavOutcome::Stay);  // no titles -> stay on Row 2

        // Shared "My games" selection stays active when combined with facet pills.
        CHECK(catalog_filter_selected(catalog_filter::kAll, 1));
        CHECK(catalog_filter_selected(catalog_filter::kGamePass, 1));
        CHECK(catalog_filter_selected(catalog_filter::kGamePass, 2));
        CHECK(catalog_filter_selected(catalog_filter::kGamePass | catalog_filter::kFavorites, 1));
        CHECK(!catalog_filter_selected(catalog_filter::kRecent | catalog_filter::kGamePass, 1));
        CHECK(catalog_filter_selected(catalog_filter::kRecent | catalog_filter::kGamePass, 0));
        CHECK(!catalog_filter_selected(catalog_filter::kOwned | catalog_filter::kCloudPlayable, 1));
        CHECK(catalog_filter_selected(catalog_filter::kOwned | catalog_filter::kCloudPlayable, 5));
    }
}

static void test_guide_chord_and_stream_menu() {
    using namespace application;

    GuideChordDetector chord;
    CHECK_EQ(chord.next_deadline_ms(), int64_t{-1});

    // Single-button holds never trigger.
    CHECK(!chord.update(true, false, 100));
    CHECK(!chord.update(true, false, 1000));
    CHECK_EQ(chord.next_deadline_ms(), int64_t{-1});
    CHECK(!chord.update(false, true, 1100));
    CHECK(!chord.update(false, true, 2000));
    CHECK_EQ(chord.next_deadline_ms(), int64_t{-1});

    // Brief tap (< 350ms) does not fire.
    CHECK(!chord.update(true, true, 2000));
    CHECK_EQ(chord.next_deadline_ms(), int64_t{2000 + GuideChordDetector::kGuideChordHoldMs});
    CHECK(!chord.update(true, true, 2349));
    CHECK(!chord.update(true, false, 2350));  // released one button just in time
    CHECK_EQ(chord.next_deadline_ms(), int64_t{-1});

    // Continuous hold >= 350ms fires exactly once and stays latched while held.
    CHECK(!chord.update(true, true, 3000));
    CHECK_EQ(chord.next_deadline_ms(), int64_t{3350});
    CHECK(!chord.update(true, true, 3349));
    CHECK(chord.update(true, true, 3350));
    CHECK_EQ(chord.next_deadline_ms(), int64_t{-1});
    CHECK(!chord.update(true, true, 3500));
    CHECK(!chord.update(true, true, 5000));

    // Re-arms only after at least one button is released.
    CHECK(!chord.update(false, true, 5100));
    CHECK(!chord.update(true, true, 5200));
    CHECK(!chord.update(true, true, 5549));
    CHECK(chord.update(true, true, 5550));

    // reset() clears pending hold without firing.
    CHECK(!chord.update(false, false, 5600));
    CHECK(!chord.update(true, true, 6000));
    CHECK_EQ(chord.next_deadline_ms(), int64_t{6350});
    chord.reset();
    CHECK_EQ(chord.next_deadline_ms(), int64_t{-1});
    CHECK(!chord.update(true, true, 6350));  // starts a fresh 350ms hold from 6350
    CHECK_EQ(chord.next_deadline_ms(), int64_t{6700});
    CHECK(chord.update(true, true, 6700));

    // In-Stream Guide row contract & hit-test parity (Cloud = 7, Remote Play = 8).
    CHECK_EQ(stream_menu_row_count(true), 7);
    CHECK_EQ(stream_menu_row_count(false), 8);
    CHECK_EQ(stream_menu_row_index(true, StreamMenuAction::RestartStream), 1);
    CHECK_EQ(stream_menu_row_index(false, StreamMenuAction::RestartStream), 1);
    CHECK_EQ(stream_menu_row_index(true, StreamMenuAction::RestartConsole), -1);
    CHECK_EQ(stream_menu_row_index(false, StreamMenuAction::RestartConsole), 6);
    CHECK_EQ(stream_menu_row_index(true, StreamMenuAction::QuitApp), 6);
    CHECK_EQ(stream_menu_row_index(false, StreamMenuAction::QuitApp), 7);

    constexpr int kItemBase = 270;
    constexpr int kDockBase = 444;
    for (bool cloud : {true, false}) {
        const int count = stream_menu_row_count(cloud);
        const auto *rows = stream_menu_rows(cloud);
        for (int i = 0; i < count; ++i) {
            CHECK(rows[i].diag_id != nullptr && rows[i].diag_id[0] != '\0');
            CHECK(rows[i].label != nullptr && rows[i].label[0] != '\0');
            CHECK_EQ(stream_menu_focus_for_hit(kItemBase + i, kItemBase, kDockBase, cloud), i);
        }
        CHECK_EQ(stream_menu_focus_for_hit(kItemBase + count, kItemBase, kDockBase, cloud), -1);
        for (int d = 0; d < kStreamMenuDockCount; ++d) {
            CHECK_EQ(stream_menu_focus_for_hit(kDockBase + d, kItemBase, kDockBase, cloud), count + d);
        }
        CHECK_EQ(stream_menu_focus_for_hit(kDockBase + kStreamMenuDockCount, kItemBase, kDockBase, cloud), -1);
    }

    // Verify new handheld UX strings are localized in long locales (German & Russian).
    i18n::set_language("de");
    CHECK(std::string(i18n::tr("Extra large")) != "Extra large");
    CHECK(std::string(i18n::tr("Restart stream")) != "Restart stream");
    CHECK(std::string(i18n::tr("Hold View + Menu for Guide")) != "Hold View + Menu for Guide");
    i18n::set_language("ru");
    CHECK(std::string(i18n::tr("Extra large")) != "Extra large");
    CHECK(std::string(i18n::tr("Restart stream")) != "Restart stream");
    CHECK(std::string(i18n::tr("Hold View + Menu for Guide")) != "Hold View + Menu for Guide");
    i18n::set_language("en");
}

static void test_aspect_ratio_persistence_and_i18n() {
    // Default SettingsState must preserve 16:9 (Fit = 0) out of the box.
    SettingsState def;
    CHECK_EQ(def.aspect_ratio, 0);
    CHECK_EQ(std::string(SettingsState::kAspectRatios[0]), std::string("Fit (16:9)"));
    CHECK_EQ(std::string(SettingsState::kAspectRatios[1]), std::string("Stretch"));
    CHECK_EQ(std::string(SettingsState::kAspectRatioCodes[0]), std::string("fit"));
    CHECK_EQ(std::string(SettingsState::kAspectRatioCodes[1]), std::string("stretch"));
    CHECK_EQ(SettingsState::kAspectRatioCount, 2);

    // Roundtrip Fit and Stretch through JSON serialization.
    for (int mode = 0; mode < SettingsState::kAspectRatioCount; ++mode) {
        SettingsState s;
        s.aspect_ratio = mode;
        const std::string saved = storage::save_settings_text(s);
        CHECK(saved.find(std::string("\"aspect_ratio\": \"") + SettingsState::kAspectRatioCodes[mode] + "\"") !=
              std::string::npos);
        SettingsState loaded;
        loaded.aspect_ratio = 1 - mode;
        storage::load_settings_text(saved, loaded);
        CHECK_EQ(loaded.aspect_ratio, mode);
    }

    // Backward compatibility: missing, unknown, case-insensitive, numeric and out-of-range values.
    {
        SettingsState missing;
        missing.aspect_ratio = 1;
        storage::load_settings_text(R"({"max_kbps": 10000})", missing);
        CHECK_EQ(missing.aspect_ratio, 0);
    }
    {
        SettingsState unknown;
        unknown.aspect_ratio = 1;
        storage::load_settings_text(R"({"aspect_ratio": "zoom"})", unknown);
        CHECK_EQ(unknown.aspect_ratio, 0);
    }
    {
        SettingsState upper;
        storage::load_settings_text(R"({"aspect_ratio": "STRETCH"})", upper);
        CHECK_EQ(upper.aspect_ratio, 1);
    }
    {
        SettingsState num_ok;
        storage::load_settings_text(R"({"aspect_ratio": 1})", num_ok);
        CHECK_EQ(num_ok.aspect_ratio, 1);
    }
    {
        SettingsState num_hi;
        storage::load_settings_text(R"({"aspect_ratio": 99})", num_hi);
        CHECK_EQ(num_hi.aspect_ratio, 1);
    }
    {
        SettingsState num_neg;
        num_neg.aspect_ratio = 1;
        storage::load_settings_text(R"({"aspect_ratio": -5})", num_neg);
        CHECK_EQ(num_neg.aspect_ratio, 0);
    }
    {
        SettingsState wrong_type;
        wrong_type.aspect_ratio = 1;
        storage::load_settings_text(R"({"aspect_ratio": true})", wrong_type);
        CHECK_EQ(wrong_type.aspect_ratio, 0);
    }

    // Verify aspect ratio and presence strings are localized in German and Russian.
    for (const char *lang : {"de", "ru"}) {
        i18n::set_language(lang);
        CHECK(std::string(i18n::tr("Aspect ratio")) != "Aspect ratio");
        CHECK(std::string(i18n::tr("Fit (16:9)")) != "Fit (16:9)");
        CHECK(std::string(i18n::tr("Stretch")) != "Stretch");
        CHECK(std::string(i18n::tr("Appear offline")) != "Appear offline");
        CHECK(std::string(i18n::tr("Away")) != "Away");
        CHECK(std::string(i18n::tr("Signed in")) != "Signed in");
    }
    i18n::set_language("en");
}

static void test_two_button_dialog_focus() {
    using namespace application;

    // Vertical confirm modals (0 = top primary action, 1 = bottom Cancel/Close).
    CHECK_EQ(step_two_button_dialog_focus(1, UiAction::Up, true), 0);
    CHECK_EQ(step_two_button_dialog_focus(0, UiAction::Up, true), 0);
    CHECK_EQ(step_two_button_dialog_focus(0, UiAction::Down, true), 1);
    CHECK_EQ(step_two_button_dialog_focus(1, UiAction::Down, true), 1);
    CHECK_EQ(step_two_button_dialog_focus(1, UiAction::Left, true), 0);
    CHECK_EQ(step_two_button_dialog_focus(0, UiAction::Left, true), 1);
    CHECK_EQ(step_two_button_dialog_focus(1, UiAction::Right, true), 0);
    CHECK_EQ(step_two_button_dialog_focus(0, UiAction::Right, true), 1);
    CHECK_EQ(step_two_button_dialog_focus(0, UiAction::Confirm, true), 0);
    CHECK_EQ(step_two_button_dialog_focus(1, UiAction::Back, true), 1);
    CHECK_EQ(step_two_button_dialog_focus(1, UiAction::Menu, true), 1);
    CHECK_EQ(step_two_button_dialog_focus(-3, UiAction::None, true), 0);
    CHECK_EQ(step_two_button_dialog_focus(9, UiAction::None, true), 1);

    // Horizontal two-button dialogs (0 = left primary action, 1 = right secondary action).
    CHECK_EQ(step_two_button_dialog_focus(1, UiAction::Left, false), 0);
    CHECK_EQ(step_two_button_dialog_focus(0, UiAction::Left, false), 0);
    CHECK_EQ(step_two_button_dialog_focus(0, UiAction::Right, false), 1);
    CHECK_EQ(step_two_button_dialog_focus(1, UiAction::Right, false), 1);
    CHECK_EQ(step_two_button_dialog_focus(1, UiAction::Up, false), 0);
    CHECK_EQ(step_two_button_dialog_focus(0, UiAction::Up, false), 1);
    CHECK_EQ(step_two_button_dialog_focus(1, UiAction::Down, false), 0);
    CHECK_EQ(step_two_button_dialog_focus(0, UiAction::Down, false), 1);
    CHECK_EQ(step_two_button_dialog_focus(0, UiAction::Confirm, false), 0);
    CHECK_EQ(step_two_button_dialog_focus(1, UiAction::Exit, false), 1);
}

static void test_effective_recovery_rtt() {
    using namespace application;

    // Direct LAN + legacy ordered SCTP input: Delayed-SACK 224 ms SRTT must not saturate
    // RtpRecovery wait to 180 ms; it caps cleanly at LAN cadence.
    const int lan_legacy_224 = effective_recovery_rtt_ms(224, true, false);
    CHECK_EQ(lan_legacy_224, kDirectLanLegacyRecoveryRttCapMs);
    const RecoveryTiming lan_timing = recovery_timing(lan_legacy_224, 0);
    CHECK_EQ(lan_timing.max_wait_ms, 55u);
    CHECK_EQ(lan_timing.nack_retry_ms, 20u);
    CHECK(lan_timing.max_wait_ms < 180u);

    // Genuine low LAN RTT passes through below the cap untouched.
    CHECK_EQ(effective_recovery_rtt_ms(4, true, false), 4);
    CHECK_EQ(recovery_max_wait_ms(effective_recovery_rtt_ms(4, true, false)), 45u);
    CHECK_EQ(effective_recovery_rtt_ms(20, true, false), 20);
    // Unknown / non-positive RTT stays unchanged.
    CHECK_EQ(effective_recovery_rtt_ms(-1, true, false), -1);
    CHECK_EQ(effective_recovery_rtt_ms(0, true, false), 0);

    // Non-LAN (relay / srflx / WAN) paths keep full RTT scaling so high-RTT recovery still works.
    CHECK_EQ(effective_recovery_rtt_ms(224, false, false), 224);
    CHECK_EQ(recovery_max_wait_ms(effective_recovery_rtt_ms(224, false, false)), 180u);
    CHECK_EQ(effective_recovery_rtt_ms(60, false, false), 60);
    CHECK_EQ(recovery_max_wait_ms(effective_recovery_rtt_ms(60, false, false)), 135u);

    // Unreliable V2 input keeps full RTT scaling even on direct LAN.
    CHECK_EQ(effective_recovery_rtt_ms(224, true, true), 224);
    CHECK_EQ(effective_recovery_rtt_ms(224, false, true), 224);

    // ICE STUN RTT (rtt_from_ice == true) bypasses the legacy SCTP Delayed-SACK cap completely.
    CHECK_EQ(effective_recovery_rtt_ms(35, true, false, true), 35);
    CHECK_EQ(effective_recovery_rtt_ms(224, true, false, true), 224);
    CHECK_EQ(effective_recovery_rtt_ms(2, true, false, true), 2);
    CHECK_EQ(effective_recovery_rtt_ms(0, true, false, true), 0);
    CHECK_EQ(effective_recovery_rtt_ms(-1, true, false, true), -1);

    // select_effective_rtt_ms: prefers ICE STUN RTT over Delayed-SACK SCTP SRTT on all paths.
    {
        const EffectiveRtt lan_ice = select_effective_rtt_ms(3, 224, true, false);
        CHECK(lan_ice.from_ice);
        CHECK_EQ(lan_ice.hud_ms, 3);
        CHECK_EQ(lan_ice.recovery_ms, 3);

        // Sub-millisecond LAN ICE RTT (0 ms) is valid, must not fall back to SCTP SRTT,
        // and maps monotonically to the 45 ms low-RTT recovery floor (not the 65 ms unknown default).
        const EffectiveRtt zero_ice = select_effective_rtt_ms(0, 224, true, false);
        CHECK(zero_ice.from_ice);
        CHECK_EQ(zero_ice.hud_ms, 0);
        CHECK_EQ(zero_ice.recovery_ms, 0);
        CHECK_EQ(recovery_max_wait_ms(zero_ice.recovery_ms), 45u);

        // Real elevated ICE RTT on Wi-Fi LAN with legacy input passes through without 20 ms cap.
        const EffectiveRtt wifi_lan_ice = select_effective_rtt_ms(45, 224, true, false);
        CHECK(wifi_lan_ice.from_ice);
        CHECK_EQ(wifi_lan_ice.hud_ms, 45);
        CHECK_EQ(wifi_lan_ice.recovery_ms, 45);

        // WAN / modern input with ICE RTT uses ICE RTT directly.
        const EffectiveRtt wan_ice = select_effective_rtt_ms(38, 62, false, true);
        CHECK(wan_ice.from_ice);
        CHECK_EQ(wan_ice.hud_ms, 38);
        CHECK_EQ(wan_ice.recovery_ms, 38);

        // Fallback to SCTP SRTT when ICE RTT is not yet measured (< 0): keeps legacy LAN cap.
        const EffectiveRtt fallback_lan_legacy = select_effective_rtt_ms(-1, 224, true, false);
        CHECK(!fallback_lan_legacy.from_ice);
        CHECK_EQ(fallback_lan_legacy.hud_ms, 224);
        CHECK_EQ(fallback_lan_legacy.recovery_ms, kDirectLanLegacyRecoveryRttCapMs);

        // Fallback to SCTP SRTT on WAN or modern V2 input keeps full SCTP RTT.
        const EffectiveRtt fallback_wan = select_effective_rtt_ms(-1, 88, false, false);
        CHECK(!fallback_wan.from_ice);
        CHECK_EQ(fallback_wan.hud_ms, 88);
        CHECK_EQ(fallback_wan.recovery_ms, 88);

        const EffectiveRtt fallback_modern = select_effective_rtt_ms(-1, 224, true, true);
        CHECK(!fallback_modern.from_ice);
        CHECK_EQ(fallback_modern.hud_ms, 224);
        CHECK_EQ(fallback_modern.recovery_ms, 224);

        // Neither ICE nor SCTP RTT measured yet: unknown (-1) keeps the 65 ms default wait.
        const EffectiveRtt none = select_effective_rtt_ms(-1, -1, true, false);
        CHECK(!none.from_ice);
        CHECK_EQ(none.hud_ms, -1);
        CHECK_EQ(none.recovery_ms, -1);
        CHECK_EQ(recovery_max_wait_ms(none.recovery_ms), 65u);
    }

    // should_sample_rtt: 1 Hz throttle after RTT acquisition; bounded initial retry before RTT.
    {
        CHECK(should_sample_rtt(0, 0, false, false));
        CHECK(should_sample_rtt(500, 0, false, true));

        // Once valid RTT is acquired, 20 ms NACK wakeups must stay throttled for 1000 ms.
        CHECK(!should_sample_rtt(1020, 1000, true, true));
        CHECK(!should_sample_rtt(1500, 1000, true, true));
        CHECK(!should_sample_rtt(1999, 1000, true, true));
        CHECK(should_sample_rtt(2000, 1000, true, true));

        // Before valid RTT is acquired, retries are bounded to 250 ms instead of spinning at 20 ms.
        CHECK(!should_sample_rtt(1020, 1000, true, false));
        CHECK(!should_sample_rtt(1249, 1000, true, false));
        CHECK(should_sample_rtt(1250, 1000, true, false));

        // Backward clock jump recovers cleanly.
        CHECK(should_sample_rtt(900, 1000, true, true));
    }
}

static void test_tizen_ui_worker_deferral() {
    using tv::app_detail::AppWorker;
    using tv::app_detail::run_deferred_ui_transition_if_idle;

    // Nonblocking UI (Tizen/Emscripten): replacing a running worker must return to the event
    // loop without joining, and the deferred action must run only after the worker finishes.
    {
        AppWorker worker;
        worker.set_nonblocking(true);
        std::atomic<bool> started{false};
        std::atomic<bool> release{false};
        std::atomic<bool> continued{false};
        worker.start(
            [&] {
                started.store(true, std::memory_order_release);
                while (!release.load(std::memory_order_acquire))
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            },
            [] {});
        while (!started.load(std::memory_order_acquire)) std::this_thread::yield();

        std::thread unblocker([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            release.store(true, std::memory_order_release);
        });
        const auto defer_started = std::chrono::steady_clock::now();
        std::function<void()> continuation = [&] {
            continued.store(true, std::memory_order_release);
        };
        const bool deferred = worker.defer(continuation);
        const auto defer_elapsed = std::chrono::steady_clock::now() - defer_started;
        CHECK(deferred);
        CHECK(defer_elapsed < std::chrono::milliseconds(100));
        CHECK(worker.busy());
        CHECK(worker.has_pending());
        CHECK(!worker.reap());
        CHECK(!continued.load(std::memory_order_acquire));

        release.store(true, std::memory_order_release);
        unblocker.join();
        while (!worker.finished()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(worker.reap());
        CHECK(continued.load(std::memory_order_acquire));
        CHECK(!worker.has_pending());
        CHECK(!worker.joinable());
    }

    // Nonblocking finish() on a busy worker never blocks and clears any stale continuation.
    {
        AppWorker worker;
        worker.set_nonblocking(true);
        std::atomic<bool> started{false};
        std::atomic<bool> release{false};
        std::atomic<bool> continued{false};
        worker.start(
            [&] {
                started.store(true, std::memory_order_release);
                while (!release.load(std::memory_order_acquire))
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            },
            [] {});
        while (!started.load(std::memory_order_acquire)) std::this_thread::yield();
        std::thread unblocker([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            release.store(true, std::memory_order_release);
        });
        std::function<void()> continuation = [&] {
            continued.store(true, std::memory_order_release);
        };
        CHECK(worker.defer(continuation));
        CHECK(worker.has_pending());
        const auto finish_started = std::chrono::steady_clock::now();
        worker.finish();
        const auto finish_elapsed = std::chrono::steady_clock::now() - finish_started;
        CHECK(finish_elapsed < std::chrono::milliseconds(100));
        CHECK(worker.busy());
        CHECK(!worker.has_pending());
        release.store(true, std::memory_order_release);
        unblocker.join();
        while (!worker.finished()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(worker.reap());
        CHECK(!continued.load(std::memory_order_acquire));
        worker.finish();
        CHECK(!worker.joinable());
    }

    // start() clears a pending continuation from the previous worker; it never fires later.
    {
        AppWorker worker;
        worker.set_nonblocking(true);
        std::atomic<bool> started{false};
        std::atomic<bool> release{false};
        std::atomic<bool> second_started{false};
        std::vector<int> calls;
        worker.start(
            [&] {
                started.store(true, std::memory_order_release);
                while (!release.load(std::memory_order_acquire))
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            },
            [] {});
        while (!started.load(std::memory_order_acquire)) std::this_thread::yield();
        std::function<void()> stale = [&] { calls.push_back(1); };
        CHECK(worker.defer(stale));
        release.store(true, std::memory_order_release);
        while (!worker.finished()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        worker.join_finished();
        CHECK(worker.has_pending());
        worker.start(
            [&] { second_started.store(true, std::memory_order_release); },
            [] {});
        CHECK(!worker.has_pending());
        while (!second_started.load(std::memory_order_acquire) || !worker.finished())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(worker.reap());
        CHECK(calls.empty());
        CHECK(!worker.has_pending());
        CHECK(!worker.joinable());
    }

    // Rapid UI presses collapse to the latest pending continuation.
    {
        AppWorker worker;
        worker.set_nonblocking(true);
        std::atomic<bool> started{false};
        std::atomic<bool> release{false};
        worker.start(
            [&] {
                started.store(true, std::memory_order_release);
                while (!release.load(std::memory_order_acquire))
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            },
            [] {});
        while (!started.load(std::memory_order_acquire)) std::this_thread::yield();
        std::vector<int> calls;
        std::function<void()> first = [&] { calls.push_back(1); };
        std::function<void()> second = [&] { calls.push_back(2); };
        std::function<void()> third = [&] { calls.push_back(3); };
        CHECK(worker.defer(first));
        CHECK(worker.defer(second));
        CHECK(worker.defer(third));
        release.store(true, std::memory_order_release);
        while (!worker.finished()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(worker.reap());
        CHECK_EQ(calls.size(), 1u);
        if (!calls.empty()) CHECK_EQ(calls[0], 3);
    }

    // Nonblocking transition waits for both the worker and the startup background thread.
    {
        AppWorker worker;
        worker.set_nonblocking(true);
        std::atomic<bool> worker_started{false};
        std::atomic<bool> worker_release{false};
        std::atomic<bool> startup_release{false};
        worker.start(
            [&] {
                worker_started.store(true, std::memory_order_release);
                while (!worker_release.load(std::memory_order_acquire))
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
            },
            [] {});
        std::thread startup([&] {
            while (!startup_release.load(std::memory_order_acquire))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });
        while (!worker_started.load(std::memory_order_acquire)) std::this_thread::yield();
        std::vector<int> calls;
        std::function<void()> transition = [&] { calls.push_back(1); };
        CHECK(worker.defer_for_background(true, true, transition));
        CHECK(worker.has_pending());
        worker_release.store(true, std::memory_order_release);
        while (!worker.finished()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        worker.join_finished();
        CHECK(!worker.joinable());
        run_deferred_ui_transition_if_idle(worker, false);
        CHECK(calls.empty());
        CHECK(worker.has_pending());
        startup_release.store(true, std::memory_order_release);
        startup.join();
        run_deferred_ui_transition_if_idle(worker, true);
        CHECK_EQ(calls.size(), 1u);
        if (!calls.empty()) CHECK_EQ(calls[0], 1);
        CHECK(!worker.has_pending());

        // Startup-background-only busy on an idle worker also defers.
        std::function<void()> startup_only = [&] { calls.push_back(2); };
        CHECK(worker.defer_for_background(true, true, startup_only));
        CHECK(!worker.joinable());
        CHECK(worker.has_pending());
        run_deferred_ui_transition_if_idle(worker, false);
        CHECK_EQ(calls.size(), 1u);
        run_deferred_ui_transition_if_idle(worker, true);
        CHECK_EQ(calls.size(), 2u);
        if (calls.size() == 2u) CHECK_EQ(calls[1], 2);
        CHECK(!worker.has_pending());
    }

    // Blocking platforms keep synchronous join semantics and never defer.
    {
        AppWorker worker;
        worker.set_nonblocking(false);
        std::atomic<bool> started{false};
        worker.start(
            [&] {
                started.store(true, std::memory_order_release);
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            },
            [] {});
        while (!started.load(std::memory_order_acquire)) std::this_thread::yield();
        std::function<void()> unused = [] {};
        CHECK(!worker.defer(unused));
        CHECK(worker.busy());
        worker.finish();
        CHECK(worker.finished());
        CHECK(!worker.joinable());
    }

    // join_or_detach_thread: nonblocking detaches live helper threads instead of blocking shutdown.
    {
        std::atomic<bool> gate{false};
        std::atomic<bool> done{false};
        std::atomic<bool> entered{false};
        std::thread live([&] {
            tv::app_detail::ThreadDoneGuard guard{done};
            entered.store(true, std::memory_order_release);
            while (!gate.load(std::memory_order_acquire)) std::this_thread::yield();
        });
        while (!entered.load(std::memory_order_acquire)) std::this_thread::yield();
        CHECK(tv::app_detail::join_or_detach_thread(live, true, done.load(std::memory_order_acquire)));
        CHECK(!live.joinable());
        gate.store(true, std::memory_order_release);
        while (!done.load(std::memory_order_acquire)) std::this_thread::yield();

        // Nonblocking joins cleanly once the thread marked itself done.
        std::atomic<bool> done2{false};
        std::thread finished([&] {
            tv::app_detail::ThreadDoneGuard guard{done2};
        });
        while (!done2.load(std::memory_order_acquire)) std::this_thread::yield();
        CHECK(!tv::app_detail::join_or_detach_thread(finished, true, done2.load(std::memory_order_acquire)));
        CHECK(!finished.joinable());

        // Blocking mode always joins and returns false.
        std::atomic<bool> done3{false};
        std::thread blocking_t([&] {
            tv::app_detail::ThreadDoneGuard guard{done3};
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        });
        CHECK(!tv::app_detail::join_or_detach_thread(blocking_t, false, false));
        CHECK(!blocking_t.joinable());
        CHECK(done3.load(std::memory_order_acquire));
    }
}

static void test_diagnostic_card() {
    using application::DiagnosticCardInput;
    using application::format_diagnostic_card;
    using application::sanitize_diagnostic_text;

    // 1. Bearer, Basic and JWT tokens are redacted.
    const std::string jwt = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.sig_abc123";
    const std::string auth_err =
        sanitize_diagnostic_text("HTTP 401 Authorization: Bearer supersecret99 token=" + jwt);
    CHECK(auth_err.find("supersecret99") == std::string::npos);
    CHECK(auth_err.find("eyJhbGciOiJIUzI1NiJ9") == std::string::npos);
    CHECK(auth_err.find("[redacted]") != std::string::npos);

    const std::string bare_jwt = sanitize_diagnostic_text("auth failed: " + jwt);
    CHECK(bare_jwt.find("eyJhbGciOiJIUzI1NiJ9") == std::string::npos);
    CHECK(bare_jwt.find("[redacted-jwt]") != std::string::npos);

    const std::string basic_err = sanitize_diagnostic_text("Basic dXNlcjpwYXNz");
    CHECK(basic_err.find("dXNlcjpwYXNz") == std::string::npos);

    // 2. Email addresses, IPv4, IPv6 (compressed, full, mapped, zone) and MAC addresses.
    const std::string pii = sanitize_diagnostic_text(
        "user player.one@example.com ipv4=192.168.1.42 ipv6=2001:db8::1 "
        "ll=fe80::1ff:fe23:4567:890a%eth0 mapped=::ffff:192.0.2.1 "
        "mac1=AA:BB:CC:DD:EE:FF mac2=aa-bb-cc-dd-ee-ff");
    CHECK(pii.find("player.one@example.com") == std::string::npos);
    CHECK(pii.find("192.168.1.42") == std::string::npos);
    CHECK(pii.find("2001:db8::1") == std::string::npos);
    CHECK(pii.find("fe80::1ff:fe23:4567:890a") == std::string::npos);
    CHECK(pii.find("192.0.2.1") == std::string::npos);
    CHECK(pii.find("AA:BB:CC:DD:EE:FF") == std::string::npos);
    CHECK(pii.find("aa-bb-cc-dd-ee-ff") == std::string::npos);
    CHECK(pii.find("[redacted-email]") != std::string::npos);
    CHECK(pii.find("[redacted-ip]") != std::string::npos);
    CHECK(pii.find("[redacted-mac]") != std::string::npos);

    // 3. URL query strings (full URL and bare path) and sensitive keys.
    const std::string url = sanitize_diagnostic_text(
        "GET https://example.invalid/auth?access_token=abc&sig=xyz failed /join?code=1234 xuid=2533274790395904");
    CHECK(url.find("access_token=abc") == std::string::npos);
    CHECK(url.find("sig=xyz") == std::string::npos);
    CHECK(url.find("code=1234") == std::string::npos);
    CHECK(url.find("2533274790395904") == std::string::npos);
    CHECK(url.find("https://example.invalid/auth?[redacted]") != std::string::npos);
    CHECK(url.find("/join?[redacted]") != std::string::npos);

    // 4. Control characters are stripped/collapsed and length is strictly bounded.
    const std::string ctrl = sanitize_diagnostic_text(std::string("line1\r\n\x01\x07line2\t\x7f" "line3"));
    CHECK(ctrl.find('\n') == std::string::npos);
    CHECK(ctrl.find('\r') == std::string::npos);
    CHECK(ctrl.find('\x01') == std::string::npos);
    CHECK(ctrl.find('\x7f') == std::string::npos);
    CHECK(ctrl.find("line1") != std::string::npos);
    CHECK(ctrl.find("line2") != std::string::npos);

    const std::string long_in(400, 'a');
    const std::string trunc = sanitize_diagnostic_text(long_in, 80);
    CHECK(trunc.size() <= 80u);
    CHECK(trunc.find("aaa") == std::string::npos);  // 400 'a's redacted as token

    const std::string long_words = "word word word word word word word word word word word word";
    const std::string trunc_words = sanitize_diagnostic_text(long_words, 24);
    CHECK(trunc_words.size() <= 24u);
    CHECK(trunc_words.size() >= 3u && trunc_words.substr(trunc_words.size() - 3) == "...");

    // 4b. Sentence-ending email and IPv4 preserve trailing period; 5-part dotted token is untouched.
    const std::string sent_email = sanitize_diagnostic_text("Contact player.one@example.com.");
    CHECK(sent_email.find("player.one@example.com") == std::string::npos);
    CHECK(sent_email == "Contact [redacted-email].");

    const std::string sent_ip = sanitize_diagnostic_text("Host 192.168.1.42.");
    CHECK(sent_ip.find("192.168.1.42") == std::string::npos);
    CHECK(sent_ip == "Host [redacted-ip].");

    const std::string five_part = sanitize_diagnostic_text("ver 192.168.1.42.5 ok");
    CHECK(five_part.find("192.168.1.42.5") != std::string::npos);

    // 4c. Authorization: XBL3.0 x=<uhs>;<token> redacts full header even for short tokens.
    const std::string xbl = sanitize_diagnostic_text("Authorization: XBL3.0 x=12345;short");
    CHECK(xbl.find("12345") == std::string::npos);
    CHECK(xbl.find("short") == std::string::npos);
    CHECK(xbl.find("[redacted]") != std::string::npos);

    const std::string bare_xbl = sanitize_diagnostic_text("hdr XBL3.0 x=uhs1;tok2 ok");
    CHECK(bare_xbl.find("uhs1") == std::string::npos);
    CHECK(bare_xbl.find("tok2") == std::string::npos);

    // 4d. URL userinfo (including '@' in password) is redacted without leaking user or pass.
    const std::string uinfo = sanitize_diagnostic_text("GET https://user:pass@host/path?q=1");
    CHECK(uinfo.find("user") == std::string::npos);
    CHECK(uinfo.find("pass") == std::string::npos);
    CHECK(uinfo.find("q=1") == std::string::npos);
    CHECK(uinfo == "GET https://[redacted]@host/path?[redacted]");

    const std::string uinfo_at = sanitize_diagnostic_text("GET https://u:p@ss@host/path");
    CHECK(uinfo_at.find("u:p") == std::string::npos);
    CHECK(uinfo_at.find("@ss@") == std::string::npos);
    CHECK(uinfo_at == "GET https://[redacted]@host/path");

    // 4e. Unquoted multi-word PII values redact up to delimiter.
    const std::string mw = sanitize_diagnostic_text(
        "gamertag=John Doe, console_name=Living Room Xbox; real_name: Jane Smith | ok");
    CHECK(mw.find("John") == std::string::npos);
    CHECK(mw.find("Doe") == std::string::npos);
    CHECK(mw.find("Living") == std::string::npos);
    CHECK(mw.find("Room") == std::string::npos);
    CHECK(mw.find("Jane") == std::string::npos);
    CHECK(mw.find("Smith") == std::string::npos);
    CHECK(mw.find("ok") != std::string::npos);

    // 4f. Multi-byte UTF-8 truncation never slices a UTF-8 continuation byte.
    const std::string utf8_in = "ab \xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80 tail";
    for (size_t cap = 4; cap <= utf8_in.size(); ++cap) {
        const std::string out = sanitize_diagnostic_text(utf8_in, cap);
        CHECK(out.size() <= cap);
        // Validate every byte sequence in out is well-formed UTF-8.
        for (size_t p = 0; p < out.size();) {
            const unsigned char b = static_cast<unsigned char>(out[p]);
            size_t len = 1;
            if ((b & 0x80u) == 0) len = 1;
            else if ((b & 0xE0u) == 0xC0u) len = 2;
            else if ((b & 0xF0u) == 0xE0u) len = 3;
            else if ((b & 0xF8u) == 0xF0u) len = 4;
            else {
                CHECK(false);
                break;
            }
            CHECK(p + len <= out.size());
            for (size_t c = 1; c < len && p + c < out.size(); ++c) {
                CHECK((static_cast<unsigned char>(out[p + c]) & 0xC0u) == 0x80u);
            }
            p += len;
        }
    }

    // 5. Formatted card includes expected diagnostic metadata, stays <= 12 lines, and leaks zero PII.
    DiagnosticCardInput in;
    in.app_version = "1.4.7";
    in.channel = "release";
    in.platform_label = "Android API 34";
    in.abi = "arm64-v8a";
    in.device_model = "Pixel Test";
    in.renderer = "opengles2";
    in.audio_info = "AAudio";
    in.decoder = "H.264 modern";
    in.region = "weu";
    in.region_bypass = "off";
    in.audio_buffer_ms = 40;
    in.stage = "stream";
    in.error_summary =
        "Decoder failed for user@example.com from 10.0.0.5 mac 11:22:33:44:55:66\n" + jwt +
        " https://example.invalid/s?tok=secret";

    const std::string card = format_diagnostic_card(in);
    size_t line_count = 1;
    for (char c : card) {
        if (c == '\n') ++line_count;
    }
    CHECK(line_count <= 12u);
    CHECK(card.find("1.4.7") != std::string::npos);
    CHECK(card.find("release") != std::string::npos);
    CHECK(card.find("Android API 34") != std::string::npos);
    CHECK(card.find("arm64-v8a") != std::string::npos);
    CHECK(card.find("Pixel Test") != std::string::npos);
    CHECK(card.find("opengles2") != std::string::npos);
    CHECK(card.find("AAudio") != std::string::npos);
    CHECK(card.find("40 ms") != std::string::npos);
    CHECK(card.find("H.264 modern") != std::string::npos);
    CHECK(card.find("weu") != std::string::npos);
    CHECK(card.find("stream") != std::string::npos);
    CHECK(card.find("Decoder failed") != std::string::npos);
    CHECK(card.find("user@example.com") == std::string::npos);
    CHECK(card.find("10.0.0.5") == std::string::npos);
    CHECK(card.find("11:22:33:44:55:66") == std::string::npos);
    CHECK(card.find("eyJhbGciOiJIUzI1NiJ9") == std::string::npos);
    CHECK(card.find("tok=secret") == std::string::npos);
}

static void test_form_factor_signin_and_preflight_policy() {
    struct DefaultPort : ports::PlatformPort {
        ports::PlatformCapabilities capabilities() const override { return {}; }
    };
    DefaultPort port;
    const auto def = port.capabilities();
    CHECK(def.form_factor == ports::FormFactor::Tv);
    CHECK(!def.has_touchscreen);
    CHECK(!port.copy_to_clipboard("ABCD-EFGH"));

    // Portable form-factor classification.
    CHECK(!ports::is_portable_form_factor(ports::FormFactor::Tv));
    CHECK(ports::is_portable_form_factor(ports::FormFactor::Phone));
    CHECK(ports::is_portable_form_factor(ports::FormFactor::Tablet));
    CHECK(ports::is_portable_form_factor(ports::FormFactor::Desktop));

    // One-tap SignIn browser launch gate: strictly requires portable form factor + browser open + code.
    ports::PlatformCapabilities caps;
    caps.form_factor = ports::FormFactor::Tv;
    caps.supports_browser_open = false;
    CHECK(!ports::can_open_signin_in_browser(caps, "ABCD-EFGH"));
    caps.supports_browser_open = true;
    // Defense-in-depth: TV form factor never offers browser sign-in even if supports_browser_open is true.
    CHECK(!ports::can_open_signin_in_browser(caps, "ABCD-EFGH"));
    CHECK(!ports::can_open_signin_in_browser(caps, ""));

    for (const ports::FormFactor ff :
         {ports::FormFactor::Phone, ports::FormFactor::Tablet, ports::FormFactor::Desktop}) {
        caps.form_factor = ff;
        caps.supports_browser_open = false;
        CHECK(!ports::can_open_signin_in_browser(caps, "ABCD-EFGH"));
        caps.supports_browser_open = true;
        CHECK(!ports::can_open_signin_in_browser(caps, ""));
        CHECK(ports::can_open_signin_in_browser(caps, "ABCD-EFGH"));
    }

    // Controller preflight bypass: only non-TV touch devices skip the TV modal.
    caps.form_factor = ports::FormFactor::Tv;
    caps.has_touchscreen = false;
    CHECK(!ports::should_bypass_controller_preflight(caps));
    caps.has_touchscreen = true;
    CHECK(!ports::should_bypass_controller_preflight(caps));

    caps.form_factor = ports::FormFactor::Phone;
    caps.has_touchscreen = false;
    CHECK(!ports::should_bypass_controller_preflight(caps));
    caps.has_touchscreen = true;
    CHECK(ports::should_bypass_controller_preflight(caps));

    caps.form_factor = ports::FormFactor::Tablet;
    caps.has_touchscreen = false;
    CHECK(!ports::should_bypass_controller_preflight(caps));
    caps.has_touchscreen = true;
    CHECK(ports::should_bypass_controller_preflight(caps));

    caps.form_factor = ports::FormFactor::Desktop;
    caps.has_touchscreen = false;
    CHECK(!ports::should_bypass_controller_preflight(caps));

    // Verify all 9 supported locales translate the new Sign-In strings.
    const char *const kLangs[] = {"nl", "tr", "fr", "de", "es", "it", "pt", "pl", "ru"};
    const char *const kKeys[] = {
        "Sign in to Xbox",
        "Sign in in browser",
        "Code copied, finish sign-in in browser",
        "Opened in browser",
        "Couldn't open browser. Code copied to clipboard.",
        "Couldn't open browser. Enter the code manually.",
    };
    const std::string prev_lang = i18n::language();
    for (const char *lang : kLangs) {
        i18n::set_language(lang);
        for (const char *key : kKeys) {
            const char *val = i18n::tr(key);
            CHECK(val != nullptr && val[0] != '\0');
            CHECK(std::strcmp(val, key) != 0);
        }
    }
    i18n::set_language(prev_lang);
}

static void test_boot_chime_bounce_rollback_and_defaults() {
    // 1. Boot chime transient-bounce policy: never silence chime inside grace window.
    {
        ui::BootIntroGate gate;
        CHECK(gate.arm(true));
        // Before Frame 0 release: transient background keeps intro and chime alive.
        CHECK(!gate.should_finish_on_background(1.00));
        CHECK(!gate.should_stop_chime_on_background(false, false));
        CHECK(!gate.should_stop_chime_on_background(false, true));

        // Started and inside the 0.40 s grace window: bounce keeps both video and chime alive.
        CHECK(gate.release_frame0(5.00));
        CHECK(!gate.should_finish_on_background(5.20));
        CHECK(!gate.should_stop_chime_on_background(false, true));
        gate.note_background(5.20);
        CHECK(!gate.long_background_expired(5.55));
        // Background persisting >= 0.40 s expires and finishes cleanly on tick or foreground return.
        CHECK(gate.long_background_expired(5.65));
        CHECK(gate.consume_long_background(5.65));
        CHECK(!gate.long_background_expired(5.80));

        // Past grace window while active: background finishes intro and stops chime.
        CHECK(gate.should_finish_on_background(5.45));
        CHECK(gate.finish());
        CHECK(gate.should_stop_chime_on_background(true, true));
        // Already inactive with a late chime started: background still stops chime.
        CHECK(gate.should_stop_chime_on_background(false, true));
        CHECK(!gate.should_stop_chime_on_background(false, false));
    }

    // 2. SettingsState::defaults() resets every modified video/audio/controller/UI field safely.
    {
        SettingsState s;
        s.bitrate = 5;
        s.audio = 4;
        s.resolution = 4;
        s.fps_mode = 2;
        s.locale = 3;
        s.ui_locale = 4;
        s.hud = 2;
        s.layout = 3;
        s.deadzone = 3;
        s.rumble = 0;
        s.trigger_sensitivity = 1;
        s.logs = 1;
        s.codec_profile = 2;
        s.aspect_ratio = 1;
        s.display_mode = 1;
        s.video_upscaling = 2;
        s.video_sharpness = 4;
        s.ui_animations = 3;
        s.startup_sound = 0;
        s.high_contrast = 1;
        s.text_scale = 2;
        s.ui_scale = 4;
        s.prefer_ipv6 = 1;
        s.local_coop = 1;
        s.library_sort = 2;
        s.region = "westeurope";
        s.region_bypass = "jp";

        s.defaults();
        const SettingsState def;
        CHECK_EQ(s.bitrate, def.bitrate);
        CHECK_EQ(s.audio, def.audio);
        CHECK_EQ(s.resolution, def.resolution);
        CHECK_EQ(s.fps_mode, def.fps_mode);
        CHECK_EQ(s.locale, def.locale);
        CHECK_EQ(s.ui_locale, def.ui_locale);
        CHECK_EQ(s.hud, def.hud);
        CHECK_EQ(s.layout, def.layout);
        CHECK_EQ(s.deadzone, def.deadzone);
        CHECK_EQ(s.rumble, def.rumble);
        CHECK_EQ(s.rumble, 1);
        CHECK_EQ(s.rumble_intensity, def.rumble_intensity);
        CHECK_EQ(s.rumble_intensity, 3);
        CHECK_EQ(s.trigger_sensitivity, def.trigger_sensitivity);
        CHECK_EQ(s.trigger_sensitivity, 0);
        CHECK_EQ(s.logs, def.logs);
        CHECK_EQ(s.codec_profile, def.codec_profile);
        CHECK_EQ(s.aspect_ratio, def.aspect_ratio);
        CHECK_EQ(s.display_mode, def.display_mode);
        CHECK_EQ(s.display_mode, 0);
        CHECK_EQ(s.video_upscaling, def.video_upscaling);
        CHECK_EQ(s.video_upscaling, 0);
        CHECK_EQ(s.video_sharpness, def.video_sharpness);
        CHECK_EQ(s.video_sharpness, 2);
        CHECK_EQ(s.ui_animations, def.ui_animations);
        CHECK_EQ(s.startup_sound, def.startup_sound);
        CHECK_EQ(s.high_contrast, def.high_contrast);
        CHECK_EQ(s.text_scale, def.text_scale);
        CHECK_EQ(s.ui_scale, def.ui_scale);
        CHECK_EQ(s.prefer_ipv6, def.prefer_ipv6);
        CHECK_EQ(s.local_coop, def.local_coop);
        CHECK_EQ(s.library_sort, def.library_sort);
        CHECK_EQ(s.region, def.region);
        CHECK_EQ(s.region_bypass, def.region_bypass);
    }

    // 2b. Manual 30 Mbit/s and 25 Mbit/s bitrate caps round-trip cleanly and migrate saved settings.
    {
        CHECK_EQ(SettingsState::kBitrateCount, 11);
        CHECK_EQ(SettingsState::kBitrates[0], 0u);
        CHECK_EQ(SettingsState::kBitrates[1], 30000u);
        CHECK_EQ(SettingsState::kBitrates[2], 25000u);
        CHECK_EQ(SettingsState::kBitrates[3], 20000u);
        CHECK_EQ(SettingsState::kBitrates[4], 15000u);
        CHECK_EQ(SettingsState::kBitrates[10], 1000u);

        auto format_bitrate = [](int idx) -> std::string {
            const unsigned kbps = SettingsState::kBitrates[idx];
            return kbps ? std::to_string(kbps / 1000) + " Mbit/s" : std::string("Auto");
        };
        CHECK_EQ(format_bitrate(1), std::string("30 Mbit/s"));
        CHECK_EQ(format_bitrate(2), std::string("25 Mbit/s"));

        for (unsigned kbps : {0u, 30000u, 25000u, 20000u, 15000u, 1000u}) {
            SettingsState out;
            for (int i = 0; i < SettingsState::kBitrateCount; ++i) {
                if (SettingsState::kBitrates[i] == kbps) out.bitrate = i;
            }
            const std::string saved = storage::save_settings_text(out);
            SettingsState loaded;
            loaded.bitrate = 5;  // non-zero initial state must not survive load
            storage::load_settings_text(saved, loaded);
            CHECK_EQ(SettingsState::kBitrates[loaded.bitrate], kbps);
        }
        // Legacy settings.json saved before 25/30 Mbit/s were added migrates by kbps value.
        SettingsState migrated;
        storage::load_settings_text(R"({"max_kbps": 20000})", migrated);
        CHECK_EQ(migrated.bitrate, 3);
        CHECK_EQ(SettingsState::kBitrates[migrated.bitrate], 20000u);
        storage::load_settings_text(R"({"max_kbps": 15000})", migrated);
        CHECK_EQ(migrated.bitrate, 4);
        CHECK_EQ(SettingsState::kBitrates[migrated.bitrate], 15000u);
    }

    // 3. Fixed Releases rollback URL validation + all 9 locales with zero U+2014 em dashes.
    CHECK(application::is_releases_list_url("https://github.com/batjeciftci/openxcloud/releases"));
    CHECK(!application::is_releases_list_url("http://github.com/batjeciftci/openxcloud/releases"));
    CHECK(!application::is_releases_list_url("https://github.com/batjeciftci/openxcloud/releases/"));
    CHECK(!application::is_releases_list_url("https://github.com/batjeciftci/openxcloud/releases?x=1"));
    CHECK(!application::is_releases_list_url("https://github.com/batjeciftci/openxcloud/releases#top"));
    CHECK(!application::is_releases_list_url("https://github.com/batjeciftci/openxcloud/releases/tag/v1.0.0"));
    CHECK(!application::is_releases_list_url("https://evil.example/batjeciftci/openxcloud/releases"));
    CHECK(!application::is_releases_list_url(""));

    const char *const kLangs[] = {"nl", "tr", "fr", "de", "es", "it", "pt", "pl", "ru"};
    const char *const kKeys[] = {
        "Previous versions",
        "Browse older releases if a newer version has issues on your device. OpenXCloud never downloads or installs packages automatically.",
        "Current version: {version}",
        "Open Releases",
        "Opened Releases in browser",
        "Couldn't open browser. Scan the QR code instead.",
        "Uninstall OpenXCloud first (Android blocks downgrades), then install an older APK from Releases.",
        "Install an older IPK from Releases via Homebrew Channel or webOS Dev Manager.",
        "Sideload an older WGT package from Releases.",
        "Download an older package from Releases and follow your platform's install steps.",
        "Restore defaults?",
        "Resets video, audio, controller, and UI settings to defaults. Your Xbox sign-in stays intact.",
        "Settings reset to defaults",
    };
    const std::string prev_lang = i18n::language();
    for (const char *lang : kLangs) {
        i18n::set_language(lang);
        for (const char *key : kKeys) {
            const char *val = i18n::tr(key);
            CHECK(val != nullptr && val[0] != '\0');
            CHECK(std::strcmp(val, key) != 0);
            CHECK(std::string(val).find("\xE2\x80\x94") == std::string::npos);
        }
    }
    i18n::set_language(prev_lang);
}

static void test_library_back_filter_shortcut() {
    using application::LibraryBackAction;
    using application::resolve_library_back_action;
    constexpr int kFocusFilters = -3;
    constexpr int kFocusSearch = -4;

    // Mid-scroll inside Library grid (focus >= 1, scroll_row > 0, not search_mode):
    // Back jumps straight to filter bar instead of exiting to Home.
    CHECK(resolve_library_back_action(15, 2, false, false, kFocusSearch) ==
          LibraryBackAction::JumpToFilters);
    CHECK(resolve_library_back_action(7, 1, false, true, kFocusSearch) ==
          LibraryBackAction::JumpToFilters);

    // Second Back from filters (or Back when already at scroll_row == 0) exits to Home.
    CHECK(resolve_library_back_action(kFocusFilters, 0, false, false, kFocusSearch) ==
          LibraryBackAction::ExitToHome);
    CHECK(resolve_library_back_action(kFocusFilters, 3, false, false, kFocusSearch) ==
          LibraryBackAction::ExitToHome);
    CHECK(resolve_library_back_action(3, 0, false, false, kFocusSearch) ==
          LibraryBackAction::ExitToHome);

    // Dedicated Search mode still exits directly to Home from grid (filters bar not shown).
    CHECK(resolve_library_back_action(15, 2, true, true, kFocusSearch) ==
          LibraryBackAction::ExitToHome);

    // On search capsule with non-empty query: clears query first; empty query exits to Home.
    CHECK(resolve_library_back_action(kFocusSearch, 0, true, true, kFocusSearch) ==
          LibraryBackAction::ClearQuery);
    CHECK(resolve_library_back_action(kFocusSearch, 0, true, false, kFocusSearch) ==
          LibraryBackAction::ExitToHome);
}

static void test_companion_cast_ui_policies_and_settings() {
    using application::ProfileNavOutcome;
    using application::ProfileRowKind;
    using application::ScreenshotRefusalInput;
    using application::ShellEvent;
    using application::StreamMenuAction;

    // 1. ShellEvent::CompanionEvent mailbox bit is distinct and merges/drains cleanly.
    uint32_t pending = 0;
    pending = application::merge_shell_events(pending, ShellEvent::CompanionEvent);
    CHECK(application::has_shell_event(pending, ShellEvent::CompanionEvent));
    CHECK(!application::has_shell_event(pending, ShellEvent::SessionEvent));
    const uint32_t taken = application::take_shell_events(pending);
    CHECK(application::has_shell_event(taken, ShellEvent::CompanionEvent));
    CHECK_EQ(pending, uint32_t{0});

    // 2. Stream Quick Menu rows: fixed 7 Cloud / 8 Remote Play rows (no LAN Cast-to-TV row).
    CHECK_EQ(application::stream_menu_row_count(true), 7);
    CHECK_EQ(application::stream_menu_row_count(false), 8);
    CHECK_EQ(application::stream_menu_row_index(true, StreamMenuAction::QuitApp), 6);
    CHECK_EQ(application::stream_menu_row_index(false, StreamMenuAction::QuitApp), 7);
    constexpr int kItemBase = 270;
    constexpr int kDockBase = 444;
    CHECK_EQ(application::stream_menu_focus_for_hit(kItemBase + 2, kItemBase, kDockBase, true), 2);
    CHECK_EQ(application::stream_menu_focus_for_hit(kDockBase + 0, kItemBase, kDockBase, true), 7);
    CHECK_EQ(application::stream_menu_focus_for_hit(kDockBase + 0, kItemBase, kDockBase, false), 8);

    // 3. Profile overlay rows: 6 standard rows (AddAccount, Consoles, Controllers, Settings, Search, SignOut).
    {
        const auto rows = application::build_profile_rows(1, true);
        const int ctrl_idx = application::find_profile_row_index(rows, ProfileRowKind::Controllers);
        const int settings_idx = application::find_profile_row_index(rows, ProfileRowKind::Settings);
        CHECK(ctrl_idx >= 0);
        CHECK_EQ(ctrl_idx + 1, settings_idx);

        int focus = 0;
        int scroll = 0;
        for (int i = 0; i < ctrl_idx; ++i) {
            CHECK(application::step_profile_navigation(
                      focus, scroll, 1, true, UiAction::Down,
                      application::kProfileMaxVisibleSwitchAccounts) == ProfileNavOutcome::None);
        }
        CHECK_EQ(focus, ctrl_idx);
        CHECK(application::step_profile_navigation(
                  focus, scroll, 1, true, UiAction::Confirm,
                  application::kProfileMaxVisibleSwitchAccounts) == ProfileNavOutcome::Activate);
    }

    // 4. Screenshot refusal on TV Companion Pairing modal & Phone Cast modal (full & UI readback).
    {
        ScreenshotRefusalInput clean;
        CHECK(application::screenshot_refusal_reason(clean, false) == nullptr);
        CHECK(application::screenshot_refusal_reason(clean, true) == nullptr);

        ScreenshotRefusalInput tv_pair;
        tv_pair.companion_tv_pair_open = true;
        CHECK(application::screenshot_refusal_reason(tv_pair, false) != nullptr);
        CHECK(application::screenshot_refusal_reason(tv_pair, true) != nullptr);

        ScreenshotRefusalInput tv_approval;
        tv_approval.companion_tv_approval_open = true;
        CHECK(application::screenshot_refusal_reason(tv_approval, false) != nullptr);
        CHECK(application::screenshot_refusal_reason(tv_approval, true) != nullptr);

        ScreenshotRefusalInput phone_cast;
        phone_cast.companion_cast_open = true;
        CHECK(application::screenshot_refusal_reason(phone_cast, false) != nullptr);
        CHECK(application::screenshot_refusal_reason(phone_cast, true) != nullptr);
    }

    // 4b. TV Approval modal horizontal D-pad navigation + 400 ms Allow input-arm grace delay.
    {
        using application::kTvApprovalAllowArmDelayMs;
        using application::TvApprovalModalOutcome;
        CHECK_EQ(kTvApprovalAllowArmDelayMs, int64_t{400});

        int focus = 0;  // Initial focus = Allow (1-click OK on TV remote).
        // Confirm on Allow MUST be ignored before 400 ms to prevent accidental/clickjacked Allow.
        CHECK(application::step_tv_approval_modal(focus, UiAction::Confirm, 0) ==
              TvApprovalModalOutcome::None);
        CHECK(application::step_tv_approval_modal(focus, UiAction::Confirm, 399) ==
              TvApprovalModalOutcome::None);
        // Back / Exit and Left/Right navigation work IMMEDIATELY at 0 ms.
        CHECK(application::step_tv_approval_modal(focus, UiAction::Back, 0) ==
              TvApprovalModalOutcome::Decline);
        CHECK(application::step_tv_approval_modal(focus, UiAction::Exit, 0) ==
              TvApprovalModalOutcome::Decline);
        CHECK(application::step_tv_approval_modal(focus, UiAction::Right, 0) ==
              TvApprovalModalOutcome::None);
        CHECK_EQ(focus, 1);
        // Confirm on Decline also works immediately at 0 ms.
        CHECK(application::step_tv_approval_modal(focus, UiAction::Confirm, 0) ==
              TvApprovalModalOutcome::Decline);
        CHECK(application::step_tv_approval_modal(focus, UiAction::Left, 0) ==
              TvApprovalModalOutcome::None);
        CHECK_EQ(focus, 0);
        // At >= 400 ms, Confirm on Allow succeeds cleanly.
        CHECK(application::step_tv_approval_modal(focus, UiAction::Confirm, 400) ==
              TvApprovalModalOutcome::Allow);
        CHECK(application::step_tv_approval_modal(focus, UiAction::Confirm, 500) ==
              TvApprovalModalOutcome::Allow);
    }

    // 4c. TV Approval eligibility policy (blocking dialogs, Error, Busy, Streaming, PiP, SignIn),
    //     stale-generation RPC cancellation policy, and account-transition cleanup policy.
    {
        using companion::CompanionAccountTransition;
        using companion::CompanionRpcOp;
        using companion::TvApprovalUiContext;

        TvApprovalUiContext ok_home;
        ok_home.receiver_enabled = true;
        ok_home.signed_in = true;
        CHECK(companion::is_approval_eligible(companion::evaluate_tv_approval_eligibility(ok_home)));

        // Blocking dialogs (preflight, Quit/Sign-out confirm, Update, Rollback, Diagnostics, BT confirm)
        // and Screen::Error MUST mark tv_busy = true so tv_approval_modal never stacks over them.
        {
            TvApprovalUiContext dlg = ok_home;
            dlg.blocking_dialog_open = true;
            const auto e = companion::evaluate_tv_approval_eligibility(dlg);
            CHECK(e.tv_busy);
            CHECK(!companion::is_approval_eligible(e));
        }
        {
            TvApprovalUiContext err = ok_home;
            err.error_screen = true;
            const auto e = companion::evaluate_tv_approval_eligibility(err);
            CHECK(e.tv_busy);
            CHECK(!companion::is_approval_eligible(e));
        }
        {
            TvApprovalUiContext stream = ok_home;
            stream.active_pip = true;
            CHECK(!companion::is_approval_eligible(
                companion::evaluate_tv_approval_eligibility(stream)));
        }
        {
            TvApprovalUiContext add_acct = ok_home;
            add_acct.add_account_active = true;
            const auto e = companion::evaluate_tv_approval_eligibility(add_acct);
            CHECK(!e.signed_in);
            CHECK(!companion::is_approval_eligible(e));
        }

        // P1-1: cancel_approval_wait unconditionally bumps gen & clears queued continuations/results
        // even when Discover is running (Repro A) or ApprovalPair already completed (Repro B).
        {
            const auto p_behind_disc = companion::plan_cancel_approval_wait(
                /*rpc_running=*/true, CompanionRpcOp::Discover, false, CompanionRpcOp::Discover);
            CHECK(p_behind_disc.bump_generation);
            CHECK(p_behind_disc.clear_pending_continuation);
            CHECK(p_behind_disc.clear_approval_pending);
            CHECK(!p_behind_disc.set_cancel_flag);

            const auto p_completed = companion::plan_cancel_approval_wait(
                /*rpc_running=*/false, CompanionRpcOp::ApprovalPair, true,
                CompanionRpcOp::ApprovalPair);
            CHECK(p_completed.bump_generation);
            CHECK(p_completed.clear_queued_result);
            CHECK(p_completed.clear_pending_continuation);
            CHECK(p_completed.clear_approval_pending);

            const auto p_running = companion::plan_cancel_approval_wait(
                /*rpc_running=*/true, CompanionRpcOp::ApprovalPair, false,
                CompanionRpcOp::ApprovalPair);
            CHECK(p_running.bump_generation);
            CHECK(p_running.set_cancel_flag);
        }

        // P1-1: close_phone_controller_modal cancels Pair/ApprovalPair/Discover/ControllerBind & clears results.
        {
            const auto p_pair = companion::plan_close_phone_controller_modal(
                /*rpc_running=*/true, CompanionRpcOp::Pair, false);
            CHECK(p_pair.bump_generation);
            CHECK(p_pair.set_cancel_flag);
            CHECK(p_pair.clear_pending_continuation);

            const auto p_done = companion::plan_close_phone_controller_modal(
                /*rpc_running=*/false, CompanionRpcOp::Discover, true);
            CHECK(p_done.bump_generation);
            CHECK(p_done.clear_queued_result);
        }

        // P1-4: backgrounding cancels active ApprovalPair / Discover polling.
        {
            const auto p_bg = companion::plan_background_cast_cancel(
                true, CompanionRpcOp::ApprovalPair, true, CompanionRpcOp::ApprovalPair);
            CHECK(p_bg.bump_generation);
            CHECK(p_bg.set_cancel_flag);
            CHECK(p_bg.clear_queued_result);
            CHECK(p_bg.clear_pending_continuation);
        }

        // P1-2 & P2-2: every account transition wipes pairings & stops receiver; AddAccountCommit
        // and RestoreDefaults resync receiver cleanly while SignOut and StartupAuthRejected stay off.
        {
            const auto so = companion::plan_companion_account_cleanup(CompanionAccountTransition::SignOut);
            CHECK(so.wipe_pairings_and_stop);
            CHECK(!so.resync_receiver_after_wipe);

            const auto rej =
                companion::plan_companion_account_cleanup(CompanionAccountTransition::StartupAuthRejected);
            CHECK(rej.wipe_pairings_and_stop);
            CHECK(!rej.resync_receiver_after_wipe);

            const auto add =
                companion::plan_companion_account_cleanup(CompanionAccountTransition::AddAccountCommit);
            CHECK(add.wipe_pairings_and_stop);
            CHECK(add.resync_receiver_after_wipe);

            const auto rst =
                companion::plan_companion_account_cleanup(CompanionAccountTransition::RestoreDefaults);
            CHECK(rst.wipe_pairings_and_stop);
            CHECK(rst.resync_receiver_after_wipe);
        }
    }

    // 5. Settings persistence for companion_receiver (unset -> auto-On on receiver-capable TVs,
    //    preserving explicit saved false in settings.json) + restore defaults reset.
    {
        SettingsState s;
        CHECK_EQ(s.companion_receiver, -1);
        CHECK(s.effective_companion_receiver(true));
        CHECK(!s.effective_companion_receiver(false));
        const std::string def_json = storage::save_settings_text(s);
        CHECK(def_json.find("\"companion_receiver\"") == std::string::npos);

        SettingsState loaded_unset;
        storage::load_settings_text("{\"logs\": false}", loaded_unset);
        CHECK_EQ(loaded_unset.companion_receiver, -1);
        CHECK(loaded_unset.effective_companion_receiver(true));
        CHECK(!loaded_unset.effective_companion_receiver(false));

        s.companion_receiver = 0;
        const std::string off_json = storage::save_settings_text(s);
        CHECK(off_json.find("\"companion_receiver\": false") != std::string::npos);
        SettingsState loaded_off;
        storage::load_settings_text(off_json, loaded_off);
        CHECK_EQ(loaded_off.companion_receiver, 0);
        CHECK(!loaded_off.effective_companion_receiver(true));

        s.companion_receiver = 1;
        const std::string on_json = storage::save_settings_text(s);
        CHECK(on_json.find("\"companion_receiver\": true") != std::string::npos);

        SettingsState loaded;
        storage::load_settings_text(on_json, loaded);
        CHECK_EQ(loaded.companion_receiver, 1);
        CHECK(loaded.effective_companion_receiver(true));
        CHECK(!loaded.effective_companion_receiver(false));

        SettingsState loaded_int;
        storage::load_settings_text("{\"companion_receiver\": 1}", loaded_int);
        CHECK_EQ(loaded_int.companion_receiver, 1);

        loaded.defaults();
        CHECK_EQ(loaded.companion_receiver, -1);
        CHECK(loaded.effective_companion_receiver(true));
    }

    // 6. All Wireless Phone Controller & rehomed Settings/Controllers strings localized across
    //    all 9 non-English locales, zero em dashes.
    const char *const kLangs[] = {"nl", "tr", "fr", "de", "es", "it", "pt", "pl", "ru"};
    const char *const kControllerKeys[] = {
        "Allow phone controllers",
        "Pair phone controller",
        "Phone controller for TV",
        "Use as TV controller",
        "Control OpenXCloud on a TV over Wi-Fi",
        "Phone controller",
        "New PIN",
        "Unpair all devices",
        "Enter this PIN or IP in OpenXCloud on your phone",
        "Paired TVs",
        "Nearby TVs",
        "Forget",
        "Scan again",
        "Enter IP manually",
        "No TVs found on your network",
        "Pair with TV",
        "Enter the 6-digit PIN shown on your TV",
        "Incorrect PIN",
        "Too many attempts. Try again in {n} s",
        "TV unreachable",
        "Sign in on your TV first",
        "TV is busy",
        "Allow phone controller?",
        "{device} wants to connect as a controller on this TV.",
        "Code: {code}",
        "Allow",
        "Decline",
        "Check your TV",
        "Select Allow on {tv}",
        "Enter PIN instead",
        "TV is busy; finish current game or pair in TV Settings",
        "Request declined on TV",
        "Request expired on TV",
        "Another pairing request is already open on this TV",
        "Phone controllers are disabled on this TV",
        "Please wait {n} s before trying again",
        "Tap to connect",
        "Connect",
        "Pairing verification failed",
    };
    const std::string prev_lang = i18n::language();
    for (const char *lang : kLangs) {
        i18n::set_language(lang);
        for (const char *key : kControllerKeys) {
            const char *val = i18n::tr(key);
            CHECK(val != nullptr && val[0] != '\0');
            const bool cognate_code =
                std::strcmp(key, "Code: {code}") == 0 &&
                (std::strcmp(lang, "nl") == 0 || std::strcmp(lang, "de") == 0);
            if (!cognate_code) CHECK(std::strcmp(val, key) != 0);
            CHECK(std::string(val).find("\xE2\x80\x94") == std::string::npos);
        }
    }
    i18n::set_language(prev_lang);

    // 6. Continuous pixel-scroll math on LibraryGridLayout (flat + grouped):
    //    clamping, visible/next-row artwork ranges, D-pad focus sync, and viewport clipping.
    {
        // PhonePortrait 2-column flat grid: 16 tiles (8 rows), section_y=360, viewport_bottom=1450.
        application::LibraryGridMetrics pm;
        pm.origin_x = 24;
        pm.section_y = 360;
        pm.header_h = 52;
        pm.card_w = 328;
        pm.card_h = 328;
        pm.gap_x = 16;
        pm.gap_y = 16;
        pm.group_gap_y = 20;
        pm.columns = 2;
        pm.viewport_bottom = 1450;
        pm.grouped = false;
        std::vector<int64_t> flat_epochs(16, 0);
        const auto pl = application::build_library_grid_layout(flat_epochs, 0, pm);
        const int max_s = pl.max_scroll_px();
        CHECK(max_s > 1000);
        // At scroll_px == 0: row 0 starts at 412, rows 0..3 intersect [360, 1450) -> indices [0, 8), prefetch [8, 10).
        CHECK_EQ(pl.cell_for_index_px(0, 0).y, 412);
        const auto vis0 = pl.visible_index_range_px(0);
        CHECK_EQ(vis0.start, 0);
        CHECK_EQ(vis0.end, 8);
        const auto nxt0 = pl.next_row_index_range_px(0);
        CHECK_EQ(nxt0.start, 8);
        CHECK_EQ(nxt0.end, 10);

        // Dragging finger up by 420px (scroll_px = 420): row 0 is completely above section_y (412 - 420 + 328 = 320 <= 360),
        // row 1 becomes first visible row, and newly visible rows 4..5 enter visible_index_range_px immediately!
        const int scroll_px = 420;
        CHECK_EQ(pl.first_visible_row_px(scroll_px), 1);
        const auto cell0 = pl.cell_for_index_px(0, scroll_px);
        CHECK(cell0.y + cell0.h <= pm.section_y);  // scrolled completely above pinned filter bar!
        const auto vis_scrolled = pl.visible_index_range_px(scroll_px);
        CHECK_EQ(vis_scrolled.start, 2);
        CHECK(vis_scrolled.end >= 10);
        const auto nxt_scrolled = pl.next_row_index_range_px(scroll_px);
        CHECK_EQ(nxt_scrolled.start, vis_scrolled.end);
        CHECK(nxt_scrolled.end > nxt_scrolled.start);

        // Clamped beyond max_scroll_px: last row bottom aligns exactly with viewport_bottom.
        const auto last_cell = pl.cell_for_index_px(15, max_s + 9999);
        CHECK_EQ(last_cell.y + last_cell.h, pm.viewport_bottom);

        // D-pad focus sync brings off-screen focused tile back into view cleanly.
        CHECK_EQ(pl.scroll_px_for_focus(scroll_px, 0), 0);
        CHECK(pl.scroll_px_for_focus(0, 15) == max_s);
        // Focused tile already inside viewport does not jump scroll_px.
        CHECK_EQ(pl.scroll_px_for_focus(scroll_px, 4), scroll_px);

        // PR #133 Review Finding #1: peeking rows in [viewport_bottom, render_bottom) MUST be
        // included in visible_index_range_px() so drawn peeking cards always get live art and
        // backdrop keys (never dangling/blank).
        pm.viewport_top = pm.section_y;
        pm.render_bottom = pm.viewport_bottom + 48;  // e.g. TabletLandscape 48px band below viewport_bottom
        const auto pl_peek = application::build_library_grid_layout(flat_epochs, 0, pm);
        // Row 3 unscrolled y = 412 + 3 * (328 + 16) = 1444. Scroll down by 20px -> row 4 unscrolled y = 1788 ->
        // choose scroll_px so row 4 top lands strictly inside [viewport_bottom=1450, render_bottom=1498):
        // 1788 - 320 = 1468 (in [1450, 1498))!
        const auto peek_vis = pl_peek.visible_index_range_px(320);
        CHECK(peek_vis.end >= 10);  // row 4 (indices 8, 9) peeking at y=1468 MUST be included!
        const auto peek_nxt = pl_peek.next_row_index_range_px(320);
        CHECK_EQ(peek_nxt.start, 10);  // prefetch starts at row 5 right after peeking row 4

        // PR #133 Review Finding #2: filter/sort/Back reset stays at scroll_px == 0 even with a
        // stale saved_focus, and rotation from non-scrolling to scrolling starts drag from exact displayed offset.
        CHECK_EQ(pl_peek.effective_portable_scroll_px(false, false, 0, 0, -3, 15), 0);
        // When tile #15 (1-based focus=16) is focused after rotation (scroll_px=0, scroll_row=0,
        // touch_scroll_active=false), effective_portable_scroll_px matches the rendered offset (> 0)
        // so the first drag delta starts smoothly from it without teleporting to 0.
        const int rot_offset = pl_peek.effective_portable_scroll_px(false, false, 0, 0, 16, 16);
        CHECK(rot_offset > 0);
        CHECK_EQ(rot_offset, pl_peek.effective_portable_scroll_px(false, true, rot_offset, 0, 16, 16));

        // PR #133 Review Finding #3: portable Search pinned heading (viewport_top = section_y + header_h).
        // D-pad Up to row >= 1 MUST align row top to viewport_top (258), never section_y (214), so
        // the top 44 px and focus ring are never clipped behind the pinned heading.
        application::LibraryGridMetrics sm;
        sm.origin_x = 24;
        sm.section_y = 214;
        sm.header_h = 44;
        sm.viewport_top = sm.section_y + sm.header_h;  // 258
        sm.card_w = 328;
        sm.card_h = 492;
        sm.gap_x = 16;
        sm.gap_y = 16;
        sm.group_gap_y = 0;
        sm.columns = 2;
        sm.viewport_bottom = 1450;
        sm.render_bottom = 1466;
        sm.grouped = false;
        const auto sl = application::build_library_grid_layout(flat_epochs, 0, sm);
        // Row 0 y_unscrolled = 258; Row 1 y_unscrolled = 258 + 508 = 766.
        CHECK_EQ(sl.cell_for_index_px(2, 0).y, 766);
        const int synced_r1 = sl.scroll_px_for_focus(1000, 2);  // focus row 1 from below
        CHECK_EQ(synced_r1, 766 - sm.viewport_top);             // 508, NOT 766 - 214 = 552!
        CHECK_EQ(sl.cell_for_index_px(2, synced_r1).y, sm.viewport_top);
        CHECK_EQ(sl.first_visible_row_px(synced_r1), 1);
        CHECK_EQ(sl.scroll_px_for_focus(synced_r1, 0), 0);
    }
}

static void test_companion_wireless_controller_ui_lifecycle() {
    using companion::CompanionControllerAction;
    using companion::CompanionControllerUiState;
    using companion::CompanionRpcOp;

    // 1. Screen::CompanionController lifecycle: enter, Back -> confirm (Keep playing / Disconnect),
    //    and non-TCP fast unbind on background / sign-out / Restore defaults.
    CompanionControllerUiState st;
    CHECK(!st.active);
    CHECK(st.handle_action(UiAction::Back) == CompanionControllerAction::None);

    st.enter("0123456789abcdef", "OpenXCloud TV (webOS)", 42u);
    CHECK(st.active);
    CHECK_EQ(st.tv_id, std::string("0123456789abcdef"));
    CHECK_EQ(st.tv_label, std::string("OpenXCloud TV (webOS)"));
    CHECK_EQ(st.bind_id, uint32_t{42});
    CHECK(!st.confirm_open);

    // Back opens 2-button confirm with safe default focus = 1 (Keep playing).
    CHECK(st.handle_action(UiAction::Back) == CompanionControllerAction::OpenConfirm);
    CHECK(st.confirm_open);
    CHECK_EQ(st.confirm_focus, 1);

    // Confirm on safe default (1) keeps playing and closes confirm cleanly.
    CHECK(st.handle_action(UiAction::Confirm) == CompanionControllerAction::CloseConfirm);
    CHECK(st.active);
    CHECK(!st.confirm_open);

    // Tapping [Disconnect] pill opens confirm; Back dismisses safely.
    CHECK(st.open_confirm() == CompanionControllerAction::OpenConfirm);
    CHECK(st.confirm_open);
    CHECK(st.handle_action(UiAction::Back) == CompanionControllerAction::CloseConfirm);
    CHECK(st.active);
    CHECK(!st.confirm_open);

    // Back -> Up (focus = 0 Disconnect) -> Confirm triggers explicit Disconnect (fast UDP + TCP unbind).
    CHECK(st.handle_action(UiAction::Back) == CompanionControllerAction::OpenConfirm);
    CHECK(st.handle_action(UiAction::Up) == CompanionControllerAction::None);
    CHECK_EQ(st.confirm_focus, 0);
    CHECK(st.handle_action(UiAction::Confirm) == CompanionControllerAction::DisconnectConfirmed);
    const auto explicit_exit = st.exit(/*explicit_disconnect=*/true);
    CHECK(explicit_exit.was_active);
    CHECK(explicit_exit.send_fast_unbind);
    CHECK(explicit_exit.send_tcp_unbind);
    CHECK_EQ(explicit_exit.tv_id, std::string("0123456789abcdef"));
    CHECK_EQ(explicit_exit.bind_id, uint32_t{42});
    CHECK(!st.active);
    CHECK(!st.confirm_open);
    CHECK_EQ(st.bind_id, uint32_t{0});

    // Background / sign-out / Restore defaults: fast UDP unbind ONLY (zero slow TCP block) & clean exit.
    st.enter("fedcba9876543210", "Bedroom TV", 99u);
    CHECK(st.open_confirm() == CompanionControllerAction::OpenConfirm);
    const auto bg_exit = st.exit(/*explicit_disconnect=*/false);
    CHECK(bg_exit.was_active);
    CHECK(bg_exit.send_fast_unbind);
    CHECK(!bg_exit.send_tcp_unbind);
    CHECK(!st.active);
    CHECK(!st.confirm_open);
    CHECK(st.tv_id.empty());

    // Exiting when already inactive is a clean no-op.
    const auto noop_exit = st.exit(true);
    CHECK(!noop_exit.was_active);
    CHECK(!noop_exit.send_fast_unbind);
    CHECK(!noop_exit.send_tcp_unbind);

    // 2. Stale ControllerBind RPC cancellation on modal close and app backgrounding.
    CHECK(companion::rpc_is_modal_owned(CompanionRpcOp::ControllerBind));
    const auto close_plan = companion::plan_close_phone_controller_modal(
        /*rpc_running=*/true, CompanionRpcOp::ControllerBind, /*has_queued_result=*/true);
    CHECK(close_plan.bump_generation);
    CHECK(close_plan.set_cancel_flag);
    CHECK(close_plan.clear_pending_continuation);
    CHECK(close_plan.clear_queued_result);

    const auto bg_plan = companion::plan_background_cast_cancel(
        /*rpc_running=*/true, CompanionRpcOp::ControllerBind, /*has_queued_result=*/true,
        CompanionRpcOp::ControllerBind);
    CHECK(bg_plan.bump_generation);
    CHECK(bg_plan.set_cancel_flag);
    CHECK(bg_plan.clear_queued_result);
    CHECK(bg_plan.clear_pending_continuation);

    // Stale generation, backgrounded state, or closed modal MUST suppress applying a bind result.
    CHECK(companion::should_apply_controller_bind_result(7u, 7u, false, true));
    CHECK(!companion::should_apply_controller_bind_result(6u, 7u, false, true));
    CHECK(!companion::should_apply_controller_bind_result(7u, 7u, true, true));
    CHECK(!companion::should_apply_controller_bind_result(7u, 7u, false, false));

    // 2b. [PR #139 P1-1] Shared orientation & low-latency Wi-Fi lock ownership across Streaming
    //     and CompanionController: neither exit path releases locks while the other mode is active.
    CHECK(!companion::should_hold_streaming_session_locks(false, false));
    CHECK(companion::should_hold_streaming_session_locks(true, false));
    CHECK(companion::should_hold_streaming_session_locks(false, true));
    CHECK(companion::should_hold_streaming_session_locks(true, true));

    // 2c. [PR #139 P2-4] Best-effort ControllerUnbind is preemptable by every user-initiated RPC
    //     and is cancelled immediately on app backgrounding.
    for (CompanionRpcOp op : {CompanionRpcOp::Discover, CompanionRpcOp::Pair,
                              CompanionRpcOp::ApprovalPair, CompanionRpcOp::ForgetTv,
                              CompanionRpcOp::ControllerBind}) {
        CHECK(companion::companion_rpc_is_preemptable(CompanionRpcOp::ControllerUnbind, op));
    }
    CHECK(!companion::companion_rpc_is_preemptable(CompanionRpcOp::ControllerUnbind,
                                                   CompanionRpcOp::ControllerUnbind));
    const auto bg_unbind_plan = companion::plan_background_cast_cancel(
        /*rpc_running=*/true, CompanionRpcOp::ControllerUnbind, /*has_queued_result=*/true,
        CompanionRpcOp::ControllerUnbind);
    CHECK(bg_unbind_plan.bump_generation);
    CHECK(bg_unbind_plan.set_cancel_flag);
    CHECK(bg_unbind_plan.clear_queued_result);

    // 2d. [PR #139 P3-5] slots_full error code maps to the dedicated slot-exhausted message key.
    CHECK_EQ(std::string(companion::controller_bind_error_message_key("slots_full")),
             std::string("No free controller slot on TV"));
    CHECK_EQ(std::string(companion::controller_bind_error_message_key("busy")),
             std::string("Controller already in use on TV"));
    CHECK_EQ(std::string(companion::controller_bind_error_message_key("not_signed_in")),
             std::string("Sign in on your TV first"));
    CHECK_EQ(std::string(companion::controller_bind_error_message_key("disabled")),
             std::string("Phone controllers are disabled on this TV"));
    CHECK_EQ(std::string(companion::controller_bind_error_message_key("timeout")),
             std::string("TV unreachable"));
    CHECK_EQ(std::string(companion::controller_bind_error_message_key("internal_error")),
             std::string("Couldn't connect controller"));

    // 3. All Wireless Controller UI strings exist across all 9 locales without U+2014 em dashes.
    static const char *const kLocales[] = {"nl", "tr", "fr", "de", "es", "it", "pt", "pl", "ru"};
    static const char *const kKeys[] = {
        "Use as controller",
        "Connected to {tv}",
        "Disconnect controller?",
        "Disconnect this phone from {tv}?",
        "Keep playing",
        "Connecting controller...",
        "Controller already in use on TV",
        "No free controller slot on TV",
        "Couldn't connect controller",
    };
    for (const char *loc : kLocales) {
        i18n::set_language(loc);
        for (const char *key : kKeys) {
            const std::string translated = i18n::tr(key);
            CHECK(!translated.empty());
            CHECK(translated != std::string(key));
            CHECK(translated.find("\xE2\x80\x94") == std::string::npos);
        }
    }
    i18n::set_language("en");
}

void test_google_cast_settings_and_ui_policy() {
    // 0. FeatureFlags & experimental_google_cast default Off, persistence round-trip, and gating.
    {
        const FeatureFlags def_flags = default_feature_flags();
        CHECK(!def_flags.google_cast);
        CHECK(!is_google_cast_enabled(true, true, def_flags));
        CHECK(!is_google_cast_enabled(false, true, FeatureFlags{true}));
        CHECK(!is_google_cast_enabled(true, false, FeatureFlags{true}));
        CHECK(is_google_cast_enabled(true, true, FeatureFlags{true}));

        SettingsState st;
        CHECK(!st.experimental_google_cast);
        CHECK(!st.feature_flags().google_cast);
        const std::string def_json = storage::save_settings_text(st);
        CHECK(def_json.find("experimental_google_cast") == std::string::npos);

        // Legacy settings.json without experimental_google_cast defaults cleanly to false.
        SettingsState legacy_loaded;
        legacy_loaded.experimental_google_cast = true;
        storage::load_settings_text(R"({"max_kbps": 10000})", legacy_loaded);
        CHECK(!legacy_loaded.experimental_google_cast);
        CHECK(!is_google_cast_enabled(true, true, legacy_loaded.feature_flags()));

        // Round-trip when enabled.
        st.experimental_google_cast = true;
        CHECK(st.feature_flags().google_cast);
        const std::string on_json = storage::save_settings_text(st);
        CHECK(on_json.find("\"experimental_google_cast\": true") != std::string::npos);

        SettingsState loaded;
        storage::load_settings_text(on_json, loaded);
        CHECK(loaded.experimental_google_cast);
        CHECK(is_google_cast_enabled(true, true, loaded.feature_flags()));

        // Wrong-type JSON values must default safely to false without throwing.
        for (const char *bad_json : {R"({"experimental_google_cast": null})",
                                     R"({"experimental_google_cast": "true"})",
                                     R"({"experimental_google_cast": []})",
                                     R"({"experimental_google_cast": false})",
                                     R"({"experimental_google_cast": 0})"}) {
            SettingsState bad_loaded;
            bad_loaded.experimental_google_cast = true;
            storage::load_settings_text(bad_json, bad_loaded);
            CHECK(!bad_loaded.experimental_google_cast);
        }

        // defaults() resets experimental_google_cast back to false.
        loaded.defaults();
        CHECK(!loaded.experimental_google_cast);

        // Disabling experimental_google_cast resets orphaned GameDetail kCast focus.
        int detail_focus = screens::detail_focus::kCast;
        CHECK_EQ(screens::detail_layout::normalize_focus(detail_focus, true, true),
                 screens::detail_focus::kCast);
        detail_focus = screens::detail_layout::normalize_focus(detail_focus, true, false);
        CHECK_EQ(detail_focus, screens::detail_focus::kPlay);
        CHECK_EQ(screens::detail_layout::normalize_focus(screens::detail_focus::kCast, false, false),
                 screens::detail_focus::kBack);
        CHECK_EQ(screens::detail_layout::normalize_focus(screens::detail_focus::kFavorite, true, false),
                 screens::detail_focus::kFavorite);
    }

    // 1. cast_app_id settings.json persistence: valid 8-hex saved & reloaded, empty omitted, invalid rejected.
    {
        SettingsState st;
        st.cast_app_id = "";
        const std::string empty_json = storage::save_settings_text(st);
        CHECK(empty_json.find("cast_app_id") == std::string::npos);

        st.cast_app_id = "A1B2C3D4";
        const std::string saved_json = storage::save_settings_text(st);
        CHECK(saved_json.find("\"cast_app_id\": \"A1B2C3D4\"") != std::string::npos);

        SettingsState loaded;
        storage::load_settings_text(saved_json, loaded);
        CHECK_EQ(loaded.cast_app_id, std::string("A1B2C3D4"));

        // Invalid values rejected on load AND save.
        for (const char *bad : {"a1b2c3d4", "1234567", "123456789", "GGGGGGGG", "A1B2C3D!"}) {
            SettingsState bad_st;
            bad_st.cast_app_id = bad;
            CHECK(storage::save_settings_text(bad_st).find("cast_app_id") == std::string::npos);

            SettingsState bad_loaded;
            bad_loaded.cast_app_id = "DEADBEEF";
            storage::load_settings_text(std::string(R"({"cast_app_id":")") + bad + "\"}", bad_loaded);
            CHECK(bad_loaded.cast_app_id.empty());
        }
    }

    // 2. App ID resolution precedence (baked default 771890A5, runtime override, and explicit empty fallback).
    CHECK_EQ(std::string(cast::kDefaultGoogleCastAppId), std::string("771890A5"));
    CHECK_EQ(cast::resolve_cast_app_id(""), std::string("771890A5"));
    CHECK_EQ(cast::resolve_cast_app_id("CAFEBABE", "12345678"), std::string("CAFEBABE"));
    CHECK_EQ(cast::resolve_cast_app_id("", "12345678"), std::string("12345678"));
    CHECK_EQ(cast::resolve_cast_app_id("bad", "12345678"), std::string("12345678"));
    CHECK(cast::resolve_cast_app_id("", "").empty());

    // 3. Google Cast Picker RPC cancellation & stale result suppression.
    {
        const auto close_plan = application::plan_close_google_cast_modal(true, true);
        CHECK(close_plan.bump_generation);
        CHECK(close_plan.set_cancel_flag);
        CHECK(close_plan.clear_queued_result);
        CHECK(close_plan.clear_pending_launch);

        const auto close_idle = application::plan_close_google_cast_modal(false, false);
        CHECK(close_idle.bump_generation);
        CHECK(!close_idle.set_cancel_flag);
        CHECK(!close_idle.clear_queued_result);
        CHECK(close_idle.clear_pending_launch);

        const auto bg_disc = application::plan_background_google_cast_cancel(
            true, application::GoogleCastRpcOp::Discover, true);
        CHECK(bg_disc.bump_generation);
        CHECK(bg_disc.set_cancel_flag);
        CHECK(bg_disc.clear_queued_result);
        CHECK(bg_disc.clear_pending_launch);

        const auto bg_idle = application::plan_background_google_cast_cancel(
            false, application::GoogleCastRpcOp::None, false);
        CHECK(!bg_idle.bump_generation);
        CHECK(!bg_idle.set_cancel_flag);
        CHECK(bg_idle.clear_pending_launch);

        CHECK(application::should_apply_google_cast_result(5u, 5u, false, true));
        CHECK(!application::should_apply_google_cast_result(4u, 5u, false, true));
        CHECK(!application::should_apply_google_cast_result(5u, 5u, true, true));
        CHECK(!application::should_apply_google_cast_result(5u, 5u, false, false));
    }

    // 4. GoogleCastControllerUiState lifecycle (enter, Back/Stop confirm, route fallback, exit).
    {
        application::GoogleCastControllerUiState st;
        CHECK(!st.active);
        st.enter("Nest Hub", "Halo Infinite", cast::CastInputRoute::LocalUdp);
        CHECK(st.active);
        CHECK(!st.confirm_open);
        CHECK_EQ(st.confirm_focus, 1);

        CHECK(st.handle_action(UiAction::Back) == application::GoogleCastControllerAction::OpenConfirm);
        CHECK(st.confirm_open);
        CHECK_EQ(st.confirm_focus, 1);  // Safe default: Keep playing

        // Confirm on Keep playing closes confirm cleanly.
        CHECK(st.handle_action(UiAction::Confirm) ==
              application::GoogleCastControllerAction::CloseConfirm);
        CHECK(!st.confirm_open);

        // Open confirm via Stop button -> move Left/Up to Stop -> Confirm returns StopConfirmed.
        CHECK(st.open_confirm() == application::GoogleCastControllerAction::OpenConfirm);
        CHECK(st.confirm_open);
        CHECK(st.handle_action(UiAction::Up) == application::GoogleCastControllerAction::None);
        CHECK_EQ(st.confirm_focus, 0);
        CHECK(st.handle_action(UiAction::Confirm) ==
              application::GoogleCastControllerAction::StopConfirmed);

        // Status updates propagate route switch & idle warning; Error/Idle signals remote end.
        cast::CastSessionStatus live;
        live.state = cast::CastSessionState::Streaming;
        live.input_route = cast::CastInputRoute::CastFallback;
        live.idle_warning_seconds = 60;
        CHECK(!st.apply_status(live));
        CHECK(st.input_route == cast::CastInputRoute::CastFallback);
        CHECK_EQ(st.idle_warning_seconds, 60);

        live.state = cast::CastSessionState::Error;
        CHECK(st.apply_status(live));

        CHECK(st.exit());
        CHECK(!st.active);
        CHECK(!st.exit());
    }

    // 5. Shared orientation & WifiLock ownership across all 3 modes (Streaming / Companion / GoogleCast).
    CHECK(!companion::should_hold_streaming_session_locks(false, false, false));
    CHECK(companion::should_hold_streaming_session_locks(true, false, false));
    CHECK(companion::should_hold_streaming_session_locks(false, true, false));
    CHECK(companion::should_hold_streaming_session_locks(false, false, true));
    CHECK(companion::should_hold_streaming_session_locks(false, true, true));

    // 6. Screenshot refusal blocks capture while Google Cast picker is open (displays LAN IPs).
    {
        application::ScreenshotRefusalInput in;
        in.google_cast_open = true;
        CHECK(application::screenshot_refusal_reason(in, false) != nullptr);
        CHECK(application::screenshot_refusal_reason(in, true) != nullptr);
    }

    // 7. All new Google Cast UI strings exist across all 9 locales without U+2014 em dashes.
    static const char *const kLocales[] = {"nl", "tr", "fr", "de", "es", "it", "pt", "pl", "ru"};
    static const char *const kKeys[] = {
        "Cast",
        "Cast to device",
        "Nearby Cast displays",
        "Scanning for Cast devices...",
        "No Cast displays found on your network",
        "Set a Google Cast App ID in conf/settings.json to start casting",
        "Casting to {device}",
        "Connecting to {device}...",
        "Stop",
        "Stop casting?",
        "Stop casting to {device} and end the Xbox session?",
        "Cast session ended",
        "Cast failed",
        "Google Cast (Experimental)",
        "Experimental: stream Xbox games to nearby Google Cast displays using this device as a controller. Hidden by default.",
    };
    for (const char *loc : kLocales) {
        i18n::set_language(loc);
        for (const char *key : kKeys) {
            const std::string translated = i18n::tr(key);
            CHECK(!translated.empty());
            CHECK(translated != std::string(key));
            CHECK(translated.find("\xE2\x80\x94") == std::string::npos);
        }
    }
    i18n::set_language("en");
}

static void test_animated_loading_policies() {
    using ui::LoadingAnimationWakeInputs;
    using ui::MotionTier;

    // 1. Indeterminate sweep animates for both Fluid and Reduced (webOS 4 Auto), freezes only on Minimal.
    const auto sw_fluid_a = ui::evaluate_indeterminate_sweep(0.2, MotionTier::Fluid);
    const auto sw_fluid_b = ui::evaluate_indeterminate_sweep(0.9, MotionTier::Fluid);
    CHECK(std::fabs(sw_fluid_a.start - sw_fluid_b.start) > 0.05f ||
          std::fabs(sw_fluid_a.end - sw_fluid_b.end) > 0.05f);

    const auto sw_red_a = ui::evaluate_indeterminate_sweep(0.2, MotionTier::Reduced);
    const auto sw_red_b = ui::evaluate_indeterminate_sweep(0.9, MotionTier::Reduced);
    CHECK(std::fabs(sw_red_a.start - sw_red_b.start) > 0.05f ||
          std::fabs(sw_red_a.end - sw_red_b.end) > 0.05f);

    const auto sw_min_a = ui::evaluate_indeterminate_sweep(0.2, MotionTier::Minimal);
    const auto sw_min_b = ui::evaluate_indeterminate_sweep(0.9, MotionTier::Minimal);
    CHECK(std::fabs(sw_min_a.start - 0.28f) < 1e-5f && std::fabs(sw_min_a.end - 0.62f) < 1e-5f);
    CHECK(std::fabs(sw_min_b.start - 0.28f) < 1e-5f && std::fabs(sw_min_b.end - 0.62f) < 1e-5f);

    // 2. Launch bar motion helper produces distinct shimmer phase & glow pulse on Fluid and Reduced.
    const auto lb_fluid_a = ui::evaluate_launch_bar_motion(0.2, MotionTier::Fluid);
    const auto lb_fluid_b = ui::evaluate_launch_bar_motion(0.9, MotionTier::Fluid);
    CHECK(std::fabs(lb_fluid_a.shimmer_phase - lb_fluid_b.shimmer_phase) > 0.05f);
    CHECK(lb_fluid_a.outer_glow_alpha != lb_fluid_b.outer_glow_alpha);
    CHECK(lb_fluid_a.inner_glow_alpha != lb_fluid_b.inner_glow_alpha);

    const auto lb_red_a = ui::evaluate_launch_bar_motion(0.2, MotionTier::Reduced);
    const auto lb_red_b = ui::evaluate_launch_bar_motion(0.9, MotionTier::Reduced);
    CHECK(std::fabs(lb_red_a.shimmer_phase - lb_red_b.shimmer_phase) > 0.05f);
    CHECK(lb_red_a.outer_glow_alpha != lb_red_b.outer_glow_alpha);
    CHECK(lb_red_a.inner_glow_alpha != lb_red_b.inner_glow_alpha);

    const auto lb_min = ui::evaluate_launch_bar_motion(0.9, MotionTier::Minimal);
    const auto lb_preview = ui::evaluate_launch_bar_motion(0.0, MotionTier::Fluid);
    CHECK(lb_min.shimmer_phase < -0.5f && lb_preview.shimmer_phase < -0.5f);

    // 3. Shell loading animation wake policy covers all loading skeletons, Guide social loaders,
    //    and Cast WaitingApproval, while staying dormant on idle screens or Minimal skeletons.
    for (MotionTier tier : {MotionTier::Fluid, MotionTier::Reduced}) {
        LoadingAnimationWakeInputs idle;
        idle.tier = tier;
        CHECK(!ui::should_animate_loading_shell(idle));

        LoadingAnimationWakeInputs home = idle;
        home.home_loading = true;
        CHECK(ui::should_animate_loading_shell(home));

        LoadingAnimationWakeInputs lib = idle;
        lib.library_loading = true;
        CHECK(ui::should_animate_loading_shell(lib));

        LoadingAnimationWakeInputs cons = idle;
        cons.consoles_loading = true;
        CHECK(ui::should_animate_loading_shell(cons));

        LoadingAnimationWakeInputs det = idle;
        det.detail_loading = true;
        CHECK(ui::should_animate_loading_shell(det));

        LoadingAnimationWakeInputs guide_ach = idle;
        guide_ach.guide_open = true;
        guide_ach.guide_achievements_loading = true;
        CHECK(ui::should_animate_loading_shell(guide_ach));

        LoadingAnimationWakeInputs guide_fr = idle;
        guide_fr.guide_open = true;
        guide_fr.guide_friends_loading = true;
        CHECK(ui::should_animate_loading_shell(guide_fr));

        // Closed guide must not keep the shell awake for social loaders.
        LoadingAnimationWakeInputs guide_closed = idle;
        guide_closed.guide_open = false;
        guide_closed.guide_achievements_loading = true;
        guide_closed.guide_friends_loading = true;
        CHECK(!ui::should_animate_loading_shell(guide_closed));

        LoadingAnimationWakeInputs cast_wait = idle;
        cast_wait.cast_modal_open = true;
        cast_wait.cast_waiting_approval = true;
        cast_wait.cast_waiting_busy = true;
        CHECK(ui::should_animate_loading_shell(cast_wait));

        // Denied/timed-out WaitingApproval modal (busy == false or error set) must NOT wake the shell.
        LoadingAnimationWakeInputs cast_wait_done = cast_wait;
        cast_wait_done.cast_waiting_busy = false;
        CHECK(!ui::should_animate_loading_shell(cast_wait_done));

        LoadingAnimationWakeInputs cast_wait_err = cast_wait;
        cast_wait_err.cast_waiting_has_error = true;
        CHECK(!ui::should_animate_loading_shell(cast_wait_err));
    }

    // Minimal tier disables skeleton wakeups, while active WaitingApproval spinner still animates.
    LoadingAnimationWakeInputs min_skel;
    min_skel.tier = MotionTier::Minimal;
    min_skel.home_loading = true;
    min_skel.library_loading = true;
    min_skel.consoles_loading = true;
    min_skel.detail_loading = true;
    min_skel.guide_open = true;
    min_skel.guide_achievements_loading = true;
    min_skel.guide_friends_loading = true;
    CHECK(!ui::should_animate_loading_shell(min_skel));

    LoadingAnimationWakeInputs min_cast;
    min_cast.tier = MotionTier::Minimal;
    min_cast.cast_modal_open = true;
    min_cast.cast_waiting_approval = true;
    min_cast.cast_waiting_busy = true;
    CHECK(ui::should_animate_loading_shell(min_cast));

    min_cast.cast_waiting_busy = false;
    CHECK(!ui::should_animate_loading_shell(min_cast));
}

static void test_mobile_touch_mode_and_scroll_momentum_policy() {
    using namespace xs::ui;
    using xs::ports::FormFactor;
    using xs::ports::PlatformCapabilities;

    // Touch mode defaults: true only on portable touchscreen devices, always false on TV.
    PlatformCapabilities caps;
    caps.form_factor = FormFactor::Tv;
    caps.has_touchscreen = false;
    CHECK(!initial_touch_input_mode(caps));
    caps.has_touchscreen = true;
    CHECK(!initial_touch_input_mode(caps));
    CHECK(!resolve_touch_input_mode(FormFactor::Tv, true));
    CHECK(should_show_focus_ring(FormFactor::Tv, true, true));

    caps.form_factor = FormFactor::Phone;
    caps.has_touchscreen = true;
    CHECK(initial_touch_input_mode(caps));
    // Touch tap/scroll hides focus ring; gamepad/D-pad restores it immediately.
    bool touch_mode = initial_touch_input_mode(caps);
    CHECK(!should_show_focus_ring(FormFactor::Phone, touch_mode, true));
    touch_mode = resolve_touch_input_mode(FormFactor::Phone, false);  // gamepad/D-pad press
    CHECK(should_show_focus_ring(FormFactor::Phone, touch_mode, true));
    touch_mode = resolve_touch_input_mode(FormFactor::Phone, true);   // pointer tap/scroll
    CHECK(!should_show_focus_ring(FormFactor::Phone, touch_mode, true));

    // Android system back (AC_BACK) preserves touch_mode; directional/confirm keys restore focus rings.
    CHECK(!key_exits_touch_mode(270, 0x4000010E, 270, 0x4000010E));
    CHECK(key_exits_touch_mode(80, 0x40000050, 270, 0x4000010E));
    CHECK(key_exits_touch_mode(40, 13, 270, 0x4000010E));

    // ScrollMomentum: finger-hold never auto-coasts mid-drag; explicit ScrollEnd launches coast;
    // TV is always a no-op; cancel() (touch-down or background) stops immediately.
    ScrollMomentum m;
    m.note_drag(-36.0f, 10.000);
    m.note_drag(-36.0f, 10.016);
    CHECK(!m.active());
    CHECK(!m.needs_tick());
    CHECK_EQ(m.step(10.060), 0.0f);  // holding finger still > 25 ms must NOT auto-coast
    CHECK(!m.active());
    CHECK(!m.needs_tick());
    CHECK(m.start_coast(10.070));    // ScrollEnd within idle window launches fling
    CHECK(m.active());
    CHECK(m.needs_tick());
    const float dy = m.step_dt(0.016);
    CHECK(dy < 0.0f);
    // TV never scrolls even if fed a non-zero delta.
    CHECK_EQ(apply_touch_scroll_delta(0, dy, 1000, LayoutMode::Tv), 0);
    // Portable scrolls smoothly down on upward finger flick.
    CHECK(apply_touch_scroll_delta(0, dy, 1000, LayoutMode::PhonePortrait) > 0);
    // Backgrounding or touch-down cancels momentum cleanly with zero lingering wakeups.
    m.cancel();
    CHECK(!m.active());
    CHECK(!m.needs_tick());

    // AAOS safe-parked background stream teardown policy (stop_stream_on_background).
    using xs::application::BackgroundStreamAction;
    using xs::application::resolve_background_stream_action;
    PlatformCapabilities aaos_caps;
    aaos_caps.form_factor = FormFactor::Tablet;
    aaos_caps.has_touchscreen = true;
    aaos_caps.stop_stream_on_background = true;
    CHECK(resolve_background_stream_action(aaos_caps, true, true, false, false) ==
          BackgroundStreamAction::Stop);
    CHECK(resolve_background_stream_action(aaos_caps, true, false, true, false) ==
          BackgroundStreamAction::Stop);  // paused PiP still tears down cleanly on AAOS
    CHECK(resolve_background_stream_action(aaos_caps, false, false, false, true) ==
          BackgroundStreamAction::CancelLaunch);  // early launch cancels cooperatively on worker
    CHECK(resolve_background_stream_action(aaos_caps, true, false, false, true) ==
          BackgroundStreamAction::CancelLaunch);  // mid-handshake launch (stream_ non-null) MUST NOT Stop on main thread
    CHECK(resolve_background_stream_action(aaos_caps, true, true, false, true) ==
          BackgroundStreamAction::CancelLaunch);  // even if stream_->running() flips before launch finishes
    CHECK(resolve_background_stream_action(aaos_caps, false, false, false, false) ==
          BackgroundStreamAction::None);

    // Phone / Tablet / TV keep existing pause-on-background policy (never forced Stop).
    for (FormFactor ff : {FormFactor::Phone, FormFactor::Tablet, FormFactor::Tv}) {
        PlatformCapabilities std_caps;
        std_caps.form_factor = ff;
        std_caps.stop_stream_on_background = false;
        CHECK(resolve_background_stream_action(std_caps, true, true, false, false) ==
              BackgroundStreamAction::Pause);
        CHECK(resolve_background_stream_action(std_caps, true, true, false, true) ==
              BackgroundStreamAction::None);
        CHECK(resolve_background_stream_action(std_caps, true, true, true, false) ==
              BackgroundStreamAction::None);
        CHECK(resolve_background_stream_action(std_caps, true, false, false, false) ==
              BackgroundStreamAction::None);
        CHECK(resolve_background_stream_action(std_caps, false, false, false, true) ==
              BackgroundStreamAction::None);
        CHECK(resolve_background_stream_action(std_caps, false, false, false, false) ==
              BackgroundStreamAction::None);
    }
}

static void test_auto_reconnect_policy_and_session_preservation() {
    using namespace xs::application;

    // 1. Remote session preservation (should_delete_remote_session) and non-transient refusal.
    CHECK(!should_delete_remote_session(DisconnectReason::ConnectionLost, false, false));
    CHECK(should_delete_remote_session(DisconnectReason::ConnectionLost, true, false));   // explicit user stop
    CHECK(should_delete_remote_session(DisconnectReason::ConnectionLost, false, true));   // background-teardown platform
    for (DisconnectReason permanent : {DisconnectReason::RemoteEnded,
                                       DisconnectReason::KickedByNewSession,
                                       DisconnectReason::KickedForIdle,
                                       DisconnectReason::KickedForStop,
                                       DisconnectReason::KickedForServerShutdown,
                                       DisconnectReason::KickedForPlaytimeLimit,
                                       DisconnectReason::None}) {
        CHECK(should_delete_remote_session(permanent, false, false));
        CHECK(!should_auto_reconnect(permanent, false, 0));
    }

    // 2. Auto-reconnect eligibility and bounded backoff.
    CHECK(should_auto_reconnect(DisconnectReason::ConnectionLost, false, 0));
    CHECK(should_auto_reconnect(DisconnectReason::ConnectionLost, false, 1));
    CHECK(!should_auto_reconnect(DisconnectReason::ConnectionLost, false, 2));
    CHECK(!should_auto_reconnect(DisconnectReason::ConnectionLost, true, 0));  // AAOS never auto-reconnects
    CHECK_EQ(auto_reconnect_backoff_ms(1), 1000);
    CHECK_EQ(auto_reconnect_backoff_ms(2), 3000);

    // 3. Foreground transient drop -> attempt 1 (1000ms) -> launch fails -> attempt 2 (3000ms) -> fails -> Error.
    {
        AutoReconnectState st;
        st.on_stream_established(1000);

        auto d1 = st.on_disconnect(DisconnectReason::ConnectionLost, false, false, 5000, 120, 4000);
        CHECK(d1.disposition == DisconnectDisposition::ScheduleForegroundRetry);
        CHECK(!d1.delete_remote_session);
        CHECK_EQ(d1.attempt_number, 1);
        CHECK_EQ(d1.delay_ms, 1000);
        CHECK(st.phase == ReconnectPhase::WaitingBackoff);
        CHECK_EQ(st.backoff_remaining_ms(5200), 800);
        CHECK(!st.poll_backoff_ready(5999));
        CHECK(st.poll_backoff_ready(6000));
        CHECK(st.phase == ReconnectPhase::Connecting);

        // Attempt 1 launch fails -> schedules attempt 2 with 3000ms backoff, preserving remote session.
        auto d2 = st.on_reconnect_launch_failed(false, false, 6500);
        CHECK(d2.disposition == DisconnectDisposition::ScheduleForegroundRetry);
        CHECK(!d2.delete_remote_session);
        CHECK_EQ(d2.attempt_number, 2);
        CHECK_EQ(d2.delay_ms, 3000);
        CHECK(st.phase == ReconnectPhase::WaitingBackoff);
        CHECK(!st.poll_backoff_ready(9499));
        CHECK(st.poll_backoff_ready(9500));
        CHECK(st.phase == ReconnectPhase::Connecting);

        // Attempt 2 launch fails -> falls back cleanly to Error with delete_remote_session = true.
        auto d3 = st.on_reconnect_launch_failed(false, false, 10000);
        CHECK(d3.disposition == DisconnectDisposition::ShowError);
        CHECK(d3.delete_remote_session);
        CHECK(st.phase == ReconnectPhase::Idle);
    }

    // 4. Stalled/frozen link (1 frame then 20s freeze) MUST NOT reset retry budget (prevents infinite loop).
    {
        AutoReconnectState st;
        st.on_stream_established(1000);
        auto d1 = st.on_disconnect(DisconnectReason::ConnectionLost, false, false, 2000, 10, 500);
        CHECK_EQ(d1.attempt_number, 1);
        CHECK(st.poll_backoff_ready(3000));
        st.on_stream_established(3500);

        // Single frame arrives at t=4000, then link freezes for 20s with 0 new frames (media_flowing_segment_ms=0).
        CHECK(!st.note_healthy_playback(4000, 1, 0));
        CHECK(!st.note_healthy_playback(24000, 1, 0));
        auto d2 = st.on_disconnect(DisconnectReason::ConnectionLost, false, false, 24500, 1, 0);
        CHECK(d2.disposition == DisconnectDisposition::ScheduleForegroundRetry);
        CHECK_EQ(d2.attempt_number, 2);  // NOT reset!
        CHECK(st.poll_backoff_ready(27500));
        st.on_stream_established(28000);

        // Another immediate disconnect at attempts_used == max_attempts -> ShowError, preserving remote
        // session for manual Reconnect button (flushed on Back/Exit).
        auto d3 = st.on_disconnect(DisconnectReason::ConnectionLost, false, false, 30000, 1, 0);
        CHECK(d3.disposition == DisconnectDisposition::ShowError);
        CHECK(!d3.delete_remote_session);
        CHECK(st.phase == ReconnectPhase::Idle);
    }

    // 5. Background time + dead-NAT foreground resume with 0 new frames MUST NOT reset retry budget.
    {
        AutoReconnectState st;
        st.on_stream_established(1000);
        auto d1 = st.on_disconnect(DisconnectReason::ConnectionLost, false, false, 2000, 30, 1000);
        CHECK_EQ(d1.attempt_number, 1);
        CHECK(st.poll_backoff_ready(3000));
        st.on_stream_established(3500);

        // Play 1s (30 frames) -> background for 20s -> resume into dead NAT for 20s with 0 new frames.
        st.on_backgrounded(4500, 30, 1000);
        st.on_foreground_stream_resumed(30);
        auto d2 = st.on_disconnect(DisconnectReason::ConnectionLost, false, false, 44500, 30, 0);
        CHECK(d2.disposition == DisconnectDisposition::ScheduleForegroundRetry);
        CHECK_EQ(d2.attempt_number, 2);  // Still attempt 2; dead NAT did NOT reset budget!
        CHECK(st.poll_backoff_ready(47500));
        st.on_stream_established(48000);

        // Real healthy foreground playback >= 15s (dormant shell with media_flowing_segment_ms=15000) resets budget!
        auto d3 = st.on_disconnect(DisconnectReason::ConnectionLost, false, false, 63500, 450, 15000);
        CHECK(d3.disposition == DisconnectDisposition::ScheduleForegroundRetry);
        CHECK(!d3.delete_remote_session);
        CHECK_EQ(d3.attempt_number, 1);
        CHECK_EQ(d3.delay_ms, 1000);
    }

    // 6. Periodic advancing frame observations >= 15s reset budget even when media_flowing_segment_ms is 0.
    {
        AutoReconnectState st;
        st.on_stream_established(1000);
        auto d1 = st.on_disconnect(DisconnectReason::ConnectionLost, false, false, 2000, 5, 0);
        CHECK_EQ(d1.attempt_number, 1);
        CHECK(st.poll_backoff_ready(3000));
        st.on_stream_established(3500);

        CHECK(!st.note_healthy_playback(4000, 10, 0));
        CHECK(!st.note_healthy_playback(12000, 250, 0));
        CHECK(st.note_healthy_playback(19000, 500, 0));  // 15s of advancing frames -> resets attempts_used!
        CHECK_EQ(st.attempts_used, 0);
    }

    // 7. Background transient drop defers without wasting retry attempts; foreground resume starts at 0ms.
    {
        AutoReconnectState st;
        st.on_stream_established(1000);
        st.on_backgrounded(4000, 90, 3000);

        auto d = st.on_disconnect(DisconnectReason::ConnectionLost, false, true, 12000, 90, 0);
        CHECK(d.disposition == DisconnectDisposition::DeferUntilForeground);
        CHECK(!d.delete_remote_session);
        CHECK_EQ(st.attempts_used, 0);
        CHECK(st.phase == ReconnectPhase::DeferredUntilForeground);
        CHECK(!st.poll_backoff_ready(99999));

        // Returning to foreground triggers immediate 0ms reconnect (attempt 1).
        CHECK(st.on_foreground_resumed(false, 25000));
        CHECK(st.phase == ReconnectPhase::Connecting);
        CHECK_EQ(st.attempts_used, 1);
        CHECK_EQ(st.backoff_deadline_ms, 25000);
        CHECK(!st.on_foreground_resumed(false, 25001));  // one-shot
    }

    // 8. Foreground backoff interrupted by backgrounding rolls back unused attempt & defers.
    {
        AutoReconnectState st;
        st.on_stream_established(1000);
        auto d = st.on_disconnect(DisconnectReason::ConnectionLost, false, false, 2000, 30, 1000);
        CHECK_EQ(d.attempt_number, 1);
        CHECK(st.phase == ReconnectPhase::WaitingBackoff);

        st.on_backgrounded(2400, 30, 0);
        CHECK(st.phase == ReconnectPhase::DeferredUntilForeground);
        CHECK_EQ(st.attempts_used, 0);
        CHECK(st.on_foreground_resumed(false, 8000));
        CHECK_EQ(st.attempts_used, 1);
        CHECK(st.phase == ReconnectPhase::Connecting);
    }

    // 9. Cancel immediately aborts backoff or deferred reconnect.
    {
        AutoReconnectState st;
        st.on_stream_established(1000);
        (void)st.on_disconnect(DisconnectReason::ConnectionLost, false, true, 2000, 10, 0);
        CHECK(st.phase == ReconnectPhase::DeferredUntilForeground);
        st.cancel();
        CHECK(st.phase == ReconnectPhase::Idle);
        CHECK(!st.on_foreground_resumed(false, 5000));
    }

    // 10. AAOS (stop_stream_on_background) and RemoteEnded/Kicked never auto-reconnect and always delete.
    {
        AutoReconnectState st;
        st.on_stream_established(1000);
        auto aaos_d = st.on_disconnect(DisconnectReason::ConnectionLost, true, false, 3000, 60, 2000);
        CHECK(aaos_d.disposition == DisconnectDisposition::ShowError);
        CHECK(aaos_d.delete_remote_session);
        CHECK(st.phase == ReconnectPhase::Idle);

        st.on_stream_established(1000);
        auto kick_d = st.on_disconnect(DisconnectReason::KickedByNewSession, false, false, 3000, 60, 2000);
        CHECK(kick_d.disposition == DisconnectDisposition::ShowError);
        CHECK(kick_d.delete_remote_session);
        CHECK(st.phase == ReconnectPhase::Idle);
    }

    // 11. SessionUseCase propagates delete_session=false vs delete_session=true to SessionPort.
    {
        std::vector<std::string> events;
        RecordingSessionPort sessions(events);
        fake::SignalingPort signaling;
        RecordingTransportPort transport(events);
        SessionUseCase use_case(sessions, signaling, transport);

        CHECK(use_case.start_cloud("game-preserve", {}).ok());
        CHECK(use_case.stop(false).ok());
        CHECK_EQ(sessions.stopped_ids.size(), size_t{1});
        CHECK_EQ(sessions.stopped_delete_flags.size(), size_t{1});
        CHECK(!sessions.stopped_delete_flags[0]);

        CHECK(use_case.start_cloud("game-delete", {}).ok());
        CHECK(use_case.stop(true).ok());
        CHECK_EQ(sessions.stopped_ids.size(), size_t{2});
        CHECK(sessions.stopped_delete_flags[1]);
    }

    // 12. Tizen nonblocking cancel clears pending deferred reconnect worker transition.
    {
        xs::tv::app_detail::AppWorker worker;
        worker.set_nonblocking(true);
        bool ghost_launched = false;
        std::function<void()> cont = [&] { ghost_launched = true; };
        CHECK(worker.defer_for_background(true, true, cont));
        CHECK(worker.has_pending());
        worker.clear_pending();
        CHECK(!worker.has_pending());
        xs::tv::app_detail::run_deferred_ui_transition_if_idle(worker, true);
        CHECK(!ghost_launched);
    }

    // 13. Launch progress recognizes "Reconnecting to your session..." and frame_wait_ms clamps backoff.
    {
        const auto cloud_prog =
            xs::ui::evaluate_launch_progress(false, "Reconnecting to your session...", "", "");
        CHECK_EQ(cloud_prog.step_index, 2);
        CHECK(cloud_prog.progress >= 0.34f && cloud_prog.progress <= 0.36f);
        const auto remote_prog =
            xs::ui::evaluate_launch_progress(true, "Reconnecting to your session...", "", "");
        CHECK_EQ(remote_prog.step_index, 2);
        CHECK(remote_prog.progress >= 0.34f && remote_prog.progress <= 0.36f);

        FrameWaitInputs in;
        in.animating = false;
        in.reconnect_remaining_ms = 25;
        CHECK_EQ(frame_wait_ms(in), 25);

        // Accidental-exit guard when Screen::Streaming receives shell keys with !menu_open_.
        CHECK(resolve_closed_stream_menu_key(UiAction::Back) == ClosedStreamMenuKeyAction::OpenMenu);
        CHECK(resolve_closed_stream_menu_key(UiAction::Exit) == ClosedStreamMenuKeyAction::OpenMenu);
        CHECK(resolve_closed_stream_menu_key(UiAction::Menu) == ClosedStreamMenuKeyAction::OpenMenu);
        CHECK(resolve_closed_stream_menu_key(UiAction::Confirm) == ClosedStreamMenuKeyAction::Ignore);
        CHECK(resolve_closed_stream_menu_key(UiAction::Up) == ClosedStreamMenuKeyAction::Ignore);
        CHECK(resolve_closed_stream_menu_key(UiAction::Down) == ClosedStreamMenuKeyAction::Ignore);

        // Manual same-target reconnect preserves deferred session DELETE; switching targets flushes it.
        const std::optional<SessionTarget> none_preserved;
        const std::optional<SessionTarget> cloud_game1 = SessionTarget{PlaySource::Cloud, "game-1"};
        CHECK(!should_flush_preserved_session(none_preserved, {PlaySource::Cloud, "game-1"}));
        CHECK(!should_flush_preserved_session(cloud_game1, {PlaySource::Cloud, "game-1"}));
        CHECK(should_flush_preserved_session(cloud_game1, {PlaySource::Cloud, "game-2"}));
        CHECK(should_flush_preserved_session(cloud_game1, {PlaySource::Console, "game-1"}));
    }

    // 14. All 9 non-English locales translate the reconnect Busy strings.
    {
        const std::string saved_lang = i18n::language();
        static const char *const kLocales[] = {"nl", "tr", "fr", "de", "es", "it", "pt", "pl", "ru"};
        for (const char *loc : kLocales) {
            i18n::set_language(loc);
            const std::string title = i18n::tr("Reconnecting to your session...");
            const std::string attempt = i18n::tr("Attempt {attempt} of {max}");
            CHECK(!title.empty());
            CHECK(title != "Reconnecting to your session...");
            CHECK(!attempt.empty());
            CHECK(attempt != "Attempt {attempt} of {max}");
            CHECK(attempt.find("{attempt}") != std::string::npos);
            CHECK(attempt.find("{max}") != std::string::npos);
        }
        i18n::set_language(saved_lang);
    }
}

static void test_ui_scale_settings_and_purchase_badge() {
    // 1. Settings::rows() exposes "UI scale" right after "Text size" in Account/Accessibility
    //    with clean 5-option stepper values and stable slug "ui_scale".
    {
        tv::app_detail::Settings s;
        CHECK_EQ(s.ui_scale, 0);
        CHECK_EQ(s.effective_ui_scale_pct(), 0);
        const auto rows = s.rows(true, false);
        int text_size_idx = -1;
        int ui_scale_idx = -1;
        for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
            if (rows[static_cast<size_t>(i)].label == "Text size") text_size_idx = i;
            if (rows[static_cast<size_t>(i)].label == "UI scale") ui_scale_idx = i;
        }
        CHECK(text_size_idx >= 0);
        CHECK_EQ(ui_scale_idx, text_size_idx + 1);
        const auto &row = rows[static_cast<size_t>(ui_scale_idx)];
        CHECK_EQ(row.group, screens::kGroupAccount);
        CHECK_EQ(row.value, std::string("Auto"));
        CHECK_EQ(row.value_index, 0);
        CHECK_EQ(row.value_count, SettingsState::kUiScaleCount);

        // Verify all 5 labels & percentages.
        static const char *const kExpectedLabels[] = {"Auto", "85%", "100%", "115%", "130%"};
        static const int kExpectedPcts[] = {0, 85, 100, 115, 130};
        for (int i = 0; i < SettingsState::kUiScaleCount; ++i) {
            s.ui_scale = i;
            CHECK_EQ(s.effective_ui_scale_pct(), kExpectedPcts[i]);
            const auto cycled = s.rows(true, false);
            CHECK_EQ(cycled[static_cast<size_t>(ui_scale_idx)].value, std::string(kExpectedLabels[i]));
            CHECK_EQ(cycled[static_cast<size_t>(ui_scale_idx)].value_index, i);
        }
    }

    // 2. settings_store persists ui_scale codes and falls back safely to "auto" on unknown/missing.
    {
        for (int i = 0; i < SettingsState::kUiScaleCount; ++i) {
            SettingsState out;
            out.ui_scale = i;
            const std::string saved = storage::save_settings_text(out);
            SettingsState loaded;
            storage::load_settings_text(saved, loaded);
            CHECK_EQ(loaded.ui_scale, i);
        }
        SettingsState fb;
        fb.ui_scale = 4;
        storage::load_settings_text(R"({"ui_scale":"invalid"})", fb);
        CHECK_EQ(fb.ui_scale, 0);
    }

    // 3. "Requires purchase", "UI scale", and UI scale help translate cleanly across all 9 locales,
    //    while "Unavailable" and ConsoleStatus::Unavailable remain intact for consoles/Bluetooth.
    {
        const std::string saved_lang = i18n::language();
        struct LocaleExpect {
            const char *code;
            const char *requires_purchase;
        };
        static const LocaleExpect kExpected[] = {
            {"nl-NL", "Aankoop vereist"},
            {"tr-TR", "Sat\xC4\xB1n alma gerekli"},
            {"fr-FR", "Achat requis"},
            {"de-DE", "Kauf erforderlich"},
            {"es-ES", "Compra requerida"},
            {"it-IT", "Acquisto richiesto"},
            {"pt-PT", "Compra necess\xC3\xA1ria"},
            {"pl-PL", "Wymaga zakupu"},
            {"ru-RU", "\xD0\xA2\xD1\x80\xD0\xB5\xD0\xB1\xD1\x83\xD0\xB5\xD1\x82\xD1\x81\xD1\x8F \xD0\xBF\xD0\xBE\xD0\xBA\xD1\x83\xD0\xBF\xD0\xBA\xD0\xB0"},
        };
        const char *kHelp =
            "Scales the interface size for handhelds, phones, tablets and TVs. Auto uses the default layout.";
        for (const auto &ex : kExpected) {
            i18n::set_language(ex.code);
            CHECK_EQ(std::string(i18n::tr("Requires purchase")), std::string(ex.requires_purchase));
            const std::string scale_lbl = i18n::tr("UI scale");
            const std::string scale_help = i18n::tr(kHelp);
            const std::string unavail = i18n::tr("Unavailable");
            CHECK(!scale_lbl.empty() && scale_lbl != "UI scale");
            CHECK(!scale_help.empty() && scale_help != kHelp);
            CHECK(!unavail.empty() && unavail != "Unavailable");
        }
        i18n::set_language("en-US");
        CHECK_EQ(std::string(i18n::tr("Requires purchase")), std::string("Requires purchase"));
        CHECK_EQ(std::string(i18n::tr("Unavailable")), std::string("Unavailable"));
        // ConsoleStatus::Unavailable stays untouched.
        Console c;
        CHECK(c.status == ConsoleStatus::Unavailable);
        i18n::set_language(saved_lang);
    }
}

static void test_account_switch_recovery_and_i18n() {
    // 1. Recoverable account-switch Back path policy.
    AccountRoster roster;
    roster.active_id = "bob";
    roster.accounts = {
        SavedAccount{"alice", "AliceTag", "Alice", 100},
        SavedAccount{"bob", "BobTag", "Bob", 200},
    };
    CHECK_EQ(application::recoverable_switch_account_id(roster, "alice", "bob"), std::string("alice"));
    CHECK(application::can_cancel_signin_screen(false, roster, "alice", "bob"));

    // Same account, missing account, invalid ID, or single-account roster never offers recovery.
    CHECK(application::recoverable_switch_account_id(roster, "bob", "bob").empty());
    CHECK(!application::can_cancel_signin_screen(false, roster, "bob", "bob"));
    CHECK(application::recoverable_switch_account_id(roster, "charlie", "bob").empty());
    CHECK(!application::can_cancel_signin_screen(false, roster, "charlie", "bob"));
    CHECK(application::recoverable_switch_account_id(roster, "../evil", "bob").empty());
    CHECK(!application::can_cancel_signin_screen(false, roster, "../evil", "bob"));
    CHECK(application::recoverable_switch_account_id(roster, "", "bob").empty());
    CHECK(!application::can_cancel_signin_screen(false, roster, "", "bob"));

    // Add-account flow remains cancellable even when no switch recovery account is tracked.
    CHECK(application::can_cancel_signin_screen(true, roster, "", "pending"));

    // Removing the previous account invalidates recovery immediately.
    CHECK(application::remove_account(roster, "alice"));
    CHECK(application::recoverable_switch_account_id(roster, "alice", "bob").empty());
    CHECK(!application::can_cancel_signin_screen(false, roster, "alice", "bob"));

    // 2. SignInUseCase::switch_storage_scope retargets storage and clears cached use-case state.
    {
        struct ScopeRecordingAuthPort : fake::AuthPort {
            std::vector<std::string> events;
            void reload_session() override { events.push_back("reload"); }
            void switch_storage_scope(const std::function<void()> &retarget) override {
                events.push_back("switch_begin");
                if (retarget) retarget();
                events.push_back("switch_end");
            }
        };
        ScopeRecordingAuthPort auth;
        auth.signed_in = true;
        auth.user = {"AliceTag", "Alice", "Alice Real", "pic"};
        application::SignInUseCase sign_in(auth);
        CHECK(sign_in.restore().ok());
        CHECK(sign_in.signed_in());
        CHECK_EQ(sign_in.profile().gamertag, std::string("AliceTag"));

        sign_in.switch_storage_scope([&] { auth.events.push_back("retarget"); });
        CHECK(!sign_in.signed_in());
        CHECK(sign_in.profile().gamertag.empty());
        CHECK_EQ(auth.events.size(), 3u);
        CHECK_EQ(auth.events[0], std::string("switch_begin"));
        CHECK_EQ(auth.events[1], std::string("retarget"));
        CHECK_EQ(auth.events[2], std::string("switch_end"));
    }

    // 3. All 9 non-English locales translate the account-switch expiry, SSO dedup, and
    //    incomplete sign-in messages cleanly without U+2014 em dashes.
    {
        const std::string saved_lang = i18n::language();
        static const char *const kLocales[] = {"nl", "tr", "fr", "de", "es", "it", "pt", "pl", "ru"};
        static const char *const kKeys[] = {
            "Session expired. Sign in again or press Back to return.",
            "This account is already signed in. Use a private browser tab to add another account.",
            "Sign-in response was incomplete. Please try again.",
        };
        for (const char *loc : kLocales) {
            i18n::set_language(loc);
            for (const char *key : kKeys) {
                const std::string translated = i18n::tr(key);
                CHECK(!translated.empty());
                CHECK(translated != key);
                CHECK(translated.find("\xE2\x80\x94") == std::string::npos);
            }
        }
        i18n::set_language(saved_lang);
    }
    // 4. Production AccountSwitchTransitionState seam: falsify regressions across rejected-switch
    //    SignIn Back/Cancel, failed-switch Screen::Error Back, successful B sign-in clearing A,
    //    removed A making Back safe without looping, and Add-account cancel precedence.
    {
        using tv::app_detail::AccountSwitchErrorMode;
        using tv::app_detail::AccountSwitchTransitionState;
        using tv::app_detail::SignInCancelAction;

        // 4a. Rejected / missing-token switch -> SignIn Back/Cancel restores Account A and clears
        //     recovery state so a subsequent failure on A cannot loop.
        {
            AccountRoster r;
            r.active_id = "alice";
            r.accounts = {
                SavedAccount{"alice", "AliceTag", "Alice", 100},
                SavedAccount{"bob", "BobTag", "Bob", 200},
            };
            AccountSwitchTransitionState st;
            st.begin_switch(r, "alice", "bob", /*prev_had_session=*/true, /*record_recovery=*/true);
            r.active_id = "bob";
            CHECK_EQ(st.prev_account_id(), std::string("alice"));
            CHECK(st.can_cancel_signin(false, r));

            CHECK(st.request_signin_cancel(false, r) == SignInCancelAction::CancelAccountSwitch);
            CHECK(st.cancel_pending());
            CHECK(st.consume_cancel_pending());
            CHECK(!st.cancel_pending());

            const auto restore = st.take_restore_target(r);
            CHECK(restore.restore_account);
            CHECK_EQ(restore.target_account_id, std::string("alice"));
            CHECK(st.prev_account_id().empty());

            // Completing restore with record_recovery=false leaves recovery empty (no ping-pong loop).
            st.begin_switch(r, "bob", restore.target_account_id, false, false);
            r.active_id = restore.target_account_id;
            CHECK(st.prev_account_id().empty());
            CHECK(!st.can_cancel_signin(false, r));
            CHECK(st.request_signin_cancel(false, r) == SignInCancelAction::None);
        }

        // 4b. Failed-switch Screen::Error Back handler restores Account A instead of quitting.
        {
            AccountRoster r;
            r.active_id = "alice";
            r.accounts = {
                SavedAccount{"alice", "AliceTag", "Alice", 100},
                SavedAccount{"bob", "BobTag", "Bob", 200},
            };
            AccountSwitchTransitionState st;
            st.begin_switch(r, "alice", "bob", true, true);
            r.active_id = "bob";

            // Both tokenless and signed-in load failures on Bob wire Back/alt to restore Alice.
            CHECK(st.resolve_load_home_error_mode(r, false) ==
                  AccountSwitchErrorMode::RestorePreviousAccount);
            CHECK(st.resolve_load_home_error_mode(r, true) ==
                  AccountSwitchErrorMode::RestorePreviousAccount);

            const auto restore = st.take_restore_target(r);
            CHECK(restore.restore_account);
            CHECK_EQ(restore.target_account_id, std::string("alice"));
            CHECK(st.prev_account_id().empty());
            CHECK(st.resolve_load_home_error_mode(r, true) == AccountSwitchErrorMode::SignOutOrQuit);
            CHECK(st.resolve_load_home_error_mode(r, false) == AccountSwitchErrorMode::QuitOnly);
        }

        // 4c. Successful sign-in / live Home load as Account B clears prev_account_id so later
        //     Back does not return to A.
        {
            AccountRoster r;
            r.active_id = "alice";
            r.accounts = {
                SavedAccount{"alice", "AliceTag", "Alice", 100},
                SavedAccount{"bob", "BobTag", "Bob", 200},
            };
            AccountSwitchTransitionState st;
            st.begin_switch(r, "alice", "bob", true, true);
            r.active_id = "bob";
            CHECK(st.can_cancel_signin(false, r));

            // Live Home published for Bob clears recovery.
            st.clear();
            CHECK(st.prev_account_id().empty());
            CHECK(!st.can_cancel_signin(false, r));
            CHECK(st.request_signin_cancel(false, r) == SignInCancelAction::None);
            CHECK(st.resolve_load_home_error_mode(r, true) == AccountSwitchErrorMode::SignOutOrQuit);
            CHECK(!st.take_restore_target(r).restore_account);
        }

        // 4d. Removing Account A makes Back safe (never restores deleted slot or loops).
        {
            AccountRoster r;
            r.active_id = "alice";
            r.accounts = {
                SavedAccount{"alice", "AliceTag", "Alice", 100},
                SavedAccount{"bob", "BobTag", "Bob", 200},
            };
            AccountSwitchTransitionState st;
            st.begin_switch(r, "alice", "bob", true, true);
            r.active_id = "bob";

            CHECK(application::remove_account(r, "alice"));
            CHECK(!st.can_cancel_signin(false, r));
            CHECK(st.request_signin_cancel(false, r) == SignInCancelAction::None);
            CHECK(st.resolve_load_home_error_mode(r, false) == AccountSwitchErrorMode::QuitOnly);
            const auto restore = st.take_restore_target(r);
            CHECK(!restore.restore_account);
            CHECK(restore.target_account_id.empty());
        }

        // 4e. Add-account flow takes precedence over switch recovery without arming switch cancel.
        {
            AccountRoster r;
            r.active_id = "bob";
            r.accounts = {SavedAccount{"alice", "AliceTag", "Alice", 100},
                          SavedAccount{"bob", "BobTag", "Bob", 200}};
            AccountSwitchTransitionState st;
            CHECK(st.can_cancel_signin(true, r));
            CHECK(st.request_signin_cancel(true, r) == SignInCancelAction::CancelAddAccount);
            CHECK(!st.cancel_pending());
        }
    }

    // 5. Tizen nonblocking_wait_ mode withholds an account transition while a social worker job
    //    is active (wait_social == true) and dispatches it immediately once the social job exits,
    //    without blocking the UI caller.
    {
        using tv::app_detail::AppWorker;
        AppWorker worker;
        worker.set_nonblocking(true);

        std::atomic<bool> social_started{false};
        std::atomic<bool> social_release{false};
        std::atomic<bool> social_running{true};
        std::atomic<bool> transition_ran{false};

        std::thread social_thread([&] {
            social_started.store(true, std::memory_order_release);
            while (!social_release.load(std::memory_order_acquire)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            social_running.store(false, std::memory_order_release);
        });
        while (!social_started.load(std::memory_order_acquire)) std::this_thread::yield();

        // Non-social transition (wait_social == false) does NOT defer when only social is busy.
        {
            std::function<void()> immediate = [&] { transition_ran.store(true, std::memory_order_release); };
            CHECK(!worker.defer_for_transition(true, false, /*wait_social=*/false,
                                               social_running.load(std::memory_order_acquire), immediate));
            CHECK(!worker.has_pending());
            CHECK(!worker.pending_waits_for_social());
            CHECK(!transition_ran.load(std::memory_order_acquire));
        }

        // Account transition (wait_social == true) defers immediately without blocking the UI thread.
        const auto t0 = std::chrono::steady_clock::now();
        std::function<void()> deferred_switch = [&] {
            transition_ran.store(true, std::memory_order_release);
        };
        const bool deferred = worker.defer_for_transition(
            true, false, /*wait_social=*/true, social_running.load(std::memory_order_acquire),
            deferred_switch);
        const auto elapsed = std::chrono::steady_clock::now() - t0;
        CHECK(deferred);
        CHECK(elapsed < std::chrono::milliseconds(100));
        CHECK(worker.has_pending());
        CHECK(worker.pending_waits_for_social());
        CHECK(!transition_ran.load(std::memory_order_acquire));

        // While the social job is still running, reap_transition_if_idle keeps withholding it.
        CHECK(!worker.reap_transition_if_idle(true, social_running.load(std::memory_order_acquire)));
        CHECK(!transition_ran.load(std::memory_order_acquire));
        CHECK(worker.has_pending());

        // Release social job; once it exits, reap_transition_if_idle dispatches immediately.
        social_release.store(true, std::memory_order_release);
        social_thread.join();
        CHECK(!social_running.load(std::memory_order_acquire));

        CHECK(worker.reap_transition_if_idle(true, social_running.load(std::memory_order_acquire)));
        CHECK(transition_ran.load(std::memory_order_acquire));
        CHECK(!worker.has_pending());
        CHECK(!worker.pending_waits_for_social());
    }
}

static void test_broad_ux_display_mode_controls_and_i18n() {
    // 1. Display mode Settings row is strictly gated on supports_display_mode.
    {
        xs::tv::app_detail::Settings s;
        s.display_mode = 1;
        s.set_rumble_level(2);
        s.trigger_sensitivity = 1;

        auto find_row = [](const std::vector<xs::screens::SettingRow> &rows,
                           const char *label) -> const xs::screens::SettingRow * {
            for (const auto &r : rows)
                if (r.label == label) return &r;
            return nullptr;
        };

        const auto tv_rows = s.rows(true, false, "", {}, "1.13.0", true, false, false, 0, false,
                                    false, true, false, false);
        CHECK(find_row(tv_rows, "Display mode") == nullptr);
        CHECK(find_row(tv_rows, "Video upscaling") == nullptr);
        CHECK(find_row(tv_rows, "Sharpness") == nullptr);

        s.video_upscaling = 2;
        s.video_sharpness = 3;
        const auto desktop_rows = s.rows(true, false, "", {}, "1.13.0", true, false, false, 0,
                                         false, false, true, true, true);
        const auto *dm = find_row(desktop_rows, "Display mode");
        CHECK(dm != nullptr);
        CHECK_EQ(dm->group, xs::screens::kGroupAudioVideo);
        CHECK_EQ(dm->value, std::string("Fullscreen"));
        CHECK_EQ(dm->value_index, 1);
        CHECK_EQ(dm->value_count, 2);

        const auto *up = find_row(desktop_rows, "Video upscaling");
        CHECK(up != nullptr);
        CHECK_EQ(up->group, xs::screens::kGroupAudioVideo);
        CHECK_EQ(up->value, std::string("FSR 1.0"));
        CHECK_EQ(up->value_index, 2);
        CHECK_EQ(up->value_count, 3);

        const auto *sh = find_row(desktop_rows, "Sharpness");
        CHECK(sh != nullptr);
        CHECK_EQ(sh->group, xs::screens::kGroupAudioVideo);
        CHECK_EQ(sh->value, std::string("75%"));
        CHECK_EQ(sh->value_index, 3);
        CHECK_EQ(sh->value_count, 5);

        const auto *rum = find_row(desktop_rows, "Controller rumble");
        CHECK(rum != nullptr);
        CHECK_EQ(rum->group, xs::screens::kGroupInput);
        CHECK(!rum->toggle);
        CHECK_EQ(rum->value, std::string("Medium"));
        CHECK_EQ(rum->value_index, 2);
        CHECK_EQ(rum->value_count, 4);

        const auto *trig = find_row(desktop_rows, "Trigger sensitivity");
        CHECK(trig != nullptr);
        CHECK_EQ(trig->group, xs::screens::kGroupInput);
        CHECK_EQ(trig->value, std::string("Hair trigger"));
        CHECK_EQ(trig->value_index, 1);
        CHECK_EQ(trig->value_count, 2);

        s.display_mode = 0;
        const auto windowed_rows = s.rows(true, false, "", {}, "1.13.0", true, false, false, 0,
                                          false, false, true, true);
        const auto *dm_win = find_row(windowed_rows, "Display mode");
        CHECK(dm_win != nullptr);
        CHECK_EQ(dm_win->value, std::string("Windowed"));
        CHECK_EQ(dm_win->value_index, 0);
    }

    // 2. fake::WindowPort fullscreen contract matches desktop sync expectations.
    {
        fake::WindowPort win;
        CHECK(!win.is_fullscreen());
        CHECK(win.set_fullscreen(true));
        CHECK(win.is_fullscreen());
        CHECK_EQ(win.set_fullscreen_calls, 1);
        win.fullscreen_supported = false;
        CHECK(!win.set_fullscreen(false));
        CHECK(win.is_fullscreen());
    }

    // 3. All 9 non-English locales have real translations for every new Wave 1C UI string.
    {
        static const char *const kLocales[9] = {"nl-NL", "tr-TR", "fr-FR", "de-DE", "es-ES",
                                                "it-IT", "pt-PT", "pl-PL", "ru-RU"};
        static const char *const kTranslatedKeys[] = {
            "Display mode",
            "Windowed",
            "Fullscreen",
            "Switch between Windowed and Fullscreen display modes on desktop.",
            "Mouse & keyboard",
            "All genres",
            "Low",
            "Medium",
            "Full",
            "Adjust controller haptic vibration intensity while streaming (Off, Low, Medium, Full).",
            "Trigger sensitivity",
            "Hair trigger",
            "Standard uses the full trigger travel. Hair trigger reaches full output after a short pull.",
            "Video upscaling",
            "Sharpen (RCAS)",
            "Sharpness",
            "GPU sharpening or FSR 1.0 upscaling for the video stream. On Windows and macOS, restart the app after enabling from Off.",
            "Controls RCAS sharpening strength when Video upscaling is set to Sharpen (RCAS) or FSR 1.0.",
        };
        for (const char *loc : kLocales) {
            i18n::set_language(loc);
            for (const char *key : kTranslatedKeys) {
                const std::string translated = i18n::tr(key);
                CHECK(!translated.empty());
                CHECK(translated != std::string(key));
                CHECK(translated.find("\xE2\x80\x94") == std::string::npos);
            }
            // "Touch", "Genre", and "Standard" are valid cognates in some locales, so check non-empty & no em dash.
            for (const char *cognate : {"Touch", "Genre", "Standard"}) {
                const std::string translated = i18n::tr(cognate);
                CHECK(!translated.empty());
                CHECK(translated.find("\xE2\x80\x94") == std::string::npos);
            }
        }
        i18n::set_language("en-US");
    }

    // 4. [P2-3] Recently played entry shortcut clears stale selected_genre alongside filters.
    {
        Game g_recent_shooter = game("R_SHOOT", "Halo", true, false);
        g_recent_shooter.recent = true;
        g_recent_shooter.recent_rank = 0;
        g_recent_shooter.genre = "Shooter";

        Game g_recent_strategy = game("R_STRAT", "Age of Empires", true, false);
        g_recent_strategy.recent = true;
        g_recent_strategy.recent_rank = 1;
        g_recent_strategy.genre = "Strategy";

        Game g_non_recent = game("NR_STRAT", "Civilization", true, false);
        g_non_recent.recent = false;
        g_non_recent.genre = "Strategy";

        const std::vector<Game> catalog = {g_recent_shooter, g_recent_strategy, g_non_recent};
        CatalogQuery q;
        q.filters = catalog_filter::kTouchControls | catalog_filter::kGamePass;
        q.genre = "Strategy";
        // Before shortcut, genre narrows results strictly to Strategy.
        CHECK_EQ(application::filter_games(catalog, CatalogQuery{"", catalog_filter::kRecent, false,
                                                                 LibrarySort::Default, q.genre})
                     .size(),
                 size_t(1));

        // Triggering "Recently played" shortcut clears genre and resets filters to kRecent.
        apply_recent_library_shortcut(q.filters, q.genre);
        CHECK_EQ(q.filters, catalog_filter::kRecent);
        CHECK(q.genre.empty());
        const auto recent_all = application::filter_games(catalog, q);
        CHECK_EQ(recent_all.size(), size_t(2));
        CHECK_EQ(recent_all[0].id, std::string("R_SHOOT"));
        CHECK_EQ(recent_all[1].id, std::string("R_STRAT"));
    }

    // 5. [P3-3] D-pad vertical navigation strictly matches visual row order on both TV/landscape
    // and PhonePortrait (Row 0 tabs -> Row 1 GamePass/Cloud/FreeToPlay -> Row 2 Favorites/Sort ->
    // Row 3 Touch/MouseKeyboard/Genre -> Grid).
    {
        using namespace application::library_filter_nav;
        auto portrait_visual_row = [](int cursor) -> int {
            switch (cursor) {
                case kRecent:
                case kAll:
                case kOwned: return 0;
                case kGamePass:
                case kCloud:
                case kFreeToPlay: return 1;
                case kFavorites:
                case kSort: return 2;
                case kTouch:
                case kMouseKeyboard:
                case kGenre: return 3;
                default: return -1;
            }
        };
        auto tv_visual_row = [](int cursor) -> int {
            switch (cursor) {
                case kRecent:
                case kAll:
                case kOwned: return 0;
                case kGamePass:
                case kCloud:
                case kFreeToPlay:
                case kFavorites:
                case kSort: return 1;
                case kTouch:
                case kMouseKeyboard:
                case kGenre: return 2;
                default: return -1;
            }
        };
        const int all_cursors[11] = {kRecent, kAll,   kOwned,    kGamePass,      kCloud, kFreeToPlay,
                                     kFavorites, kSort, kTouch, kMouseKeyboard, kGenre};
        for (int c : all_cursors) {
            const auto down = application::step_library_filter_navigation(c, UiAction::Down, false, true);
            if (down.outcome == application::LibraryFilterNavOutcome::FocusGrid) {
                CHECK_EQ(portrait_visual_row(c), 3);
                CHECK_EQ(tv_visual_row(c), 2);
            } else {
                CHECK(portrait_visual_row(down.cursor) > portrait_visual_row(c));
                CHECK(tv_visual_row(down.cursor) > tv_visual_row(c));
            }
            const auto up = application::step_library_filter_navigation(c, UiAction::Up, false, true);
            if (up.outcome == application::LibraryFilterNavOutcome::FocusHeader) {
                CHECK_EQ(portrait_visual_row(c), 0);
                CHECK_EQ(tv_visual_row(c), 0);
            } else {
                CHECK(portrait_visual_row(up.cursor) < portrait_visual_row(c));
                CHECK(tv_visual_row(up.cursor) < tv_visual_row(c));
            }
        }
    }

    // 6. SettingsState::effective_audio_target_ms() maps all 5 kAudio buckets cleanly for StreamOptions.
    {
        SettingsState s;
        CHECK_EQ(s.effective_audio_target_ms(), 40);
        for (int i = 0; i < SettingsState::kAudioCount; ++i) {
            s.audio = i;
            CHECK_EQ(s.effective_audio_target_ms(), SettingsState::kAudio[i]);
        }
        s.audio = -1;
        CHECK_EQ(s.effective_audio_target_ms(), 40);
        s.audio = 99;
        CHECK_EQ(s.effective_audio_target_ms(), 40);
    }
}

static void test_auth_error_diagnostics_and_switch_recovery() {
    using application::DiagnosticCardInput;
    using application::SignInUseCase;
    using application::format_diagnostic_card;
    using application::sanitize_diagnostic_text;
    using application::user_facing_error_message;
    using tv::app_detail::AccountSwitchErrorMode;
    using tv::app_detail::AccountSwitchTransitionState;

    const std::string generic_fallback =
        "Sign-in failed. Check the code and your connection, then try again.";

    // 1. Structured OAuth & storage sign-in errors flow verbatim through SignInUseCase ->
    //    user_facing_error_message() -> sanitize_diagnostic_text() -> Diagnostics card without
    //    collapsing into the generic fallback or redacting/truncating the code tag.
    struct DiagAuthCase {
        const char *code;
        const char *message;
        const char *expected_tag;
    };
    const DiagAuthCase cases[] = {
        {"authorization_declined",
         "Sign-in was declined on Microsoft (authorization_declined). Try again and approve the request.",
         "(authorization_declined)"},
        {"bad_verification_code",
         "Sign-in code was not recognized (bad_verification_code). Try again with a new code.",
         "(bad_verification_code)"},
        {"invalid_grant",
         "Microsoft rejected the sign-in code (invalid_grant). Try again with a new code.",
         "(invalid_grant)"},
        {"consent_required",
         "Additional Microsoft account approval is required (consent_required). Check your account on "
         "microsoft.com and try again.",
         "(consent_required)"},
        {"oauth_unauthorized_client",
         "Sign-in failed (HTTP 400: unauthorized_client). Check the code and your connection, then try again.",
         "(HTTP 400: unauthorized_client)"},
        {"oauth_failed",
         "Sign-in failed (HTTP 400). Check the code and your connection, then try again.",
         "(HTTP 400)"},
        {"device_code_failed",
         "Couldn't request a sign-in code (HTTP 400). Check your connection and try again.",
         "(HTTP 400)"},
        {"storage_write_failed",
         "Couldn't save your sign-in session (storage_write_failed). Check available storage and try again.",
         "(storage_write_failed)"},
    };
    for (const auto &c : cases) {
        fake::AuthPort auth;
        auth.sign_in_error = DomainError{c.code, c.message};
        SignInUseCase use_case(auth);
        auto res = use_case.sign_in([](const SignInRequest &) {}, {});
        CHECK(!res.ok());
        const std::string shown = user_facing_error_message(res.error(), generic_fallback);
        CHECK_EQ(shown, std::string(c.message));
        CHECK(shown != generic_fallback);

        const std::string stored = sanitize_diagnostic_text("Couldn\xE2\x80\x99t sign in: " + shown, 240);
        CHECK(stored.find(c.expected_tag) != std::string::npos);
        CHECK(stored.find("[redacted") == std::string::npos);

        DiagnosticCardInput card_in;
        card_in.app_version = "1.13.0";
        card_in.platform_label = "Android API 34";
        card_in.stage = "home";
        card_in.error_summary = stored;
        const std::string card = format_diagnostic_card(card_in);
        CHECK(card.find("Stage: home") != std::string::npos);
        CHECK(card.find("Error: none") == std::string::npos);
        CHECK(card.find(c.expected_tag) != std::string::npos);
    }

    // 2. Failing a switch sign-in and recovering via Back (record_recovery=false) preserves
    //    last_diag_error_ across account reset and updates stage from "auth" to "home" on warm
    //    or fresh Home publish, while a normal switch (record_recovery=true) clears it cleanly.
    {
        AccountRoster roster;
        roster.active_id = "alice";
        roster.accounts = {
            SavedAccount{"alice", "AliceTag", "Alice", 100},
            SavedAccount{"bob", "BobTag", "Bob", 200},
        };
        AccountSwitchTransitionState switch_state;
        std::string last_diag_stage = "home";
        std::string last_diag_error;

        auto switch_account = [&](const std::string &target_id, bool prev_had_session, bool record_recovery) {
            std::string preserved_stage;
            std::string preserved_error;
            if (!record_recovery && !last_diag_error.empty()) {
                preserved_stage = last_diag_stage;
                preserved_error = last_diag_error;
            }
            switch_state.begin_switch(roster, roster.active_id, target_id, prev_had_session, record_recovery);
            roster.active_id = target_id;
            // Simulates reset_account_views_and_art() -> clear_account_state_locked().
            last_diag_stage = "idle";
            last_diag_error.clear();
            if (!preserved_error.empty()) {
                last_diag_stage = std::move(preserved_stage);
                last_diag_error = std::move(preserved_error);
            }
        };

        auto begin_job_home = [&] { last_diag_stage = "auth"; };
        auto publish_home = [&] { last_diag_stage = "home"; };

        // Step A: Deliberate switch alice -> bob starts in auth stage with clean error state.
        switch_account("bob", /*prev_had_session=*/true, /*record_recovery=*/true);
        begin_job_home();
        CHECK_EQ(last_diag_stage, std::string("auth"));
        CHECK(last_diag_error.empty());

        // Step B: Bob's sign-in fails with a classified OAuth error; Error Back wires recovery.
        CHECK(switch_state.resolve_load_home_error_mode(roster, false) ==
              AccountSwitchErrorMode::RestorePreviousAccount);
        last_diag_error = sanitize_diagnostic_text(
            "Couldn\xE2\x80\x99t sign in: Microsoft rejected the sign-in code (invalid_grant). "
            "Try again with a new code.",
            240);

        // Step C: User presses Back -> finish_account_switch_cancel() restores alice with
        //         record_recovery=false, then warm-cache Home publishes for alice.
        const auto restore = switch_state.take_restore_target(roster);
        CHECK(restore.restore_account);
        CHECK_EQ(restore.target_account_id, std::string("alice"));
        switch_account(restore.target_account_id, /*prev_had_session=*/false, /*record_recovery=*/false);
        CHECK(!last_diag_error.empty());
        CHECK_EQ(last_diag_stage, std::string("auth"));

        begin_job_home();
        publish_home();
        CHECK_EQ(last_diag_stage, std::string("home"));
        CHECK(last_diag_error.find("(invalid_grant)") != std::string::npos);

        DiagnosticCardInput recovered_in;
        recovered_in.app_version = "1.13.0";
        recovered_in.platform_label = "Android API 34";
        recovered_in.stage = last_diag_stage;
        recovered_in.error_summary = last_diag_error;
        const std::string recovered_card = format_diagnostic_card(recovered_in);
        CHECK(recovered_card.find("Stage: home") != std::string::npos);
        CHECK(recovered_card.find("Stage: auth") == std::string::npos);
        CHECK(recovered_card.find("Error: none") == std::string::npos);
        CHECK(recovered_card.find("(invalid_grant)") != std::string::npos);

        // Step D: A subsequent normal deliberate switch clears the preserved error, and healthy
        //         Home publish sets Stage: home with Error: none.
        switch_account("bob", /*prev_had_session=*/true, /*record_recovery=*/true);
        CHECK(last_diag_error.empty());
        CHECK_EQ(last_diag_stage, std::string("idle"));
        begin_job_home();
        CHECK_EQ(last_diag_stage, std::string("auth"));
        publish_home();
        CHECK_EQ(last_diag_stage, std::string("home"));

        DiagnosticCardInput healthy_in;
        healthy_in.app_version = "1.13.0";
        healthy_in.platform_label = "Android API 34";
        healthy_in.stage = last_diag_stage;
        healthy_in.error_summary = last_diag_error;
        const std::string healthy_card = format_diagnostic_card(healthy_in);
        CHECK(healthy_card.find("Stage: home") != std::string::npos);
        CHECK(healthy_card.find("Error: none") != std::string::npos);
    }
}

static void test_signin_and_error_diagnostics_focus_policy() {
    using namespace application;

    // 1. TV first-run SignIn (!can_open_browser, !can_cancel): Diagnostics is always focused.
    CHECK_EQ(normalize_signin_focus(0, false, false), signin_focus::kDiagnostics);
    CHECK_EQ(step_signin_focus(0, false, false, UiAction::Down), signin_focus::kDiagnostics);
    CHECK_EQ(step_signin_focus(2, false, false, UiAction::Up), signin_focus::kDiagnostics);

    // 2. TV switch/add-account SignIn (!can_open_browser, can_cancel): Cancel <-> Diagnostics.
    CHECK_EQ(normalize_signin_focus(0, false, true), signin_focus::kCancel);
    CHECK_EQ(step_signin_focus(1, false, true, UiAction::Right), signin_focus::kDiagnostics);
    CHECK_EQ(step_signin_focus(2, false, true, UiAction::Left), signin_focus::kCancel);

    // 3. Portable first-run SignIn (can_open_browser, !can_cancel): OpenBrowser <-> Diagnostics.
    CHECK_EQ(normalize_signin_focus(0, true, false), signin_focus::kOpenBrowser);
    CHECK_EQ(step_signin_focus(0, true, false, UiAction::Down), signin_focus::kDiagnostics);
    CHECK_EQ(step_signin_focus(2, true, false, UiAction::Up), signin_focus::kOpenBrowser);

    // 4. Portable add/switch SignIn (can_open_browser, can_cancel): OpenBrowser / [Cancel, Diagnostics].
    CHECK_EQ(step_signin_focus(0, true, true, UiAction::Down), signin_focus::kCancel);
    CHECK_EQ(step_signin_focus(1, true, true, UiAction::Right), signin_focus::kDiagnostics);
    CHECK_EQ(step_signin_focus(2, true, true, UiAction::Left), signin_focus::kCancel);
    CHECK_EQ(step_signin_focus(2, true, true, UiAction::Up), signin_focus::kOpenBrowser);

    // 5. Error screen without alt: ok (0) <-> Diagnostics (1).
    CHECK_EQ(error_diagnostics_focus(false), 1);
    CHECK_EQ(step_error_focus(0, false, UiAction::Down), 1);
    CHECK_EQ(step_error_focus(1, false, UiAction::Up), 0);

    // 6. Error screen with alt: ok (0) / [alt (1), Diagnostics (2)].
    CHECK_EQ(error_diagnostics_focus(true), 2);
    CHECK_EQ(step_error_focus(0, true, UiAction::Down), 1);
    CHECK_EQ(step_error_focus(1, true, UiAction::Right), 2);
    CHECK_EQ(step_error_focus(2, true, UiAction::Left), 1);
    CHECK_EQ(step_error_focus(2, true, UiAction::Up), 0);
}

int main() {
    test_signin_and_error_diagnostics_focus_policy();
    test_auth_error_diagnostics_and_switch_recovery();
    test_broad_ux_display_mode_controls_and_i18n();
    test_account_switch_recovery_and_i18n();
    test_ui_scale_settings_and_purchase_badge();
    test_auto_reconnect_policy_and_session_preservation();
    test_mobile_touch_mode_and_scroll_momentum_policy();
    test_animated_loading_policies();
    test_companion_cast_ui_policies_and_settings();
    test_companion_wireless_controller_ui_lifecycle();
    test_google_cast_settings_and_ui_policy();
    test_library_back_filter_shortcut();
    test_boot_chime_bounce_rollback_and_defaults();
    test_form_factor_signin_and_preflight_policy();
    test_diagnostic_card();
    test_effective_recovery_rtt();
    test_tizen_ui_worker_deferral();
    test_two_button_dialog_focus();
    test_aspect_ratio_persistence_and_i18n();
    test_guide_chord_and_stream_menu();
    test_favorites_and_library_sort();
    test_stream_hud_formatting_and_frame_deadline();
    test_library_grid_layout();
    test_spatial_navigation();
    test_social_enrichment();
    test_background_work_policy();
    test_background_write_admission_interleaving();
    test_frame_wait_policy();
    test_frame_turn_quit_ordering();
    test_runtime_events_and_shell_dormancy();
    test_guide_hold_detector();
    test_paused_pip_and_audio_fallback_policy();
    test_localization_selector_and_fallback();
    test_ui_locale_persistence_and_migration();
    test_merge_and_recent();
    test_catalog_use_case_with_fake();
    test_filters_and_counts();
    test_filter_games_rebuilds_when_names_arrive();
    test_lookahead_windows();
    test_vertical_grid_scroll_and_prefetch();
    test_navigation_and_fakes();
    test_shell_focus_normalization();
    test_sign_in_and_session_use_cases();
    test_auth_error_messages_and_remote_play_only();
    test_session_intent_resolution();
    test_session_use_case_lifecycle();
    test_text_wrap_edge_cases();
    test_connected_controllers_merge();
    test_settings_resolution_and_stream_profiles();
    test_control_bootstrap_ordering();
    test_preview_identity();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
