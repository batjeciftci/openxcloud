// Host tests for Auth external JSON parsing and profile recovery. Uses a deterministic fake
// HTTP transport so no network, curl or libdatachannel is required.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "fake_ports.hpp"
#include "account_roster_store.hpp"
#include "auth.hpp"
#include "scoped_storage.hpp"
#include "http.hpp"
#include "xbox_protocol.hpp"
#include "application/settings.hpp"
#include "ports/log_port.hpp"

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

struct RecordedRequest {
    std::string method;
    std::string url;
    std::string body;
    Headers headers;
};

struct FakeHttp {
    std::string profile_body =
        R"({"profileUsers":[{"settings":[
            {"id":"ModernGamertag","value":"Modern"},
            {"id":"ModernGamertagSuffix","value":"1234"},
            {"id":"Gamertag","value":"OldTag"},
            {"id":"GameDisplayName","value":"Display"},
            {"id":"GameDisplayPicRaw","value":"https://img"}]}]})";
    std::string device_code_body =
        R"({"device_code":"dev","user_code":"ABCD","verification_uri":"https://microsoft.com/link",
            "expires_in":1,"interval":0})";
    // Scripted device-code poll replies, consumed in order; once exhausted the default success applies.
    std::vector<Response> device_poll_script;
    size_t device_poll_calls = 0;
    long device_code_status = 200;
    std::string device_code_error;
    std::string device_code_error_body;
    long profile_status = 200;
    long xboxlive_xsts_status = 200;
    std::string xboxlive_xsts_error;
    std::string xboxlive_xsts_body =
        R"({"Token":"xbl-token","DisplayClaims":{"xui":[
            {"uhs":"UHS","xid":"2535410551663423","gtg":"Fallback"}]}})";
    bool cloud_denied = false;
    long cloud_login_override_status = 0;
    std::string cloud_login_override_body;
    std::string cloud_token_value = "cloud-gs";
    std::string cloud_duration = "14400";
    std::string xhome_duration = "14400";
    std::string xhome_regions =
        R"([{"name":"weu","baseUri":"https://weu.core.gssv-play-prodxhome.xboxlive.com","isDefault":true}])";
    std::vector<RecordedRequest> requests;
    struct CloudLoginCall {
        std::string url;
        Headers headers;
        http::RequestOptions options;
    };
    struct CloudProbeCall {
        std::string url;
        Headers headers;
        http::RequestOptions options;
    };
    std::vector<CloudLoginCall> cloud_login_calls;
    std::vector<CloudProbeCall> cloud_probe_calls;
    Headers last_cloud_login_headers;
    http::RequestOptions last_cloud_login_options;
    // Nonzero status makes that login variant fail; Samsung variants carry X-MS-Device-Info.
    long cloud_login_samsung_failure_status = 0;
    long cloud_login_generic_failure_status = 0;
    // Samsung CSE probe target/result for Samsung identity logins.
    bool samsung_login_returns_cse = false;
    std::string samsung_cse_base_uri = "https://weu.core.gssv-play-prod.xboxlive.com";
    long samsung_cse_probe_status = 404;
    std::string samsung_cse_probe_error = "Failed to fetch";
    bool cloud_login_samsung_transport_failure = false;
    bool refresh_msa_fail_once = false;
    long refresh_msa_override_status = 0;
    std::string refresh_msa_override_body;
    std::string samsung_login_extra_region;
    // Replaces the cloud login offeringSettings.regions array when non-empty.
    std::string cloud_regions_override;
    // Optional hook invoked during handle() to simulate blocking network I/O on a worker thread.
    std::function<void(const std::string &url)> on_request;

    Response handle(const std::string &method, const std::string &url, const Headers &headers,
                    const std::string &body);
};

FakeHttp g_http;
std::mutex g_http_mutex;

Response FakeHttp::handle(const std::string &method, const std::string &url, const Headers &headers,
                          const std::string &body) {
    std::function<void(const std::string &)> hook;
    {
        std::lock_guard<std::mutex> lock(g_http_mutex);
        requests.push_back({method, url, body, headers});
        hook = on_request;
    }
    if (hook) hook(url);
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
                r.error = device_code_error;
                r.body = device_code_error_body;
                return r;
            }
            return ok(device_code_body);
        }
        if (url.find("login.microsoftonline.com/consumers/oauth2/v2.0/token") != std::string::npos) {
            if (body.find("grant_type=urn:ietf:params:oauth:grant-type:device_code") != std::string::npos) {
                std::lock_guard<std::mutex> lock(g_http_mutex);
                if (device_poll_calls < device_poll_script.size()) return device_poll_script[device_poll_calls++];
                device_poll_calls++;
            }
            if (body.find("grant_type=refresh_token") != std::string::npos) {
                long override_status = 0;
                std::string override_body;
                {
                    std::lock_guard<std::mutex> lock(g_http_mutex);
                    if (refresh_msa_fail_once) {
                        refresh_msa_fail_once = false;
                        Response r;
                        r.status = 0;
                        r.error = "Network unreachable";
                        return r;
                    }
                    override_status = refresh_msa_override_status;
                    override_body = refresh_msa_override_body;
                }
                if (override_status != 0) {
                    Response r;
                    r.status = override_status;
                    r.body = override_body;
                    return r;
                }
                if (body.find("refresh_token=ref-alice") != std::string::npos) {
                    return ok(R"({"access_token":"msa-alice-2","refresh_token":"ref-alice-rotated","expires_in":3600})");
                }
                if (body.find("refresh_token=ref-bob") != std::string::npos) {
                    return ok(R"({"access_token":"msa-bob-2","refresh_token":"ref-bob-rotated","expires_in":3600})");
                }
                return ok(R"({"access_token":"msa2","refresh_token":"ref2","expires_in":3600})");
            }
            return ok(R"({"access_token":"msa","refresh_token":"ref1","expires_in":3600})");
        }
        if (url == "https://user.auth.xboxlive.com/user/authenticate")
            return ok(R"({"Token":"user-token"})");
        if (url == "https://xsts.auth.xboxlive.com/xsts/authorize") {
            if (body.find("gssv.xboxlive.com") != std::string::npos)
                return ok(R"({"Token":"gssv-token","DisplayClaims":{"xui":[{"uhs":"UHS"}]}})");
            Response r;
            r.status = xboxlive_xsts_status;
            r.body = xboxlive_xsts_body;
            r.error = xboxlive_xsts_error;
            return r;
        }
        if (url == "https://xgpuweb.gssv-play-prod.xboxlive.com/v2/login/user" ||
            url == "https://xgpuwebf2p.gssv-play-prod.xboxlive.com/v2/login/user") {
            const bool samsung_variant = headers.count("X-MS-Device-Info") != 0;
            if (samsung_variant && cloud_login_samsung_transport_failure) {
                Response r;
                r.status = 0;
                r.error = "Failed to fetch";
                return r;
            }
            const long failure_status = samsung_variant ? cloud_login_samsung_failure_status
                                                        : cloud_login_generic_failure_status;
            if (failure_status != 0) {
                Response r;
                r.status = failure_status;
                r.body = failure_status == 403 ? R"({"code":"OfferingAccessDenied"})" : "{}";
                return r;
            }
            if (cloud_login_override_status != 0) {
                Response r;
                r.status = cloud_login_override_status;
                r.body = cloud_login_override_body;
                return r;
            }
            if (cloud_denied) {
                Response r;
                r.status = 403;
                r.body = R"({"code":"OfferingAccessDenied"})";
                return r;
            }
            const std::string base_uri =
                (samsung_variant && samsung_login_returns_cse)
                    ? samsung_cse_base_uri
                    : std::string("https://weu.core.gssv-play-prod.xboxlive.com");
            std::string regions_json =
                R"([{"name":"weu","baseUri":")" + base_uri + R"(","isDefault":true}])";
            if (samsung_variant && !samsung_login_extra_region.empty()) {
                regions_json = R"([{"name":")" + samsung_login_extra_region + R"(","baseUri":")" +
                               base_uri + R"(","isDefault":false},{"name":"weu","baseUri":")" +
                               base_uri + R"(","isDefault":true}])";
            }
            if (!cloud_regions_override.empty()) regions_json = cloud_regions_override;
            return ok(R"({"gsToken":")" + cloud_token_value + R"(","durationInSeconds":)" + cloud_duration +
                      R"(,"offeringSettings":{"regions":)" + regions_json + "}}");
        }
        if (url.find("/v2/titles?mr=1") != std::string::npos) {
            Response r;
            r.status = samsung_cse_probe_status;
            if (r.status == 0) r.error = samsung_cse_probe_error;
            else r.body = "{}";
            return r;
        }
        if (url == "https://xhome.gssv-play-prod.xboxlive.com/v2/login/user") {
            return ok(R"({"gsToken":"xhome-gs","durationInSeconds":)" + xhome_duration +
                      R"(,"offeringSettings":{"regions":)" + xhome_regions + "}}");
        }
        if (url.find("profile.xboxlive.com") != std::string::npos) {
            Response r;
            r.status = profile_status;
            r.body = profile_body;
            return r;
        }
        if (url == "https://login.live.com/oauth20_token.srf")
            return ok(R"({"access_token":"lpt"})");
        Response r;
        r.status = 404;
        r.body = "{}";
        return r;
}

const std::string *header_value(const Headers &headers, const char *name) {
    auto it = headers.find(name);
    return it == headers.end() ? nullptr : &it->second;
}

bool cloud_login_url(const std::string &url) {
    return url == "https://xgpuweb.gssv-play-prod.xboxlive.com/v2/login/user" ||
           url == "https://xgpuwebf2p.gssv-play-prod.xboxlive.com/v2/login/user";
}

bool cloud_cse_probe_url(const std::string &url) {
    return url.find("/v2/titles?mr=1") != std::string::npos;
}

bool has_forwarded_header() {
    for (const auto &req : g_http.requests)
        if (header_value(req.headers, "X-Forwarded-For")) return true;
    return false;
}

struct VirtualTimer {
    double now = 1700000000.0;
    int slept_ms = 0;
    Auth::Clock clock() {
        return [this] { return now; };
    }
    Auth::Sleeper sleeper() {
        return [this](int ms) {
            slept_ms += ms;
            now += static_cast<double>(ms) / 1000.0;
        };
    }
};

Auth::Sleeper fast_sleeper() {
    return [](int) {};
}

bool login_auth(Auth &auth, std::string &error, int *expires_out = nullptr) {
    bool code_shown = false;
    try {
        auth.login(
            [&](const std::string &, const std::string &, int expires_in) {
                code_shown = true;
                if (expires_out) *expires_out = expires_in;
            },
            {});
    } catch (const std::exception &e) {
        error = e.what();
        return false;
    }
    return code_shown;
}

}  // namespace

namespace xs {
json Response::json_body() const {
    if (body.empty()) return nullptr;
    return json::parse(body, nullptr, false);
}
namespace http {
namespace {
std::mutex g_test_cert_mutex;
ClientCertConfig g_test_cert;
}  // namespace
void set_client_cert(const ClientCertConfig &config) {
    std::lock_guard<std::mutex> lock(g_test_cert_mutex);
    g_test_cert = config;
}
bool has_client_cert() {
    std::lock_guard<std::mutex> lock(g_test_cert_mutex);
    return !g_test_cert.cert_path.empty() && !g_test_cert.key_path.empty();
}
Response request(const std::string &method, const std::string &url, const Headers &headers,
                 const std::string &body, const RequestOptions &options) {
    if (url.find(".gssv-play-prod.xboxlive.com/v2/login/user") != std::string::npos &&
        url.find("xhome.") == std::string::npos) {
        g_http.last_cloud_login_headers = headers;
        g_http.last_cloud_login_options = options;
        g_http.cloud_login_calls.push_back({url, headers, options});
    } else if (cloud_cse_probe_url(url)) {
        g_http.cloud_probe_calls.push_back({url, headers, options});
    }
    return g_http.handle(method, url, headers, body);
}
Response post_form(const std::string &url, const std::map<std::string, std::string> &fields,
                   Headers headers, const RequestOptions &) {
    std::string body;
    for (const auto &[k, v] : fields) {
        if (!body.empty()) body += '&';
        body += k + "=" + v;
    }
    return g_http.handle("POST", url, headers, body);
}
Response post_json(const std::string &url, const json &body, Headers headers, const RequestOptions &options) {
    headers.emplace("Content-Type", "application/json");
    RequestOptions effective = options;
    if (effective.prefer_system_tls && !effective.fallback_headers.empty())
        effective.fallback_headers.emplace("Content-Type", "application/json");
    return request("POST", url, headers, body.is_null() ? std::string() : body.dump(), effective);
}
Response get(const std::string &url, const Headers &headers, const RequestOptions &options) {
    return request("GET", url, headers, {}, options);
}
}  // namespace http
}  // namespace xs

static void test_valid_profile_and_malformed_settings() {
    g_http = FakeHttp{};
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK(auth.cloud_available());

    PlayerProfile p = auth.profile();
    CHECK_EQ(p.gamertag, std::string("Modern#1234"));
    CHECK_EQ(p.display_name, std::string("Display"));
    CHECK_EQ(p.picture_url, std::string("https://img"));

    XboxAuthClient client(auth);
    // Null/number/object setting values used to throw nlohmann type_error and turn into the
    // generic profile.failed fallback ("Couldn't load your profile. Check your connection...").
    g_http.profile_body =
        R"({"profileUsers":[{"settings":[
            {"id":"ModernGamertag","value":null},
            {"id":"ModernGamertagSuffix","value":1234},
            {"id":"Gamertag","value":"FallbackGamertag"},
            {"id":"GameDisplayName","value":null},
            {"id":"GameDisplayPicRaw","value":{"nested":1}}]}]})";
    auto result = client.profile();
    CHECK(result.ok());
    if (result) {
        CHECK_EQ(result->gamertag, std::string("FallbackGamertag"));
        CHECK_EQ(result->display_name, std::string("FallbackGamertag"));
        CHECK(result->picture_url.empty());
    }

    // Malformed profileUsers / settings containers must not kill profile loading either.
    const char *malformed_profiles[] = {
        R"({"profileUsers":{}})",
        R"({"profileUsers":"bad"})",
        R"({"profileUsers":[{"settings":{"id":"x"}}]})",
        R"({"profileUsers":[]})",
        "null",
    };
    for (const char *body : malformed_profiles) {
        g_http.profile_body = body;
        auto partial = client.profile();
        CHECK(partial.ok());
        if (partial) CHECK_EQ(partial->gamertag, std::string("Fallback"));
    }
}

static void test_malformed_xsts_does_not_fail_profile() {
    g_http = FakeHttp{};
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));

    XboxAuthClient client(auth);
    // HTTP 200 with non-object / malformed DisplayClaims used to throw type_error from
    // xj["DisplayClaims"]["xui"][0].value(...) and surface as profile.failed.
    const char *malformed_xsts[] = {
        "null",
        R"({"Token":"xbl-token","DisplayClaims":{"xui":"bad"}})",
        R"({"Token":123,"DisplayClaims":[]})",
        R"({"DisplayClaims":{"xui":[]}})",
    };
    for (const char *body : malformed_xsts) {
        g_http.xboxlive_xsts_body = body;
        auto result = client.profile();
        CHECK(result.ok());
    }

    // A real XSTS account error stays classified instead of being swallowed.
    g_http.xboxlive_xsts_status = 401;
    g_http.xboxlive_xsts_body = R"({"XErr":2148916233})";
    auto denied = client.profile();
    CHECK(!denied.ok());
    CHECK_EQ(denied.error().code, std::string("no_xbox_profile"));
    CHECK(denied.error().message_key.find("Xbox profile") != std::string::npos);

    // Status 0 XSTS transport errors keep their sanitized Tizen transport tag without leaking URLs.
    g_http.xboxlive_xsts_status = 0;
    g_http.xboxlive_xsts_body.clear();
    g_http.xboxlive_xsts_error =
        "[tizen:sock=0 via=fetch->xhr] Failed to fetch https://xsts.auth.xboxlive.com/xsts/authorize?token=secret123";
    auto net_err = client.profile();
    CHECK(!net_err.ok());
    CHECK_EQ(net_err.error().code, std::string("network"));
    CHECK(net_err.error().message_key.find("Couldn't reach Xbox Live.") != std::string::npos);
    CHECK(net_err.error().message_key.find("[tizen:sock=0 via=fetch->xhr] Failed to fetch [redacted]") !=
          std::string::npos);
    CHECK(net_err.error().message_key.find("xboxlive") == std::string::npos);
    CHECK(net_err.error().message_key.find("secret123") == std::string::npos);
}

static void test_nonfinite_and_huge_device_code_numbers() {
    struct ExpiresCase {
        const char *json_value;
        int expected;
    };
    const ExpiresCase cases[] = {
        {R"("nan")", 900},    {R"("inf")", 900},    {R"("-inf")", 900},
        {R"("1e999")", 900},  {R"("1e300")", 86400}, {R"(1e300)", 86400},
        {R"("-5")", 1},
    };
    for (const auto &c : cases) {
        g_http = FakeHttp{};
        g_http.device_code_body =
            std::string(R"({"device_code":"dev","user_code":"ABCD","verification_uri":"https://microsoft.com/link","expires_in":)") +
            c.json_value + R"(,"interval":0})";
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        int seen = -1;
        CHECK(login_auth(auth, error, &seen));
        CHECK_EQ(seen, c.expected);
    }

    const char *intervals[] = {R"("nan")", R"("inf")", R"("1e300")", R"(1e300)"};
    for (const char *interval : intervals) {
        g_http = FakeHttp{};
        g_http.device_code_body =
            std::string(R"({"device_code":"dev","user_code":"ABCD","verification_uri":"https://microsoft.com/link","expires_in":60,"interval":)") +
            interval + "}";
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        int seen = -1;
        bool cancelled = false;
        try {
            auth.login(
                [&](const std::string &, const std::string &, int expires_in) { seen = expires_in; },
                []() { return true; });
        } catch (const Auth::Cancelled &) {
            cancelled = true;
        }
        CHECK(cancelled);
        CHECK_EQ(seen, 60);
    }
}

namespace {
class CaptureLog : public ports::LogPort {
public:
    std::vector<std::string> lines;
    void log(ports::LogLevel, const char *, const std::string &message) override {
        lines.push_back(message);
    }
};
}  // namespace

static void test_samsung_cloud_login_headers_and_transport() {
    set_samsung_tv_identity(false, "");
    {
        g_http = FakeHttp{};
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK(g_http.last_cloud_login_headers.count("X-MS-Device-Info") == 0);
        CHECK(g_http.last_cloud_login_headers.count("Content-Type") == 1);
        CHECK_EQ(g_http.last_cloud_login_headers.at("x-gssv-client"), std::string("XboxComBrowser"));
        CHECK(!g_http.last_cloud_login_options.prefer_system_tls);
        CHECK(g_http.last_cloud_login_options.fallback_headers.empty());
    }
    set_samsung_tv_identity(true, "");
    {
        g_http = FakeHttp{};
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK(g_http.last_cloud_login_options.prefer_system_tls);
        CHECK(!g_http.last_cloud_login_options.allow_native_fallback);
        CHECK(g_http.last_cloud_login_headers.count("X-MS-Device-Info") == 1);
        const json info = json::parse(g_http.last_cloud_login_headers.at("X-MS-Device-Info"), nullptr, false);
        CHECK_EQ(info["appInfo"]["env"]["clientAppVersion"].get<std::string>(), std::string("29.19.17"));
        CHECK_EQ(info["appInfo"]["env"]["clientSdkVersion"].get<std::string>(), std::string("10.6.57"));
        CHECK_EQ(info["appInfo"]["env"]["nativeAppVersion"].get<std::string>(), std::string("4.55.962"));
        CHECK_EQ(info["dev"]["hw"]["make"].get<std::string>(), std::string("Samsung"));
        CHECK_EQ(info["dev"]["os"]["name"].get<std::string>(), std::string("tizen"));
        CHECK_EQ(info["dev"]["os"]["ver"].get<std::string>(), std::string("6.5"));
        CHECK(!info["dev"]["hw"].contains("id"));
        const auto &fb = g_http.last_cloud_login_options.fallback_headers;
        CHECK(fb.count("X-MS-Device-Info") == 0);
        CHECK(fb.count("x-gssv-client") == 1);
        CHECK(fb.count("Content-Type") == 1);
    }
    set_samsung_tv_identity(true, "DUID-SECRET-9876", "8.0");
    {
        g_http = FakeHttp{};
        CaptureLog logs;
        ports::set_log_port(&logs);
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        ports::set_log_port(nullptr);
        CHECK_EQ(error, std::string());
        CHECK(g_http.last_cloud_login_options.prefer_system_tls);
        const json info = json::parse(g_http.last_cloud_login_headers.at("X-MS-Device-Info"), nullptr, false);
        CHECK_EQ(info["appInfo"]["env"]["nativeAppVersion"].get<std::string>(), std::string("4.55.962"));
        CHECK_EQ(info["dev"]["os"]["ver"].get<std::string>(), std::string("8.0"));
        CHECK(!info["dev"]["hw"].contains("id"));
        CHECK(g_http.last_cloud_login_headers.at("X-MS-Device-Info").find("DUID-SECRET-9876") ==
              std::string::npos);
        const auto &fb = g_http.last_cloud_login_options.fallback_headers;
        CHECK(fb.count("X-MS-Device-Info") == 0);
        CHECK(fb.count("Content-Type") == 1);
        CHECK_EQ(fb.at("x-gssv-client"), std::string("XboxComBrowser"));
        bool fallback_has_duid = false;
        for (const auto &kv : fb)
            if (kv.second.find("DUID-SECRET-9876") != std::string::npos) fallback_has_duid = true;
        CHECK(!fallback_has_duid);
        for (const auto &line : logs.lines) {
            CHECK(line.find("DUID-SECRET-9876") == std::string::npos);
            CHECK(line.find("X-MS-Device-Info") == std::string::npos);
        }
    }
    set_samsung_tv_identity(false, "");
}

static void test_samsung_cloud_login_http_error_fallback() {
    const std::string xgpu = "https://xgpuweb.gssv-play-prod.xboxlive.com/v2/login/user";
    const std::string xgpu_f2p = "https://xgpuwebf2p.gssv-play-prod.xboxlive.com/v2/login/user";
    const auto count_url = [](const std::vector<FakeHttp::CloudLoginCall> &calls, const std::string &url) {
        size_t n = 0;
        for (const auto &call : calls)
            if (call.url == url) n++;
        return n;
    };

    // Samsung identity HTTP rejection (400 or 403) falls back once per offering to clean
    // generic headers over native TLS and succeeds with no DUID or Samsung device info.
    for (long first_status : {400L, 403L}) {
        set_samsung_tv_identity(true, "DUID-SECRET-9876");
        g_http = FakeHttp{};
        g_http.cloud_login_samsung_failure_status = first_status;
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK(auth.cloud_available());
        CHECK_EQ(count_url(g_http.cloud_login_calls, xgpu), size_t{2});
        CHECK_EQ(count_url(g_http.cloud_login_calls, xgpu_f2p), size_t{2});
        for (const auto &call : g_http.cloud_login_calls) {
            if (call.headers.count("X-MS-Device-Info")) {
                CHECK(call.options.prefer_system_tls);
                const json info = json::parse(call.headers.at("X-MS-Device-Info"), nullptr, false);
                CHECK_EQ(info["appInfo"]["env"]["nativeAppVersion"].get<std::string>(), std::string("4.55.962"));
                CHECK_EQ(info["dev"]["hw"]["make"].get<std::string>(), std::string("Samsung"));
                CHECK(!info["dev"]["hw"].contains("id"));
                continue;
            }
            CHECK(!call.options.prefer_system_tls);
            CHECK(call.options.fallback_headers.empty());
            CHECK_EQ(call.headers.at("x-gssv-client"), std::string("XboxComBrowser"));
            CHECK_EQ(call.headers.at("Cache-Control"), std::string("no-store"));
            for (const auto &kv : call.headers) {
                CHECK(kv.first != "X-MS-Device-Info");
                CHECK(kv.second.find("DUID-SECRET-9876") == std::string::npos);
            }
        }
        for (const std::string &url : {xgpu, xgpu_f2p}) {
            size_t index = 0;
            for (const auto &call : g_http.cloud_login_calls) {
                if (call.url != url) continue;
                CHECK_EQ(call.headers.count("X-MS-Device-Info"), index == 0 ? size_t{1} : size_t{0});
                index++;
            }
            CHECK_EQ(index, size_t{2});
        }
    }

    // Both attempts fail: keep the original Samsung 403 denial classification and retry once.
    set_samsung_tv_identity(true, "DUID-SECRET-9876");
    {
        g_http = FakeHttp{};
        g_http.cloud_login_samsung_failure_status = 403;
        g_http.cloud_login_generic_failure_status = 400;
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK(!auth.cloud_available());
        CHECK(auth.cloud_region_unavailable());
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{4});
        CHECK_EQ(count_url(g_http.cloud_login_calls, xgpu), size_t{2});
        CHECK_EQ(count_url(g_http.cloud_login_calls, xgpu_f2p), size_t{2});
    }

    // Inactive Samsung identity: one request per offering, never a retry.
    set_samsung_tv_identity(false, "");
    {
        g_http = FakeHttp{};
        g_http.cloud_login_generic_failure_status = 400;
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK(!auth.cloud_available());
        CHECK(!auth.cloud_region_unavailable());
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
        CHECK_EQ(count_url(g_http.cloud_login_calls, xgpu), size_t{1});
        CHECK_EQ(count_url(g_http.cloud_login_calls, xgpu_f2p), size_t{1});
        for (const auto &call : g_http.cloud_login_calls) {
            CHECK(call.headers.count("X-MS-Device-Info") == 0);
            CHECK(!call.options.prefer_system_tls);
            CHECK(call.options.fallback_headers.empty());
        }
    }
}

static void test_samsung_region_bypass_headers() {
    const std::string us_ip = "143.244.47.65";
    const auto is_cloud = [](const std::string &url) { return cloud_login_url(url); };

    // Samsung active + bypass: every cloud offering login and its clean native fallback carry
    // X-Forwarded-For; only the WebView request carries Samsung device info.
    set_samsung_tv_identity(true, "DUID-SECRET-9876");
    {
        g_http = FakeHttp{};
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        auth.set_region_bypass("us");
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK(auth.cloud_available());
        bool saw_cloud = false;
        for (const auto &req : g_http.requests) {
            const std::string *ff = header_value(req.headers, "X-Forwarded-For");
            if (cloud_login_url(req.url)) {
                saw_cloud = true;
                CHECK(ff != nullptr && *ff == us_ip);
                CHECK_EQ(req.headers.count("X-MS-Device-Info"), size_t{1});
            } else if (cloud_cse_probe_url(req.url)) {
                CHECK(ff == nullptr);
                CHECK_EQ(req.headers.count("X-MS-Device-Info"), size_t{1});
            } else {
                CHECK(ff == nullptr);
                CHECK_EQ(req.headers.count("X-MS-Device-Info"), size_t{0});
            }
        }
        CHECK(saw_cloud);
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
        for (const auto &call : g_http.cloud_login_calls) {
            CHECK(is_cloud(call.url));
            CHECK(call.options.prefer_system_tls);
            CHECK_EQ(call.headers.count("X-MS-Device-Info"), size_t{1});
            const std::string *ff = header_value(call.headers, "X-Forwarded-For");
            CHECK(ff != nullptr && *ff == us_ip);
            const auto &fb = call.options.fallback_headers;
            const std::string *fb_ff = header_value(fb, "X-Forwarded-For");
            CHECK(fb_ff != nullptr && *fb_ff == us_ip);
            CHECK_EQ(fb.count("X-MS-Device-Info"), size_t{0});
            CHECK_EQ(fb.at("x-gssv-client"), std::string("XboxComBrowser"));
        }
    }

    // Samsung rejection retry: the clean native retry drops Samsung headers but keeps bypass.
    {
        g_http = FakeHttp{};
        g_http.cloud_login_samsung_failure_status = 403;
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        auth.set_region_bypass("us");
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK(auth.cloud_available());
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{4});
        for (const auto &call : g_http.cloud_login_calls) {
            const std::string *ff = header_value(call.headers, "X-Forwarded-For");
            CHECK(ff != nullptr && *ff == us_ip);
            if (call.headers.count("X-MS-Device-Info")) {
                CHECK(call.options.prefer_system_tls);
                continue;
            }
            CHECK(!call.options.prefer_system_tls);
            CHECK(call.options.fallback_headers.empty());
            CHECK_EQ(call.headers.at("x-gssv-client"), std::string("XboxComBrowser"));
            CHECK_EQ(call.headers.at("Cache-Control"), std::string("no-store"));
        }
        for (const auto &req : g_http.requests) {
            if (req.url == "https://xhome.gssv-play-prod.xboxlive.com/v2/login/user") {
                CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
                CHECK_EQ(req.headers.count("X-MS-Device-Info"), size_t{0});
            }
        }
    }

    // Non-Samsung with bypass keeps the legacy single-request path and bypass header.
    set_samsung_tv_identity(false, "");
    {
        g_http = FakeHttp{};
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        auth.set_region_bypass("us");
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
        for (const auto &call : g_http.cloud_login_calls) {
            CHECK(!call.options.prefer_system_tls);
            CHECK(call.options.fallback_headers.empty());
            CHECK_EQ(call.headers.count("X-MS-Device-Info"), size_t{0});
            const std::string *ff = header_value(call.headers, "X-Forwarded-For");
            CHECK(ff != nullptr && *ff == us_ip);
        }
    }

    // Samsung without bypass sends Samsung identity headers but no bypass on either path.
    set_samsung_tv_identity(true, "DUID-SECRET-9876");
    {
        g_http = FakeHttp{};
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
        for (const auto &call : g_http.cloud_login_calls) {
            CHECK(call.options.prefer_system_tls);
            CHECK_EQ(call.headers.count("X-MS-Device-Info"), size_t{1});
            CHECK(header_value(call.headers, "X-Forwarded-For") == nullptr);
            CHECK(header_value(call.options.fallback_headers, "X-Forwarded-For") == nullptr);
            CHECK_EQ(call.options.fallback_headers.count("X-MS-Device-Info"), size_t{0});
        }
    }
    set_samsung_tv_identity(false, "");
}

static void test_samsung_cse_probe_and_clean_fallback() {
    const std::string samsung_base = "https://samsung-cse.core.gssv-play-prod.xboxlive.com";
    const std::string clean_base = "https://weu.core.gssv-play-prod.xboxlive.com";

    // A real HTTP response (including 404) from the Samsung CSE host keeps the Samsung baseUri
    // and marks the credential as verified for system TLS.
    for (long probe_status : {200L, 404L}) {
        set_samsung_tv_identity(true, "DUID-PROBE-1");
        g_http = FakeHttp{};
        g_http.samsung_login_returns_cse = true;
        g_http.samsung_cse_base_uri = samsung_base;
        g_http.samsung_cse_probe_status = probe_status;
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK(auth.cloud_available());
        CHECK_EQ(auth.cloud().base_uri, samsung_base);
        CHECK(auth.cloud().prefer_system_tls);
        CHECK(storage.files["tokens.json"].find("\"prefer_system_tls\": true") != std::string::npos);
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
        for (const auto &call : g_http.cloud_login_calls) {
            CHECK(call.options.prefer_system_tls);
            CHECK(!call.options.allow_native_fallback);
            CHECK(call.options.require_fresh_tls);
        }
        CHECK_EQ(g_http.cloud_probe_calls.size(), size_t{2});
        for (const auto &probe : g_http.cloud_probe_calls) {
            CHECK_EQ(probe.url, samsung_base + "/v2/titles?mr=1");
            CHECK(probe.options.prefer_system_tls);
            CHECK(!probe.options.allow_native_fallback);
            CHECK(probe.options.require_fresh_tls);
            CHECK_EQ(probe.options.timeout_ms, 8000L);
            CHECK_EQ(probe.options.connect_timeout_ms, 5000L);
            CHECK_EQ(probe.headers.count("X-MS-Device-Info"), size_t{1});
            const json info = json::parse(probe.headers.at("X-MS-Device-Info"), nullptr, false);
            CHECK_EQ(info["appInfo"]["env"]["nativeAppVersion"].get<std::string>(), std::string("4.55.962"));
            CHECK_EQ(info["dev"]["os"]["name"].get<std::string>(), std::string("tizen"));
            CHECK_EQ(info["dev"]["hw"]["make"].get<std::string>(), std::string("Samsung"));
            CHECK_EQ(probe.options.fallback_headers.count("X-MS-Device-Info"), size_t{1});
            const json native_info =
                json::parse(probe.options.fallback_headers.at("X-MS-Device-Info"), nullptr, false);
            CHECK_EQ(native_info["dev"]["os"]["name"].get<std::string>(), std::string("android"));
            CHECK(probe.options.fallback_headers.at("X-MS-Device-Info").find("4.55.962") ==
                  std::string::npos);
        }
        XboxAuthClient client(auth);
        const auto creds = client.cloud_credentials();
        CHECK_EQ(creds.size(), size_t{2});
        for (const auto &cred : creds) {
            CHECK_EQ(cred.base_uri, samsung_base);
            CHECK(cred.prefer_system_tls);
        }
    }

    // Transport failure (0) or mTLS edge denial (401/403) retries the offering login once with
    // clean headers, preserving the region bypass, and exposes clean credentials.
    for (long probe_status : {0L, 401L, 403L}) {
        set_samsung_tv_identity(true, "DUID-PROBE-2");
        g_http = FakeHttp{};
        g_http.samsung_login_returns_cse = true;
        g_http.samsung_cse_base_uri = samsung_base;
        g_http.samsung_cse_probe_status = probe_status;
        g_http.samsung_cse_probe_error = "Failed to fetch";
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        auth.set_region_bypass("us");
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK(auth.cloud_available());
        CHECK_EQ(auth.cloud().base_uri, clean_base);
        CHECK(!auth.cloud().prefer_system_tls);
        CHECK(storage.files["tokens.json"].find("\"prefer_system_tls\": false") != std::string::npos);
        CHECK_EQ(g_http.cloud_probe_calls.size(), size_t{2});
        for (const auto &probe : g_http.cloud_probe_calls) {
            CHECK(probe.options.prefer_system_tls);
            CHECK(!probe.options.allow_native_fallback);
        }
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{4});
        for (const auto &call : g_http.cloud_login_calls) {
            const std::string *ff = header_value(call.headers, "X-Forwarded-For");
            CHECK(ff != nullptr && *ff == "143.244.47.65");
            if (call.headers.count("X-MS-Device-Info")) {
                CHECK(call.options.prefer_system_tls);
            } else {
                CHECK(!call.options.prefer_system_tls);
                CHECK(call.options.fallback_headers.empty());
            }
        }
        XboxAuthClient client(auth);
        const auto creds = client.cloud_credentials();
        CHECK_EQ(creds.size(), size_t{2});
        for (const auto &cred : creds) {
            CHECK_EQ(cred.base_uri, clean_base);
            CHECK(!cred.prefer_system_tls);
        }

        // Sign-out clears the fallback state and persisted credentials.
        auth.sign_out();
        CHECK(!auth.has_refresh_token());
        CHECK(!auth.cloud_available());
        CHECK(storage.files.find("tokens.json") == storage.files.end());

        // A fresh sign-in re-runs the probe and can verify Samsung system TLS again.
        g_http = FakeHttp{};
        g_http.samsung_login_returns_cse = true;
        g_http.samsung_cse_base_uri = samsung_base;
        g_http.samsung_cse_probe_status = 200;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK_EQ(auth.cloud().base_uri, samsung_base);
        CHECK(auth.cloud().prefer_system_tls);
    }

    // Samsung login transport failure (status 0) triggers the explicit clean retry without
    // running the CSE probe or marking a clean token as prefer_system_tls.
    set_samsung_tv_identity(true, "DUID-PROBE-4");
    {
        g_http = FakeHttp{};
        g_http.cloud_login_samsung_transport_failure = true;
        g_http.samsung_login_returns_cse = true;
        g_http.samsung_cse_base_uri = samsung_base;
        g_http.samsung_cse_probe_status = 200;
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK(auth.cloud_available());
        CHECK_EQ(auth.cloud().base_uri, clean_base);
        CHECK(!auth.cloud().prefer_system_tls);
        CHECK(storage.files["tokens.json"].find("\"prefer_system_tls\": false") != std::string::npos);
        CHECK(g_http.cloud_probe_calls.empty());
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{4});
        for (const auto &call : g_http.cloud_login_calls) {
            if (call.headers.count("X-MS-Device-Info")) {
                CHECK(call.options.prefer_system_tls);
                CHECK(!call.options.allow_native_fallback);
            } else {
                CHECK(!call.options.prefer_system_tls);
                CHECK(call.options.fallback_headers.empty());
            }
        }
        XboxAuthClient client(auth);
        const auto creds = client.cloud_credentials();
        CHECK_EQ(creds.size(), size_t{2});
        for (const auto &cred : creds) {
            CHECK_EQ(cred.base_uri, clean_base);
            CHECK(!cred.prefer_system_tls);
        }
    }

    // CSE probe failure discards Samsung-attempt region names and keeps only the clean login.
    set_samsung_tv_identity(true, "DUID-PROBE-5");
    {
        g_http = FakeHttp{};
        g_http.samsung_login_returns_cse = true;
        g_http.samsung_cse_base_uri = samsung_base;
        g_http.samsung_cse_probe_status = 403;
        g_http.samsung_login_extra_region = "samsungonly";
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        const auto regions = auth.cloud_regions();
        CHECK(std::find(regions.begin(), regions.end(), "samsungonly") == regions.end());
        CHECK(std::find(regions.begin(), regions.end(), "weu") != regions.end());
    }

    // A standard GSSV host (no Samsung CSE) is never reported as CSE verified, even when it
    // answers the probe URL with HTTP 200: no probe, no clean retry, native TLS credential.
    set_samsung_tv_identity(true, "DUID-PROBE-6");
    {
        g_http = FakeHttp{};
        g_http.samsung_cse_probe_status = 200;
        CaptureLog logs;
        ports::set_log_port(&logs);
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        ports::set_log_port(nullptr);
        CHECK_EQ(error, std::string());
        CHECK(auth.cloud_available());
        CHECK_EQ(auth.cloud().base_uri, clean_base);
        CHECK(!auth.cloud().prefer_system_tls);
        CHECK(storage.files["tokens.json"].find("\"prefer_system_tls\": false") != std::string::npos);
        CHECK(g_http.cloud_probe_calls.empty());
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
        for (const auto &line : logs.lines) CHECK(line.find("Samsung CSE verified") == std::string::npos);
    }

    // Account switch does not leak the previous account's verified Samsung state.
    set_samsung_tv_identity(true, "DUID-PROBE-3");
    {
        g_http = FakeHttp{};
        g_http.samsung_login_returns_cse = true;
        g_http.samsung_cse_base_uri = samsung_base;
        g_http.samsung_cse_probe_status = 200;
        fake::StoragePort root;
        storage::ScopedStoragePort scoped(root, "alice");
        Auth auth(scoped, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK(auth.cloud().prefer_system_tls);

        scoped.set_account_id("bob");
        auth.reload();
        CHECK(!auth.has_refresh_token());
        CHECK(!auth.cloud_available());

        g_http = FakeHttp{};
        g_http.samsung_login_returns_cse = true;
        g_http.samsung_cse_base_uri = samsung_base;
        g_http.samsung_cse_probe_status = 403;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK_EQ(auth.cloud().base_uri, clean_base);
        CHECK(!auth.cloud().prefer_system_tls);

        scoped.set_account_id("alice");
        auth.reload();
        CHECK(auth.cloud_available());
        CHECK_EQ(auth.cloud().base_uri, samsung_base);
        CHECK(auth.cloud().prefer_system_tls);
    }
    set_samsung_tv_identity(false, "");
}

static void test_legacy_cse_tokens_default_to_system_tls() {
    set_samsung_tv_identity(true, "DUID-LEGACY");
    const std::string cse = "https://samsung-cse.core.gssv-play-prod.xboxlive.com";
    const std::string clean = "https://weu.core.gssv-play-prod.xboxlive.com";
    auto saved_tokens = [](const std::string &base_uri, const char *prefer_tls) {
        std::string doc = R"({"msa":{"refresh_token":"ref"},"cloud":{"tokens":[{"offering":"xgpuweb","gsToken":"gs","baseUri":")" +
                          base_uri + R"(","region":"weu","expires":9999999999)";
        if (prefer_tls)
            doc += std::string(",\"prefer_system_tls\":") + prefer_tls;
        doc += R"(}]},"regions":["weu"]})";
        return doc;
    };

    fake::StoragePort storage;
    // Legacy v1.4.2 tokens without the flag: only Samsung CSE endpoints default to system TLS.
    storage.files["tokens.json"] = saved_tokens(cse, nullptr);
    Auth legacy_cse(storage, "tokens.json", {}, fast_sleeper());
    CHECK(legacy_cse.cloud_available());
    CHECK(legacy_cse.cloud().prefer_system_tls);
    XboxAuthClient cse_client(legacy_cse);
    CHECK(cse_client.cloud_credential().prefer_system_tls);

    storage.files["tokens.json"] =
        saved_tokens("https://samsung.cse.gssv-play-prod.xboxlive.com", nullptr);
    Auth legacy_dot_cse(storage, "tokens.json", {}, fast_sleeper());
    CHECK(legacy_dot_cse.cloud_available());
    CHECK(legacy_dot_cse.cloud().prefer_system_tls);

    storage.files["tokens.json"] =
        saved_tokens("https://SAMSUNG-CSE.CORE.GSSV-PLAY-PROD.XBOX.LIVE.COM", nullptr);
    Auth legacy_cse_upper(storage, "tokens.json", {}, fast_sleeper());
    CHECK(legacy_cse_upper.cloud_available());
    CHECK(legacy_cse_upper.cloud().prefer_system_tls);

    storage.files["tokens.json"] =
        saved_tokens(clean + "/not-a-host.cse.samsung-cse.html", nullptr);
    Auth legacy_path_only(storage, "tokens.json", {}, fast_sleeper());
    CHECK(legacy_path_only.cloud_available());
    CHECK(!legacy_path_only.cloud().prefer_system_tls);

    storage.files["tokens.json"] = saved_tokens(clean, nullptr);
    Auth legacy_clean(storage, "tokens.json", {}, fast_sleeper());
    CHECK(legacy_clean.cloud_available());
    CHECK(!legacy_clean.cloud().prefer_system_tls);
    XboxAuthClient clean_client(legacy_clean);
    CHECK(!clean_client.cloud_credential().prefer_system_tls);

    // An explicit saved false is honored even on a Samsung CSE endpoint while Samsung identity
    // is active without a BYO client cert.
    storage.files["tokens.json"] = saved_tokens(cse, "false");
    Auth explicit_off(storage, "tokens.json", {}, fast_sleeper());
    CHECK(explicit_off.cloud_available());
    CHECK(!explicit_off.cloud().prefer_system_tls);
    set_samsung_tv_identity(false, "");
}

static void test_samsung_stale_token_reconciliation_and_diagnostics() {
    const std::string cse = "https://samsung-cse.core.gssv-play-prod.xboxlive.com";
    const std::string clean = "https://weu.core.gssv-play-prod.xboxlive.com";
    auto saved_tokens = [](const std::string &base_uri, bool prefer_tls) {
        return std::string(
                   R"({"msa":{"refresh_token":"ref"},"xhome":{"gsToken":"xh","baseUri":"https://weu.core.gssv-play-prodxhome.xboxlive.com","region":"weu","expires":9999999999},"cloud":{"tokens":[{"offering":"xgpuweb","gsToken":"cached-gs","baseUri":")") +
               base_uri + R"(","region":"weu","expires":9999999999,"prefer_system_tls":)" +
               (prefer_tls ? "true" : "false") + R"(}]},"regions":["weu"]})";
    };

    // 1. Removing cert / inactive Samsung identity IMMEDIATELY discards cached tokens with
    // prefer_system_tls=true OR a samsung-cse baseUri so plain non-mTLS traffic is never sent to CSE.
    http::set_client_cert({});
    set_samsung_tv_identity(false, "");
    for (const auto &[uri, flag] : std::vector<std::pair<std::string, bool>>{
             {cse, true}, {cse, false}, {clean, true}}) {
        g_http = FakeHttp{};
        fake::StoragePort storage;
        storage.files["tokens.json"] = saved_tokens(uri, flag);
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        CHECK(!auth.cloud_available());
        const CloudToken refreshed = auth.cloud();
        CHECK_EQ(refreshed.base_uri, clean);
        CHECK(!refreshed.prefer_system_tls);
        CHECK(!g_http.cloud_login_calls.empty());
        for (const auto &call : g_http.cloud_login_calls) {
            CHECK(!call.options.prefer_system_tls);
            CHECK(call.headers.count("X-MS-Device-Info") == 0);
        }
        for (const auto &req : g_http.requests) {
            CHECK(req.url.find("samsung-cse") == std::string::npos);
        }
    }

    // 2. Adding a BYO client cert after sign-in treats cached prefer_system_tls=false tokens as
    // stale ONCE per session so /v2/login/user actually runs with BYO mTLS.
    {
        set_samsung_tv_identity(true, "");
        http::set_client_cert({"/tmp/fake-samsung.pem", "/tmp/fake-samsung.key"});
        g_http = FakeHttp{};
        g_http.samsung_login_returns_cse = true;
        g_http.samsung_cse_base_uri = cse;
        g_http.samsung_cse_probe_status = 200;
        fake::StoragePort storage;
        storage.files["tokens.json"] = saved_tokens(clean, false);
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        auth.ensure_session();
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
        CHECK_EQ(auth.cloud().base_uri, cse);
        CHECK(auth.cloud().prefer_system_tls);
        // Subsequent cloud() calls hit cache without extra logins.
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
    }

    // 2b. Transient refresh_msa() failure at boot (before fetch_cloud_with_xsts() runs) MUST NOT
    // permanently latch byo_mtls_refresh_attempted_; retrying after connectivity returns upgrades
    // cached non-mTLS tokens to Samsung CSE.
    {
        set_samsung_tv_identity(true, "");
        http::set_client_cert({"/tmp/fake-samsung.pem", "/tmp/fake-samsung.key"});
        g_http = FakeHttp{};
        g_http.refresh_msa_fail_once = true;
        g_http.samsung_login_returns_cse = true;
        g_http.samsung_cse_base_uri = cse;
        g_http.samsung_cse_probe_status = 200;
        fake::StoragePort storage;
        storage.files["tokens.json"] = saved_tokens(clean, false);
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        bool first_threw = false;
        try {
            auth.ensure_session();
        } catch (const std::exception &) {
            first_threw = true;
        }
        CHECK(first_threw);
        CHECK(g_http.cloud_login_calls.empty());
        // Connectivity restored: retry now runs BYO mTLS login and upgrades to Samsung CSE.
        auth.ensure_session();
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
        CHECK_EQ(auth.cloud().base_uri, cse);
        CHECK(auth.cloud().prefer_system_tls);
        // Re-constructing Auth AFTER BYO cert + Samsung identity are configured (matching startup
        // order across TV and host composition roots) preserves valid cached Samsung CSE tokens.
        g_http.cloud_login_calls.clear();
        Auth restarted(storage, "tokens.json", {}, fast_sleeper());
        CHECK(restarted.cloud_available());
        CHECK_EQ(restarted.cloud().base_uri, cse);
        CHECK(restarted.cloud().prefer_system_tls);
        CHECK(g_http.cloud_login_calls.empty());
    }

    // 3. When the one-shot BYO refresh returns a standard non-CSE host (prefer_system_tls=false),
    // subsequent cloud()/cloud_tokens()/ensure_session() calls MUST NOT re-login in a loop;
    // reload() resets the one-shot latch for a switched account.
    {
        set_samsung_tv_identity(true, "");
        http::set_client_cert({"/tmp/fake-samsung.pem", "/tmp/fake-samsung.key"});
        g_http = FakeHttp{};
        g_http.samsung_login_returns_cse = false;
        fake::StoragePort storage;
        storage.files["tokens.json"] = saved_tokens(clean, false);
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        const CloudToken first = auth.cloud();
        CHECK_EQ(first.base_uri, clean);
        CHECK(!first.prefer_system_tls);
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
        (void)auth.cloud();
        (void)auth.cloud_tokens();
        auth.ensure_session();
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
        auth.reload();
        (void)auth.cloud();
        CHECK_EQ(g_http.cloud_login_calls.size(), size_t{4});
    }

    // 4. Sanitized LOGW emitted when Samsung login fails and clean fallback succeeds,
    // without leaking DUID, tokens, cert CNs, or IP addresses.
    {
        set_samsung_tv_identity(true, "DUID-SECRET-FALLBACK", "7.0");
        http::set_client_cert({"/tmp/fake-samsung.pem", "/tmp/fake-samsung.key"});
        g_http = FakeHttp{};
        g_http.cloud_login_samsung_transport_failure = true;
        CaptureLog logs;
        ports::set_log_port(&logs);
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        ports::set_log_port(nullptr);
        CHECK_EQ(error, std::string());
        bool saw_fallback_log = false;
        for (const auto &line : logs.lines) {
            if (line.find("Samsung login failed (HTTP 0") != std::string::npos &&
                line.find("falling back to clean GSSV login") != std::string::npos) {
                saw_fallback_log = true;
            }
            CHECK(line.find("DUID-SECRET-FALLBACK") == std::string::npos);
            CHECK(line.find("fake-samsung.pem") == std::string::npos);
        }
        CHECK(saw_fallback_log);
    }

    // 5. Pinned preferred_region overriding a Samsung CSE endpoint emits a clear sanitized log
    // and keeps prefer_system_tls=false.
    {
        set_samsung_tv_identity(true, "DUID-OVERRIDE-1", "8.0");
        http::set_client_cert({});
        g_http = FakeHttp{};
        g_http.cloud_regions_override =
            R"([{"name":"weu","baseUri":"https://samsung-cse.core.gssv-play-prod.xboxlive.com","isDefault":true},)"
            R"({"name":"eus","baseUri":"https://eus.core.gssv-play-prod.xboxlive.com","isDefault":false}])";
        CaptureLog logs;
        ports::set_log_port(&logs);
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        auth.set_preferred_region("eus");
        std::string error;
        CHECK(login_auth(auth, error));
        ports::set_log_port(nullptr);
        CHECK_EQ(error, std::string());
        CHECK_EQ(auth.cloud().base_uri, std::string("https://eus.core.gssv-play-prod.xboxlive.com"));
        CHECK(!auth.cloud().prefer_system_tls);
        bool saw_override_log = false;
        for (const auto &line : logs.lines) {
            if (line.find("preferred region eus overrides Samsung CSE endpoint") != std::string::npos)
                saw_override_log = true;
            CHECK(line.find("DUID-OVERRIDE-1") == std::string::npos);
        }
        CHECK(saw_override_log);
    }

    http::set_client_cert({});
    set_samsung_tv_identity(false, "");
}

static void test_remote_play_only_login_with_numeric_string_duration() {
    g_http = FakeHttp{};
    g_http.cloud_denied = true;
    // The xHome login reply carries durationInSeconds as a numeric string; value<int>() used to
    // throw type_error and fail the Remote Play-only login (then startup showed the profile
    // fallback on every launch).
    g_http.xhome_duration = R"("14400")";
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK(!auth.cloud_available());
    CHECK(auth.cloud_region_unavailable());

    XboxAuthClient client(auth);
    auto session = client.sign_in({}, {});
    CHECK(session.ok());
    auto profile = client.profile();
    CHECK(profile.ok());
    if (profile) CHECK_EQ(profile->gamertag, std::string("Modern#1234"));

    // The same tolerance applies to cloud offering duration and malformed saved tokens.
    const std::string saved = storage.files["tokens.json"];
    CHECK(saved.find("\"refresh_token\": \"ref1\"") != std::string::npos);
    storage.files["tokens.json"] = R"({"msa":{"refresh_token":123},"xhome":{"expires":"bad"}})";
    Auth malformed(storage, "tokens.json", {}, fast_sleeper());
    CHECK(!malformed.has_refresh_token());
}

static void test_auth_reload_switches_scoped_accounts() {
    fake::StoragePort root;
    storage::ScopedStoragePort scoped(root, "alice");
    root.save("accounts/alice/tokens.json",
              R"({"msa":{"refresh_token":"alice-refresh"},"cloud":{"tokens":[{"offering":"xgpuweb","gsToken":"alice-gs","baseUri":"https://weu.example","region":"weu","expires":9999999999}]},"regions":["weu"]})");
    root.save("accounts/bob/tokens.json",
              R"({"msa":{"refresh_token":"bob-refresh"},"cloud":{"tokens":[{"offering":"xgpuweb","gsToken":"bob-gs","baseUri":"https://eus.example","region":"eus","expires":9999999999}]},"regions":["eus"]})");

    Auth auth(scoped, "tokens.json", {}, fast_sleeper());
    CHECK(auth.has_refresh_token());
    CHECK_EQ(auth.selected_cloud_region(), std::string("weu"));

    // Switch scope to Bob and reload: in-memory tokens and regions must switch with zero leakage.
    scoped.set_account_id("bob");
    auth.reload();
    CHECK(auth.has_refresh_token());
    CHECK_EQ(auth.selected_cloud_region(), std::string("eus"));

    // Switch to an empty slot: has_refresh_token() becomes false cleanly without touching Alice or Bob.
    scoped.set_account_id("empty-slot");
    auth.reload();
    CHECK(!auth.has_refresh_token());
    CHECK(auth.cloud_regions().empty());

    // Switch back to Alice: Alice's tokens are still intact.
    scoped.set_account_id("alice");
    auth.reload();
    CHECK(auth.has_refresh_token());
    CHECK_EQ(auth.selected_cloud_region(), std::string("weu"));
}

static void test_preferred_region_wins_when_default_is_listed_first() {
    g_http = FakeHttp{};
    g_http.cloud_regions_override =
        R"([{"name":"weu","baseUri":"https://weu.example.test","isDefault":true},)"
        R"({"name":"eus","baseUri":"https://eus.example.test","isDefault":false},)"
        R"({"name":"uks","baseUri":"https://uks.example.test","isDefault":false}])";
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    auth.set_preferred_region("eus");
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK_EQ(auth.selected_cloud_region(), std::string("eus"));
    const auto regions = auth.cloud_regions();
    // The xHome "weu" duplicates a cloud region: the picker list is sorted and unique.
    CHECK(regions == (std::vector<std::string>{"eus", "uks", "weu"}));

    // Auto (no preference) still picks the first isDefault region.
    g_http = FakeHttp{};
    g_http.cloud_regions_override =
        R"([{"name":"uks","baseUri":"https://uks.example.test","isDefault":false},)"
        R"({"name":"weu","baseUri":"https://weu.example.test","isDefault":true},)"
        R"({"name":"eus","baseUri":"https://eus.example.test","isDefault":true}])";
    fake::StoragePort storage_auto;
    Auth auto_auth(storage_auto, "tokens.json", {}, fast_sleeper());
    CHECK(login_auth(auto_auth, error));
    CHECK_EQ(auto_auth.selected_cloud_region(), std::string("weu"));
    CHECK(auto_auth.cloud_regions() == (std::vector<std::string>{"eus", "uks", "weu"}));
}

static void test_region_bypass_default_off_has_no_header() {
    g_http = FakeHttp{};
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK(auth.cloud_available());
    bool saw_cloud = false, saw_xhome = false;
    for (const auto &req : g_http.requests) {
        if (cloud_login_url(req.url)) saw_cloud = true;
        if (req.url == "https://xhome.gssv-play-prod.xboxlive.com/v2/login/user") saw_xhome = true;
    }
    CHECK(saw_cloud);
    CHECK(saw_xhome);
    CHECK(!has_forwarded_header());
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"off\"") != std::string::npos);
}

static void test_region_bypass_unlocks_cloud_after_region_denial() {
    g_http = FakeHttp{};
    g_http.cloud_denied = true;
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK(!auth.cloud_available());
    CHECK(auth.cloud_region_unavailable());
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"off\"") != std::string::npos);

    g_http.cloud_denied = false;
    g_http.requests.clear();
    auth.set_region_bypass("us");
    CHECK(!auth.cloud_available());
    auth.ensure_session();
    CHECK(auth.cloud_available());
    CHECK(!auth.cloud_region_unavailable());
    CHECK_EQ(auth.cloud().offering, std::string("xgpuweb"));
    bool saw_cloud = false, saw_xhome = false;
    for (const auto &req : g_http.requests) {
        if (req.url == "https://xhome.gssv-play-prod.xboxlive.com/v2/login/user") saw_xhome = true;
        if (cloud_login_url(req.url)) {
            saw_cloud = true;
            const std::string *ff = header_value(req.headers, "X-Forwarded-For");
            CHECK(ff != nullptr);
            if (ff) CHECK_EQ(*ff, std::string("143.244.47.65"));
        } else {
            CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
        }
    }
    CHECK(saw_cloud);
    CHECK(!saw_xhome);
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"us\"") != std::string::npos);
}

static void test_region_bypass_header_scope_and_country_switch() {
    g_http = FakeHttp{};
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    auth.set_region_bypass("us");
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK(auth.cloud_available());
    PlayerProfile p = auth.profile();
    CHECK_EQ(p.gamertag, std::string("Modern#1234"));

    bool saw_cloud = false, saw_xhome = false, saw_token = false, saw_xsts = false, saw_profile = false;
    for (const auto &req : g_http.requests) {
        if (cloud_login_url(req.url)) {
            saw_cloud = true;
            const std::string *ff = header_value(req.headers, "X-Forwarded-For");
            CHECK(ff != nullptr);
            if (ff) CHECK_EQ(*ff, std::string("143.244.47.65"));
            continue;
        }
        CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
        if (req.url == "https://xhome.gssv-play-prod.xboxlive.com/v2/login/user") saw_xhome = true;
        if (req.url.find("login.microsoftonline.com/consumers/oauth2/v2.0/token") != std::string::npos)
            saw_token = true;
        if (req.url == "https://xsts.auth.xboxlive.com/xsts/authorize") saw_xsts = true;
        if (req.url.find("profile.xboxlive.com") != std::string::npos) saw_profile = true;
    }
    CHECK(saw_cloud);
    CHECK(saw_xhome);
    CHECK(saw_token);
    CHECK(saw_xsts);
    CHECK(saw_profile);

    g_http.requests.clear();
    auth.set_region_bypass("jp");
    CHECK_EQ(auth.cloud().offering, std::string("xgpuweb"));
    bool saw_jp = false;
    for (const auto &req : g_http.requests) {
        if (cloud_login_url(req.url)) {
            saw_jp = true;
            const std::string *ff = header_value(req.headers, "X-Forwarded-For");
            CHECK(ff != nullptr);
            if (ff) CHECK_EQ(*ff, std::string("138.199.21.239"));
        } else {
            CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
        }
    }
    CHECK(saw_jp);
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"jp\"") != std::string::npos);
}

static void test_region_bypass_defers_until_last_session_ends() {
    g_http = FakeHttp{};
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK(auth.cloud_available());
    auth.begin_session();
    auth.begin_session();
    g_http.requests.clear();
    auth.set_region_bypass("jp");
    CHECK(auth.cloud_available());
    CHECK_EQ(auth.cloud().gs_token, std::string("cloud-gs"));
    CHECK(g_http.requests.empty());
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"off\"") != std::string::npos);

    auth.end_session();
    CHECK(auth.cloud_available());
    CHECK_EQ(auth.cloud().gs_token, std::string("cloud-gs"));
    CHECK(g_http.requests.empty());

    auth.end_session();
    CHECK(!auth.cloud_available());
    CHECK(g_http.requests.empty());
    auth.ensure_session();
    CHECK(auth.cloud_available());
    bool saw_jp = false;
    for (const auto &req : g_http.requests) {
        if (cloud_login_url(req.url)) {
            saw_jp = true;
            const std::string *ff = header_value(req.headers, "X-Forwarded-For");
            CHECK(ff != nullptr && *ff == "138.199.21.239");
        } else {
            CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
        }
    }
    CHECK(saw_jp);
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"jp\"") != std::string::npos);
}

static void test_region_bypass_deferred_header_survives_active_session() {
    g_http = FakeHttp{};
    g_http.cloud_duration = "0";  // force a fresh cloud offering login on each cloud() call
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    auth.set_region_bypass("us");
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK(auth.cloud_available());
    auth.begin_session();
    auth.begin_session();
    auth.set_region_bypass("jp");

    auto expect_chain = [&](const char *expected_ip) {
        g_http.requests.clear();
        CHECK_EQ(auth.cloud().offering, std::string("xgpuweb"));
        bool saw_cloud = false;
        for (const auto &req : g_http.requests) {
            if (cloud_login_url(req.url)) {
                saw_cloud = true;
                const std::string *ff = header_value(req.headers, "X-Forwarded-For");
                CHECK(ff != nullptr && *ff == expected_ip);
            } else {
                CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
            }
        }
        CHECK(saw_cloud);
    };
    expect_chain("143.244.47.65");
    auth.end_session();
    expect_chain("143.244.47.65");
    auth.end_session();
    expect_chain("138.199.21.239");
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"jp\"") != std::string::npos);
}

static void test_region_bypass_unknown_and_off_send_no_header() {
    g_http = FakeHttp{};
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    auth.set_region_bypass("us");
    std::string error;
    CHECK(login_auth(auth, error));
    bool saw_us = false;
    for (const auto &req : g_http.requests) {
        if (cloud_login_url(req.url)) {
            saw_us = true;
            const std::string *ff = header_value(req.headers, "X-Forwarded-For");
            CHECK(ff != nullptr && *ff == "143.244.47.65");
        }
    }
    CHECK(saw_us);

    g_http.requests.clear();
    auth.set_region_bypass("not-a-country");
    CHECK(!auth.cloud_available());
    auth.cloud();
    bool saw_unknown_cloud = false;
    for (const auto &req : g_http.requests) {
        CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
        if (cloud_login_url(req.url)) saw_unknown_cloud = true;
    }
    CHECK(saw_unknown_cloud);
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"off\"") != std::string::npos);

    g_http.requests.clear();
    auth.set_region_bypass("us");
    auth.cloud();
    CHECK(has_forwarded_header());
    g_http.requests.clear();
    auth.set_region_bypass("");
    auth.cloud();
    CHECK(!has_forwarded_header());
    g_http.requests.clear();
    auth.set_region_bypass("us");
    auth.cloud();
    CHECK(has_forwarded_header());
    g_http.requests.clear();
    auth.set_region_bypass("off");
    auth.cloud();
    CHECK(!has_forwarded_header());
}

static void test_region_bypass_deferred_after_cloud_denial() {
    g_http = FakeHttp{};
    g_http.cloud_denied = true;
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK(!auth.cloud_available());
    CHECK(auth.cloud_region_unavailable());
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"off\"") != std::string::npos);

    auth.begin_session();
    g_http.requests.clear();
    auth.set_region_bypass("us");
    CHECK(!auth.cloud_available());
    CHECK(auth.cloud_region_unavailable());
    CHECK(g_http.requests.empty());
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"off\"") != std::string::npos);

    // The stale denial short-circuits without retrying the off-bypass cloud login.
    auth.ensure_session();
    CHECK(!auth.cloud_available());
    CHECK(auth.cloud_region_unavailable());
    bool saw_off_cloud_login = false;
    for (const auto &req : g_http.requests)
        if (cloud_login_url(req.url)) saw_off_cloud_login = true;
    CHECK(!saw_off_cloud_login);

    g_http.cloud_denied = false;
    g_http.requests.clear();
    auth.end_session();
    CHECK(!auth.cloud_available());
    CHECK(g_http.requests.empty());
    auth.ensure_session();
    CHECK(auth.cloud_available());
    CHECK(!auth.cloud_region_unavailable());
    CHECK_EQ(auth.cloud().offering, std::string("xgpuweb"));
    bool saw_cloud = false;
    for (const auto &req : g_http.requests) {
        if (cloud_login_url(req.url)) {
            saw_cloud = true;
            const std::string *ff = header_value(req.headers, "X-Forwarded-For");
            CHECK(ff != nullptr);
            if (ff) CHECK_EQ(*ff, std::string("143.244.47.65"));
        } else {
            CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
        }
    }
    CHECK(saw_cloud);
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"us\"") != std::string::npos);
}

static void test_region_bypass_all_settings_codes_send_ip() {
    const std::pair<const char *, const char *> expected[] = {
        {"br", "169.150.198.66"}, {"jp", "138.199.21.239"}, {"kr", "121.125.60.151"},
        {"pl", "45.134.212.66"},  {"us", "143.244.47.65"},
    };
    g_http = FakeHttp{};
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    int covered = 0;
    for (int i = 0; i < SettingsState::kRegionBypassCount; i++) {
        const std::string code = SettingsState::kRegionBypassCodes[i];
        if (code == "off") continue;
        const char *want = nullptr;
        for (const auto &entry : expected)
            if (code == entry.first) want = entry.second;
        CHECK(want != nullptr);
        g_http.requests.clear();
        auth.set_region_bypass(code);
        CHECK(!auth.cloud_available());
        CHECK_EQ(auth.cloud().offering, std::string("xgpuweb"));
        bool saw_cloud = false;
        for (const auto &req : g_http.requests) {
            if (cloud_login_url(req.url)) {
                saw_cloud = true;
                const std::string *ff = header_value(req.headers, "X-Forwarded-For");
                CHECK(ff != nullptr && !ff->empty());
                if (ff && want) CHECK_EQ(*ff, std::string(want));
            } else {
                CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
            }
        }
        CHECK(saw_cloud);
        covered++;
    }
    CHECK_EQ(covered, 5);
}

static void test_region_bypass_persistence_across_restart() {
    g_http = FakeHttp{};
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    auth.set_region_bypass("us");
    std::string error;
    CHECK(login_auth(auth, error));
    const std::string saved = storage.files["tokens.json"];
    CHECK(saved.find("\"region_bypass\": \"us\"") != std::string::npos);
    CHECK(saved.find("\"gsToken\": \"cloud-gs\"") != std::string::npos);

    g_http.requests.clear();
    Auth same(storage, "tokens.json", {}, fast_sleeper());
    same.set_region_bypass("us");
    CHECK(same.cloud_available());
    CHECK_EQ(same.cloud().gs_token, std::string("cloud-gs"));
    CHECK(g_http.requests.empty());

    Auth changed(storage, "tokens.json", {}, fast_sleeper());
    changed.set_region_bypass("jp");
    CHECK(!changed.cloud_available());
    changed.ensure_session();
    CHECK(changed.cloud_available());
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"jp\"") != std::string::npos);

    json legacy = json::parse(saved);
    legacy.erase("region_bypass");
    storage.files["tokens.json"] = legacy.dump(2);
    g_http.requests.clear();
    Auth legacy_auth(storage, "tokens.json", {}, fast_sleeper());
    legacy_auth.set_region_bypass("us");
    CHECK(!legacy_auth.cloud_available());
    legacy_auth.ensure_session();
    CHECK(legacy_auth.cloud_available());
    bool saw_cloud = false;
    for (const auto &req : g_http.requests) {
        if (cloud_login_url(req.url)) {
            saw_cloud = true;
            const std::string *ff = header_value(req.headers, "X-Forwarded-For");
            CHECK(ff != nullptr && *ff == "143.244.47.65");
        } else {
            CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
        }
    }
    CHECK(saw_cloud);
    CHECK(storage.files["tokens.json"].find("\"region_bypass\": \"us\"") != std::string::npos);

    // Legacy tokens.json without region_bypass loaded with requested off keeps cached cloud tokens.
    json legacy_off = json::parse(saved);
    legacy_off.erase("region_bypass");
    storage.files["tokens.json"] = legacy_off.dump(2);
    g_http.requests.clear();
    Auth off_auth(storage, "tokens.json", {}, fast_sleeper());
    off_auth.set_region_bypass("off");
    CHECK(off_auth.cloud_available());
    CHECK_EQ(off_auth.cloud().gs_token, std::string("cloud-gs"));
    CHECK(g_http.requests.empty());
}

static void test_region_bypass_scoped_accounts_stay_isolated() {
    g_http = FakeHttp{};
    fake::StoragePort root;
    storage::ScopedStoragePort scoped(root, "alice");
    Auth auth(scoped, "tokens.json", {}, fast_sleeper());
    auth.set_region_bypass("us");
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK(auth.cloud_available());
    const std::string alice_saved = root.files["accounts/alice/tokens.json"];
    CHECK(alice_saved.find("\"region_bypass\": \"us\"") != std::string::npos);

    // Switching to an empty account slot applies the device-wide setting before sign-in.
    scoped.set_account_id("bob");
    auth.reload();
    auth.set_region_bypass("jp");
    g_http.requests.clear();
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    bool bob_saw_jp = false;
    for (const auto &req : g_http.requests) {
        if (cloud_login_url(req.url)) {
            bob_saw_jp = true;
            const std::string *ff = header_value(req.headers, "X-Forwarded-For");
            CHECK(ff != nullptr && *ff == "138.199.21.239");
        } else {
            CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
        }
    }
    CHECK(bob_saw_jp);
    const std::string bob_saved = root.files["accounts/bob/tokens.json"];
    CHECK(bob_saved.find("\"region_bypass\": \"jp\"") != std::string::npos);
    CHECK(root.files["accounts/alice/tokens.json"] == alice_saved);

    // Returning to Alice drops her cached us cloud tokens when the device-wide setting is jp.
    scoped.set_account_id("alice");
    auth.reload();
    CHECK(auth.cloud_available());
    CHECK_EQ(auth.cloud().gs_token, std::string("cloud-gs"));
    auth.set_region_bypass("jp");
    CHECK(!auth.cloud_available());
    g_http.requests.clear();
    auth.ensure_session();
    CHECK(auth.cloud_available());
    bool alice_saw_jp = false;
    for (const auto &req : g_http.requests) {
        if (cloud_login_url(req.url)) {
            alice_saw_jp = true;
            const std::string *ff = header_value(req.headers, "X-Forwarded-For");
            CHECK(ff != nullptr && *ff == "138.199.21.239");
        } else {
            CHECK(header_value(req.headers, "X-Forwarded-For") == nullptr);
        }
    }
    CHECK(alice_saw_jp);
    CHECK(root.files["accounts/alice/tokens.json"].find("\"region_bypass\": \"jp\"") != std::string::npos);
    CHECK(root.files["accounts/bob/tokens.json"] == bob_saved);
}

static void test_ui_getters_do_not_block_during_http_refresh() {
    g_http = FakeHttp{};
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK(auth.has_refresh_token());
    CHECK(!auth.cloud_regions().empty());

    // Trigger a fresh cloud login and block inside the fake HTTP handler so the worker thread
    // is genuinely mid-request. UI getters/setters must complete immediately without blocking.
    std::mutex gate_mutex;
    std::condition_variable gate_cv;
    bool in_http = false;
    bool release_http = false;

    g_http.on_request = [&](const std::string &url) {
        if (url != "https://xgpuweb.gssv-play-prod.xboxlive.com/v2/login/user") return;
        std::unique_lock<std::mutex> lock(gate_mutex);
        if (release_http) return;
        in_http = true;
        gate_cv.notify_all();
        gate_cv.wait_for(lock, std::chrono::seconds(5), [&] { return release_http; });
    };

    auth.set_preferred_region("eus");
    std::thread worker([&] {
        try {
            auth.ensure_session();
        } catch (...) {
        }
    });

    {
        std::unique_lock<std::mutex> lock(gate_mutex);
        const bool entered = gate_cv.wait_for(lock, std::chrono::seconds(2), [&] { return in_http; });
        CHECK(entered);
    }

    // Run UI-thread Auth accessors on a timed future so a regression (holding Auth::mutex_
    // across HTTP) fails cleanly instead of hanging the test runner.
    auto ui_future = std::async(std::launch::async, [&] {
        const bool has_tok = auth.has_refresh_token();
        const auto regions = auth.cloud_regions();
        const auto selected = auth.selected_cloud_region();
        const auto console_reg = auth.console_region();
        const bool avail = auth.cloud_available();
        const bool unavail = auth.cloud_region_unavailable();
        auth.set_preferred_region("weu");
        auth.set_region_bypass("us");
        (void)selected;
        (void)console_reg;
        (void)avail;
        (void)unavail;
        return has_tok && !regions.empty();
    });

    const auto wait_status = ui_future.wait_for(std::chrono::milliseconds(500));
    CHECK(wait_status == std::future_status::ready);
    if (wait_status == std::future_status::ready) {
        CHECK(ui_future.get());
    }

    {
        std::lock_guard<std::mutex> lock(gate_mutex);
        release_http = true;
    }
    gate_cv.notify_all();
    worker.join();
    if (wait_status != std::future_status::ready) {
        (void)ui_future.get();
    }
    g_http.on_request = nullptr;
}

static void test_sign_out_during_http_refresh_is_not_overwritten() {
    g_http = FakeHttp{};
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK(auth.has_refresh_token());

    std::mutex gate_mutex;
    std::condition_variable gate_cv;
    bool in_http = false;
    bool release_http = false;

    g_http.on_request = [&](const std::string &url) {
        if (url != "https://xgpuweb.gssv-play-prod.xboxlive.com/v2/login/user") return;
        std::unique_lock<std::mutex> lock(gate_mutex);
        if (release_http) return;
        in_http = true;
        gate_cv.notify_all();
        gate_cv.wait_for(lock, std::chrono::seconds(5), [&] { return release_http; });
    };

    auth.set_preferred_region("eus");
    std::thread worker([&] {
        try {
            auth.ensure_session();
        } catch (...) {
        }
    });

    {
        std::unique_lock<std::mutex> lock(gate_mutex);
        CHECK(gate_cv.wait_for(lock, std::chrono::seconds(2), [&] { return in_http; }));
    }

    // Sign out concurrently while ensure_session() is mid-HTTP; it must not block and
    // must not be overwritten when the stale HTTP response returns.
    auto sign_out_future = std::async(std::launch::async, [&] { auth.sign_out(); });
    const auto status = sign_out_future.wait_for(std::chrono::milliseconds(500));
    CHECK(status == std::future_status::ready);

    {
        std::lock_guard<std::mutex> lock(gate_mutex);
        release_http = true;
    }
    gate_cv.notify_all();
    worker.join();
    if (status == std::future_status::ready) sign_out_future.get();
    else sign_out_future.wait();
    g_http.on_request = nullptr;

    CHECK(!auth.has_refresh_token());
    CHECK(!auth.cloud_available());
    CHECK(storage.files.find("tokens.json") == storage.files.end());
}

static void test_ambiguous_403_does_not_latch_and_denial_retries_after_cooldown() {
    double fake_now = 1700000000.0;
    auto clock = [&] { return fake_now; };

    // Empty and HTML gateway 403s must not latch cloud_region_unavailable().
    for (const char *gateway_body : {"", "<html><body>403 Forbidden</body></html>"}) {
        g_http = FakeHttp{};
        g_http.cloud_login_override_status = 403;
        g_http.cloud_login_override_body = gateway_body;
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", clock, fast_sleeper());
        std::string error;
        CHECK(login_auth(auth, error));
        CHECK_EQ(error, std::string());
        CHECK(!auth.cloud_available());
        CHECK(!auth.cloud_region_unavailable());

        g_http.cloud_login_override_status = 0;
        g_http.cloud_login_override_body.clear();
        g_http.cloud_login_calls.clear();
        auth.ensure_session();
        CHECK(!g_http.cloud_login_calls.empty());
        CHECK(auth.cloud_available());
        CHECK(!auth.cloud_region_unavailable());
    }

    // Real denial latches during cooldown, then retries automatically once cooldown expires.
    g_http = FakeHttp{};
    g_http.cloud_login_override_status = 403;
    g_http.cloud_login_override_body = R"({"code":"InvalidCountry"})";
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", clock, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK_EQ(error, std::string());
    CHECK(!auth.cloud_available());
    CHECK(auth.cloud_region_unavailable());

    g_http.cloud_login_override_status = 0;
    g_http.cloud_login_override_body.clear();
    g_http.cloud_login_calls.clear();
    fake_now += Auth::kCloudDenialCooldownSeconds - 10.0;
    CHECK(auth.cloud_region_unavailable());
    auth.ensure_session();
    CHECK(g_http.cloud_login_calls.empty());
    CHECK(auth.cloud_tokens().empty());
    bool threw_region = false;
    try {
        (void)auth.cloud();
    } catch (const Auth::AuthError &e) {
        threw_region = (e.code == "cloud_region_unavailable");
    }
    CHECK(threw_region);
    CHECK(g_http.cloud_login_calls.empty());

    // Advance past cooldown: cloud_tokens() retries and recovers without restarting the session.
    fake_now += 20.0;
    CHECK(!auth.cloud_region_unavailable());
    const auto tokens = auth.cloud_tokens();
    CHECK(!g_http.cloud_login_calls.empty());
    CHECK(!tokens.empty());
    CHECK(auth.cloud_available());
    CHECK(!auth.cloud_region_unavailable());
}

static void test_secondary_cloud_token_expiry_and_cache_preservation() {
    double fake_now = 1700000000.0;
    auto clock = [&] { return fake_now; };
    fake::StoragePort storage;
    // Primary xgpuweb token is valid for 1h; secondary xgpuwebf2p expires inside the 300s margin.
    storage.files["tokens.json"] =
        R"({"msa":{"refresh_token":"ref-init"},"cloud":{"tokens":[)"
        R"({"offering":"xgpuweb","gsToken":"primary-old","baseUri":"https://weu.example","region":"weu","expires":1700003600},)"
        R"({"offering":"xgpuwebf2p","gsToken":"secondary-expiring","baseUri":"https://weu.example","region":"weu","expires":1700000100})"
        R"(]},"xhome":{"gsToken":"xhome-old","baseUri":"https://weu.xhome.example","region":"weu","expires":1700003600},"regions":["weu"]})";

    Auth auth(storage, "tokens.json", clock, fast_sleeper());
    CHECK(auth.cloud_available());

    // Transient 500 during refresh must be attempted (triggered by secondary expiry) AND must
    // preserve the still-valid cached tokens instead of clearing cloud_ prematurely.
    g_http = FakeHttp{};
    g_http.cloud_login_override_status = 500;
    g_http.cloud_login_override_body = "upstream error";
    const CloudToken c = auth.cloud();
    CHECK(!g_http.cloud_login_calls.empty());
    CHECK_EQ(c.gs_token, std::string("primary-old"));
    CHECK(auth.cloud_available());

    g_http.cloud_login_calls.clear();
    const auto fallback = auth.cloud_tokens();
    CHECK(!g_http.cloud_login_calls.empty());
    CHECK_EQ(fallback.size(), size_t{2});
    CHECK_EQ(fallback[0].gs_token, std::string("primary-old"));
    CHECK(auth.cloud_available());

    // Once the upstream recovers, refresh swaps in the new tokens.
    g_http.cloud_login_override_status = 0;
    g_http.cloud_login_override_body.clear();
    g_http.cloud_token_value = "cloud-gs-new";
    g_http.cloud_login_calls.clear();
    const auto refreshed = auth.cloud_tokens();
    CHECK(!g_http.cloud_login_calls.empty());
    CHECK(!refreshed.empty());
    CHECK_EQ(refreshed[0].gs_token, std::string("cloud-gs-new"));
    CHECK_EQ(auth.cloud().gs_token, std::string("cloud-gs-new"));
}

static void test_device_code_interval_zero_clamped_to_one_second() {
    // With interval=0 clamped to 1s, cancellation is checked before any token poll.
    g_http = FakeHttp{};
    g_http.device_code_body =
        R"({"device_code":"dev","user_code":"ABCD","verification_uri":"https://microsoft.com/link","expires_in":10,"interval":0})";
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    bool cancelled = false;
    try {
        auth.login([](const std::string &, const std::string &, int) {}, [] { return true; });
    } catch (const Auth::Cancelled &) {
        cancelled = true;
    }
    CHECK(cancelled);
    size_t token_posts = 0;
    for (const auto &req : g_http.requests)
        if (req.url.find("login.microsoftonline.com/consumers/oauth2/v2.0/token") != std::string::npos)
            token_posts++;
    CHECK_EQ(token_posts, size_t{0});

    // Without cancellation, interval=0 still sleeps at least ~1s before polling.
    g_http = FakeHttp{};
    g_http.device_code_body =
        R"({"device_code":"dev","user_code":"ABCD","verification_uri":"https://microsoft.com/link","expires_in":5,"interval":0})";
    VirtualTimer timer;
    Auth timed_auth(storage, "tokens.json", timer.clock(), timer.sleeper());
    std::string error;
    CHECK(login_auth(timed_auth, error));
    CHECK(timer.slept_ms >= 900);
    CHECK_EQ(timer.slept_ms, 1000);
}

namespace {
Response poll_reply(long status, const std::string &body = {}, const std::string &error = {}) {
    Response r;
    r.status = status;
    r.body = body;
    r.error = error;
    return r;
}

const char *kPending = R"({"error":"authorization_pending"})";

// Runs login() against a scripted poll sequence; returns "" on success, else the thrown type.
std::string poll_login(Auth &auth, std::string &code, std::string &message) {
    try {
        auth.login([](const std::string &, const std::string &, int) {}, {});
    } catch (const Auth::Expired &) {
        return "expired";
    } catch (const Auth::AuthError &e) {
        code = e.code;
        message = e.user_message;
        return "auth_error";
    } catch (const std::exception &e) {
        message = e.what();
        return "runtime_error";
    }
    return "";
}

void use_poll_script(std::vector<Response> script, int expires_in) {
    g_http = FakeHttp{};
    g_http.device_code_body =
        std::string(R"({"device_code":"dev","user_code":"ABCD","verification_uri":"https://microsoft.com/link","expires_in":)") +
        std::to_string(expires_in) + R"(,"interval":0})";
    g_http.device_poll_script = std::move(script);
}
}  // namespace

static void test_device_code_poll_tolerates_transient_errors_and_resets_on_pending() {
    // 3 + 3 transient errors separated by authorization_pending: only a reset keeps each run <= 5.
    use_poll_script({poll_reply(0, "", "Couldn't connect to server"), poll_reply(503), poll_reply(0, "", "Timeout was reached"),
                     poll_reply(400, kPending), poll_reply(502), poll_reply(0, "", "Failure when receiving data"),
                     poll_reply(500)},
                    30);
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string code, message;
    CHECK_EQ(poll_login(auth, code, message), std::string(""));
    CHECK_EQ(g_http.device_poll_calls, size_t{8});
}

static void test_device_code_poll_fails_cleanly_after_six_consecutive_transient_errors() {
    use_poll_script({poll_reply(503), poll_reply(0, "", "Timeout was reached"), poll_reply(0, "", "Couldn't connect to server"),
                     poll_reply(504), poll_reply(0, "", "Timeout was reached"),
                     poll_reply(0, "", "SSL certificate problem: unable to get local issuer certificate"),
                     poll_reply(400, kPending)},
                    30);
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string code, message;
    CHECK_EQ(poll_login(auth, code, message), std::string("auth_error"));
    CHECK_EQ(g_http.device_poll_calls, size_t{6});
    CHECK_EQ(code, std::string("tls_error"));
    CHECK(message.find("secure connection") != std::string::npos);
    CHECK(message.find("certificate") == std::string::npos);
    CHECK(storage.files.count("tokens.json") == 0);
}

static void test_device_code_poll_non_transient_errors_fail_immediately() {
    // OAuth expired_token transparently triggers Auth::Expired so the UI requests a fresh QR code
    // immediately instead of crashing to Screen::Error.
    {
        use_poll_script({poll_reply(400, R"({"error":"expired_token"})"), poll_reply(400, kPending)}, 30);
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string code, message;
        CHECK_EQ(poll_login(auth, code, message), std::string("expired"));
        CHECK_EQ(g_http.device_poll_calls, size_t{1});
    }
    struct OAuthImmediateCase {
        const char *wire;
        const char *expected_code;
        const char *expected_message;
    };
    const OAuthImmediateCase cases[] = {
        {"authorization_declined", "authorization_declined",
         "Sign-in was declined on Microsoft (authorization_declined). Try again and approve the request."},
        {"bad_verification_code", "bad_verification_code",
         "Sign-in code was not recognized (bad_verification_code). Try again with a new code."},
    };
    for (const auto &c : cases) {
        use_poll_script({poll_reply(400, std::string("{\"error\":\"") + c.wire + "\"}"), poll_reply(400, kPending)}, 30);
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string code, message;
        CHECK_EQ(poll_login(auth, code, message), std::string("auth_error"));
        CHECK_EQ(g_http.device_poll_calls, size_t{1});
        CHECK_EQ(code, std::string(c.expected_code));
        CHECK_EQ(message, std::string(c.expected_message));
    }
}

static void test_device_code_missing_refresh_token_fails_fast() {
    const char *bad_payloads[] = {
        R"({"access_token":"msa-only","expires_in":3600})",
        R"({"access_token":"msa-only","refresh_token":"","expires_in":3600})",
        R"({"access_token":"msa-only","refresh_token":null,"expires_in":3600})",
    };
    for (const char *payload : bad_payloads) {
        use_poll_script({poll_reply(200, payload)}, 30);
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        std::string code, message;
        CHECK_EQ(poll_login(auth, code, message), std::string("auth_error"));
        CHECK_EQ(code, std::string("missing_refresh_token"));
        CHECK_EQ(message, std::string("Sign-in response was incomplete. Please try again."));
        CHECK(!auth.has_refresh_token());
        CHECK(storage.files.count("tokens.json") == 0);
    }
}

static void test_switch_storage_scope_serializes_concurrent_refresh() {
    // Subcase 1: Concurrent xbl_credential() -> refresh_msa() (HTTP 200 rotating Alice's refresh
    // token) racing with Auth::switch_storage_scope() to Bob MUST save Alice's rotated token into
    // Alice's tokens.json, NEVER overwrite Bob's tokens.json, and cleanly load Bob's session.
    {
        g_http = FakeHttp{};
        fake::StoragePort root;
        root.files["accounts/alice/tokens.json"] =
            R"({"msa":{"refresh_token":"ref-alice-orig"},"cloud":{"tokens":[]},"regions":[]})";
        root.files["accounts/bob/tokens.json"] =
            R"({"msa":{"refresh_token":"ref-bob-orig"},"cloud":{"tokens":[]},"regions":[]})";

        storage::ScopedStoragePort scoped(root, "alice");
        Auth auth(scoped, "tokens.json", {}, fast_sleeper());
        CHECK(auth.has_refresh_token());

        std::mutex gate_mutex;
        std::condition_variable gate_cv;
        bool in_refresh_http = false;
        bool release_refresh_http = false;
        std::atomic<bool> switch_done{false};

        g_http.on_request = [&](const std::string &url) {
            if (url.find("login.microsoftonline.com/consumers/oauth2/v2.0/token") == std::string::npos) return;
            std::unique_lock<std::mutex> lock(gate_mutex);
            if (release_refresh_http) return;
            in_refresh_http = true;
            gate_cv.notify_all();
            gate_cv.wait_for(lock, std::chrono::seconds(5), [&] { return release_refresh_http; });
        };

        std::thread social_worker([&] { (void)auth.xbl_credential(); });

        {
            std::unique_lock<std::mutex> lock(gate_mutex);
            CHECK(gate_cv.wait_for(lock, std::chrono::seconds(2), [&] { return in_refresh_http; }));
        }

        std::thread switcher([&] {
            auth.switch_storage_scope([&] { scoped.set_account_id("bob"); });
            switch_done.store(true, std::memory_order_release);
        });

        // Give switcher time to block on refresh_mutex_; it must NOT retarget mid-refresh.
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        CHECK(!switch_done.load(std::memory_order_acquire));
        CHECK_EQ(scoped.account_id(), std::string("alice"));

        {
            std::lock_guard<std::mutex> lock(gate_mutex);
            release_refresh_http = true;
        }
        gate_cv.notify_all();
        social_worker.join();
        switcher.join();
        g_http.on_request = nullptr;

        CHECK(switch_done.load(std::memory_order_acquire));
        CHECK_EQ(scoped.account_id(), std::string("bob"));
        CHECK(auth.has_refresh_token());
        // Alice kept her rotated refresh token; Bob's tokens.json was never clobbered!
        CHECK(root.files["accounts/alice/tokens.json"].find("ref-alice-rotated") != std::string::npos);
        CHECK(root.files["accounts/bob/tokens.json"].find("ref-bob-orig") != std::string::npos);
        CHECK(root.files["accounts/bob/tokens.json"].find("ref-alice") == std::string::npos);
    }

    // Subcase 2: Concurrent refresh_msa() returning HTTP 400 invalid_grant on Alice while
    // switch_storage_scope() switches to Bob MUST delete ONLY Alice's tokens.json and NEVER
    // delete Bob's tokens.json.
    {
        g_http = FakeHttp{};
        g_http.refresh_msa_override_status = 400;
        g_http.refresh_msa_override_body = R"({"error":"invalid_grant"})";
        fake::StoragePort root;
        root.files["accounts/alice/tokens.json"] =
            R"({"msa":{"refresh_token":"ref-alice-revoked"},"cloud":{"tokens":[]},"regions":[]})";
        root.files["accounts/bob/tokens.json"] =
            R"({"msa":{"refresh_token":"ref-bob-valid"},"cloud":{"tokens":[]},"regions":[]})";

        storage::ScopedStoragePort scoped(root, "alice");
        Auth auth(scoped, "tokens.json", {}, fast_sleeper());

        std::mutex gate_mutex;
        std::condition_variable gate_cv;
        bool in_refresh_http = false;
        bool release_refresh_http = false;

        g_http.on_request = [&](const std::string &url) {
            if (url.find("login.microsoftonline.com/consumers/oauth2/v2.0/token") == std::string::npos) return;
            std::unique_lock<std::mutex> lock(gate_mutex);
            if (release_refresh_http) return;
            in_refresh_http = true;
            gate_cv.notify_all();
            gate_cv.wait_for(lock, std::chrono::seconds(5), [&] { return release_refresh_http; });
        };

        std::thread social_worker([&] {
            auto cred = auth.xbl_credential();
            CHECK(!cred.ok());
        });

        {
            std::unique_lock<std::mutex> lock(gate_mutex);
            CHECK(gate_cv.wait_for(lock, std::chrono::seconds(2), [&] { return in_refresh_http; }));
        }

        std::thread switcher([&] {
            auth.switch_storage_scope([&] { scoped.set_account_id("bob"); });
        });

        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        {
            std::lock_guard<std::mutex> lock(gate_mutex);
            release_refresh_http = true;
        }
        gate_cv.notify_all();
        social_worker.join();
        switcher.join();
        g_http.on_request = nullptr;

        CHECK_EQ(scoped.account_id(), std::string("bob"));
        CHECK(auth.has_refresh_token());
        CHECK(root.files.count("accounts/alice/tokens.json") == 0);
        CHECK(root.files.count("accounts/bob/tokens.json") == 1);
        CHECK(root.files["accounts/bob/tokens.json"].find("ref-bob-valid") != std::string::npos);
    }

    // Subcase 3: Multi-threaded TSan stress loop racing xbl_credential() against rapid
    // switch_storage_scope() flips between Alice and Bob.
    {
        g_http = FakeHttp{};
        fake::StoragePort root;
        root.files["accounts/alice/tokens.json"] =
            R"({"msa":{"refresh_token":"ref-alice-0"},"cloud":{"tokens":[]},"regions":[]})";
        root.files["accounts/bob/tokens.json"] =
            R"({"msa":{"refresh_token":"ref-bob-0"},"cloud":{"tokens":[]},"regions":[]})";

        storage::ScopedStoragePort scoped(root, "alice");
        Auth auth(scoped, "tokens.json", {}, fast_sleeper());
        std::atomic<bool> stop{false};

        std::thread social_worker([&] {
            while (!stop.load(std::memory_order_acquire)) {
                (void)auth.xbl_credential();
                std::this_thread::yield();
            }
        });

        for (int i = 0; i < 20; ++i) {
            const std::string target = (i % 2 == 0) ? "bob" : "alice";
            auth.switch_storage_scope([&] { scoped.set_account_id(target); });
            CHECK(auth.has_refresh_token());
        }
        stop.store(true, std::memory_order_release);
        social_worker.join();

        CHECK(root.files["accounts/alice/tokens.json"].find("ref-alice") != std::string::npos);
        CHECK(root.files["accounts/alice/tokens.json"].find("ref-bob") == std::string::npos);
        CHECK(root.files["accounts/bob/tokens.json"].find("ref-bob") != std::string::npos);
        CHECK(root.files["accounts/bob/tokens.json"].find("ref-alice") == std::string::npos);
    }
}

static void test_device_code_poll_transient_errors_still_honor_expiry() {
    use_poll_script({poll_reply(503), poll_reply(503), poll_reply(503), poll_reply(503), poll_reply(503)}, 2);
    fake::StoragePort storage;
    VirtualTimer timer;
    Auth auth(storage, "tokens.json", timer.clock(), timer.sleeper());
    std::string code, message;
    CHECK_EQ(poll_login(auth, code, message), std::string("expired"));
    CHECK(g_http.device_poll_calls <= size_t{2});
    CHECK(timer.slept_ms >= 2000);
}

static void test_device_code_request_transport_failure_is_classified() {
    g_http = FakeHttp{};
    g_http.device_code_status = 0;
    g_http.device_code_error = "Couldn't resolve host name";
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", {}, fast_sleeper());
    std::string code, message;
    CHECK_EQ(poll_login(auth, code, message), std::string("auth_error"));
    CHECK_EQ(code, std::string("network"));
    CHECK(message.find("Check your connection") != std::string::npos);
    CHECK(message.find("resolve") == std::string::npos);
    CHECK_EQ(g_http.device_poll_calls, size_t{0});

    g_http.device_code_status = 400;
    g_http.device_code_error.clear();
    g_http.device_code_error_body =
        R"({"error":"invalid_client","error_description":"secret@example.com raw-body-token"})";
    CHECK_EQ(poll_login(auth, code, message), std::string("auth_error"));
    CHECK_EQ(code, std::string("device_code_failed"));
    CHECK_EQ(message, std::string("Couldn't request a sign-in code (HTTP 400). Check your connection and try again."));
    CHECK(message.find("secret@example.com") == std::string::npos);
    CHECK(message.find("raw-body-token") == std::string::npos);
}

static void test_device_code_oauth_error_classification_and_sanitization() {
    struct ClassifiedCase {
        long status;
        std::string body;
        std::string expected_code;
        std::string expected_message;
    };
    const ClassifiedCase cases[] = {
        {400,
         R"({"error":"authorization_declined","error_description":"alice@example.com declined code ABCD-EFGH"})",
         "authorization_declined",
         "Sign-in was declined on Microsoft (authorization_declined). Try again and approve the request."},
        {400,
         R"({"error":"access_denied","error_description":"alice@example.com denied bearer_secret_99"})",
         "authorization_declined",
         "Sign-in was declined on Microsoft (authorization_declined). Try again and approve the request."},
        {400,
         R"({"error":"bad_verification_code","error_description":"code ABCD-EFGH invalid"})",
         "bad_verification_code",
         "Sign-in code was not recognized (bad_verification_code). Try again with a new code."},
        {400,
         R"({"error":"invalid_grant","error_description":"AADSTS70000 secret_token_xyz"})",
         "invalid_grant",
         "Microsoft rejected the sign-in code (invalid_grant). Try again with a new code."},
        {400,
         R"({"error":"consent_required","error_description":"alice@example.com needs consent"})",
         "consent_required",
         "Additional Microsoft account approval is required (consent_required). Check your account on "
         "microsoft.com and try again."},
        {400,
         R"({"error":"interaction_required","error_description":"alice@example.com needs interaction"})",
         "consent_required",
         "Additional Microsoft account approval is required (consent_required). Check your account on "
         "microsoft.com and try again."},
        {400,
         R"({"error":"unauthorized_client","error_description":"secret_token_xyz"})",
         "oauth_unauthorized_client",
         "Sign-in failed (HTTP 400: unauthorized_client). Check the code and your connection, then try again."},
        {403,
         R"({"error":"custom-err_42","error_description":"secret_token_xyz"})",
         "oauth_custom-err_42",
         "Sign-in failed (HTTP 403: custom-err_42). Check the code and your connection, then try again."},
        // Wire values matching internal control codes must never collide with cancelled/expired/rejected.
        {400,
         R"({"error":"cancelled"})",
         "oauth_cancelled",
         "Sign-in failed (HTTP 400: cancelled). Check the code and your connection, then try again."},
        {400,
         R"({"error":"expired"})",
         "oauth_expired",
         "Sign-in failed (HTTP 400: expired). Check the code and your connection, then try again."},
        {400,
         R"({"error":"rejected"})",
         "oauth_rejected",
         "Sign-in failed (HTTP 400: rejected). Check the code and your connection, then try again."},
        // Unsafe wire "error" strings (emails, URLs, spaces, JWTs, >40 chars) are rejected completely.
        {400,
         R"({"error":"alice@example.com","error_description":"secret_token_xyz"})",
         "oauth_failed",
         "Sign-in failed (HTTP 400). Check the code and your connection, then try again."},
        {400,
         R"({"error":"https://evil.example/cb?tok=secret","error_description":"secret_token_xyz"})",
         "oauth_failed",
         "Sign-in failed (HTTP 400). Check the code and your connection, then try again."},
        {400,
         R"({"error":"invalid grant with space","error_description":"secret_token_xyz"})",
         "oauth_failed",
         "Sign-in failed (HTTP 400). Check the code and your connection, then try again."},
        {400,
         R"({"error":"eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxIn0.sig"})",
         "oauth_failed",
         "Sign-in failed (HTTP 400). Check the code and your connection, then try again."},
        {400,
         std::string(R"({"error":")") + std::string(41, 'x') + R"("})",
         "oauth_failed",
         "Sign-in failed (HTTP 400). Check the code and your connection, then try again."},
        // Non-JSON, empty, and non-string error bodies fall back cleanly to HTTP status only.
        {400,
         "<html><body>400 Bad Request alice@example.com secret_token_xyz</body></html>",
         "oauth_failed",
         "Sign-in failed (HTTP 400). Check the code and your connection, then try again."},
        {401,
         "",
         "oauth_failed",
         "Sign-in failed (HTTP 401). Check the code and your connection, then try again."},
        {400,
         R"({"error":12345,"error_description":"alice@example.com"})",
         "oauth_failed",
         "Sign-in failed (HTTP 400). Check the code and your connection, then try again."},
    };

    for (const auto &c : cases) {
        use_poll_script({poll_reply(c.status, c.body)}, 30);
        CaptureLog logs;
        ports::set_log_port(&logs);
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        XboxAuthClient client(auth);
        auto res = client.sign_in([](const SignInRequest &) {}, {});
        ports::set_log_port(nullptr);

        CHECK(!res.ok());
        CHECK_EQ(res.error().code, c.expected_code);
        CHECK_EQ(res.error().message_key, c.expected_message);
        CHECK(!auth.has_refresh_token());
        CHECK(storage.files.count("tokens.json") == 0);

        const auto check_no_leaks = [](const std::string &text) {
            CHECK(text.find("alice@example.com") == std::string::npos);
            CHECK(text.find("ABCD-EFGH") == std::string::npos);
            CHECK(text.find("secret_token_xyz") == std::string::npos);
            CHECK(text.find("bearer_secret_99") == std::string::npos);
            CHECK(text.find("AADSTS70000") == std::string::npos);
            CHECK(text.find("evil.example") == std::string::npos);
            CHECK(text.find("eyJhbGciOiJIUzI1NiJ9") == std::string::npos);
            CHECK(text.find("<html>") == std::string::npos);
            CHECK(text.find(std::string(41, 'x')) == std::string::npos);
        };
        check_no_leaks(res.error().message_key);
        for (const auto &line : logs.lines) check_no_leaks(line);
    }

    // Device-code endpoint HTTP 400 also propagates cleanly through XboxAuthClient::sign_in().
    {
        g_http = FakeHttp{};
        g_http.device_code_status = 400;
        g_http.device_code_error_body = R"({"error":"invalid_client","error_description":"alice@example.com"})";
        CaptureLog logs;
        ports::set_log_port(&logs);
        fake::StoragePort storage;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        XboxAuthClient client(auth);
        auto res = client.sign_in([](const SignInRequest &) {}, {});
        ports::set_log_port(nullptr);

        CHECK(!res.ok());
        CHECK_EQ(res.error().code, std::string("device_code_failed"));
        CHECK_EQ(res.error().message_key,
                 std::string("Couldn't request a sign-in code (HTTP 400). Check your connection and try again."));
        CHECK(res.error().message_key.find("alice@example.com") == std::string::npos);
        for (const auto &line : logs.lines)
            CHECK(line.find("alice@example.com") == std::string::npos);
    }
}

static void test_save_locked_storage_write_failure_is_classified_without_path_leak() {
    struct FailingSaveStoragePort : fake::StoragePort {
        bool fail_save = true;
        Result<void> save(const std::string &key, const std::string &value) override {
            if (fail_save) {
                return Result<void>::failure(
                    {"storage.write",
                     "/data/user/0/org.openxcloud/files/accounts/alice/tokens.json: ENOSPC"});
            }
            return fake::StoragePort::save(key, value);
        }
    };

    const auto check_no_path_or_secret = [](const std::string &text) {
        CHECK(text.find("/data/user") == std::string::npos);
        CHECK(text.find("org.openxcloud") == std::string::npos);
        CHECK(text.find("alice") == std::string::npos);
        CHECK(text.find("tokens.json") == std::string::npos);
        CHECK(text.find("ENOSPC") == std::string::npos);
        CHECK(text.find("ref1") == std::string::npos);
        CHECK(text.find("ref2") == std::string::npos);
    };

    // 1. Initial sign-in storage write failure surfaces storage_write_failed and cleans up memory.
    {
        g_http = FakeHttp{};
        FailingSaveStoragePort storage;
        storage.fail_save = true;
        CaptureLog logs;
        ports::set_log_port(&logs);
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        XboxAuthClient client(auth);
        auto res = client.sign_in([](const SignInRequest &) {}, {});
        ports::set_log_port(nullptr);

        CHECK(!res.ok());
        CHECK_EQ(res.error().code, std::string("storage_write_failed"));
        CHECK_EQ(res.error().message_key,
                 std::string("Couldn't save your sign-in session (storage_write_failed). Check available "
                             "storage and try again."));
        CHECK(!auth.has_refresh_token());
        check_no_path_or_secret(res.error().message_key);
        for (const auto &line : logs.lines) check_no_path_or_secret(line);
    }

    // 2. Session restore and profile refresh also preserve storage_write_failed cleanly.
    {
        g_http = FakeHttp{};
        FailingSaveStoragePort storage;
        storage.files["tokens.json"] =
            R"({"msa":{"refresh_token":"ref-init"},"cloud":{"tokens":[]},"regions":[]})";
        storage.fail_save = true;
        Auth auth(storage, "tokens.json", {}, fast_sleeper());
        XboxAuthClient client(auth);

        auto restored = client.restore_session();
        CHECK(!restored.ok());
        CHECK_EQ(restored.error().code, std::string("storage_write_failed"));
        CHECK_EQ(restored.error().message_key,
                 std::string("Couldn't save your sign-in session (storage_write_failed). Check available "
                             "storage and try again."));
        check_no_path_or_secret(restored.error().message_key);

        auto prof = client.profile();
        CHECK(!prof.ok());
        CHECK_EQ(prof.error().code, std::string("storage_write_failed"));
        CHECK_EQ(prof.error().message_key,
                 std::string("Couldn't save your sign-in session (storage_write_failed). Check available "
                             "storage and try again."));
        check_no_path_or_secret(prof.error().message_key);
    }

    // 3. Allowlisted structured storage error codes map to distinct non-secret tags without path leaks.
    {
        struct Case {
            const char *storage_code;
            const char *expected_code;
            const char *expected_msg;
        };
        const Case cases[] = {
            {"storage.invalid_key", "storage_write_failed:invalid_key",
             "Couldn't save your sign-in session (storage_write_failed:invalid_key). Restart the app and try again."},
            {"storage.write_failed.enospc", "storage_write_failed:enospc",
             "Couldn't save your sign-in session (storage_write_failed:enospc). Check available storage and try again."},
            {"storage.write_failed.eacces", "storage_write_failed:eacces",
             "Couldn't save your sign-in session (storage_write_failed:eacces). Check available storage and try again."},
            {"storage.write_failed.symlink", "storage_write_failed:symlink",
             "Couldn't save your sign-in session (storage_write_failed:symlink). Check available storage and try again."},
            {"storage.write_failed./secret/path", "storage_write_failed",
             "Couldn't save your sign-in session (storage_write_failed). Check available storage and try again."},
        };
        class CustomCodeStorage : public fake::StoragePort {
        public:
            std::string code;
            Result<void> save(const std::string &, const std::string &) override {
                return Result<void>::failure(
                    {code, "/data/user/0/org.openxcloud/files/accounts/alice/tokens.json"});
            }
        };
        for (const auto &c : cases) {
            g_http = FakeHttp{};
            CustomCodeStorage storage;
            storage.code = c.storage_code;
            CaptureLog logs;
            ports::set_log_port(&logs);
            Auth auth(storage, "tokens.json", {}, fast_sleeper());
            XboxAuthClient client(auth);
            auto res = client.sign_in([](const SignInRequest &) {}, {});
            ports::set_log_port(nullptr);

            CHECK(!res.ok());
            CHECK_EQ(res.error().code, std::string(c.expected_code));
            CHECK_EQ(res.error().message_key, std::string(c.expected_msg));
            CHECK(res.error().message_key.find("/secret/path") == std::string::npos);
            check_no_path_or_secret(res.error().message_key);
            for (const auto &line : logs.lines) {
                check_no_path_or_secret(line);
                CHECK(line.find("/secret/path") == std::string::npos);
            }
        }
    }
}

static void test_sign_in_transport_failure_classification() {
    CHECK_EQ(classify_sign_in_transport_failure(0, "Timeout was reached").code, std::string("timeout"));
    CHECK_EQ(classify_sign_in_transport_failure(0, "Operation timed out after 30000 ms").code, std::string("timeout"));
    CHECK_EQ(classify_sign_in_transport_failure(0, "SSL connect error").code, std::string("tls_error"));
    CHECK_EQ(classify_sign_in_transport_failure(0, "Couldn't resolve host name").code, std::string("network"));
    CHECK_EQ(classify_sign_in_transport_failure(0, "").code, std::string("network"));
    CHECK_EQ(classify_sign_in_transport_failure(503, "").code, std::string("service_unavailable"));
}

static void test_all_expired_cloud_falls_back_to_remote_play_on_transient_error() {
    double fake_now = 1700000000.0;
    auto clock = [&] { return fake_now; };
    fake::StoragePort storage;
    storage.files["tokens.json"] =
        R"({"msa":{"refresh_token":"ref-init"},"cloud":{"tokens":[)"
        R"({"offering":"xgpuweb","gsToken":"primary-expired","baseUri":"https://weu.example","region":"weu","expires":1699999990},)"
        R"({"offering":"xgpuwebf2p","gsToken":"secondary-expired","baseUri":"https://weu.example","region":"weu","expires":1699999995})"
        R"(]},"xhome":{"gsToken":"xhome-valid","baseUri":"https://weu.xhome.example","region":"weu","expires":1700003600},"regions":["weu"]})";

    Auth auth(storage, "tokens.json", clock, fast_sleeper());
    g_http = FakeHttp{};
    g_http.cloud_login_override_status = 500;
    g_http.cloud_login_override_body = "upstream error";

    XboxAuthClient client(auth);
    auto session = client.restore_session();
    CHECK(session.ok());
    CHECK_EQ(session->token.value, std::string("xhome-valid"));
    CHECK(!auth.cloud_available());
    CHECK(!auth.cloud_region_unavailable());
    // Must not re-run cloud login a second time via restore_session() -> cloud().
    CHECK_EQ(g_http.cloud_login_calls.size(), size_t{2});
    const json saved = json::parse(storage.files["tokens.json"], nullptr, false);
    CHECK(saved.is_object());
    if (saved.is_object()) {
        CHECK(saved["cloud"]["tokens"].is_array());
        CHECK_EQ(saved["cloud"]["tokens"].size(), size_t{0});
    }
}

static void test_prune_expired_cloud_entries_preserves_valid_tokens() {
    // Subcase A: expired primary + valid secondary -> prune primary, promote secondary.
    {
        double fake_now = 1700000000.0;
        auto clock = [&] { return fake_now; };
        fake::StoragePort storage;
        storage.files["tokens.json"] =
            R"({"msa":{"refresh_token":"ref-init"},"cloud":{"tokens":[)"
            R"({"offering":"xgpuweb","gsToken":"primary-expired","baseUri":"https://weu.example","region":"weu","expires":1699999990},)"
            R"({"offering":"xgpuwebf2p","gsToken":"secondary-valid","baseUri":"https://weu.example","region":"weu","expires":1700003600})"
            R"(]},"xhome":{"gsToken":"xhome-valid","baseUri":"https://weu.xhome.example","region":"weu","expires":1700003600},"regions":["weu"]})";

        Auth auth(storage, "tokens.json", clock, fast_sleeper());
        g_http = FakeHttp{};
        g_http.cloud_login_override_status = 500;
        g_http.cloud_login_override_body = "upstream error";

        const CloudToken c = auth.cloud();
        CHECK(!g_http.cloud_login_calls.empty());
        CHECK_EQ(c.gs_token, std::string("secondary-valid"));
        CHECK(auth.cloud_available());
        const auto tokens = auth.cloud_tokens();
        CHECK_EQ(tokens.size(), size_t{1});
        CHECK_EQ(tokens[0].gs_token, std::string("secondary-valid"));
    }

    // Subcase B: valid primary + actually-expired secondary -> prune secondary, keep primary.
    {
        double fake_now = 1700000000.0;
        auto clock = [&] { return fake_now; };
        fake::StoragePort storage;
        storage.files["tokens.json"] =
            R"({"msa":{"refresh_token":"ref-init"},"cloud":{"tokens":[)"
            R"({"offering":"xgpuweb","gsToken":"primary-valid","baseUri":"https://weu.example","region":"weu","expires":1700003600},)"
            R"({"offering":"xgpuwebf2p","gsToken":"secondary-expired","baseUri":"https://weu.example","region":"weu","expires":1699999990})"
            R"(]},"xhome":{"gsToken":"xhome-valid","baseUri":"https://weu.xhome.example","region":"weu","expires":1700003600},"regions":["weu"]})";

        Auth auth(storage, "tokens.json", clock, fast_sleeper());
        g_http = FakeHttp{};
        g_http.cloud_login_override_status = 500;
        g_http.cloud_login_override_body = "upstream error";

        const auto tokens = auth.cloud_tokens();
        CHECK(!g_http.cloud_login_calls.empty());
        CHECK_EQ(tokens.size(), size_t{1});
        CHECK_EQ(tokens[0].gs_token, std::string("primary-valid"));
        CHECK(auth.cloud_available());
    }

    // Subcase C: token expiring mid-request is pruned using post-HTTP clock.
    {
        double fake_now = 1700000000.0;
        auto clock = [&] { return fake_now; };
        fake::StoragePort storage;
        storage.files["tokens.json"] =
            R"({"msa":{"refresh_token":"ref-init"},"cloud":{"tokens":[)"
            R"({"offering":"xgpuweb","gsToken":"primary-mid-expiry","baseUri":"https://weu.example","region":"weu","expires":1700000050})"
            R"(]},"xhome":{"gsToken":"xhome-valid","baseUri":"https://weu.xhome.example","region":"weu","expires":1700003600},"regions":["weu"]})";

        Auth auth(storage, "tokens.json", clock, fast_sleeper());
        g_http = FakeHttp{};
        g_http.cloud_login_override_status = 500;
        g_http.cloud_login_override_body = "upstream error";
        g_http.on_request = [&](const std::string &url) {
            if (url == "https://xgpuweb.gssv-play-prod.xboxlive.com/v2/login/user")
                fake_now = 1700000100.0;
        };

        bool threw_failed = false;
        try {
            (void)auth.cloud();
        } catch (const Auth::AuthError &e) {
            threw_failed = (e.code == "cloud_failed");
        }
        g_http.on_request = nullptr;
        CHECK(threw_failed);
        CHECK(!auth.cloud_available());
    }
}

static void test_cooldown_resets_on_region_and_bypass_changes() {
    double fake_now = 1700000000.0;
    auto clock = [&] { return fake_now; };
    g_http = FakeHttp{};
    g_http.cloud_login_override_status = 403;
    g_http.cloud_login_override_body = R"({"code":"InvalidCountry"})";
    fake::StoragePort storage;
    Auth auth(storage, "tokens.json", clock, fast_sleeper());
    std::string error;
    CHECK(login_auth(auth, error));
    CHECK(auth.cloud_region_unavailable());

    // set_region_bypass() resets cooldown and allows immediate retry.
    g_http.cloud_login_override_status = 0;
    g_http.cloud_login_override_body.clear();
    g_http.cloud_login_calls.clear();
    auth.set_region_bypass("us");
    CHECK(!auth.cloud_region_unavailable());
    auth.ensure_session();
    CHECK(!g_http.cloud_login_calls.empty());
    CHECK(auth.cloud_available());

    // Trigger denial again, then verify set_preferred_region() resets cooldown immediately.
    g_http.cloud_login_override_status = 403;
    g_http.cloud_login_override_body = R"({"code":"InvalidCountry"})";
    auth.set_preferred_region("weu");
    bool threw_region = false;
    try {
        (void)auth.cloud();
    } catch (const Auth::AuthError &e) {
        threw_region = (e.code == "cloud_region_unavailable");
    }
    CHECK(threw_region);
    CHECK(auth.cloud_region_unavailable());

    g_http.cloud_login_override_status = 0;
    g_http.cloud_login_override_body.clear();
    g_http.cloud_login_calls.clear();
    auth.set_preferred_region("eus");
    CHECK(!auth.cloud_region_unavailable());
    auth.ensure_session();
    CHECK(!g_http.cloud_login_calls.empty());
    CHECK(auth.cloud_available());
}

static void test_retarget_storage_scope_preserves_live_session_and_region_denial() {
    // Same-account slot migration ("default" -> "modern") must preserve live non-persisted
    // Auth state (cloud_region_unavailable(), cached xbl_credential()) with zero extra HTTP
    // requests, while directing subsequent storage writes/deletes to the migrated slot.
    double fake_now = 1700000000.0;
    auto clock = [&] { return fake_now; };
    g_http = FakeHttp{};
    g_http.cloud_login_override_status = 403;
    g_http.cloud_login_override_body = R"({"code":"InvalidCountry"})";

    fake::StoragePort root;
    storage::ScopedStoragePort scoped(root, storage::kLegacyDefaultAccountId);
    Auth auth(scoped, "tokens.json", clock, fast_sleeper());
    XboxAuthClient client(auth);

    auto signed_in = client.sign_in([](const SignInRequest &) {}, {});
    CHECK(signed_in.ok());
    auto prof = client.profile();
    CHECK(prof.ok());
    CHECK(!client.cloud_available());
    CHECK(client.cloud_region_unavailable());

    const size_t requests_before = g_http.requests.size();
    AccountRoster roster;
    storage::AccountRosterStore::ActiveProfileCommitResult commit_res;
    client.retarget_storage_scope([&] {
        commit_res = storage::AccountRosterStore::commit_active_account_profile(
            root, roster, scoped.account_id(), prof->gamertag, prof->display_name, 1700000000);
        if (commit_res.committed && commit_res.slot_changed) {
            scoped.set_account_id(commit_res.final_id);
        }
    });

    CHECK(commit_res.committed);
    CHECK(commit_res.slot_changed);
    CHECK(scoped.account_id() != storage::kLegacyDefaultAccountId);
    CHECK(!client.cloud_available());
    CHECK(client.cloud_region_unavailable());

    auto cred = client.xbl_credential();
    CHECK(cred.ok());
    CHECK(cred->valid());
    CHECK_EQ(g_http.requests.size(), requests_before);

    // Tokens were migrated to the new slot and purged from "default".
    auto old_tok = root.load("accounts/default/tokens.json");
    CHECK(old_tok && !old_tok->has_value());
    auto new_tok = root.load("accounts/" + scoped.account_id() + "/tokens.json");
    CHECK(new_tok && new_tok->has_value());
}

int main() {
    test_retarget_storage_scope_preserves_live_session_and_region_denial();
    test_valid_profile_and_malformed_settings();
    test_malformed_xsts_does_not_fail_profile();
    test_samsung_cloud_login_headers_and_transport();
    test_samsung_cloud_login_http_error_fallback();
    test_samsung_region_bypass_headers();
    test_samsung_cse_probe_and_clean_fallback();
    test_legacy_cse_tokens_default_to_system_tls();
    test_samsung_stale_token_reconciliation_and_diagnostics();
    test_nonfinite_and_huge_device_code_numbers();
    test_remote_play_only_login_with_numeric_string_duration();
    test_auth_reload_switches_scoped_accounts();
    test_preferred_region_wins_when_default_is_listed_first();
    test_region_bypass_default_off_has_no_header();
    test_region_bypass_unlocks_cloud_after_region_denial();
    test_region_bypass_header_scope_and_country_switch();
    test_region_bypass_defers_until_last_session_ends();
    test_region_bypass_deferred_after_cloud_denial();
    test_region_bypass_all_settings_codes_send_ip();
    test_region_bypass_deferred_header_survives_active_session();
    test_region_bypass_unknown_and_off_send_no_header();
    test_region_bypass_persistence_across_restart();
    test_region_bypass_scoped_accounts_stay_isolated();
    test_ui_getters_do_not_block_during_http_refresh();
    test_sign_out_during_http_refresh_is_not_overwritten();
    test_ambiguous_403_does_not_latch_and_denial_retries_after_cooldown();
    test_secondary_cloud_token_expiry_and_cache_preservation();
    test_all_expired_cloud_falls_back_to_remote_play_on_transient_error();
    test_prune_expired_cloud_entries_preserves_valid_tokens();
    test_cooldown_resets_on_region_and_bypass_changes();
    test_device_code_interval_zero_clamped_to_one_second();
    test_sign_in_transport_failure_classification();
    test_device_code_request_transport_failure_is_classified();
    test_device_code_oauth_error_classification_and_sanitization();
    test_save_locked_storage_write_failure_is_classified_without_path_leak();
    test_device_code_poll_tolerates_transient_errors_and_resets_on_pending();
    test_device_code_poll_fails_cleanly_after_six_consecutive_transient_errors();
    test_device_code_poll_non_transient_errors_fail_immediately();
    test_device_code_missing_refresh_token_fails_fast();
    test_switch_storage_scope_serializes_concurrent_refresh();
    test_device_code_poll_transient_errors_still_honor_expiry();
    printf("auth: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
