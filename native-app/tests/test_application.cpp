// Host tests for pure application/domain behavior and deterministic fake ports.
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "adapters/fake/fake_ports.hpp"
#include "adapters/ui/sdl/i18n.hpp"
#include "app/tv/background_write_gate.hpp"
#include "core/application/art_lookahead.hpp"
#include "core/application/background_policy.hpp"
#include "core/application/catalog_use_case.hpp"
#include "core/application/connected_controllers.hpp"
#include "core/application/control_bootstrap.hpp"
#include "core/application/controller_input.hpp"
#include "core/application/frame_policy.hpp"
#include "core/application/media_policy.hpp"
#include "core/application/runtime_events.hpp"
#include "core/application/navigation.hpp"
#include "core/domain/console.hpp"
#include "core/application/preview_identity.hpp"
#include "core/application/session_use_case.hpp"
#include "core/application/settings.hpp"
#include "core/application/shell_focus.hpp"
#include "core/application/sign_in_use_case.hpp"
#include "core/application/social_enrichment.hpp"
#include "core/application/stream_profile.hpp"
#include "core/application/text_wrap.hpp"
#include "core/domain/input.hpp"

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
    Result<void> stop(const SessionId &id) override {
        events_.push_back("session.stop:" + id);
        stopped_ids.push_back(id);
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

    auto evdev_only = merge_connected_controllers({"8BitDo Pro 2", "8bitdo pro 2"}, {});
    CHECK_EQ(evdev_only.size(), 1u);
    CHECK_EQ(evdev_only[0], std::string("8BitDo Pro 2"));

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
    CHECK_EQ(std::string(p.resolution_alias), std::string(""));
    p = application::stream_profile_for(false, false, 4, true);
    CHECK_EQ(std::string(p.os_name), std::string("windows"));
    CHECK_EQ(p.width, 1920);
    CHECK_EQ(p.height, 1080);
    CHECK(!p.modern_web);
    p = application::stream_profile_for(false, true, 4, true);
    CHECK_EQ(std::string(p.os_name), std::string("android"));
    CHECK_EQ(p.width, 1280);
    CHECK_EQ(p.height, 720);
    CHECK(!p.modern_web);

    // 1440p is a modern-only option; legacy cycle never lands on index 4.
    s.resolution = 4;
    CHECK_EQ(s.cycle_resolution(1, true), 0);
    CHECK_EQ(s.cycle_resolution(-1, true), 3);
    CHECK_EQ(s.cycle_resolution(1, false), 3);
    CHECK_EQ(s.cycle_resolution(-1, false), 1);
    s.resolution = 3;
    CHECK_EQ(s.cycle_resolution(1, false), 0);
    CHECK_EQ(s.cycle_resolution(-1, false), 2);
    s.resolution = 0;
    CHECK_EQ(s.cycle_resolution(-1, false), 3);
}

static void test_control_bootstrap_ordering() {
    application::ControlBootstrapState b;
    CHECK(!b.should_send_resolution());
    CHECK(b.should_send_authorization());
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

int main() {
    test_social_enrichment();
    test_background_work_policy();
    test_background_write_admission_interleaving();
    test_frame_wait_policy();
    test_frame_turn_quit_ordering();
    test_runtime_events_and_shell_dormancy();
    test_guide_hold_detector();
    test_paused_pip_and_audio_fallback_policy();
    test_localization_selector_and_fallback();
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
