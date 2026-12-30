#include "auth.hpp"


#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <thread>

#include "http.hpp"
#include "xbox_protocol.hpp"
#include "ports/log_port.hpp"

namespace xs {
namespace {

// Public client ID used by xal-node / Greenlight; fine for now, the app should get its own.
const char *kDefaultClientId = "1f907974-e22b-4810-a9de-d9647380c97e";

// $XS_CLIENT_ID overrides the client ID (for testing other app registrations).
const char *client_id() {
    static const char *id = getenv("XS_CLIENT_ID") ? getenv("XS_CLIENT_ID") : kDefaultClientId;
    return id;
}
const char *kScope = "xboxlive.signin openid profile offline_access";
const char *kMsaToken = "https://login.microsoftonline.com/consumers/oauth2/v2.0/token";
const char *kLptScope = "service::http://Passport.NET/purpose::PURPOSE_XBOX_CLOUD_CONSOLE_TRANSFER_TOKEN";

// Order of preference per PROTOCOL.md §1.3: Game Pass Ultimate cloud streaming, then F2P/owned cloud titles.
const char *kOfferings[] = {"xgpuweb", "xgpuwebf2p"};

// Fixed region-lock bypass exit IPs for the cloud offering login only.
struct RegionBypassIp {
    const char *code;
    const char *ip;
};
constexpr RegionBypassIp kRegionBypassIps[] = {
    {"br", "169.150.198.66"}, {"jp", "138.199.21.239"}, {"kr", "121.125.60.151"},
    {"pl", "45.134.212.66"},  {"us", "143.244.47.65"},
};

std::string normalize_region_bypass(const std::string &code) {
    for (const auto &entry : kRegionBypassIps)
        if (code == entry.code) return entry.code;
    return "off";
}

const char *region_bypass_ip(const std::string &code) {
    for (const auto &entry : kRegionBypassIps)
        if (code == entry.code) return entry.ip;
    return nullptr;
}

const Headers kXblHeaders = {{"x-xbl-contract-version", "1"},
                             {"Origin", "https://www.xbox.com"},
                             {"Referer", "https://www.xbox.com/"}};

double now() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

// Payload of a JWT (base64url JSON); null if malformed. Not verified: only used for display.
json jwt_claims(const std::string &jwt) {
    size_t a = jwt.find('.'), b = jwt.find('.', a + 1);
    if (a == std::string::npos || b == std::string::npos) return nullptr;
    std::string in = jwt.substr(a + 1, b - a - 1), out;
    int val = 0, bits = 0;
    for (char c : in) {
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26
              : c >= '0' && c <= '9' ? c - '0' + 52 : c == '-' || c == '+' ? 62 : c == '_' || c == '/' ? 63 : -1;
        if (d < 0) break;
        val = (val << 6) | d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((val >> bits) & 0xFF);
        }
    }
    return json::parse(out, nullptr, false);
}

[[noreturn]] void fail(const std::string &what, const Response &r) {
    std::string detail;
    if (!r.error.empty()) {
        detail = http::sanitize_transport_error(r.error);
        if (detail.empty()) detail = "http.transport";
    } else {
        detail = r.body.substr(0, 300);
    }
    throw std::runtime_error(what + " failed (" + std::to_string(r.status) + "): " + detail);
}

constexpr int kMaxTransientPollErrors = 5;

bool is_transient_status(long status) { return status == 0 || status >= 500; }

[[noreturn]] void throw_sign_in_transport_failure(const char *what, const Response &r) {
    const XboxAuthFailure failure = classify_sign_in_transport_failure(r.status, r.error);
    LOGW("auth", "%s failed (HTTP %ld): %s", what, r.status, failure.code.c_str());
    throw Auth::AuthError(failure.code, failure.message);
}

[[noreturn]] void throw_xsts_failure(const char *what, const Response &r) {
    const json body = r.json_body();
    const uint64_t xerr = parse_xsts_xerr(body);
    const XboxAuthFailure failure = classify_xsts_failure(r.status, body, r.error);
    std::string message = failure.message;
    if (r.status == 0 && !r.error.empty()) {
        const std::string detail = http::sanitize_transport_error(r.error);
        if (!detail.empty()) message += " (" + detail + ")";
    }
    LOGW("auth", "%s failed (HTTP %ld, XErr %llu): %s", what, r.status,
         static_cast<unsigned long long>(xerr), failure.code.c_str());
    throw Auth::AuthError(failure.code, message);
}

std::string trim_slash(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

std::string json_string(const json &j, const char *key) {
    if (!j.is_object()) return "";
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : "";
}

bool json_bool(const json &j, const char *key, bool fallback = false) {
    if (!j.is_object()) return fallback;
    auto it = j.find(key);
    return it != j.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

// Tolerates finite numbers and numeric strings; never throws on unexpected wire types.
double json_seconds(const json &j, const char *key, double fallback = 0) {
    if (!j.is_object()) return fallback;
    auto it = j.find(key);
    if (it == j.end()) return fallback;
    if (it->is_number()) {
        const double value = it->get<double>();
        return std::isfinite(value) ? value : fallback;
    }
    if (it->is_string()) {
        try {
            const std::string s = it->get<std::string>();
            size_t used = 0;
            const double value = std::stod(s, &used);
            if (used == s.size() && std::isfinite(value)) return value;
        } catch (...) {
        }
    }
    return fallback;
}

// Clamp before converting so non-finite or huge values cannot trigger UB in the cast.
int json_seconds_int(const json &j, const char *key, int fallback, int min_value, int max_value) {
    const double value = json_seconds(j, key, fallback);
    if (!std::isfinite(value)) return fallback;
    return static_cast<int>(std::clamp(value, static_cast<double>(min_value),
                                       static_cast<double>(max_value)));
}

std::string lower_host_part(const std::string &uri) {
    const size_t scheme = uri.find("://");
    const size_t start = scheme == std::string::npos ? 0 : scheme + 3;
    size_t end = uri.find_first_of("/?#", start);
    if (end == std::string::npos) end = uri.size();
    std::string host = uri.substr(start, end - start);
    std::transform(host.begin(), host.end(), host.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return host;
}

bool is_samsung_cse_base_uri(const std::string &base_uri) {
    const std::string host = lower_host_part(base_uri);
    return host.find(".cse.") != std::string::npos ||
           host.find("samsung-cse.") != std::string::npos;
}

bool parse_offering_login_response(const Response &h, const std::string &offering,
                                   const std::string &preferred_region, double now_ts,
                                   std::vector<std::string> &regions_out, CloudToken &out,
                                   std::string &err) {
    const json body = h.json_body();
    if (!body.is_object()) {
        err = offering + " login: response is not JSON";
        return false;
    }
    const std::string gs = json_string(body, "gsToken");
    const json *regions = nullptr;
    if (auto settings = body.find("offeringSettings");
        settings != body.end() && settings->is_object()) {
        if (auto list = settings->find("regions"); list != settings->end() && list->is_array())
            regions = &*list;
    }
    std::string base, region;
    if (regions) {
        std::string pref_base, pref_name;
        bool have_default = false;
        bool offering_had_cse = false;
        for (const auto &r : *regions) {
            if (!r.is_object()) continue;
            const std::string name = json_string(r, "name");
            if (!name.empty() &&
                std::find(regions_out.begin(), regions_out.end(), name) == regions_out.end())
                regions_out.push_back(name);
            const std::string bu = json_string(r, "baseUri");
            if (bu.empty()) continue;
            if (is_samsung_cse_base_uri(bu)) offering_had_cse = true;
            if (!preferred_region.empty() && name == preferred_region) {
                pref_base = bu;
                pref_name = name;
            }
            // Keep scanning after isDefault: a preferred_region listed later must still win.
            const bool is_default = json_bool(r, "isDefault");
            if (!have_default && (region.empty() || is_default)) {
                base = bu;
                region = name;
                have_default = is_default;
            }
        }
        if (!pref_base.empty()) {
            if ((is_samsung_cse_base_uri(base) || offering_had_cse) &&
                !is_samsung_cse_base_uri(pref_base)) {
                LOGI("auth",
                     "%s preferred region %s overrides Samsung CSE endpoint; using standard regional GSSV",
                     offering.c_str(), pref_name.c_str());
            }
            base = pref_base;
            region = pref_name;
            LOGI("auth", "Preferred xCloud region %s selected", region.c_str());
        }
    }
    if (gs.empty() || base.empty()) {
        err = offering + " login: missing gsToken or region baseUri";
        return false;
    }
    out.offering = offering;
    out.gs_token = gs;
    out.base_uri = trim_slash(base);
    out.region = region;
    out.expires = now_ts + json_seconds(body, "durationInSeconds", 0);
    out.prefer_system_tls = false;
    return true;
}

// A real HTTP response from the Samsung CSE host proves TLS/mTLS reached the service; 0 is a
// transport failure and 401/403 are mTLS edge denials.
bool samsung_cse_probe_reachable(long status) {
    return status >= 200 && status < 500 && status != 401 && status != 403;
}

}  // namespace

Auth::Auth(ports::StoragePort &storage, std::string token_key, Clock clock)
    : clock_(std::move(clock)), storage_(storage), token_key_(std::move(token_key)) {
    std::lock_guard<std::mutex> lock(mutex_);
    load_locked();
    applied_region_ = preferred_region_;
}

double Auth::current_time() const {
    return clock_ ? clock_() : now();
}

void Auth::reconcile_samsung_cloud_tokens_locked() {
    if (cloud_.empty() || samsung_tv_identity().active) return;
    bool has_samsung_cse = false;
    for (const auto &token : cloud_) {
        if (token.prefer_system_tls || is_samsung_cse_base_uri(token.base_uri)) {
            has_samsung_cse = true;
            break;
        }
    }
    if (has_samsung_cse) {
        cloud_.clear();
        LOGI("auth", "Discarded cached Samsung CSE cloud tokens because Samsung identity is inactive");
    }
}

bool Auth::needs_byo_mtls_refresh_locked() const {
    if (byo_mtls_refresh_attempted_ || active_sessions_ > 0) return false;
    if (!samsung_tv_identity().active || !http::has_client_cert()) return false;
    if (cloud_.empty()) return false;
    for (const auto &token : cloud_) {
        if (!token.prefer_system_tls) return true;
    }
    return false;
}

bool Auth::cloud_valid_locked(double now_ts) const {
    if (cloud_.empty()) return false;
    const bool samsung_active = samsung_tv_identity().active;
    for (const auto &token : cloud_) {
        if (token.gs_token.empty() || token.expires < now_ts + 300) return false;
        if (!samsung_active && (token.prefer_system_tls || is_samsung_cse_base_uri(token.base_uri)))
            return false;
    }
    if (needs_byo_mtls_refresh_locked()) return false;
    return true;
}

void Auth::prune_expired_cloud_locked(double now_ts) {
    cloud_.erase(std::remove_if(cloud_.begin(), cloud_.end(),
                                [now_ts](const CloudToken &token) {
                                    return token.gs_token.empty() || token.expires <= now_ts;
                                }),
                 cloud_.end());
}

bool Auth::cloud_denial_active_locked(double now_ts) const {
    return cloud_unavailable_ && now_ts < cloud_unavailable_until_;
}

void Auth::load_locked() {
    auto loaded = storage_.load(token_key_);
    if (!loaded || !loaded->has_value()) return;
    json j = json::parse(**loaded, nullptr, false);
    if (!j.is_object()) return;
    refresh_token_ = "";
    if (auto msa = j.find("msa"); msa != j.end() && msa->is_object())
        refresh_token_ = json_string(*msa, "refresh_token");
    if (auto xh = j.find("xhome"); xh != j.end() && xh->is_object()) {
        xhome_ = {json_string(*xh, "gsToken"), json_string(*xh, "baseUri"), json_string(*xh, "region"),
                  json_seconds(*xh, "expires")};
    } else {
        xhome_ = {};
    }
    cloud_.clear();
    if (auto cloud = j.find("cloud"); cloud != j.end() && cloud->is_object()) {
        if (auto tokens = cloud->find("tokens"); tokens != cloud->end() && tokens->is_array()) {
            for (const auto &t : *tokens) {
                if (!t.is_object()) continue;
                CloudToken ct{json_string(t, "offering"), json_string(t, "gsToken"), json_string(t, "baseUri"),
                              json_string(t, "region"), json_seconds(t, "expires")};
                const auto saved_tls = t.find("prefer_system_tls");
                if (saved_tls != t.end() && saved_tls->is_boolean()) {
                    ct.prefer_system_tls = saved_tls->get<bool>();
                } else {
                    // Legacy v1.4.2 tokens omitted the flag; Samsung CSE hosts need system TLS.
                    ct.prefer_system_tls = is_samsung_cse_base_uri(ct.base_uri);
                }
                if (!ct.gs_token.empty()) cloud_.push_back(std::move(ct));
            }
        }
    }
    regions_.clear();
    if (auto regions = j.find("regions"); regions != j.end() && regions->is_array()) {
        for (const auto &r : *regions)
            if (r.is_string() && !r.get<std::string>().empty()) regions_.push_back(r.get<std::string>());
    }
    if (regions_.empty())
        for (const auto &c : cloud_)
            if (!c.region.empty()) regions_.push_back(c.region);
    preferred_region_ = json_string(j, "preferred_region");
    region_bypass_ = normalize_region_bypass(json_string(j, "region_bypass"));
    applied_region_bypass_ = region_bypass_;
    cloud_unavailable_ = false;
    cloud_unavailable_until_ = 0;
    last_cloud_denied_ = false;
    last_cloud_error_.clear();
    byo_mtls_refresh_attempted_ = false;
    reconcile_samsung_cloud_tokens_locked();
}

// Persist atomically (temp file + fsync + rename) with mode 0600: the refresh token rotates on
// every MSA refresh, and a torn write would lose the account sign-in.
void Auth::save_locked() {
    json j = {{"msa", {{"refresh_token", refresh_token_}}}, {"cloud", {{"tokens", json::array()}}}};
    for (const auto &c : cloud_) {
        j["cloud"]["tokens"].push_back({{"offering", c.offering},
                                        {"gsToken", c.gs_token},
                                        {"baseUri", c.base_uri},
                                        {"region", c.region},
                                        {"expires", c.expires},
                                        {"prefer_system_tls", c.prefer_system_tls}});
    }
    if (!xhome_.gs_token.empty()) {
        j["xhome"] = {{"gsToken", xhome_.gs_token}, {"baseUri", xhome_.base_uri},
                      {"region", xhome_.region}, {"expires", xhome_.expires}};
    }
    j["regions"] = regions_;
    j["preferred_region"] = preferred_region_;
    j["region_bypass"] = applied_region_bypass_;
    auto saved = storage_.save(token_key_, j.dump(2));
    if (!saved) throw std::runtime_error("Can't write " + token_key_ + ": " + saved.error().message_key);
}

void Auth::clear_tokens_locked(bool clear_regions) {
    refresh_token_.clear();
    msa_access_.clear();
    msa_access_expires_ = 0;
    xbl_user_token_.clear();
    xbl_user_token_expires_ = 0;
    gssv_xsts_.clear();
    gssv_xsts_expires_ = 0;
    xbl_xuid_.clear();
    xbl_uhs_.clear();
    xbl_xsts_.clear();
    xbl_xsts_expires_ = 0;
    id_claims_ = json();
    cloud_.clear();
    if (clear_regions) regions_.clear();
    xhome_ = {};
    cloud_unavailable_ = false;
    cloud_unavailable_until_ = 0;
    last_cloud_denied_ = false;
    last_cloud_error_.clear();
    byo_mtls_refresh_attempted_ = false;
}

void Auth::merge_regions_locked(const std::vector<std::string> &discovered) {
    for (const auto &name : discovered) {
        if (!name.empty() && std::find(regions_.begin(), regions_.end(), name) == regions_.end())
            regions_.push_back(name);
    }
}

bool Auth::has_refresh_token() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !refresh_token_.empty();
}

void Auth::login(const CodeCallback &on_code, const CancelCheck &cancelled) {
    auto r = http::post_form("https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode",
                             {{"client_id", client_id()}, {"scope", kScope}});
    if (!r.ok()) {
        if (is_transient_status(r.status)) throw_sign_in_transport_failure("Device code request", r);
        fail("Device code request", r);
    }
    const json dc = r.json_body();
    if (!dc.is_object()) fail("Device code request", r);
    const int expires_in = json_seconds_int(dc, "expires_in", 900, 1, 86400);
    const std::string verification_uri = json_string(dc, "verification_uri");
    const std::string user_code = json_string(dc, "user_code");
    const std::string device_code = json_string(dc, "device_code");
    if (device_code.empty()) fail("Device code request", r);
    on_code(verification_uri.empty() ? "https://www.microsoft.com/link" : verification_uri, user_code, expires_in);

    // Clamp to at least 1s so interval=0 cannot spin without sleeping or skip cancellation checks.
    int interval = json_seconds_int(dc, "interval", 5, 1, 60);
    double deadline = now() + expires_in;
    int transient_errors = 0;
    while (now() < deadline) {
        // Sleep in short steps so a cancel is noticed quickly.
        for (int i = 0; i < interval * 5; i++) {
            if (cancelled && cancelled()) throw Cancelled();
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        auto t = http::post_form(kMsaToken, {{"grant_type", "urn:ietf:params:oauth:grant-type:device_code"},
                                             {"client_id", client_id()},
                                             {"device_code", device_code}});
        const json tok = t.json_body();
        if (t.ok()) {
            if (!tok.is_object()) fail("Sign-in", t);
            std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
            uint64_t epoch = 0;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                ++session_epoch_;
                ++cloud_config_epoch_;
                epoch = session_epoch_;
                clear_tokens_locked(false);
                refresh_token_ = json_string(tok, "refresh_token");
                msa_access_ = json_string(tok, "access_token");
                msa_access_expires_ = msa_access_.empty() ? 0 : current_time() + json_seconds(tok, "expires_in", 3600);
                if (const auto id_token = tok.find("id_token"); id_token != tok.end() && id_token->is_string())
                    id_claims_ = jwt_claims(id_token->get<std::string>());
            }
            try {
                ensure_session();
            } catch (...) {
                // A failed initial sign-in must not leave a token file that traps every launch.
                std::lock_guard<std::mutex> lock(mutex_);
                if (session_epoch_ == epoch) {
                    ++session_epoch_;
                    ++cloud_config_epoch_;
                    clear_tokens_locked(false);
                    if (!storage_.remove(token_key_))
                        LOGW("auth", "Could not delete %s after failed sign-in", token_key_.c_str());
                }
                throw;
            }
            return;
        }
        const std::string err = json_string(tok, "error");
        if (err == "slow_down") {
            transient_errors = 0;
            interval += 5;
        } else if (err == "authorization_pending") {
            transient_errors = 0;
        } else if (is_transient_status(t.status)) {
            // The user may be in the browser entering the code; keep polling through short network drops.
            if (++transient_errors > kMaxTransientPollErrors) throw_sign_in_transport_failure("Sign-in", t);
            LOGW("auth", "Device-code poll transient failure %d/%d (HTTP %ld)", transient_errors,
                 kMaxTransientPollErrors, t.status);
        } else {
            fail("Sign-in", t);
        }
    }
    throw Expired();
}

void Auth::sign_out() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++session_epoch_;
    ++cloud_config_epoch_;
    clear_tokens_locked(true);
    if (!storage_.remove(token_key_)) LOGW("auth", "Could not delete %s", token_key_.c_str());
}

void Auth::reload() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++session_epoch_;
    ++cloud_config_epoch_;
    clear_tokens_locked(true);
    const std::string saved_preferred_region = preferred_region_;
    load_locked();
    if (!saved_preferred_region.empty()) preferred_region_ = saved_preferred_region;
    applied_region_ = preferred_region_;
}

std::string Auth::refresh_msa() {
    std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
    std::string refresh_token;
    uint64_t epoch = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (refresh_token_.empty()) throw std::runtime_error("Not signed in");
        if (!msa_access_.empty() && msa_access_expires_ > current_time() + 60) return msa_access_;
        refresh_token = refresh_token_;
        epoch = session_epoch_;
    }
    auto r = http::post_form(kMsaToken, {{"client_id", client_id()},
                                         {"grant_type", "refresh_token"},
                                         {"refresh_token", refresh_token},
                                         {"scope", kScope}});
    if (r.status == 400 || r.status == 401) {
        // invalid_grant etc.: the refresh token is no good any more.
        LOGW("auth", "Refresh rejected (%ld): %s", r.status, r.body.substr(0, 200).c_str());
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (session_epoch_ == epoch) {
                ++session_epoch_;
                ++cloud_config_epoch_;
                clear_tokens_locked(true);
                if (!storage_.remove(token_key_)) LOGW("auth", "Could not delete %s", token_key_.c_str());
            }
        }
        throw SignInRejected();
    }
    if (!r.ok()) fail("Token refresh", r);
    const json tok = r.json_body();
    if (!tok.is_object()) fail("Token refresh", r);
    const std::string rotated = json_string(tok, "refresh_token");
    const std::string access = json_string(tok, "access_token");
    const double access_expires = access.empty() ? 0 : current_time() + json_seconds(tok, "expires_in", 3600);
    json claims;
    bool has_claims = false;
    if (const auto id_token = tok.find("id_token"); id_token != tok.end() && id_token->is_string()) {
        claims = jwt_claims(id_token->get<std::string>());
        has_claims = true;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_epoch_ != epoch || refresh_token_.empty()) throw std::runtime_error("Not signed in");
        if (!rotated.empty()) refresh_token_ = rotated;
        msa_access_ = access;
        msa_access_expires_ = access_expires;
        if (has_claims) id_claims_ = std::move(claims);
        save_locked();
    }
    return access;
}

double jwt_expiry(const std::string &token) {
    json claims = jwt_claims(token);
    if (!claims.is_object()) return 0;
    auto exp = claims.find("exp");
    return exp != claims.end() && exp->is_number() ? exp->get<double>() : 0;
}

std::string Auth::xbl_user_token(const std::string &msa_access_token) {
    std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
    uint64_t epoch = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!xbl_user_token_.empty() && xbl_user_token_expires_ > current_time() + 60) return xbl_user_token_;
        epoch = session_epoch_;
    }
    auto u = http::post_json("https://user.auth.xboxlive.com/user/authenticate",
                             {{"Properties", {{"AuthMethod", "RPS"},
                                              {"RpsTicket", "d=" + msa_access_token},
                                              {"SiteName", "user.auth.xboxlive.com"}}},
                              {"RelyingParty", "http://auth.xboxlive.com"},
                              {"TokenType", "JWT"}},
                             kXblHeaders);
    if (!u.ok()) throw_xsts_failure("Xbox user auth", u);
    const std::string token = json_string(u.json_body(), "Token");
    const double exp = jwt_expiry(token);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_epoch_ == epoch && !refresh_token_.empty()) {
            xbl_user_token_ = token;
            xbl_user_token_expires_ = exp > 0 ? exp : 0;
        }
    }
    return token;
}

PlayerProfile Auth::profile() {
    std::string user;
    PlayerProfile p;
    uint64_t epoch = 0;
    {
        std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
        ensure_session();
        user = xbl_user_token(refresh_msa());
        std::lock_guard<std::mutex> lock(mutex_);
        if (id_claims_.is_object()) p.real_name = json_string(id_claims_, "name");
        epoch = session_epoch_;
    }

    // XSTS for Xbox Live services, then the profile settings. Remote JSON is read defensively:
    // a malformed or incomplete profile response must not fail startup.
    auto x = http::post_json("https://xsts.auth.xboxlive.com/xsts/authorize",
                             {{"Properties", {{"SandboxId", "RETAIL"}, {"UserTokens", {user}}}},
                              {"RelyingParty", "http://xboxlive.com"},
                              {"TokenType", "JWT"}},
                             kXblHeaders);
    if (!x.ok()) throw_xsts_failure("XSTS (xboxlive)", x);
    const json xj = x.json_body();
    const std::string xbl_token = json_string(xj, "Token");
    std::string uhs, xid, gtg;
    if (xj.is_object()) {
        if (auto dc = xj.find("DisplayClaims"); dc != xj.end() && dc->is_object()) {
            if (auto xui = dc->find("xui"); xui != dc->end() && xui->is_array() && !xui->empty() &&
                                                (*xui)[0].is_object()) {
                const json &first = (*xui)[0];
                uhs = json_string(first, "uhs");
                xid = json_string(first, "xid");
                gtg = json_string(first, "gtg");
            }
        }
    }
    p.gamertag = gtg;
    if (xbl_token.empty() || uhs.empty()) {
        LOGW("auth", "XSTS (xboxlive) response incomplete (token=%s uhs=%s)",
             xbl_token.empty() ? "missing" : "ok", uhs.empty() ? "missing" : "ok");
        return p;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_epoch_ == epoch && !refresh_token_.empty()) {
            const double exp = jwt_expiry(xbl_token);
            xbl_xuid_ = xid;
            xbl_uhs_ = uhs;
            xbl_xsts_ = xbl_token;
            xbl_xsts_expires_ = exp > 0 ? exp : current_time() + 3600;
        }
    }
    if (xid.empty()) {
        LOGW("auth", "XSTS (xboxlive) response missing xuid; using basic profile");
        return p;
    }

    auto r = http::get("https://profile.xboxlive.com/users/xuid(" + xid + ")/profile/settings?settings="
                       "GameDisplayName,Gamertag,ModernGamertag,ModernGamertagSuffix,GameDisplayPicRaw",
                       {{"Authorization", "XBL3.0 x=" + uhs + ";" + xbl_token},
                        {"x-xbl-contract-version", "3"},
                        {"Accept", "application/json"}});
    if (!r.ok()) {
        LOGW("auth", "Profile lookup failed (%ld)", r.status);
        return p;
    }
    const json body = r.json_body();
    if (!body.is_object()) return p;
    auto users = body.find("profileUsers");
    if (users == body.end() || !users->is_array() || users->empty() || !(*users)[0].is_object()) return p;
    auto settings_it = (*users)[0].find("settings");
    if (settings_it == (*users)[0].end() || !settings_it->is_array()) return p;
    std::map<std::string, std::string> settings;
    for (const auto &s : *settings_it) {
        if (!s.is_object()) continue;
        const std::string id = json_string(s, "id");
        if (!id.empty()) settings[id] = json_string(s, "value");
    }
    const auto value_of = [&](const char *key) {
        auto it = settings.find(key);
        return it == settings.end() ? std::string() : it->second;
    };
    const std::string modern = value_of("ModernGamertag"), suffix = value_of("ModernGamertagSuffix");
    const std::string gamertag = value_of("Gamertag"), display_name = value_of("GameDisplayName");
    if (!modern.empty()) p.gamertag = suffix.empty() ? modern : modern + "#" + suffix;
    else if (!gamertag.empty()) p.gamertag = gamertag;
    p.display_name = display_name.empty() ? p.gamertag : display_name;
    p.picture_url = value_of("GameDisplayPicRaw");
    return p;
}

Result<XblCredential> Auth::xbl_credential() {
    uint64_t epoch = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (refresh_token_.empty())
            return Result<XblCredential>::failure({"unauthenticated", "auth.required"});
        if (!xbl_uhs_.empty() && !xbl_xsts_.empty() && xbl_xsts_expires_ > current_time() + 60)
            return XblCredential{xbl_xuid_, xbl_uhs_, xbl_xsts_};
        epoch = session_epoch_;
    }
    Response x;
    try {
        std::string user;
        {
            std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (refresh_token_.empty())
                    return Result<XblCredential>::failure({"unauthenticated", "auth.required"});
                if (!xbl_uhs_.empty() && !xbl_xsts_.empty() && xbl_xsts_expires_ > current_time() + 60)
                    return XblCredential{xbl_xuid_, xbl_uhs_, xbl_xsts_};
                epoch = session_epoch_;
            }
            user = xbl_user_token(refresh_msa());
        }
        x = http::post_json("https://xsts.auth.xboxlive.com/xsts/authorize",
                            {{"Properties", {{"SandboxId", "RETAIL"}, {"UserTokens", {user}}}},
                             {"RelyingParty", "http://xboxlive.com"},
                             {"TokenType", "JWT"}},
                            kXblHeaders);
    } catch (const std::exception &) {
        LOGW("auth", "Xbox Live authorization refresh failed");
        return Result<XblCredential>::failure({"xbox_auth", "auth.failed"});
    }
    if (!x.ok()) {
        LOGW("auth", "XSTS (xboxlive) refresh failed (%ld)", x.status);
        return Result<XblCredential>::failure({"xbox_auth", "auth.failed"});
    }
    json xj = x.json_body();
    const std::string token = json_string(xj, "Token");
    std::string uhs, xid;
    if (xj.is_object()) {
        auto dc = xj.find("DisplayClaims");
        if (dc != xj.end() && dc->is_object()) {
            auto xui = dc->find("xui");
            if (xui != dc->end() && xui->is_array() && !xui->empty()) {
                uhs = json_string((*xui)[0], "uhs");
                xid = json_string((*xui)[0], "xid");
            }
        }
    }
    if (token.empty() || uhs.empty()) {
        LOGW("auth", "XSTS (xboxlive) refresh response incomplete");
        return Result<XblCredential>::failure({"xbox_auth", "auth.failed"});
    }
    double exp = jwt_expiry(token);
    if (exp <= 0) exp = current_time() + 3600;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_epoch_ != epoch || refresh_token_.empty())
            return Result<XblCredential>::failure({"unauthenticated", "auth.required"});
        xbl_xuid_ = xid;
        xbl_uhs_ = uhs;
        xbl_xsts_ = token;
        xbl_xsts_expires_ = exp;
    }
    return XblCredential{xid, uhs, token};
}

bool Auth::login_offering(const std::string &offering, const std::string &xsts_token,
                          const std::string &preferred_region, const std::string &applied_region_bypass,
                          double now_ts, CloudToken &out, std::vector<std::string> &regions_out,
                          std::string &err, bool &denied) {
    denied = false;
    const std::string url = "https://" + offering + ".gssv-play-prod.xboxlive.com/v2/login/user";
    GssvCloudHeaders gh = make_gssv_cloud_login_headers();
    if (const char *ip = region_bypass_ip(applied_region_bypass)) {
        gh.headers["X-Forwarded-For"] = ip;
        gh.native_headers["X-Forwarded-For"] = ip;
    }
    http::RequestOptions options;
    gh.apply(options);
    if (gh.prefer_system_tls) {
        options.allow_native_fallback = false;
        options.require_fresh_tls = true;
    }
    const json payload = {{"token", xsts_token}, {"offeringId", offering}};
    Response h = http::post_json(url, payload, gh.headers, options);
    bool samsung_attempt = gh.prefer_system_tls;
    if (!h.ok() && samsung_attempt) {
        // Samsung identity headers failed or were rejected: retry once with the clean generic
        // login headers over native TLS. Keep the bypass header and the original response on failure.
        const std::string detail = http::sanitize_transport_error(h.error);
        LOGW("auth", "%s Samsung login failed (HTTP %ld%s%s); falling back to clean GSSV login",
             offering.c_str(), h.status, detail.empty() ? "" : ", ", detail.c_str());
        const http::RequestOptions clean_options;
        Response clean = http::post_json(url, payload, gh.native_headers, clean_options);
        if (clean.ok()) {
            h = std::move(clean);
            samsung_attempt = false;
        } else {
            const std::string clean_detail = http::sanitize_transport_error(clean.error);
            LOGW("auth", "%s Samsung login HTTP %ld; clean retry HTTP %ld%s%s", offering.c_str(),
                 h.status, clean.status, clean_detail.empty() ? "" : ", ", clean_detail.c_str());
        }
    }
    if (!h.ok()) {
        denied = is_cloud_offering_denied(h.status, h.body);
        err = offering + " login failed (" + std::to_string(h.status) + "): " +
              (h.error.empty() ? h.body.substr(0, 200) : h.error);
        LOGW("auth", "%s", err.c_str());
        return false;
    }
    std::vector<std::string> winning_regions;
    CloudToken token;
    if (!parse_offering_login_response(h, offering, preferred_region, now_ts, winning_regions, token, err)) {
        LOGW("auth", "%s", err.c_str());
        return false;
    }
    if (samsung_attempt && !is_samsung_cse_base_uri(token.base_uri)) {
        // A standard GSSV host proves nothing about Samsung CSE: the token keeps native TLS like a
        // clean login instead of being marked as CSE verified.
        LOGI("auth", "%s Samsung identity login returned a standard GSSV host; CSE probe skipped",
             offering.c_str());
    } else if (samsung_attempt) {
        GssvCloudHeaders probe_headers = make_gssv_cloud_api_headers(
            token.gs_token, "android", 1920, 1080, false, false, true);
        http::RequestOptions probe_options;
        probe_options.timeout_ms = 8000;
        probe_options.connect_timeout_ms = 5000;
        probe_headers.apply(probe_options);
        probe_options.prefer_system_tls = true;
        probe_options.allow_native_fallback = false;
        probe_options.require_fresh_tls = true;
        Response probe =
            http::get(token.base_uri + "/v2/titles?mr=1", probe_headers.headers, probe_options);
        if (samsung_cse_probe_reachable(probe.status)) {
            token.prefer_system_tls = true;
            LOGI("auth", "%s Samsung CSE verified over system TLS (HTTP %ld)", offering.c_str(), probe.status);
        } else {
            const std::string probe_detail = http::sanitize_transport_error(probe.error);
            LOGW("auth",
                 "%s Samsung CSE unavailable over system TLS (HTTP %ld%s%s); retrying clean GSSV login",
                 offering.c_str(), probe.status, probe_detail.empty() ? "" : ", ",
                 probe_detail.c_str());
            const http::RequestOptions clean_options;
            Response clean = http::post_json(url, payload, gh.native_headers, clean_options);
            if (!clean.ok()) {
                denied = is_cloud_offering_denied(clean.status, clean.body);
                err = offering + " login fallback failed (" + std::to_string(clean.status) + "): " +
                      (clean.error.empty() ? clean.body.substr(0, 200) : clean.error);
                LOGW("auth", "%s", err.c_str());
                return false;
            }
            std::vector<std::string> clean_regions;
            CloudToken clean_token;
            if (!parse_offering_login_response(clean, offering, preferred_region, now_ts, clean_regions,
                                               clean_token, err)) {
                LOGW("auth", "%s", err.c_str());
                return false;
            }
            clean_token.prefer_system_tls = false;
            token = std::move(clean_token);
            winning_regions = std::move(clean_regions);
            LOGI("auth", "%s adopted clean GSSV login after Samsung CSE probe failure", offering.c_str());
        }
    }
    for (const auto &name : winning_regions) {
        if (std::find(regions_out.begin(), regions_out.end(), name) == regions_out.end())
            regions_out.push_back(name);
    }
    out = std::move(token);
    LOGI("auth", "xCloud offering %s region %s (%s)", offering.c_str(), out.region.c_str(), out.base_uri.c_str());
    return true;
}

std::string Auth::gssv_xsts_token(const std::string &user_token) {
    std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
    uint64_t epoch = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!gssv_xsts_.empty() && gssv_xsts_expires_ > current_time() + 60) return gssv_xsts_;
        epoch = session_epoch_;
    }
    auto x = http::post_json("https://xsts.auth.xboxlive.com/xsts/authorize",
                             {{"Properties", {{"SandboxId", "RETAIL"},
                                              {"UserTokens", {user_token}}}},
                              {"RelyingParty", "http://gssv.xboxlive.com/"},
                              {"TokenType", "JWT"}},
                             kXblHeaders);
    if (!x.ok()) throw_xsts_failure("XSTS (gssv)", x);
    const std::string token = json_string(x.json_body(), "Token");
    const double exp = jwt_expiry(token);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_epoch_ == epoch && !refresh_token_.empty()) {
            gssv_xsts_ = token;
            gssv_xsts_expires_ = exp > 0 ? exp : 0;
        }
    }
    return token;
}

Auth::CloudFetchResult Auth::fetch_cloud_with_xsts(const std::string &xsts,
                                                   const std::string &preferred_region,
                                                   const std::string &applied_region_bypass,
                                                   double now_ts) {
    CloudFetchResult result;
    bool all_denied = true;
    for (const char *offering : kOfferings) {
        CloudToken ct;
        std::string err;
        bool denied = false;
        if (login_offering(offering, xsts, preferred_region, applied_region_bypass, now_ts, ct,
                           result.regions, err, denied)) {
            result.tokens.push_back(std::move(ct));
        } else {
            result.last_error = err;
            if (!denied) all_denied = false;
        }
    }
    result.all_denied = result.tokens.empty() && all_denied;
    return result;
}

bool Auth::xhome_valid_locked() const {
    return !xhome_.gs_token.empty() && xhome_.expires >= current_time() + 300;
}

void Auth::ensure_session() {
    std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
    bool have_cloud = false;
    bool have_xhome = false;
    uint64_t epoch = 0;
    uint64_t cloud_cfg_epoch = 0;
    std::string pref_region;
    std::string bypass;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const double now_ts = current_time();
        reconcile_samsung_cloud_tokens_locked();
        have_cloud = cloud_valid_locked(now_ts);
        have_xhome = xhome_valid_locked();
        if (have_cloud && have_xhome) {
            cloud_unavailable_ = false;
            cloud_unavailable_until_ = 0;
            return;
        }
        if (cloud_denial_active_locked(now_ts) && have_xhome) return;
        if (!have_xhome) xhome_ = {};
        epoch = session_epoch_;
        cloud_cfg_epoch = cloud_config_epoch_;
        pref_region = preferred_region_;
        bypass = applied_region_bypass_;
    }
    const std::string access = refresh_msa();
    const std::string user = xbl_user_token(access);
    const std::string xsts = gssv_xsts_token(user);
    bool cloud_ok = have_cloud;
    bool cloud_denied = false;
    std::string cloud_error;
    if (!have_cloud) {
        const bool byo_refresh = samsung_tv_identity().active && http::has_client_cert();
        const double fetch_ts = current_time();
        CloudFetchResult fetched = fetch_cloud_with_xsts(xsts, pref_region, bypass, fetch_ts);
        cloud_denied = fetched.all_denied;
        if (!fetched.tokens.empty()) {
            cloud_ok = true;
            std::lock_guard<std::mutex> lock(mutex_);
            if (session_epoch_ == epoch && !refresh_token_.empty()) {
                merge_regions_locked(fetched.regions);
                if (cloud_config_epoch_ == cloud_cfg_epoch) {
                    if (byo_refresh) byo_mtls_refresh_attempted_ = true;
                    cloud_ = std::move(fetched.tokens);
                    cloud_unavailable_ = false;
                    cloud_unavailable_until_ = 0;
                    last_cloud_denied_ = false;
                    last_cloud_error_.clear();
                }
            }
        } else {
            const double after_ts = current_time();
            cloud_error = fetched.all_denied
                              ? "Xbox Cloud Gaming isn't available in your region. Remote Play is ready."
                              : "Couldn't reach Xbox Cloud Gaming. Check your connection and try again.";
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (session_epoch_ == epoch && !refresh_token_.empty()) {
                    merge_regions_locked(fetched.regions);
                    if (cloud_config_epoch_ == cloud_cfg_epoch) {
                        if (byo_refresh) byo_mtls_refresh_attempted_ = true;
                        last_cloud_denied_ = fetched.all_denied;
                        last_cloud_error_ = fetched.all_denied ? cloud_error : fetched.last_error;
                        if (fetched.all_denied) {
                            cloud_.clear();
                            cloud_unavailable_ = true;
                            cloud_unavailable_until_ = after_ts + kCloudDenialCooldownSeconds;
                        } else {
                            cloud_unavailable_ = false;
                            cloud_unavailable_until_ = 0;
                            prune_expired_cloud_locked(after_ts);
                            if (!cloud_.empty()) cloud_ok = true;
                        }
                    }
                }
            }
            if (fetched.all_denied) {
                LOGW("auth",
                     "Xbox Cloud Gaming is unavailable for this account or region (offering denied); continuing "
                     "with Remote Play");
            } else {
                LOGW("auth", "Xbox Cloud Gaming login failed: %s", cloud_error.c_str());
            }
        }
    }
    bool xhome_ok = have_xhome;
    std::string xhome_error;
    if (!have_xhome) {
        try {
            XhomeToken fetched = fetch_xhome_with_xsts(xsts, current_time());
            xhome_ok = true;
            std::lock_guard<std::mutex> lock(mutex_);
            if (session_epoch_ == epoch && !refresh_token_.empty()) {
                xhome_ = std::move(fetched);
            }
        } catch (const std::exception &e) {
            xhome_error = e.what();
            LOGW("auth", "xHome Remote Play login failed: %s", xhome_error.c_str());
        }
    }
    if (!cloud_ok && !xhome_ok) {
        LOGW("auth", "Xbox initialization failed: cloud=%s xHome=%s",
             cloud_error.empty() ? "unavailable" : cloud_error.c_str(),
             xhome_error.empty() ? "unavailable" : xhome_error.c_str());
        if (cloud_denied)
            throw AuthError("cloud_region_unavailable",
                            "Xbox Cloud Gaming isn't available in this account's region and Remote Play couldn't be "
                            "set up. Check your connection and try again.");
        throw AuthError("xbox_unavailable",
                        "Couldn't set up Xbox Cloud Gaming or Remote Play. Check your connection and try again.");
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_epoch_ == epoch && !refresh_token_.empty()) save_locked();
    }
}

bool Auth::cloud_available() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !cloud_unavailable_ && !cloud_.empty();
}

bool Auth::cloud_region_unavailable() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cloud_denial_active_locked(current_time());
}

CloudToken Auth::cloud() {
    std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
    uint64_t epoch = 0;
    uint64_t cloud_cfg_epoch = 0;
    std::string pref_region;
    std::string bypass;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const double now_ts = current_time();
        reconcile_samsung_cloud_tokens_locked();
        if (cloud_denial_active_locked(now_ts) && xhome_valid_locked())
            throw AuthError("cloud_region_unavailable",
                            "Xbox Cloud Gaming isn't available in your region. Remote Play is ready.");
        if (cloud_valid_locked(now_ts)) return cloud_.front();
        epoch = session_epoch_;
        cloud_cfg_epoch = cloud_config_epoch_;
        pref_region = preferred_region_;
        bypass = applied_region_bypass_;
    }
    const std::string access = refresh_msa();
    const std::string user = xbl_user_token(access);
    const std::string xsts = gssv_xsts_token(user);
    const bool byo_refresh = samsung_tv_identity().active && http::has_client_cert();
    const double fetch_ts = current_time();
    CloudFetchResult fetched = fetch_cloud_with_xsts(xsts, pref_region, bypass, fetch_ts);
    const double after_ts = current_time();
    CloudToken fallback;
    bool have_fallback = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_epoch_ == epoch && !refresh_token_.empty()) {
            merge_regions_locked(fetched.regions);
            if (cloud_config_epoch_ == cloud_cfg_epoch) {
                if (byo_refresh) byo_mtls_refresh_attempted_ = true;
                if (fetched.tokens.empty()) {
                    last_cloud_denied_ = fetched.all_denied;
                    last_cloud_error_ = fetched.last_error;
                    if (fetched.all_denied) {
                        cloud_.clear();
                        cloud_unavailable_ = true;
                        cloud_unavailable_until_ = after_ts + kCloudDenialCooldownSeconds;
                    } else {
                        cloud_unavailable_ = false;
                        cloud_unavailable_until_ = 0;
                        prune_expired_cloud_locked(after_ts);
                        if (!cloud_.empty()) {
                            fallback = cloud_.front();
                            have_fallback = true;
                        }
                    }
                } else {
                    cloud_ = fetched.tokens;
                    cloud_unavailable_ = false;
                    cloud_unavailable_until_ = 0;
                    last_cloud_denied_ = false;
                    last_cloud_error_.clear();
                    save_locked();
                }
            }
        }
    }
    if (fetched.tokens.empty()) {
        if (fetched.all_denied)
            throw AuthError("cloud_region_unavailable",
                            "Xbox Cloud Gaming isn't available in your region. Remote Play is ready.");
        if (have_fallback) return fallback;
        throw AuthError("cloud_failed", "Couldn't reach Xbox Cloud Gaming. Check your connection and try again.");
    }
    return fetched.tokens.front();
}

std::vector<CloudToken> Auth::cloud_tokens() {
    std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
    uint64_t epoch = 0;
    uint64_t cloud_cfg_epoch = 0;
    std::string pref_region;
    std::string bypass;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const double now_ts = current_time();
        reconcile_samsung_cloud_tokens_locked();
        if (cloud_denial_active_locked(now_ts) && xhome_valid_locked()) return {};
        if (cloud_valid_locked(now_ts)) return cloud_;
        epoch = session_epoch_;
        cloud_cfg_epoch = cloud_config_epoch_;
        pref_region = preferred_region_;
        bypass = applied_region_bypass_;
    }
    const std::string access = refresh_msa();
    const std::string user = xbl_user_token(access);
    const std::string xsts = gssv_xsts_token(user);
    const bool byo_refresh = samsung_tv_identity().active && http::has_client_cert();
    const double fetch_ts = current_time();
    CloudFetchResult fetched = fetch_cloud_with_xsts(xsts, pref_region, bypass, fetch_ts);
    const double after_ts = current_time();
    std::vector<CloudToken> fallback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_epoch_ == epoch && !refresh_token_.empty()) {
            merge_regions_locked(fetched.regions);
            if (cloud_config_epoch_ == cloud_cfg_epoch) {
                if (byo_refresh) byo_mtls_refresh_attempted_ = true;
                if (fetched.tokens.empty()) {
                    last_cloud_denied_ = fetched.all_denied;
                    last_cloud_error_ = fetched.last_error;
                    if (fetched.all_denied) {
                        cloud_.clear();
                        cloud_unavailable_ = true;
                        cloud_unavailable_until_ = after_ts + kCloudDenialCooldownSeconds;
                    } else {
                        cloud_unavailable_ = false;
                        cloud_unavailable_until_ = 0;
                        prune_expired_cloud_locked(after_ts);
                        fallback = cloud_;
                    }
                } else {
                    cloud_ = fetched.tokens;
                    cloud_unavailable_ = false;
                    cloud_unavailable_until_ = 0;
                    last_cloud_denied_ = false;
                    last_cloud_error_.clear();
                    save_locked();
                }
            }
        }
    }
    if (fetched.tokens.empty()) {
        if (fetched.all_denied)
            throw AuthError("cloud_region_unavailable",
                            "Xbox Cloud Gaming isn't available in your region. Remote Play is ready.");
        if (!fallback.empty()) return fallback;
        throw AuthError("cloud_failed", "Couldn't reach Xbox Cloud Gaming. Check your connection and try again.");
    }
    return fetched.tokens;
}

XhomeToken Auth::fetch_xhome_with_xsts(const std::string &xsts, double now_ts) {
    auto h = http::post_json("https://xhome.gssv-play-prod.xboxlive.com/v2/login/user",
                             {{"token", xsts}, {"offeringId", "xhome"}},
                             {{"x-gssv-client", "XboxComBrowser"}, {"Cache-Control", "no-store"}});
    if (!h.ok()) fail("xHome login", h);
    const json xh = h.json_body();
    if (!xh.is_object()) throw std::runtime_error("xHome login: response is not JSON");
    const std::string gs = json_string(xh, "gsToken");
    std::string base, region;
    const json *regions = nullptr;
    if (auto settings = xh.find("offeringSettings");
        settings != xh.end() && settings->is_object()) {
        if (auto list = settings->find("regions"); list != settings->end() && list->is_array())
            regions = &*list;
    }
    std::string regions_log;
    if (regions) {
        bool selected_default = false;
        for (const auto &r : *regions) {
            if (!r.is_object()) continue;
            const std::string bu = json_string(r, "baseUri");
            const std::string name = json_string(r, "name");
            const bool is_default = json_bool(r, "isDefault");
            if (!regions_log.empty()) regions_log += ", ";
            regions_log += name + "=" + bu + (is_default ? " (default)" : "");
            if (bu.empty() || selected_default) continue;
            if (base.empty() || is_default) {
                base = bu;
                region = name;
                selected_default = is_default;
            }
        }
    }
    LOGI("auth", "xHome regions: %s",
         regions ? (regions_log.empty() ? "none" : regions_log.c_str()) : "absent");
    if (gs.empty() || base.empty()) throw std::runtime_error("xHome login: missing gsToken or region");
    XhomeToken token{gs, trim_slash(base), region, now_ts + json_seconds(xh, "durationInSeconds", 0)};
    LOGI("auth", "xHome region %s (%s)", region.c_str(), token.base_uri.c_str());
    return token;
}

XhomeToken Auth::xhome() {
    std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
    uint64_t epoch = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (xhome_valid_locked()) return xhome_;
        epoch = session_epoch_;
    }
    const std::string access = refresh_msa();
    const std::string user = xbl_user_token(access);
    const std::string xsts = gssv_xsts_token(user);
    XhomeToken fetched = fetch_xhome_with_xsts(xsts, current_time());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_epoch_ == epoch && !refresh_token_.empty()) {
            xhome_ = fetched;
            save_locked();
        }
    }
    return fetched;
}

std::vector<std::string> Auth::cloud_regions() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out = regions_;
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::string Auth::selected_cloud_region() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cloud_.empty() ? "" : cloud_.front().region;
}

std::string Auth::console_region() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return xhome_.region;
}

void Auth::set_preferred_region(const std::string &region) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_sessions_ > 0) {
        if (preferred_region_ == region) return;
        preferred_region_ = region;
        LOGI("auth", "Cloud region preference deferred until the active session ends");
        return;
    }
    cloud_unavailable_ = false;
    cloud_unavailable_until_ = 0;
    last_cloud_denied_ = false;
    last_cloud_error_.clear();
    if (preferred_region_ == region) return;
    preferred_region_ = region;
    // Re-login on the next fetch so both Auto and a named region take effect immediately.
    cloud_.clear();
    applied_region_ = region;
    ++cloud_config_epoch_;
}

void Auth::set_region_bypass(const std::string &code) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string normalized = normalize_region_bypass(code);
    if (active_sessions_ > 0) {
        if (region_bypass_ == normalized) return;
        region_bypass_ = normalized;
        LOGI("auth", "Region lock bypass deferred until the active session ends");
        return;
    }
    cloud_unavailable_ = false;
    cloud_unavailable_until_ = 0;
    last_cloud_denied_ = false;
    last_cloud_error_.clear();
    if (region_bypass_ == normalized) return;
    region_bypass_ = normalized;
    // Re-login on the next fetch so the new bypass header takes effect immediately.
    cloud_.clear();
    applied_region_bypass_ = normalized;
    ++cloud_config_epoch_;
}

void Auth::begin_session() {
    std::lock_guard<std::mutex> lock(mutex_);
    active_sessions_++;
}

void Auth::end_session() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_sessions_ > 0) active_sessions_--;
    if (active_sessions_ != 0) return;
    bool changed = false;
    if (preferred_region_ != applied_region_) {
        cloud_.clear();
        applied_region_ = preferred_region_;
        changed = true;
        LOGI("auth", "Applied deferred cloud region preference: %s",
             preferred_region_.empty() ? "Auto" : preferred_region_.c_str());
    }
    if (region_bypass_ != applied_region_bypass_) {
        cloud_.clear();
        applied_region_bypass_ = region_bypass_;
        changed = true;
        LOGI("auth", "Applied deferred region lock bypass: %s", applied_region_bypass_.c_str());
    }
    if (changed) {
        ++cloud_config_epoch_;
        cloud_unavailable_ = false;
        cloud_unavailable_until_ = 0;
        last_cloud_denied_ = false;
        last_cloud_error_.clear();
    }
}

std::string Auth::transfer_token() {
    std::string refresh_token;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (refresh_token_.empty()) throw std::runtime_error("Not signed in");
        refresh_token = refresh_token_;
    }
    auto r = http::post_form("https://login.live.com/oauth20_token.srf",
                             {{"client_id", client_id()},
                              {"grant_type", "refresh_token"},
                              {"refresh_token", refresh_token},
                              {"scope", kLptScope}});
    if (!r.ok()) fail("Cloud transfer token", r);
    const std::string lpt = json_string(r.json_body(), "access_token");
    if (lpt.empty()) throw std::runtime_error("Cloud transfer token: empty access_token");
    return lpt;
}

void Auth::restart_console(const ConsoleId &console_id) {
    if (console_id.empty()) throw std::runtime_error("No linked console was found.");
    std::string user_token;
    try {
        std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
        user_token = xbl_user_token(refresh_msa());
    } catch (const SignInRejected &) {
        throw;
    } catch (const std::exception &) {
        LOGW("auth", "Xbox restart sign-in refresh failed");
        throw std::runtime_error("Couldn't refresh your Xbox sign-in. Try again.");
    }
    auto x = http::post_json("https://xsts.auth.xboxlive.com/xsts/authorize",
                             {{"Properties", {{"SandboxId", "RETAIL"}, {"UserTokens", {user_token}}}},
                              {"RelyingParty", "http://xboxlive.com"},
                              {"TokenType", "JWT"}},
                             kXblHeaders);
    if (!x.ok()) {
        LOGW("auth", "Xbox restart XSTS failed (%ld)", x.status);
        throw std::runtime_error(x.status == 0
                                     ? "Couldn't reach Xbox Live. Check your connection and try again."
                                     : "Xbox Live authorization failed (HTTP " + std::to_string(x.status) + ").");
    }
    json xj = x.json_body();
    std::string xsts = json_string(xj, "Token"), uhs;
    if (xj.is_object()) {
        auto dc = xj.find("DisplayClaims");
        if (dc != xj.end() && dc->is_object()) {
            auto xui = dc->find("xui");
            if (xui != dc->end() && xui->is_array() && !xui->empty()) uhs = json_string((*xui)[0], "uhs");
        }
    }
    if (xsts.empty() || uhs.empty()) {
        LOGW("auth", "Xbox restart XSTS response incomplete");
        throw std::runtime_error("Xbox Live authorization response was incomplete.");
    }
    Headers headers = {{"Authorization", "XBL3.0 x=" + uhs + ";" + xsts},
                       {"x-xbl-contract-version", "4"},
                       {"skillplatform", "RemoteManagement"},
                       {"Accept", "application/json"}};
    auto r = http::post_json("https://xccs.xboxlive.com/commands",
                             make_restart_console_body(console_id, uuid4()), headers);
    auto status = parse_restart_console_response(r.status, r.json_body());
    if (!status.ok) {
        LOGW("auth", "Xbox restart command failed (%ld): %s", r.status, status.detail.c_str());
        throw std::runtime_error(status.detail);
    }
    LOGI("auth", "Xbox restart command accepted");
}


namespace {
CatalogOffering offering_for(const std::string &wire) {
    return wire == "xgpuweb" ? CatalogOffering::GamePass : CatalogOffering::OwnedAndFree;
}
}  // namespace

std::vector<ports::CloudCredential> XboxAuthClient::cloud_credentials() {
    std::vector<ports::CloudCredential> out;
    for (const auto &token : auth_.cloud_tokens()) {
        out.push_back({offering_for(token.offering), token.gs_token, token.base_uri, token.region, token.expires,
                       token.prefer_system_tls});
    }
    return out;
}

ports::CloudCredential XboxAuthClient::cloud_credential() {
    const CloudToken &token = auth_.cloud();
    return {offering_for(token.offering), token.gs_token, token.base_uri, token.region, token.expires,
            token.prefer_system_tls};
}

ports::XhomeCredential XboxAuthClient::xhome_credential() {
    const XhomeToken &token = auth_.xhome();
    return {token.gs_token, token.base_uri, token.region, token.expires};
}

Result<XblCredential> XboxAuthClient::xbl_credential() {
    return auth_.xbl_credential();
}

Result<AuthSession> XboxAuthClient::sign_in(const CodeCallback &on_code, const CancelCheck &cancelled) {
    try {
        auth_.login(
            [&](const std::string &uri, const std::string &code, int expires_in) {
                if (on_code) on_code(SignInRequest{uri, code, expires_in});
            },
            cancelled);
        if (auth_.cloud_available()) {
            const CloudToken &token = auth_.cloud();
            return AuthSession{{token.gs_token, token.expires}, "xbox"};
        }
        const XhomeToken &token = auth_.xhome();
        return AuthSession{{token.gs_token, token.expires}, "xbox"};
    } catch (const Auth::Cancelled &) {
        return Result<AuthSession>::failure({"cancelled", "auth.cancelled"});
    } catch (const Auth::Expired &) {
        return Result<AuthSession>::failure({"expired", "auth.expired"});
    } catch (const Auth::SignInRejected &) {
        LOGW("auth", "Sign-in rejected: refresh token no longer valid");
        return Result<AuthSession>::failure({"rejected", "auth.rejected"});
    } catch (const Auth::AuthError &e) {
        LOGW("auth", "Sign-in failed (%s)", e.code.c_str());
        return Result<AuthSession>::failure({e.code, e.user_message});
    } catch (const std::exception &e) {
        LOGW("auth", "Sign-in failed: %.200s", e.what());
        return Result<AuthSession>::failure({"failed", "auth.failed"});
    }
}

Result<AuthSession> XboxAuthClient::restore_session() {
    if (!auth_.has_refresh_token()) return Result<AuthSession>::failure({"unauthenticated", "auth.required"});
    try {
        auth_.ensure_session();
        if (auth_.cloud_available()) {
            const CloudToken &token = auth_.cloud();
            return AuthSession{{token.gs_token, token.expires}, "xbox"};
        }
        const XhomeToken &token = auth_.xhome();
        return AuthSession{{token.gs_token, token.expires}, "xbox"};
    } catch (const Auth::SignInRejected &) {
        LOGW("auth", "Session restore rejected: refresh token no longer valid");
        return Result<AuthSession>::failure({"rejected", "auth.rejected"});
    } catch (const Auth::AuthError &e) {
        LOGW("auth", "Session restore failed (%s)", e.code.c_str());
        return Result<AuthSession>::failure({e.code, e.user_message});
    } catch (const std::exception &e) {
        LOGW("auth", "Session restore failed: %.200s", e.what());
        return Result<AuthSession>::failure({"failed", "auth.failed"});
    }
}

Result<PlayerProfile> XboxAuthClient::profile() {
    try {
        return auth_.profile();
    } catch (const Auth::SignInRejected &) {
        LOGW("auth", "Profile rejected: refresh token no longer valid");
        return Result<PlayerProfile>::failure({"rejected", "auth.rejected"});
    } catch (const Auth::AuthError &e) {
        LOGW("auth", "Profile failed (%s)", e.code.c_str());
        return Result<PlayerProfile>::failure({e.code, e.user_message});
    } catch (const std::exception &e) {
        LOGW("auth", "Profile failed: %.200s", e.what());
        return Result<PlayerProfile>::failure({"profile", "profile.failed"});
    }
}

Result<void> XboxAuthClient::restart_console(const ConsoleId &console_id) {
    try {
        auth_.restart_console(console_id);
        return Result<void>();
    } catch (const Auth::SignInRejected &) {
        return Result<void>::failure({"rejected", "Your sign-in has expired. Please sign in again."});
    } catch (const std::exception &e) {
        return Result<void>::failure({"restart", e.what()});
    }
}

}  // namespace xs
