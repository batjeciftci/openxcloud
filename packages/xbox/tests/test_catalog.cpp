// Host tests for XboxCatalogClient::home_catalog() partial-offering survival.
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "catalog.hpp"
#include "http.hpp"
#include "xbox_protocol.hpp"
#include "application/catalog_use_case.hpp"

using namespace xs;

namespace xs::http {
namespace {
thread_local std::function<bool()> g_cancel_check;
}
CancelScope::CancelScope(std::function<bool()> cancelled)
    : previous_(std::move(g_cancel_check)) {
    g_cancel_check = std::move(cancelled);
}
CancelScope::~CancelScope() { g_cancel_check = std::move(previous_); }
std::function<bool()> current_cancel_check() { return g_cancel_check; }
}  // namespace xs::http

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        g_checks++;                                                                          \
        if (!(cond)) {                                                                       \
            g_fail++;                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
        }                                                                                    \
    } while (0)

#define CHECK_EQ(a, b)                                                                        \
    do {                                                                                      \
        g_checks++;                                                                           \
        auto _a = (a);                                                                        \
        auto _b = (b);                                                                        \
        if (!(_a == _b)) {                                                                    \
            g_fail++;                                                                         \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);            \
        }                                                                                     \
    } while (0)

namespace {

class StubAuth : public ports::SessionAuthPort {
public:
    std::vector<ports::CloudCredential> creds;
    std::vector<ports::CloudCredential> cloud_credentials() override { return creds; }
    ports::CloudCredential cloud_credential() override { return creds.front(); }
    ports::XhomeCredential xhome_credential() override { return {}; }
    std::string transfer_token() override { return {}; }
};

class StubHttp : public ports::HttpPort {
public:
    std::function<Result<ports::HttpResponse>(const ports::HttpRequest &)> handler;
    std::vector<ports::HttpRequest> requests;
    Result<ports::HttpResponse> send(const ports::HttpRequest &request) override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            requests.push_back(request);
        }
        return handler(request);
    }

private:
    std::mutex mutex_;
};

}  // namespace

static void test_home_catalog_survives_game_pass_failure() {
    StubAuth auth;
    auth.creds = {
        {CatalogOffering::GamePass, "tok-gp", "https://gp.test", "us", 9999999999.0},
        {CatalogOffering::OwnedAndFree, "tok-f2p", "https://f2p.test", "us", 9999999999.0},
    };
    StubHttp http;
    http.handler = [](const ports::HttpRequest &req) -> Result<ports::HttpResponse> {
        ports::HttpResponse r;
        if (req.url == "https://gp.test/v2/titles") {
            r.status = 403;
            r.body = R"({"error":"denied"})";
            return r;
        }
        if (req.url == "https://f2p.test/v2/titles") {
            r.status = 200;
            r.body = R"({"results":[
                {"titleId":"FORTNITE","details":{"name":"Fortnite","userPrograms":["F2P"]}},
                {"titleId":"BYOGGAME","details":{"name":"My Owned Game","userPrograms":["BYOG"]}}
            ]})";
            return r;
        }
        if (req.url.find("/v2/titles/mru") != std::string::npos) {
            r.status = 200;
            r.body = R"({"results":[{"titleId":"FORTNITE"}]})";
            return r;
        }
        r.status = 404;
        return r;
    };

    XboxCatalogClient client(http, auth);
    auto data = client.home_catalog(10);
    CHECK(!data.game_pass_ok);
    CHECK(data.owned_and_free_ok);
    CHECK_EQ(data.owned_and_free.size(), 2u);
    CHECK_EQ(data.recent.size(), 1u);
    CHECK_EQ(data.recent[0].game_id, std::string("FORTNITE"));

    application::CatalogUseCase use_case(client);
    auto loaded = use_case.load_home(10);
    CHECK(loaded.ok());
    CHECK_EQ(loaded->size(), 2u);
    bool saw_f2p = false, saw_owned = false;
    for (const auto &g : *loaded) {
        if (g.id == "FORTNITE") {
            saw_f2p = true;
            CHECK(g.entitlement.free_to_play);
            CHECK(g.cloud_playable);
            CHECK(g.recent);
        }
        if (g.id == "BYOGGAME") {
            saw_owned = true;
            CHECK(g.entitlement.owned);
            CHECK(g.cloud_playable);
            CHECK(!g.recent);
        }
    }
    CHECK(saw_f2p);
    CHECK(saw_owned);
}

static void test_home_catalog_fails_when_both_offerings_fail() {
    StubAuth auth;
    auth.creds = {
        {CatalogOffering::GamePass, "tok-gp", "https://gp.test", "us", 9999999999.0},
        {CatalogOffering::OwnedAndFree, "tok-f2p", "https://f2p.test", "us", 9999999999.0},
    };
    StubHttp http;
    http.handler = [](const ports::HttpRequest &) -> Result<ports::HttpResponse> {
        ports::HttpResponse r;
        r.status = 500;
        r.body = "server error";
        return r;
    };
    XboxCatalogClient client(http, auth);
    auto data = client.home_catalog(10);
    CHECK(!data.game_pass_ok);
    CHECK(!data.owned_and_free_ok);
    application::CatalogUseCase use_case(client);
    auto loaded = use_case.load_home(10);
    CHECK(!loaded.ok());
}

static Result<ports::HttpResponse> ok_catalog_response(const ports::HttpRequest &request) {
    ports::HttpResponse r;
    r.status = 200;
    if (request.url.find("/v2/titles/mru") != std::string::npos) {
        r.body = R"({"results":[]})";
    } else if (request.url.find("/v1/waittime/") != std::string::npos) {
        r.body = R"({})";
    } else if (request.url.find("/v6/servers/home") != std::string::npos) {
        r.body = R"({"results":[]})";
    } else {
        r.body = R"({"results":[]})";
    }
    return r;
}

static void test_samsung_cloud_catalog_transport() {
    set_samsung_tv_identity(false, "");
    {
        StubAuth auth;
        auth.creds = {{CatalogOffering::GamePass, "tok-gp", "https://gp.test", "us", 9999999999.0}};
        StubHttp http;
        http.handler = ok_catalog_response;
        XboxCatalogClient client(http, auth);
        CHECK(client.list_games(CatalogOffering::GamePass).ok());
        CHECK(client.recently_played(10).ok());
        CHECK(client.wait_text("GAME").ok());
        CHECK_EQ(http.requests.size(), size_t{3});
        for (const auto &request : http.requests) {
            CHECK(!request.prefer_system_tls);
            CHECK(request.allow_native_fallback);
            CHECK(request.fallback_headers.empty());
            CHECK(request.headers.at("X-MS-Device-Info").find("4.55.962") == std::string::npos);
            CHECK(request.headers.at("X-MS-Device-Info").find("\"tizen\"") == std::string::npos);
        }
    }
    set_samsung_tv_identity(true, "DUID-CATALOG-42");
    {
        StubAuth auth;
        auth.creds = {{CatalogOffering::GamePass, "tok-gp", "https://gp.test", "us", 9999999999.0, true}};
        StubHttp http;
        http.handler = ok_catalog_response;
        XboxCatalogClient client(http, auth);
        CHECK(client.list_games(CatalogOffering::GamePass).ok());
        CHECK(client.recently_played(10).ok());
        CHECK(client.wait_text("GAME").ok());
        CHECK_EQ(http.requests.size(), size_t{3});
        for (const auto &request : http.requests) {
            CHECK(request.prefer_system_tls);
            CHECK(!request.allow_native_fallback);
            CHECK(request.headers.count("X-MS-Device-Info") == 1);
            const auto info = nlohmann::json::parse(request.headers.at("X-MS-Device-Info"), nullptr, false);
            CHECK_EQ(info["appInfo"]["env"]["nativeAppVersion"].get<std::string>(), std::string("4.55.962"));
            CHECK_EQ(info["dev"]["os"]["name"].get<std::string>(), std::string("tizen"));
            CHECK_EQ(info["dev"]["os"]["platform"].get<std::string>(), std::string("tizen"));
            CHECK_EQ(info["dev"]["os"]["ver"].get<std::string>(), std::string("6.5"));
            CHECK_EQ(info["dev"]["hw"]["make"].get<std::string>(), std::string("Samsung"));
            CHECK_EQ(info["dev"]["hw"]["platformType"].get<std::string>(), std::string("tv"));
            CHECK(!info["dev"]["hw"].contains("id"));
            const std::string dump = request.headers.at("X-MS-Device-Info");
            CHECK(dump.find("Apple") == std::string::npos);
            CHECK(dump.find("desktop") == std::string::npos);
            CHECK(dump.find("10.15.7") == std::string::npos);
            CHECK(request.fallback_headers.count("X-MS-Device-Info") == 1);
            const auto fallback =
                nlohmann::json::parse(request.fallback_headers.at("X-MS-Device-Info"), nullptr, false);
            CHECK_EQ(fallback["dev"]["os"]["name"].get<std::string>(), std::string("android"));
            CHECK(!fallback["dev"]["hw"].contains("id"));
            CHECK(request.fallback_headers.at("X-MS-Device-Info").find("DUID-CATALOG-42") == std::string::npos);
        }
        // Remote Play console list keeps the native transport and non-Samsung headers.
        CHECK(client.list_consoles().ok());
        CHECK_EQ(http.requests.size(), size_t{4});
        const auto &console_request = http.requests.back();
        CHECK(!console_request.prefer_system_tls);
        CHECK(console_request.allow_native_fallback);
        CHECK(console_request.fallback_headers.empty());
        CHECK_EQ(console_request.headers.at("X-MS-Device-Info").find("tizen"), std::string::npos);
    }
    {
        // Clean fallback credential on an active Samsung TV identity: native transport and
        // clean GSSV headers, never Samsung device info or WebView mTLS.
        StubAuth auth;
        auth.creds = {{CatalogOffering::GamePass, "tok-clean", "https://gp.test", "us", 9999999999.0, false}};
        StubHttp http;
        http.handler = ok_catalog_response;
        XboxCatalogClient client(http, auth);
        CHECK(client.list_games(CatalogOffering::GamePass).ok());
        CHECK(client.recently_played(10).ok());
        CHECK(client.wait_text("GAME").ok());
        CHECK_EQ(http.requests.size(), size_t{3});
        for (const auto &request : http.requests) {
            CHECK(!request.prefer_system_tls);
            CHECK(request.allow_native_fallback);
            CHECK(request.fallback_headers.empty());
            CHECK_EQ(request.headers.at("X-MS-Device-Info").find("4.55.962"), std::string::npos);
            CHECK_EQ(request.headers.at("X-MS-Device-Info").find("tizen"), std::string::npos);
            CHECK_EQ(request.headers.at("X-MS-Device-Info").find("10.15.7"), std::string::npos);
            CHECK_EQ(request.headers.at("X-MS-Device-Info").find("Apple"), std::string::npos);
        }
    }
    set_samsung_tv_identity(false, "");
}

static void test_home_catalog_surfaces_owned_failure_when_game_pass_empty() {
    StubAuth auth;
    auth.creds = {
        {CatalogOffering::GamePass, "tok-gp", "https://gp.test", "us", 9999999999.0},
        {CatalogOffering::OwnedAndFree, "tok-f2p", "https://f2p.test", "us", 9999999999.0},
    };
    StubHttp http;
    // Empty Game Pass + failed OwnedAndFree must surface an error instead of an empty catalog.
    http.handler = [](const ports::HttpRequest &req) -> Result<ports::HttpResponse> {
        ports::HttpResponse r;
        if (req.url == "https://gp.test/v2/titles") {
            r.status = 200;
            r.body = R"({"results":[]})";
            return r;
        }
        if (req.url == "https://f2p.test/v2/titles") {
            r.status = 500;
            r.body = "server error";
            return r;
        }
        r.status = 200;
        r.body = R"({"results":[]})";
        return r;
    };
    XboxCatalogClient client(http, auth);
    auto data = client.home_catalog(10);
    CHECK(!data.game_pass_ok);
    CHECK(!data.owned_and_free_ok);
    CHECK(!data.game_pass_error.code.empty());
    application::CatalogUseCase use_case(client);
    auto loaded = use_case.load_home(10);
    CHECK(!loaded.ok());

    // Non-empty Game Pass still survives an OwnedAndFree failure.
    http.handler = [](const ports::HttpRequest &req) -> Result<ports::HttpResponse> {
        ports::HttpResponse r;
        if (req.url == "https://gp.test/v2/titles") {
            r.status = 200;
            r.body = R"({"results":[{"titleId":"HALO","details":{"name":"Halo","userPrograms":["GP"]}}]})";
            return r;
        }
        if (req.url == "https://f2p.test/v2/titles") {
            r.status = 500;
            r.body = "server error";
            return r;
        }
        r.status = 200;
        r.body = R"({"results":[]})";
        return r;
    };
    auto partial = client.home_catalog(10);
    CHECK(partial.game_pass_ok);
    CHECK(!partial.owned_and_free_ok);
    CHECK_EQ(partial.game_pass.size(), 1u);
    auto partial_loaded = use_case.load_home(10);
    CHECK(partial_loaded.ok());
    CHECK_EQ(partial_loaded->size(), 1u);

    // Both offerings returning 200 with zero titles remains a valid empty catalog.
    http.handler = ok_catalog_response;
    auto empty_ok = client.home_catalog(10);
    CHECK(empty_ok.game_pass_ok);
    CHECK(empty_ok.owned_and_free_ok);
    auto empty_loaded = use_case.load_home(10);
    CHECK(empty_loaded.ok());
    CHECK(empty_loaded->empty());
}

int main() {
    test_home_catalog_survives_game_pass_failure();
    test_home_catalog_fails_when_both_offerings_fail();
    test_home_catalog_surfaces_owned_failure_when_game_pass_empty();
    test_samsung_cloud_catalog_transport();
    printf("catalog: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
