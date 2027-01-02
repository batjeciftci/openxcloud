#include "auth_internal.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <string_view>
#include <thread>

#include "http.hpp"
#include "xbox_protocol.hpp"
#include "ports/log_port.hpp"

namespace xs {
namespace auth_detail {
namespace {

// Public client ID used by xal-node / Greenlight; fine for now, the app should get its own.
const char *kDefaultClientId = "1f907974-e22b-4810-a9de-d9647380c97e";

// Fixed region-lock bypass exit IPs for the cloud offering login only.
struct RegionBypassIp {
    const char *code;
    const char *ip;
};
constexpr RegionBypassIp kRegionBypassIps[] = {
    {"br", "169.150.198.66"}, {"jp", "138.199.21.239"}, {"kr", "121.125.60.151"},
    {"pl", "45.134.212.66"},  {"us", "143.244.47.65"},
};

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

}  // namespace

const char *const kScope = "xboxlive.signin openid profile offline_access";
const char *const kMsaToken = "https://login.microsoftonline.com/consumers/oauth2/v2.0/token";
const char *const kLptScope = "service::http://Passport.NET/purpose::PURPOSE_XBOX_CLOUD_CONSOLE_TRANSFER_TOKEN";
// Order of preference per PROTOCOL.md §1.3: Game Pass Ultimate cloud streaming, then F2P/owned cloud titles.
const char *const kOfferings[2] = {"xgpuweb", "xgpuwebf2p"};
const Headers kXblHeaders = {{"x-xbl-contract-version", "1"},
                             {"Origin", "https://www.xbox.com"},
                             {"Referer", "https://www.xbox.com/"}};

// $XS_CLIENT_ID overrides the client ID (for testing other app registrations).
const char *client_id() {
    static const char *id = getenv("XS_CLIENT_ID") ? getenv("XS_CLIENT_ID") : kDefaultClientId;
    return id;
}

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

double now_unix_seconds() {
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

double jwt_expiry(const std::string &token) {
    json claims = jwt_claims(token);
    if (!claims.is_object()) return 0;
    auto exp = claims.find("exp");
    return exp != claims.end() && exp->is_number() ? exp->get<double>() : 0;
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

bool json_bool(const json &j, const char *key, bool fallback) {
    if (!j.is_object()) return fallback;
    auto it = j.find(key);
    return it != j.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

// Tolerates finite numbers and numeric strings; never throws on unexpected wire types.
double json_seconds(const json &j, const char *key, double fallback) {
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

}  // namespace auth_detail

using namespace auth_detail;

Auth::Auth(ports::StoragePort &storage, std::string token_key, Clock clock, Sleeper sleeper)
    : clock_(std::move(clock)),
      sleeper_(std::move(sleeper)),
      storage_(storage),
      token_key_(std::move(token_key)) {
    std::lock_guard<std::mutex> lock(mutex_);
    load_locked();
    applied_region_ = preferred_region_;
}

double Auth::current_time() const {
    return clock_ ? clock_() : now_unix_seconds();
}

void Auth::sleep_ms(int milliseconds) const {
    if (sleeper_) {
        sleeper_(milliseconds);
        return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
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

bool Auth::xhome_valid_locked() const {
    return !xhome_.gs_token.empty() && xhome_.expires >= current_time() + 300;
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
    if (!saved) {
        const std::string &err_code = saved.error().code;
        if (err_code == "storage.invalid_key") {
            const std::string tag = "storage_write_failed:invalid_key";
            LOGW("auth", "Could not save sign-in session (%s)", tag.c_str());
            throw AuthError(
                tag,
                "Couldn't save your sign-in session (storage_write_failed:invalid_key). Restart the app "
                "and try again.");
        }
        std::string tag = "storage_write_failed";
        static constexpr const char *kAllowedReasons[] = {
            "enospc", "eacces", "enoent", "erofs", "eexist", "symlink", "io",
        };
        static constexpr std::string_view kPrefix = "storage.write_failed.";
        if (err_code.size() > kPrefix.size() &&
            err_code.compare(0, kPrefix.size(), kPrefix) == 0) {
            const std::string_view suffix(err_code.data() + kPrefix.size(),
                                          err_code.size() - kPrefix.size());
            for (const char *reason : kAllowedReasons) {
                if (suffix == reason) {
                    tag = std::string("storage_write_failed:") + reason;
                    break;
                }
            }
        }
        LOGW("auth", "Could not save sign-in session (%s)", tag.c_str());
        throw AuthError(tag,
                        "Couldn't save your sign-in session (" + tag +
                            "). Check available storage and try again.");
    }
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

void Auth::sign_out() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++session_epoch_;
    ++cloud_config_epoch_;
    clear_tokens_locked(true);
    if (!storage_.remove(token_key_)) LOGW("auth", "Could not delete %s", token_key_.c_str());
}

void Auth::reload() {
    switch_storage_scope({});
}

void Auth::switch_storage_scope(const std::function<void()> &retarget) {
    // Lock order: refresh_mutex_ -> mutex_ -> storage leaf lock. Serializing against
    // refresh_mutex_ guarantees no in-flight refresh_msa()/ensure_session()/xbl_credential()
    // can commit or delete tokens.json under the wrong account scope.
    std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
    std::lock_guard<std::mutex> lock(mutex_);
    ++session_epoch_;
    ++cloud_config_epoch_;
    clear_tokens_locked(true);
    const std::string saved_preferred_region = preferred_region_;
    if (retarget) retarget();
    load_locked();
    if (!saved_preferred_region.empty()) preferred_region_ = saved_preferred_region;
    applied_region_ = preferred_region_;
}

void Auth::retarget_storage_scope(const std::function<void()> &retarget) {
    // Lock order: refresh_mutex_ -> mutex_ -> storage leaf lock. Serializing against
    // refresh_mutex_ prevents concurrent token refreshes from writing to the old slot during
    // a same-account slot migration while keeping live tokens and cloud-denial state intact.
    std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
    std::lock_guard<std::mutex> lock(mutex_);
    if (retarget) retarget();
}

}  // namespace xs
