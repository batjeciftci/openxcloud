// Real headless App + real FileStorage + real ScopedStoragePort + real AccountRosterStore + real Auth
// end-to-end test suite for multi-account switching, session-expired recovery, and Sign-In / Error
// screen Diagnostics + Back quit-guard behavior.
#include <SDL2/SDL.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "account_roster_store.hpp"
#include "application/catalog_use_case.hpp"
#include "application/session_use_case.hpp"
#include "application/sign_in_use_case.hpp"
#include "auth.hpp"
#include "fake_ports.hpp"
#include "file_storage.hpp"
#include "http.hpp"
#include "ports/console_control_port.hpp"
#include "ports/log_port.hpp"
#include "ports/media_ports.hpp"
#include "ports/platform_port.hpp"
#include "ports/update_port.hpp"
#include "scoped_storage.hpp"
#include "screens.hpp"
#include "stream_session_adapter.hpp"
#include "tv_app.hpp"
#include "ui.hpp"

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

namespace {

thread_local std::function<bool()> g_cancel_check;

// Deterministic in-process fake Xbox/Microsoft HTTP server tracking distinct users by token.
struct FakeUser {
    std::string key;           // e.g. "johanone"
    std::string gamertag;      // e.g. "JohanOne"
    std::string display_name;  // e.g. "Johan One"
};

struct FakeXboxHttp {
    std::mutex mutex;
    std::map<std::string, FakeUser> users = {
        {"johanone", {"johanone", "JohanOne", "Johan One"}},
        {"johantwo", {"johantwo", "JohanTwo", "Johan Two"}},
    };
    std::string next_signin_user = "johanone";
    bool allow_device_code_approval = true;
    long device_code_status = 200;
    std::string device_code_error_body;
    bool cloud_region_denied = false;
    std::set<std::string> revoked_refresh_users;
    std::atomic<bool> hold_profile_request{false};
    std::atomic<bool> profile_request_entered{false};
    std::atomic<int> refresh_token_calls{0};

    static std::string form_value(const std::string &body, const std::string &key) {
        const std::string prefix = key + "=";
        size_t pos = 0;
        while (pos < body.size()) {
            const size_t amp = body.find('&', pos);
            const std::string part =
                amp == std::string::npos ? body.substr(pos) : body.substr(pos, amp - pos);
            if (part.rfind(prefix, 0) == 0) return part.substr(prefix.size());
            if (amp == std::string::npos) break;
            pos = amp + 1;
        }
        return {};
    }

    static std::string extract_after_prefix(const std::string &text, const std::string &prefix) {
        const size_t p = text.find(prefix);
        if (p == std::string::npos) return {};
        size_t end = p + prefix.size();
        while (end < text.size() &&
               ((text[end] >= 'a' && text[end] <= 'z') || (text[end] >= '0' && text[end] <= '9') ||
                text[end] == '-' || text[end] == '_')) {
            end++;
        }
        return text.substr(p + prefix.size(), end - (p + prefix.size()));
    }

    Response handle(const std::string & /*method*/, const std::string &url, const Headers &headers,
                    const std::string &body) {
        if (url.find("profile.xboxlive.com") != std::string::npos &&
            hold_profile_request.load(std::memory_order_acquire)) {
            profile_request_entered.store(true, std::memory_order_release);
            while (hold_profile_request.load(std::memory_order_acquire)) {
                if (g_cancel_check && g_cancel_check()) {
                    Response r;
                    r.status = 0;
                    r.error = "cancelled";
                    return r;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        std::lock_guard<std::mutex> lock(mutex);
        const auto ok = [](const std::string &payload) {
            Response r;
            r.status = 200;
            r.body = payload;
            return r;
        };

        if (url.find("login.microsoftonline.com/consumers/oauth2/v2.0/devicecode") != std::string::npos) {
            if (device_code_status != 200) {
                Response r;
                r.status = device_code_status;
                r.body = device_code_error_body;
                return r;
            }
            return ok(
                R"({"device_code":"dev-code","user_code":"ABCD1234","verification_uri":"https://www.microsoft.com/link","expires_in":300,"interval":1})");
        }

        if (url.find("login.microsoftonline.com/consumers/oauth2/v2.0/token") != std::string::npos) {
            if (body.find("device_code") != std::string::npos) {
                if (!allow_device_code_approval) {
                    Response r;
                    r.status = 400;
                    r.body = R"({"error":"authorization_pending"})";
                    return r;
                }
                const std::string u = next_signin_user.empty() ? "johanone" : next_signin_user;
                return ok(R"({"access_token":"msa-)" + u + R"(","refresh_token":"ref-)" + u +
                          R"(","expires_in":3600})");
            }
            if (body.find("refresh_token") != std::string::npos) {
                refresh_token_calls.fetch_add(1, std::memory_order_acq_rel);
                const std::string rt = form_value(body, "refresh_token");
                const std::string u = extract_after_prefix(rt, "ref-");
                if (u.empty() || revoked_refresh_users.count(u) > 0) {
                    Response r;
                    r.status = 400;
                    r.body = R"({"error":"invalid_grant"})";
                    return r;
                }
                return ok(R"({"access_token":"msa-)" + u + R"(","refresh_token":"ref-)" + u +
                          R"(","expires_in":3600})");
            }
        }

        if (url == "https://user.auth.xboxlive.com/user/authenticate") {
            std::string u = extract_after_prefix(body, "d=msa-");
            if (u.empty()) u = "johanone";
            return ok(R"({"Token":"xbl-user-)" + u + R"(","DisplayClaims":{"xui":[{"uhs":"uhs-)" + u +
                      R"("}]}})");
        }

        if (url == "https://xsts.auth.xboxlive.com/xsts/authorize") {
            std::string u = extract_after_prefix(body, "xbl-user-");
            if (u.empty()) u = "johanone";
            const auto it = users.find(u);
            const std::string gtg = it != users.end() ? it->second.gamertag : "JohanOne";
            return ok(R"({"Token":"xsts-)" + u + R"(","DisplayClaims":{"xui":[{"uhs":"uhs-)" + u +
                      R"(","xid":"xid-)" + u + R"(","gtg":")" + gtg + R"("}]}})");
        }

        if (url.find("xgpuweb.gssv-play-prod.xboxlive.com/v2/login/user") != std::string::npos ||
            url.find("xgpuwebf2p.gssv-play-prod.xboxlive.com/v2/login/user") != std::string::npos) {
            if (cloud_region_denied) {
                Response r;
                r.status = 403;
                r.body = R"({"code":"InvalidCountry"})";
                return r;
            }
            std::string u = extract_after_prefix(body, "xsts-");
            if (u.empty()) u = "johanone";
            return ok(
                R"({"gsToken":"cloud-)" + u +
                R"(","durationInSeconds":14400,"offeringSettings":{"regions":[{"name":"weu","baseUri":"https://weu.core.gssv-play-prod.xboxlive.com","isDefault":true}]}})");
        }

        if (url == "https://xhome.gssv-play-prod.xboxlive.com/v2/login/user") {
            std::string u = extract_after_prefix(body, "xsts-");
            if (u.empty()) u = "johanone";
            return ok(
                R"({"gsToken":"xhome-)" + u +
                R"(","durationInSeconds":14400,"offeringSettings":{"regions":[{"name":"weu","baseUri":"https://weu.core.gssv-play-prodxhome.xboxlive.com","isDefault":true}]}})");
        }

        if (url.find("profile.xboxlive.com") != std::string::npos) {
            std::string u = extract_after_prefix(url, "xid-");
            if (u.empty()) {
                auto it = headers.find("Authorization");
                if (it != headers.end()) u = extract_after_prefix(it->second, "uhs-");
            }
            if (u.empty()) u = "johanone";
            const auto it = users.find(u);
            const FakeUser user = it != users.end() ? it->second : FakeUser{"johanone", "JohanOne", "Johan One"};
            return ok(R"({"profileUsers":[{"settings":[)"
                      R"({"id":"ModernGamertag","value":")" +
                      user.gamertag +
                      R"("},)"
                      R"({"id":"Gamertag","value":")" +
                      user.gamertag +
                      R"("},)"
                      R"({"id":"GameDisplayName","value":")" +
                      user.display_name +
                      R"("},)"
                      R"({"id":"GameDisplayPicRaw","value":""}]})");
        }

        if (url == "https://login.live.com/oauth20_token.srf") {
            return ok(R"({"access_token":"lpt"})");
        }

        Response r;
        r.status = 404;
        r.body = "{}";
        return r;
    }
};

FakeXboxHttp g_http;

class CaptureLog : public ports::LogPort {
public:
    std::mutex mutex;
    std::vector<std::string> lines;
    void log(ports::LogLevel, const char *tag, const std::string &message) override {
        std::lock_guard<std::mutex> lock(mutex);
        lines.push_back(std::string(tag ? tag : "") + ": " + message);
    }
    bool contains(const std::string &needle) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto &l : lines) {
            if (l.find(needle) != std::string::npos) return true;
        }
        return false;
    }
    void clear() {
        std::lock_guard<std::mutex> lock(mutex);
        lines.clear();
    }
};

class TestPlatformPort : public ports::PlatformPort {
public:
    ports::PlatformCapabilities caps;
    TestPlatformPort() {
        caps.form_factor = ports::FormFactor::Tv;
        caps.supports_browser_open = false;
        caps.supports_fluid_motion = false;
        caps.modern_decoder = true;
    }
    const char *platform_id() const override { return "android"; }
    ports::PlatformCapabilities capabilities() const override { return caps; }
    std::string device_model() const override { return "Google TV Streamer Test"; }
};

class TestGamepadBackend : public ports::GamepadBackendPort {
public:
    void start(EventCallback) override {}
    void stop() override {}
};

class TestConsoleControl : public ports::ConsoleControlPort {
public:
    Result<void> restart_console(const ConsoleId &) override { return Result<void>{}; }
};

class TestMediaSink : public ports::MediaSinkPort {
public:
    bool video_frame(const std::byte *, size_t, bool, uint32_t, uint64_t) override { return true; }
    bool audio_packet(const std::byte *, size_t, uint32_t, uint64_t) override { return true; }
    void set_video_info(int, int, int) override {}
    void set_audio_target_ms(int) override {}
    void set_background(bool) override {}
    void set_display_area(int, int, int, int) override {}
    bool take_pip_failure() override { return false; }
    bool take_keyframe_request() override { return false; }
    bool failed() const override { return false; }
    uint64_t fed() const override { return 0; }
    uint64_t errors() const override { return 0; }
    uint64_t audio_feed_errors() const override { return 0; }
    uint64_t audio_dropped() const override { return 0; }
    uint64_t audio_decoded() const override { return 0; }
    uint64_t audio_concealed() const override { return 0; }
    uint64_t audio_decode_errors() const override { return 0; }
    double audio_feed_rate() const override { return 0.0; }
    std::pair<unsigned, unsigned> take_buffer_range() override { return {0, 0}; }
    std::string video_backend() const override { return "test-dummy"; }
    void close() override {}
};

class TestUpdatePort : public ports::UpdatePort {
public:
    Result<ports::LatestRelease> fetch_latest_release() override {
        return Result<ports::LatestRelease>::failure({"offline", "offline"});
    }
};

class RealClockPort : public ports::ClockPort {
public:
    int64_t monotonic_ms() override {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    double unix_seconds() override {
        return static_cast<double>(
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
    }
    void sleep_ms(int ms) override { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
};

void remove_tree(const std::string &path) {
    struct stat st {};
    if (lstat(path.c_str(), &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path.c_str());
        return;
    }
    if (DIR *d = opendir(path.c_str())) {
        while (struct dirent *ent = readdir(d)) {
            if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
            remove_tree(path + "/" + ent->d_name);
        }
        closedir(d);
    }
    rmdir(path.c_str());
}

struct TempDir {
    std::string path;
    TempDir() {
        char tmpl[] = "/tmp/xc-e2e-accounts-XXXXXX";
        char *dir = mkdtemp(tmpl);
        if (dir) path = dir;
    }
    ~TempDir() {
        if (!path.empty()) remove_tree(path);
    }
};

bool has_action(const ports::DiagnosticState &st, const std::string &id) {
    for (const auto &a : st.actions) {
        if (a.id == id) return true;
    }
    return false;
}

std::string resolve_initial_scope(ports::StoragePort &root_storage) {
    storage::AccountRosterStore store(root_storage);
    const auto now_s = std::chrono::duration_cast<std::chrono::seconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    AccountRoster roster = store.load_or_migrate(now_s);
    if (application::is_valid_account_id(roster.active_id)) return roster.active_id;
    return storage::kLegacyDefaultAccountId;
}

struct HeadlessAppHarness {
    std::string conf_dir;
    SDL_Window *win = nullptr;
    SDL_Renderer *ren = nullptr;
    storage::FileStorage storage;
    storage::ScopedStoragePort account_storage;
    TestPlatformPort platform;
    TestGamepadBackend gamepads;
    TestConsoleControl console_control;
    Auth auth;
    XboxAuthClient auth_client;
    application::SignInUseCase sign_in;
    fake::CatalogPort catalog_port;
    application::CatalogUseCase catalog;
    TestMediaSink sink;
    StreamSessionAdapter stream_adapter;
    application::SessionUseCase session_use_case;
    RealClockPort clock;
    fake::WindowPort window;
    fake::HttpPort http_port;
    fake::ArtworkPort artwork;
    TestUpdatePort update_port;
    std::unique_ptr<ui::Ui> ui;
    std::unique_ptr<tv::app_detail::App> app;
    double sim_t = 0.0;
    bool exited = false;

    explicit HeadlessAppHarness(const std::string &dir)
        : conf_dir(dir),
          storage(dir),
          account_storage(storage, resolve_initial_scope(storage)),
          auth(account_storage, "tokens.json", {},
               [](int /*ms*/) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); }),
          auth_client(auth),
          sign_in(auth_client),
          catalog(catalog_port),
          stream_adapter(auth_client, sink),
          session_use_case(stream_adapter, stream_adapter, stream_adapter) {
        Game g1;
        g1.id = "GAME_HALO";
        g1.product_id = "PROD_HALO";
        g1.name = "Halo Infinite";
        g1.recent = true;
        g1.cloud_playable = true;
        catalog_port.game_pass.push_back(g1);
        catalog_port.recent.push_back({g1.id, 1700000000});

        Console c1;
        c1.id = "CONSOLE_1";
        c1.name = "Living Room Xbox";
        c1.type = "XboxSeriesX";
        c1.status = ConsoleStatus::Online;
        catalog_port.consoles.push_back(c1);

        win = SDL_CreateWindow("OpenXCloud Test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                               1280, 720, SDL_WINDOW_HIDDEN);
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
        SDL_RenderSetLogicalSize(ren, 1920, 1080);

        std::vector<std::string> font_dirs = {
            "/usr/share/fonts/truetype/dejavu",
            "/usr/share/fonts/TTF",
            "/usr/share/fonts/truetype/liberation",
            "/usr/share/fonts",
            "/System/Library/Fonts/Supplemental",
            "/System/Library/Fonts",
            "/Library/Fonts",
        };
        ui = std::make_unique<ui::Ui>(ren, font_dirs);
        app = std::make_unique<tv::app_detail::App>(
            platform, gamepads, auth_client, console_control, sign_in, catalog, session_use_case,
            stream_adapter, storage, account_storage, clock, window, http_port, artwork, sink,
            update_port, *ui, nullptr, nullptr, "Android TV API 34", "1.14.0-test");
        // Disable startup sound so BootIntro releases Frame 0 immediately without waiting on audio.
        app->load_home();
    }

    ~HeadlessAppHarness() {
        if (app) {
            app->shutdown();
            app.reset();
        }
        ui.reset();
        if (ren) SDL_DestroyRenderer(ren);
        if (win) SDL_DestroyWindow(win);
    }

    ports::DiagnosticState state() { return app->build_diagnostics_state(); }

    void send_action(UiAction action) {
        ports::InputEvent ev;
        ev.kind = ports::InputEvent::Kind::RemoteAction;
        ev.action = action;
        app->dispatch_virtual_input(ev);
    }

    void click_hit(int hit_id) {
        // Ensure a frame has drawn so hit regions are populated.
        if (!exited) {
            sim_t += 0.016;
            exited = !app->tick(sim_t);
        }
        ports::InputEvent ev;
        ev.kind = ports::InputEvent::Kind::SemanticClick;
        ev.hit_id = hit_id;
        app->dispatch_virtual_input(ev);
        if (!exited) {
            sim_t += 0.016;
            exited = !app->tick(sim_t);
        }
    }

    bool tick_once() {
        if (exited) return false;
        sim_t += 0.016;
        if (!app->tick(sim_t)) {
            exited = true;
            return false;
        }
        return true;
    }

    bool pump_until(const std::function<bool(const ports::DiagnosticState &)> &pred,
                    int timeout_ms = 5000,
                    const std::function<void(const ports::DiagnosticState &)> &on_step = {}) {
        const auto start = std::chrono::steady_clock::now();
        for (;;) {
            if (!tick_once()) return false;
            const auto st = state();
            if (st.screen == "boot_intro") {
                send_action(UiAction::Confirm);
            }
            if (on_step) on_step(st);
            if (pred(st)) return true;
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - start)
                                     .count();
            if (elapsed >= timeout_ms) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    bool wait_home_idle(int timeout_ms = 5000,
                        const std::function<void(const ports::DiagnosticState &)> &on_step = {}) {
        return pump_until([](const ports::DiagnosticState &st) {
            return st.screen == "home" && st.idle && !st.loading;
        }, timeout_ms, on_step);
    }

    bool open_profile_overlay() {
        click_hit(screens::hit::kHeaderProfile);
        return pump_until([](const ports::DiagnosticState &st) {
            return st.screen == "home" && st.modal == "profile";
        }, 2000);
    }
};

static void test_scenario_1_exact_account_switch_repro() {
    TempDir tmp;
    CaptureLog logs;
    ports::set_log_port(&logs);

    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.next_signin_user = "johanone";
        g_http.allow_device_code_approval = true;
        g_http.device_code_status = 200;
        g_http.revoked_refresh_users.clear();
    }

    HeadlessAppHarness h(tmp.path);

    // 1. Fresh sign-in as User 1 ("JohanOne").
    CHECK(h.wait_home_idle(5000));
    CHECK_EQ(h.account_storage.account_id(), std::string("johanone"));
    {
        storage::AccountRosterStore store(h.storage);
        AccountRoster r = store.load();
        CHECK_EQ(r.active_id, std::string("johanone"));
        CHECK_EQ(r.accounts.size(), 1u);
        auto tok1 = h.storage.load("accounts/johanone/tokens.json");
        CHECK(tok1 && tok1->has_value() && (*tok1)->find("ref-johanone") != std::string::npos);
        auto legacy = h.storage.load("accounts/default/tokens.json");
        CHECK(legacy && !legacy->has_value());
    }

    // 2. Add User 2 ("JohanTwo") via Profile -> Add account.
    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.next_signin_user = "johantwo";
        g_http.allow_device_code_approval = true;
    }
    CHECK(h.open_profile_overlay());
    h.click_hit(screens::hit::kProfileAddAccount);
    CHECK(h.wait_home_idle(5000));
    CHECK_EQ(h.account_storage.account_id(), std::string("johantwo"));
    {
        storage::AccountRosterStore store(h.storage);
        AccountRoster r = store.load();
        CHECK_EQ(r.active_id, std::string("johantwo"));
        CHECK_EQ(r.accounts.size(), 2u);
        auto tok1 = h.storage.load("accounts/johanone/tokens.json");
        auto tok2 = h.storage.load("accounts/johantwo/tokens.json");
        CHECK(tok1 && tok1->has_value() && (*tok1)->find("ref-johanone") != std::string::npos);
        CHECK(tok2 && tok2->has_value() && (*tok2)->find("ref-johantwo") != std::string::npos);
    }

    // 3. Switch User 2 -> User 1 and back across both nonblocking_wait=false and nonblocking_wait=true.
    for (bool nonblocking : {false, true}) {
        h.app->set_nonblocking_wait(nonblocking);
        for (const std::string &expected_id : {std::string("johanone"), std::string("johantwo")}) {
            logs.clear();
            bool saw_signin_or_error = false;
            CHECK(h.open_profile_overlay());
            h.click_hit(screens::hit::kProfileSwitchAccountBase + 0);
            CHECK(h.wait_home_idle(5000, [&](const ports::DiagnosticState &st) {
                if (st.screen == "signin" || st.screen == "error") saw_signin_or_error = true;
            }));
            CHECK(!h.exited);
            CHECK(!saw_signin_or_error);
            CHECK_EQ(h.account_storage.account_id(), expected_id);
            CHECK(h.auth.has_refresh_token());
            CHECK(!logs.contains("storage_write_failed"));
            CHECK(!logs.contains("Could not save sign-in session"));
            storage::AccountRosterStore store(h.storage);
            AccountRoster r = store.load();
            CHECK_EQ(r.active_id, expected_id);
            CHECK_EQ(r.accounts.size(), 2u);
        }
    }

    // 4. Active-worker deferred Tizen switch_account (nonblocking_wait = true while startup_bg_thread_
    //    is actively blocked in profile fetch -> defer_ui_worker_transition queues the lambda and
    //    reap_transition_if_idle executes it cleanly once the background worker unwinds).
    {
        h.app->set_nonblocking_wait(true);
        // Switch johantwo -> johanone first so johantwo has a warm startup cache on disk.
        CHECK(h.open_profile_overlay());
        h.click_hit(screens::hit::kProfileSwitchAccountBase + 0);
        CHECK(h.wait_home_idle(5000));
        CHECK_EQ(h.account_storage.account_id(), std::string("johanone"));

        // Hold profile.xboxlive.com while switching johanone -> johantwo: warm Home publishes
        // immediately and spawns job_startup_refresh on startup_bg_thread_.
        g_http.profile_request_entered.store(false, std::memory_order_release);
        g_http.hold_profile_request.store(true, std::memory_order_release);
        CHECK(h.open_profile_overlay());
        h.click_hit(screens::hit::kProfileSwitchAccountBase + 0);
        CHECK(h.pump_until([](const ports::DiagnosticState &st) {
            return st.screen == "home" && g_http.profile_request_entered.load(std::memory_order_acquire);
        }, 5000));
        CHECK_EQ(h.account_storage.account_id(), std::string("johantwo"));

        // Open Profile overlay while startup_bg_thread_ is actively blocked, then dispatch Switch
        // Account synchronously and assert the switch was DEFERRED (not executed synchronously).
        CHECK(h.open_profile_overlay());
        CHECK(h.tick_once());
        ports::InputEvent click_ev;
        click_ev.kind = ports::InputEvent::Kind::SemanticClick;
        click_ev.hit_id = screens::hit::kProfileSwitchAccountBase + 0;
        h.app->dispatch_virtual_input(click_ev);
        CHECK_EQ(h.account_storage.account_id(), std::string("johantwo"));

        // Unblock background worker; reap_transition_if_idle() must execute the queued switch.
        g_http.hold_profile_request.store(false, std::memory_order_release);
        bool saw_signin_or_error = false;
        CHECK(h.wait_home_idle(5000, [&](const ports::DiagnosticState &st) {
            if (st.screen == "signin" || st.screen == "error") saw_signin_or_error = true;
        }));
        CHECK(!h.exited);
        CHECK(!saw_signin_or_error);
        CHECK_EQ(h.account_storage.account_id(), std::string("johanone"));
        CHECK(h.auth.has_refresh_token());
    }

    ports::set_log_port(nullptr);
}

static void test_scenario_2_revoked_slot_resignin_and_back_recovery() {
    TempDir tmp;
    CaptureLog logs;
    ports::set_log_port(&logs);

    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.next_signin_user = "johanone";
        g_http.allow_device_code_approval = true;
        g_http.device_code_status = 200;
        g_http.revoked_refresh_users.clear();
    }

    HeadlessAppHarness h(tmp.path);
    CHECK(h.wait_home_idle(5000));
    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.next_signin_user = "johantwo";
    }
    CHECK(h.open_profile_overlay());
    h.click_hit(screens::hit::kProfileAddAccount);
    CHECK(h.wait_home_idle(5000));
    CHECK_EQ(h.account_storage.account_id(), std::string("johantwo"));

    // Delete johanone's token file on real disk and pause approval so SignIn stays visible.
    CHECK(h.storage.remove("accounts/johanone/tokens.json").ok());
    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.next_signin_user = "johanone";
        g_http.allow_device_code_approval = false;
    }

    // Switch johantwo -> johanone: must land on Screen::SignIn with can_cancel == true and
    // account_storage STILL scoped to "johanone" (NOT empty!).
    CHECK(h.open_profile_overlay());
    h.click_hit(screens::hit::kProfileSwitchAccountBase + 0);
    CHECK(h.pump_until([](const ports::DiagnosticState &st) {
        return st.screen == "signin" && st.signin_code_ready;
    }, 5000));
    CHECK_EQ(h.account_storage.account_id(), std::string("johanone"));
    CHECK(has_action(h.state(), "action:cancel"));

    // Subcase B (Back recovery): pressing Back restores johantwo cleanly without exiting!
    h.send_action(UiAction::Back);
    CHECK(h.wait_home_idle(5000));
    CHECK(!h.exited);
    CHECK_EQ(h.account_storage.account_id(), std::string("johantwo"));
    CHECK(h.auth.has_refresh_token());

    // Subcase A (Re-sign-in): switch johantwo -> johanone again, then approve device code ->
    // writes accounts/johanone/tokens.json cleanly with zero storage_write_failed!
    logs.clear();
    CHECK(h.open_profile_overlay());
    h.click_hit(screens::hit::kProfileSwitchAccountBase + 0);
    CHECK(h.pump_until([](const ports::DiagnosticState &st) {
        return st.screen == "signin" && st.signin_code_ready;
    }, 5000));
    CHECK_EQ(h.account_storage.account_id(), std::string("johanone"));
    CHECK(has_action(h.state(), "action:cancel"));

    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.allow_device_code_approval = true;
    }
    CHECK(h.wait_home_idle(5000));
    CHECK(!h.exited);
    CHECK_EQ(h.account_storage.account_id(), std::string("johanone"));
    CHECK(!logs.contains("storage_write_failed"));
    {
        auto tok1 = h.storage.load("accounts/johanone/tokens.json");
        CHECK(tok1 && tok1->has_value() && (*tok1)->find("ref-johanone") != std::string::npos);
    }

    // Subcase C (HTTP 400 invalid_grant refresh rejection on switched slot):
    // Even if token file exists on disk, when refresh is rejected, account_storage remains
    // scoped to "johanone", SignIn opens with can_cancel == true, and Back restores johantwo!
    CHECK(h.open_profile_overlay());
    h.click_hit(screens::hit::kProfileSwitchAccountBase + 0);  // switch johanone -> johantwo
    CHECK(h.wait_home_idle(5000));
    CHECK_EQ(h.account_storage.account_id(), std::string("johantwo"));
    // Force johanone's saved token to have expired cloud/xhome so restore_session() hits refresh_token.
    CHECK(h.storage
              .save("accounts/johanone/tokens.json",
                    R"({"msa":{"refresh_token":"ref-johanone"},"cloud":{"tokens":[]},"regions":[]})")
              .ok());
    // Clear warm startup cache for johanone so job_home goes straight to restore_session().
    (void)h.storage.remove("accounts/johanone/cache/startup.json");
    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.revoked_refresh_users.insert("johanone");
        g_http.allow_device_code_approval = false;
    }
    CHECK(h.open_profile_overlay());
    h.click_hit(screens::hit::kProfileSwitchAccountBase + 0);  // switch johantwo -> johanone
    CHECK(h.pump_until([](const ports::DiagnosticState &st) {
        return st.screen == "signin" && st.signin_code_ready;
    }, 5000));
    CHECK_EQ(h.account_storage.account_id(), std::string("johanone"));
    CHECK(has_action(h.state(), "action:cancel"));
    h.send_action(UiAction::Back);
    CHECK(h.wait_home_idle(5000));
    CHECK(!h.exited);
    CHECK_EQ(h.account_storage.account_id(), std::string("johantwo"));
    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.revoked_refresh_users.clear();
    }

    ports::set_log_port(nullptr);
}

static void test_scenario_3_dpad_diagnostics_and_first_run_back_guard() {
    TempDir tmp;

    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.next_signin_user = "johanone";
        g_http.allow_device_code_approval = false;
        g_http.device_code_status = 200;
        g_http.revoked_refresh_users.clear();
    }

    HeadlessAppHarness h(tmp.path);
    CHECK(h.pump_until([](const ports::DiagnosticState &st) {
        return st.screen == "signin" && st.signin_code_ready;
    }, 5000));

    // On Android TV first-run (supports_browser_open == false, can_cancel == false),
    // Diagnostics is the D-pad focus target on Screen::SignIn.
    {
        const auto st = h.state();
        CHECK(!has_action(st, "action:open_browser"));
        CHECK(!has_action(st, "action:cancel"));
        CHECK(has_action(st, "action:diagnostics"));
        CHECK_EQ(st.focus.id, std::string("action:diagnostics"));
    }

    // D-pad Confirm opens Diagnostics modal; Back closes it without exiting!
    h.send_action(UiAction::Confirm);
    CHECK(h.tick_once());
    CHECK_EQ(h.state().modal, std::string("diagnostics"));
    h.send_action(UiAction::Back);
    CHECK(h.tick_once());
    CHECK(!h.exited);
    CHECK_EQ(h.state().modal, std::string("none"));
    CHECK_EQ(h.state().screen, std::string("signin"));

    // Menu key also opens Diagnostics immediately on Screen::SignIn.
    h.send_action(UiAction::Menu);
    CHECK(h.tick_once());
    CHECK_EQ(h.state().modal, std::string("diagnostics"));
    h.send_action(UiAction::Confirm);
    CHECK(h.tick_once());
    CHECK_EQ(h.state().modal, std::string("none"));

    // First-run Back on non-cancellable SignIn opens Quit confirmation instead of exiting!
    h.send_action(UiAction::Back);
    CHECK(h.tick_once());
    CHECK(!h.exited);
    CHECK_EQ(h.state().modal, std::string("quit_confirm"));
    CHECK_EQ(h.state().focus.id, std::string("dialog:cancel"));
    // Pressing Back dismisses Quit confirmation and stays on SignIn.
    h.send_action(UiAction::Back);
    CHECK(h.tick_once());
    CHECK(!h.exited);
    CHECK_EQ(h.state().modal, std::string("none"));
    CHECK_EQ(h.state().screen, std::string("signin"));

    // Now force a sign-in failure to land on Screen::Error.
    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.device_code_status = 400;
        g_http.device_code_error_body = R"({"error":"invalid_client"})";
        // Trigger a fresh error via Retry on device-code poll failure:
    }
    // Cause current device-code poll to fail with non-transient OAuth error.
    h.app->shutdown();
    h.app.reset();
    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.device_code_status = 400;
        g_http.device_code_error_body = R"({"error":"invalid_client"})";
    }
    HeadlessAppHarness h_err(tmp.path);
    CHECK(h_err.pump_until([](const ports::DiagnosticState &st) {
        return st.screen == "error" && st.has_error;
    }, 5000));

    // D-pad Down reaches Diagnostics on Screen::Error; Confirm opens Diagnostics; Back closes it.
    CHECK_EQ(h_err.state().focus.id, std::string("action:ok"));
    CHECK(has_action(h_err.state(), "action:diagnostics"));
    h_err.send_action(UiAction::Down);
    CHECK(h_err.tick_once());
    CHECK_EQ(h_err.state().focus.id, std::string("action:diagnostics"));
    h_err.send_action(UiAction::Confirm);
    CHECK(h_err.tick_once());
    CHECK_EQ(h_err.state().modal, std::string("diagnostics"));
    h_err.send_action(UiAction::Back);
    CHECK(h_err.tick_once());
    CHECK(!h_err.exited);
    CHECK_EQ(h_err.state().modal, std::string("none"));
    CHECK_EQ(h_err.state().screen, std::string("error"));

    // Back on startup Screen::Error opens Quit confirmation instead of immediate exit!
    h_err.send_action(UiAction::Back);
    CHECK(h_err.tick_once());
    CHECK(!h_err.exited);
    CHECK_EQ(h_err.state().modal, std::string("quit_confirm"));
    CHECK_EQ(h_err.state().focus.id, std::string("dialog:cancel"));
    // Selecting Quit exits cleanly.
    h_err.send_action(UiAction::Up);
    CHECK(h_err.tick_once());
    CHECK_EQ(h_err.state().focus.id, std::string("dialog:confirm"));
    h_err.send_action(UiAction::Confirm);
    CHECK(h_err.pump_until([&](const ports::DiagnosticState &) { return h_err.exited; }, 2000) ||
          h_err.exited);
}

static void test_scenario_4_remove_all_recreate_app_and_switch() {
    TempDir tmp;

    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.next_signin_user = "johanone";
        g_http.allow_device_code_approval = true;
        g_http.device_code_status = 200;
        g_http.revoked_refresh_users.clear();
    }

    // Phase 1: Sign in User 1, Add User 2, then remove both accounts.
    {
        HeadlessAppHarness h(tmp.path);
        CHECK(h.wait_home_idle(5000));
        {
            std::lock_guard<std::mutex> lock(g_http.mutex);
            g_http.next_signin_user = "johantwo";
        }
        CHECK(h.open_profile_overlay());
        h.click_hit(screens::hit::kProfileAddAccount);
        CHECK(h.wait_home_idle(5000));

        // Remove User 2 -> switches automatically to User 1.
        CHECK(h.open_profile_overlay());
        h.click_hit(screens::hit::kProfileRowBase + screens::profile_focus::kSignOut);
        CHECK(h.pump_until([](const ports::DiagnosticState &st) {
            return st.modal == "profile_sign_out";
        }, 2000));
        h.click_hit(screens::hit::kDialogConfirm);
        CHECK(h.wait_home_idle(5000));
        CHECK_EQ(h.account_storage.account_id(), std::string("johanone"));

        // Remove User 1 -> zero accounts remain, lands on SignIn.
        {
            std::lock_guard<std::mutex> lock(g_http.mutex);
            g_http.allow_device_code_approval = false;
        }
        CHECK(h.open_profile_overlay());
        h.click_hit(screens::hit::kProfileRowBase + screens::profile_focus::kSignOut);
        CHECK(h.pump_until([](const ports::DiagnosticState &st) {
            return st.modal == "profile_sign_out";
        }, 2000));
        h.click_hit(screens::hit::kDialogConfirm);
        CHECK(h.pump_until([](const ports::DiagnosticState &st) {
            return st.screen == "signin";
        }, 5000));

        storage::AccountRosterStore store(h.storage);
        AccountRoster r = store.load();
        CHECK(r.accounts.empty());
        CHECK(r.active_id.empty());
    }

    // Phase 2: Construct a brand-new App on the SAME temp conf_dir -> sign in -> add -> switch!
    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.next_signin_user = "johanone";
        g_http.allow_device_code_approval = true;
    }
    {
        HeadlessAppHarness h2(tmp.path);
        CHECK(h2.wait_home_idle(5000));
        CHECK_EQ(h2.account_storage.account_id(), std::string("johanone"));

        {
            std::lock_guard<std::mutex> lock(g_http.mutex);
            g_http.next_signin_user = "johantwo";
        }
        CHECK(h2.open_profile_overlay());
        h2.click_hit(screens::hit::kProfileAddAccount);
        CHECK(h2.wait_home_idle(5000));
        CHECK_EQ(h2.account_storage.account_id(), std::string("johantwo"));

        bool saw_error = false;
        CHECK(h2.open_profile_overlay());
        h2.click_hit(screens::hit::kProfileSwitchAccountBase + 0);
        CHECK(h2.wait_home_idle(5000, [&](const ports::DiagnosticState &st) {
            if (st.screen == "signin" || st.screen == "error") saw_error = true;
        }));
        CHECK(!saw_error);
        CHECK_EQ(h2.account_storage.account_id(), std::string("johanone"));
        CHECK(h2.auth.has_refresh_token());
    }
}

static void test_scenario_5_first_run_migration_preserves_region_denial_and_xbl() {
    TempDir tmp;
    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.next_signin_user = "johanone";
        g_http.allow_device_code_approval = true;
        g_http.device_code_status = 200;
        g_http.cloud_region_denied = true;
        g_http.revoked_refresh_users.clear();
    }
    g_http.refresh_token_calls.store(0, std::memory_order_release);
    g_http.hold_profile_request.store(false, std::memory_order_release);

    HeadlessAppHarness h(tmp.path);
    CHECK(h.wait_home_idle(5000));
    CHECK_EQ(h.account_storage.account_id(), std::string("johanone"));
    CHECK(!h.auth.cloud_available());
    CHECK(h.auth.cloud_region_unavailable());
    // Live XBL credential must still be cached after "default" -> "johanone" migration with zero
    // redundant MSA refresh_token round-trips.
    auto cred = h.auth_client.xbl_credential();
    CHECK(cred.ok());
    CHECK_EQ(g_http.refresh_token_calls.load(std::memory_order_acquire), 0);

    {
        std::lock_guard<std::mutex> lock(g_http.mutex);
        g_http.cloud_region_denied = false;
    }
}

}  // namespace

// In-process deterministic xs::http implementation (prevents libcurl from linking in).
namespace xs {
json Response::json_body() const {
    if (body.empty()) return nullptr;
    return json::parse(body, nullptr, false);
}
namespace http {
CancelScope::CancelScope(std::function<bool()> cancelled) : previous_(std::move(g_cancel_check)) {
    g_cancel_check = std::move(cancelled);
}
CancelScope::~CancelScope() { g_cancel_check = std::move(previous_); }
std::function<bool()> current_cancel_check() { return g_cancel_check; }
void global_init() {}
void set_ca_bundle(const std::string &) {}
void set_ca_dir(const std::string &) {}
void set_client_cert(const ClientCertConfig &) {}
bool has_client_cert() { return false; }
Response request(const std::string &method, const std::string &url, const Headers &headers,
                 const std::string &body, const RequestOptions &options) {
    if ((options.cancelled && options.cancelled()) || (g_cancel_check && g_cancel_check())) {
        Response r;
        r.status = 0;
        r.error = "cancelled";
        return r;
    }
    return g_http.handle(method, url, headers, body);
}
Response get(const std::string &url, const Headers &headers, const RequestOptions &options) {
    return request("GET", url, headers, {}, options);
}
Response post_json(const std::string &url, const json &body, Headers headers,
                   const RequestOptions &options) {
    headers["Content-Type"] = "application/json";
    return request("POST", url, headers, body.dump(), options);
}
Response post_form(const std::string &url, const std::map<std::string, std::string> &fields,
                   Headers headers, const RequestOptions &options) {
    std::string body;
    for (const auto &[k, v] : fields) {
        if (!body.empty()) body.push_back('&');
        body += k + "=" + v;
    }
    headers["Content-Type"] = "application/x-www-form-urlencoded";
    return request("POST", url, headers, body, options);
}
}  // namespace http
}  // namespace xs

int main() {
    setenv("SDL_VIDEODRIVER", "dummy", 0);
    setenv("SDL_AUDIODRIVER", "dummy", 0);
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "SDL_Init(SDL_INIT_VIDEO) failed: %s\n", SDL_GetError());
        return 1;
    }
    test_scenario_1_exact_account_switch_repro();
    test_scenario_2_revoked_slot_resignin_and_back_recovery();
    test_scenario_3_dpad_diagnostics_and_first_run_back_guard();
    test_scenario_4_remove_all_recreate_app_and_switch();
    test_scenario_5_first_run_migration_preserves_region_denial_and_xbl();
    SDL_Quit();
    printf("shell_accounts: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
