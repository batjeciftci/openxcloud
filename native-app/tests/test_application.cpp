// Host tests for pure application/domain behavior and deterministic fake ports.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "adapters/fake/fake_ports.hpp"
#include "adapters/ui/sdl/i18n.hpp"
#include "core/application/catalog_use_case.hpp"
#include "core/application/home_navigation.hpp"
#include "core/application/media_policy.hpp"
#include "core/application/navigation.hpp"
#include "core/application/session_use_case.hpp"
#include "core/application/settings.hpp"
#include "core/application/sign_in_use_case.hpp"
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
    return g;
}

static void test_merge_and_recent() {
    auto merged = application::merge_games({
        {game("B", "beta"), game("A", "Alpha", true)},
        {game("A", "duplicate"), game("C", "charlie", true, true)},
    });
    CHECK_EQ(merged.size(), 3u);
    CHECK_EQ(merged[0].id, std::string("A"));
    CHECK_EQ(merged[0].name, std::string("Alpha"));
    CHECK_EQ(merged[1].id, std::string("B"));
    CHECK_EQ(merged[2].id, std::string("C"));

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
    q.filter = CatalogFilter::Recent;
    auto recent = use_case.query(*loaded, q);
    CHECK_EQ(recent.size(), 2u);
    CHECK_EQ(recent[0].id, std::string("G2"));
    q.filter = CatalogFilter::GamePass;
    q.text = "game one";
    auto found = use_case.query(*loaded, q);
    CHECK_EQ(found.size(), 1u);
    CHECK_EQ(found[0].id, std::string("G1"));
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

static void test_home_tabs_three_way() {
    application::HomeTabs tabs{0, 0};
    CHECK(application::home_tab_move(tabs, 1) == application::HomeTabAction::SwitchContent);
    CHECK_EQ(tabs.content_tab, 1);
    CHECK_EQ(tabs.cursor, 1);
    // Confirm on the Consoles tab must select Consoles, never open Settings.
    CHECK(application::home_tab_confirm(tabs) == application::HomeTabAction::SwitchContent);
    CHECK_EQ(tabs.content_tab, 1);
    CHECK_EQ(tabs.cursor, 1);
    // Right from Consoles moves the cursor onto the Settings entry tab.
    CHECK(application::home_tab_move(tabs, 1) == application::HomeTabAction::None);
    CHECK_EQ(tabs.cursor, 2);
    CHECK_EQ(tabs.content_tab, 1);
    CHECK(application::home_tab_confirm(tabs) == application::HomeTabAction::OpenSettings);
    // Left from Settings returns to Consoles without changing content unexpectedly.
    CHECK(application::home_tab_move(tabs, -1) == application::HomeTabAction::SwitchContent);
    CHECK_EQ(tabs.cursor, 1);
    CHECK_EQ(tabs.content_tab, 1);
    CHECK(application::home_tab_move(tabs, -1) == application::HomeTabAction::SwitchContent);
    CHECK_EQ(tabs.cursor, 0);
    CHECK_EQ(tabs.content_tab, 0);
    CHECK(application::home_tab_move(tabs, -1) == application::HomeTabAction::None);
    CHECK_EQ(tabs.cursor, 0);
}

static void test_gamepad_stream_report_policy() {
    GamepadState pads[4]{};
    pads[0] = gamepad_from_buttons(GamepadButton::kA | GamepadButton::kUp);
    pads[0].lx = 1234;
    pads[0].rt = 65535;
    pads[1].ly = -500;
    GamepadState out[4]{};
    out[2].buttons = GamepadButton::kB;
    CHECK_EQ(application::gamepad_stream_report(pads, 0x3, false, out), uint8_t(0x3));
    for (int i = 0; i < 4; i++)
        CHECK(!out[i].buttons && !out[i].lx && !out[i].ly && !out[i].rx && !out[i].ry && !out[i].lt && !out[i].rt);
    CHECK_EQ(application::gamepad_stream_report(pads, 0x3, true, out), uint8_t(0x3));
    for (int i = 0; i < 4; i++) CHECK(gamepad_equal(out[i], pads[i]));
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
    }
    i18n::set_language("es-ES");
    CHECK_EQ(std::string(i18n::tr("Settings")), std::string("Ajustes"));
    CHECK_EQ(std::string(i18n::tr("Consoles")), std::string("Consolas"));
    i18n::set_language("en-US");
    CHECK_EQ(std::string(i18n::tr("Settings")), std::string("Settings"));
    i18n::set_language("xx-YY");
    CHECK_EQ(std::string(i18n::tr("Settings")), std::string("Settings"));
    CHECK_EQ(std::string(i18n::tr("No such translation key")), std::string("No such translation key"));
}

int main() {
    test_home_tabs_three_way();
    test_gamepad_stream_report_policy();
    test_paused_pip_and_audio_fallback_policy();
    test_localization_selector_and_fallback();
    test_merge_and_recent();
    test_catalog_use_case_with_fake();
    test_navigation_and_fakes();
    test_sign_in_and_session_use_cases();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
