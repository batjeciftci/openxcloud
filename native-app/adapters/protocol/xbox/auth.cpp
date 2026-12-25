#include "adapters/protocol/xbox/auth.hpp"


#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <thread>

#include "adapters/protocol/xbox/http.hpp"
#include "adapters/protocol/xbox/xbox_protocol.hpp"
#include "core/ports/log_port.hpp"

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
    throw std::runtime_error(what + " failed (" + std::to_string(r.status) + "): " +
                             (r.error.empty() ? r.body.substr(0, 300) : r.error));
}

[[noreturn]] void throw_xsts_failure(const char *what, const Response &r) {
    const json body = r.json_body();
    const uint64_t xerr = parse_xsts_xerr(body);
    const XboxAuthFailure failure = classify_xsts_failure(r.status, body, r.error);
    LOGW("auth", "%s failed (HTTP %ld, XErr %llu): %s", what, r.status,
         static_cast<unsigned long long>(xerr), failure.code.c_str());
    throw Auth::AuthError(failure.code, failure.message);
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

}  // namespace

Auth::Auth(ports::StoragePort &storage, std::string token_key)
    : storage_(storage), token_key_(std::move(token_key)) {
    load();
    applied_region_ = preferred_region_;
}

void Auth::load() {
    auto loaded = storage_.load(token_key_);
    if (!loaded || !loaded->has_value()) return;
    json j = json::parse(**loaded, nullptr, false);
    if (j.is_discarded()) return;
    refresh_token_ = j.value("/msa/refresh_token"_json_pointer, "");
    if (j.contains("xhome") && j["xhome"].is_object()) {
        const auto &x = j["xhome"];
        xhome_ = {x.value("gsToken", ""), x.value("baseUri", ""), x.value("region", ""), x.value("expires", 0.0)};
    } else {
        xhome_ = {};
    }
    cloud_.clear();
    if (j.contains("cloud") && j["cloud"].is_object() && j["cloud"].contains("tokens") &&
        j["cloud"]["tokens"].is_array()) {
        for (const auto &t : j["cloud"]["tokens"]) {
            CloudToken ct{t.value("offering", ""), t.value("gsToken", ""), t.value("baseUri", ""),
                          t.value("region", ""), t.value("expires", 0.0)};
            if (!ct.gs_token.empty()) cloud_.push_back(std::move(ct));
        }
    }
    regions_.clear();
    if (j.contains("regions") && j["regions"].is_array()) {
        for (const auto &r : j["regions"])
            if (r.is_string() && !r.get<std::string>().empty()) regions_.push_back(r.get<std::string>());
    }
    if (regions_.empty())
        for (const auto &c : cloud_)
            if (!c.region.empty()) regions_.push_back(c.region);
    preferred_region_ = j.value("preferred_region", "");
    cloud_unavailable_ = false;
    last_cloud_denied_ = false;
    last_cloud_error_.clear();
}

// Persist atomically (temp file + fsync + rename) with mode 0600: the refresh token rotates on
// every MSA refresh, and a torn write would lose the account sign-in.
void Auth::save() {
    json j = {{"msa", {{"refresh_token", refresh_token_}}}, {"cloud", {{"tokens", json::array()}}}};
    for (const auto &c : cloud_) {
        j["cloud"]["tokens"].push_back({{"offering", c.offering}, {"gsToken", c.gs_token},
                                        {"baseUri", c.base_uri}, {"region", c.region}, {"expires", c.expires}});
    }
    if (!xhome_.gs_token.empty()) {
        j["xhome"] = {{"gsToken", xhome_.gs_token}, {"baseUri", xhome_.base_uri},
                      {"region", xhome_.region}, {"expires", xhome_.expires}};
    }
    j["regions"] = regions_;
    j["preferred_region"] = preferred_region_;
    auto saved = storage_.save(token_key_, j.dump(2));
    if (!saved) throw std::runtime_error("Can't write " + token_key_ + ": " + saved.error().message_key);
}

bool Auth::has_refresh_token() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return !refresh_token_.empty();
}

void Auth::login(const CodeCallback &on_code, const CancelCheck &cancelled) {
    auto r = http::post_form("https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode",
                             {{"client_id", client_id()}, {"scope", kScope}});
    if (!r.ok()) fail("Device code request", r);
    json dc = r.json_body();
    int expires_in = dc.value("expires_in", 900);
    on_code(dc.value("verification_uri", "https://www.microsoft.com/link"), dc.value("user_code", ""), expires_in);

    int interval = dc.value("interval", 5);
    double deadline = now() + expires_in;
    while (now() < deadline) {
        // Sleep in short steps so a cancel is noticed quickly.
        for (int i = 0; i < interval * 5; i++) {
            if (cancelled && cancelled()) throw Cancelled();
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        auto t = http::post_form(kMsaToken, {{"grant_type", "urn:ietf:params:oauth:grant-type:device_code"},
                                             {"client_id", client_id()},
                                             {"device_code", dc.value("device_code", "")}});
        json tok = t.json_body();
        if (t.ok()) {
            std::lock_guard<std::recursive_mutex> lock(mutex_);
            ++session_epoch_;
            refresh_token_ = tok.value("refresh_token", "");
            msa_access_ = tok.value("access_token", "");
            msa_access_expires_ = msa_access_.empty() ? 0 : now() + tok.value("expires_in", 3600);
            if (tok.contains("id_token")) id_claims_ = jwt_claims(tok.value("id_token", ""));
            xbl_user_token_.clear();
            xbl_user_token_expires_ = 0;
            gssv_xsts_.clear();
            gssv_xsts_expires_ = 0;
            xbl_xuid_.clear();
            xbl_uhs_.clear();
            xbl_xsts_.clear();
            xbl_xsts_expires_ = 0;
            cloud_.clear();
            xhome_ = {};
            cloud_unavailable_ = false;
            last_cloud_denied_ = false;
            last_cloud_error_.clear();
            try {
                ensure_session();
            } catch (...) {
                // A failed initial sign-in must not leave a token file that traps every launch.
                ++session_epoch_;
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
                xhome_ = {};
                cloud_unavailable_ = false;
                last_cloud_denied_ = false;
                last_cloud_error_.clear();
                if (!storage_.remove(token_key_))
                    LOGW("auth", "Could not delete %s after failed sign-in", token_key_.c_str());
                throw;
            }
            return;
        }
        std::string err = tok.is_object() ? tok.value("error", "") : "";
        if (err == "slow_down") interval += 5;
        else if (err != "authorization_pending") fail("Sign-in", t);
    }
    throw Expired();
}

void Auth::sign_out() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    ++session_epoch_;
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
    regions_.clear();
    xhome_ = {};
    cloud_unavailable_ = false;
    last_cloud_denied_ = false;
    last_cloud_error_.clear();
    if (!storage_.remove(token_key_)) LOGW("auth", "Could not delete %s", token_key_.c_str());
}

std::string Auth::refresh_msa() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (refresh_token_.empty()) throw std::runtime_error("Not signed in");
    if (!msa_access_.empty() && msa_access_expires_ > now() + 60) return msa_access_;
    auto r = http::post_form(kMsaToken, {{"client_id", client_id()},
                                         {"grant_type", "refresh_token"},
                                         {"refresh_token", refresh_token_},
                                         {"scope", kScope}});
    if (r.status == 400 || r.status == 401) {
        // invalid_grant etc.: the refresh token is no good any more.
        LOGW("auth", "Refresh rejected (%ld): %s", r.status, r.body.substr(0, 200).c_str());
        sign_out();
        throw SignInRejected();
    }
    if (!r.ok()) fail("Token refresh", r);
    json tok = r.json_body();
    refresh_token_ = tok.value("refresh_token", refresh_token_);
    msa_access_ = tok.value("access_token", "");
    msa_access_expires_ = msa_access_.empty() ? 0 : now() + tok.value("expires_in", 3600);
    if (tok.contains("id_token")) id_claims_ = jwt_claims(tok.value("id_token", ""));
    save();
    return msa_access_;
}

double jwt_expiry(const std::string &token) {
    json claims = jwt_claims(token);
    if (!claims.is_object()) return 0;
    auto exp = claims.find("exp");
    return exp != claims.end() && exp->is_number() ? exp->get<double>() : 0;
}

std::string Auth::xbl_user_token(const std::string &msa_access_token) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!xbl_user_token_.empty() && xbl_user_token_expires_ > now() + 60) return xbl_user_token_;
    auto u = http::post_json("https://user.auth.xboxlive.com/user/authenticate",
                             {{"Properties", {{"AuthMethod", "RPS"},
                                              {"RpsTicket", "d=" + msa_access_token},
                                              {"SiteName", "user.auth.xboxlive.com"}}},
                              {"RelyingParty", "http://auth.xboxlive.com"},
                              {"TokenType", "JWT"}},
                             kXblHeaders);
    if (!u.ok()) throw_xsts_failure("Xbox user auth", u);
    xbl_user_token_ = u.json_body().value("Token", "");
    const double exp = jwt_expiry(xbl_user_token_);
    xbl_user_token_expires_ = exp > 0 ? exp : 0;
    return xbl_user_token_;
}

PlayerProfile Auth::profile() {
    std::unique_lock<std::recursive_mutex> lock(mutex_);
    ensure_session();
    std::string user = xbl_user_token(refresh_msa());

    PlayerProfile p;
    if (id_claims_.is_object()) {
        p.real_name = id_claims_.value("name", "");
    }
    const uint64_t epoch = session_epoch_;
    // Token provisioning is complete; profile HTTP can run alongside catalog/consoles reads.
    lock.unlock();

    // XSTS for Xbox Live services, then the profile settings.
    auto x = http::post_json("https://xsts.auth.xboxlive.com/xsts/authorize",
                             {{"Properties", {{"SandboxId", "RETAIL"}, {"UserTokens", {user}}}},
                              {"RelyingParty", "http://xboxlive.com"},
                              {"TokenType", "JWT"}},
                             kXblHeaders);
    if (!x.ok()) throw_xsts_failure("XSTS (xboxlive)", x);
    json xj = x.json_body();
    json xui = xj["DisplayClaims"]["xui"][0];
    std::string uhs = xui.value("uhs", ""), xid = xui.value("xid", "");
    p.gamertag = xui.value("gtg", "");
    const std::string xbl_token = json_string(xj, "Token");
    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        if (session_epoch_ == epoch && !refresh_token_.empty() && !uhs.empty() && !xbl_token.empty()) {
            const double exp = jwt_expiry(xbl_token);
            xbl_xuid_ = xid;
            xbl_uhs_ = uhs;
            xbl_xsts_ = xbl_token;
            xbl_xsts_expires_ = exp > 0 ? exp : now() + 3600;
        }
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
    json body = r.json_body();
    std::map<std::string, std::string> settings;
    for (const auto &s : body["profileUsers"][0]["settings"]) settings[s.value("id", "")] = s.value("value", "");
    std::string modern = settings["ModernGamertag"], suffix = settings["ModernGamertagSuffix"];
    if (!modern.empty()) p.gamertag = suffix.empty() ? modern : modern + "#" + suffix;
    else if (!settings["Gamertag"].empty()) p.gamertag = settings["Gamertag"];
    p.display_name = settings["GameDisplayName"].empty() ? p.gamertag : settings["GameDisplayName"];
    p.picture_url = settings["GameDisplayPicRaw"];
    return p;
}

Result<XblCredential> Auth::xbl_credential() {
    uint64_t epoch = 0;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        if (refresh_token_.empty())
            return Result<XblCredential>::failure({"unauthenticated", "auth.required"});
        if (!xbl_uhs_.empty() && !xbl_xsts_.empty() && xbl_xsts_expires_ > now() + 60)
            return XblCredential{xbl_xuid_, xbl_uhs_, xbl_xsts_};
        epoch = session_epoch_;
    }
    Response x;
    try {
        const std::string user = xbl_user_token(refresh_msa());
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
    if (exp <= 0) exp = now() + 3600;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        if (session_epoch_ != epoch || refresh_token_.empty())
            return Result<XblCredential>::failure({"unauthenticated", "auth.required"});
        xbl_xuid_ = xid;
        xbl_uhs_ = uhs;
        xbl_xsts_ = token;
        xbl_xsts_expires_ = exp;
    }
    return XblCredential{xid, uhs, token};
}

void Auth::fetch_cloud(const std::string &msa_access_token) {
    fetch_cloud_with_user_token(xbl_user_token(msa_access_token));
}

bool Auth::login_offering(const std::string &offering, const std::string &xsts_token, CloudToken &out,
                          std::string &err, bool &denied) {
    denied = false;
    const std::string url = "https://" + offering + ".gssv-play-prod.xboxlive.com/v2/login/user";
    auto h = http::post_json(url, {{"token", xsts_token}, {"offeringId", offering}},
                             {{"x-gssv-client", "XboxComBrowser"}, {"Cache-Control", "no-store"}});
    if (!h.ok()) {
        denied = is_cloud_offering_denied(h.status, h.body);
        err = offering + " login failed (" + std::to_string(h.status) + "): " +
              (h.error.empty() ? h.body.substr(0, 200) : h.error);
        LOGW("auth", "%s", err.c_str());
        return false;
    }
    json body = h.json_body();
    if (!body.is_object()) {
        err = offering + " login: response is not JSON";
        return false;
    }
    std::string gs = body.value("gsToken", "");
    const json *regions = nullptr;
    if (body.contains("offeringSettings") && body["offeringSettings"].is_object() &&
        body["offeringSettings"].contains("regions") && body["offeringSettings"]["regions"].is_array())
        regions = &body["offeringSettings"]["regions"];
    std::string base, region;
    if (regions) {
        std::string pref_base, pref_name;
        for (const auto &r : *regions) {
            if (!r.is_object()) continue;
            std::string bu = r.value("baseUri", "");
            if (bu.empty()) continue;
            std::string name = r.value("name", "");
            if (!name.empty() && std::find(regions_.begin(), regions_.end(), name) == regions_.end())
                regions_.push_back(name);
            if (!preferred_region_.empty() && name == preferred_region_) {
                pref_base = bu;
                pref_name = name;
            }
            if (region.empty() || r.value("isDefault", false)) {
                base = bu;
                region = name;
                if (r.value("isDefault", false)) break;
            }
        }
        // The default loop may break early; finish collecting region names for the picker.
        for (const auto &r : *regions) {
            if (!r.is_object()) continue;
            std::string name = r.value("name", "");
            if (!name.empty() && std::find(regions_.begin(), regions_.end(), name) == regions_.end())
                regions_.push_back(name);
        }
        if (!pref_base.empty()) {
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
    out.expires = now() + body.value("durationInSeconds", 0);
    LOGI("auth", "xCloud offering %s region %s (%s)", offering.c_str(), region.c_str(), out.base_uri.c_str());
    return true;
}

std::string Auth::gssv_xsts_token(const std::string &user_token) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!gssv_xsts_.empty() && gssv_xsts_expires_ > now() + 60) return gssv_xsts_;
    auto x = http::post_json("https://xsts.auth.xboxlive.com/xsts/authorize",
                             {{"Properties", {{"SandboxId", "RETAIL"},
                                              {"UserTokens", {user_token}}}},
                              {"RelyingParty", "http://gssv.xboxlive.com/"},
                              {"TokenType", "JWT"}},
                             kXblHeaders);
    if (!x.ok()) throw_xsts_failure("XSTS (gssv)", x);
    gssv_xsts_ = x.json_body().value("Token", "");
    const double exp = jwt_expiry(gssv_xsts_);
    gssv_xsts_expires_ = exp > 0 ? exp : 0;
    return gssv_xsts_;
}

void Auth::fetch_cloud_with_user_token(const std::string &user_token) {
    fetch_cloud_with_xsts(gssv_xsts_token(user_token));
}

void Auth::fetch_cloud_with_xsts(const std::string &xsts) {
    std::vector<CloudToken> tokens;
    std::string last_err;
    bool all_denied = true;
    for (const char *offering : kOfferings) {
        CloudToken ct;
        std::string err;
        bool denied = false;
        if (login_offering(offering, xsts, ct, err, denied)) tokens.push_back(std::move(ct));
        else {
            last_err = err;
            if (!denied) all_denied = false;
        }
    }
    last_cloud_denied_ = tokens.empty() && all_denied;
    if (tokens.empty()) {
        last_cloud_error_ = last_err;
        if (last_cloud_denied_)
            throw AuthError("cloud_region_unavailable",
                            "Xbox Cloud Gaming isn't available in your region. Remote Play is ready.");
        throw AuthError("cloud_failed", "Couldn't reach Xbox Cloud Gaming. Check your connection and try again.");
    }
    cloud_ = std::move(tokens);
    last_cloud_denied_ = false;
    last_cloud_error_.clear();
}

bool Auth::xhome_valid() const {
    return !xhome_.gs_token.empty() && xhome_.expires >= now() + 300;
}

void Auth::ensure_session() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const bool have_cloud = !cloud_.empty() && cloud_.front().expires >= now() + 300;
    const bool have_xhome = xhome_valid();
    if (have_cloud && have_xhome) {
        cloud_unavailable_ = false;
        return;
    }
    if (cloud_unavailable_ && have_xhome) return;
    if (!have_cloud) cloud_.clear();
    if (!have_xhome) xhome_ = {};
    const std::string access = refresh_msa();
    const std::string user = xbl_user_token(access);
    const std::string xsts = gssv_xsts_token(user);
    bool cloud_ok = have_cloud;
    std::string cloud_error;
    if (!have_cloud) {
        try {
            fetch_cloud_with_xsts(xsts);
            cloud_ok = true;
            cloud_unavailable_ = false;
            last_cloud_denied_ = false;
            last_cloud_error_.clear();
        } catch (const std::exception &e) {
            cloud_error = e.what();
            if (last_cloud_denied_) {
                cloud_unavailable_ = true;
                last_cloud_error_ = cloud_error;
                LOGW("auth",
                     "Xbox Cloud Gaming is unavailable for this account or region (offering denied); continuing "
                     "with Remote Play");
            } else {
                cloud_unavailable_ = false;
                LOGW("auth", "Xbox Cloud Gaming login failed: %s", cloud_error.c_str());
            }
        }
    }
    bool xhome_ok = have_xhome;
    std::string xhome_error;
    if (!have_xhome) {
        try {
            fetch_xhome_with_xsts(xsts);
            xhome_ok = true;
        } catch (const std::exception &e) {
            xhome_error = e.what();
            LOGW("auth", "xHome Remote Play login failed: %s", xhome_error.c_str());
        }
    }
    if (!cloud_ok && !xhome_ok) {
        LOGW("auth", "Xbox initialization failed: cloud=%s xHome=%s",
             cloud_error.empty() ? "unavailable" : cloud_error.c_str(),
             xhome_error.empty() ? "unavailable" : xhome_error.c_str());
        if (last_cloud_denied_)
            throw AuthError("cloud_region_unavailable",
                            "Xbox Cloud Gaming isn't available in this account's region and Remote Play couldn't be "
                            "set up. Check your connection and try again.");
        throw AuthError("xbox_unavailable",
                        "Couldn't set up Xbox Cloud Gaming or Remote Play. Check your connection and try again.");
    }
    save();
}

bool Auth::cloud_available() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return !cloud_unavailable_ && !cloud_.empty();
}

bool Auth::cloud_region_unavailable() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return cloud_unavailable_;
}

const CloudToken &Auth::cloud() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (cloud_unavailable_ && xhome_valid())
        throw AuthError("cloud_region_unavailable",
                        "Xbox Cloud Gaming isn't available in your region. Remote Play is ready.");
    if (cloud_.empty() || cloud_.front().expires < now() + 300) {
        cloud_.clear();
        try {
            fetch_cloud(refresh_msa());
            cloud_unavailable_ = false;
            save();
        } catch (const AuthError &) {
            if (last_cloud_denied_) cloud_unavailable_ = true;
            throw;
        }
    }
    return cloud_.front();
}

std::vector<CloudToken> Auth::cloud_tokens() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (cloud_unavailable_ && xhome_valid()) return {};
    if (cloud_.empty() || cloud_.front().expires < now() + 300) {
        cloud_.clear();
        try {
            fetch_cloud(refresh_msa());
            cloud_unavailable_ = false;
            save();
        } catch (const AuthError &) {
            if (last_cloud_denied_) cloud_unavailable_ = true;
            throw;
        }
    }
    return cloud_;
}

void Auth::fetch_xhome(const std::string &msa_access_token) {
    fetch_xhome_with_user_token(xbl_user_token(msa_access_token));
}

void Auth::fetch_xhome_with_user_token(const std::string &user_token) {
    fetch_xhome_with_xsts(gssv_xsts_token(user_token));
}

void Auth::fetch_xhome_with_xsts(const std::string &xsts) {
    auto h = http::post_json("https://xhome.gssv-play-prod.xboxlive.com/v2/login/user",
                             {{"token", xsts}, {"offeringId", "xhome"}},
                             {{"x-gssv-client", "XboxComBrowser"}, {"Cache-Control", "no-store"}});
    if (!h.ok()) fail("xHome login", h);
    json xh = h.json_body();
    if (!xh.is_object()) throw std::runtime_error("xHome login: response is not JSON");
    std::string gs = xh.value("gsToken", ""), base, region;
    const bool has_regions = xh.contains("offeringSettings") && xh["offeringSettings"].is_object() &&
                             xh["offeringSettings"].contains("regions") &&
                             xh["offeringSettings"]["regions"].is_array();
    std::string regions_log;
    if (has_regions) {
        bool selected_default = false;
        for (const auto &r : xh["offeringSettings"]["regions"]) {
            if (!r.is_object()) continue;
            const std::string bu = r.value("baseUri", "");
            const std::string name = r.value("name", "");
            const bool is_default = r.value("isDefault", false);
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
         has_regions ? (regions_log.empty() ? "none" : regions_log.c_str()) : "absent");
    if (gs.empty() || base.empty()) throw std::runtime_error("xHome login: missing gsToken or region");
    xhome_ = {gs, trim_slash(base), region, now() + xh.value("durationInSeconds", 0)};
    LOGI("auth", "xHome region %s (%s)", region.c_str(), xhome_.base_uri.c_str());
}

const XhomeToken &Auth::xhome() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (xhome_.gs_token.empty() || xhome_.expires < now() + 300) {
        fetch_xhome(refresh_msa());
        save();
    }
    return xhome_;
}

std::vector<std::string> Auth::cloud_regions() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    std::vector<std::string> out = regions_;
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::string Auth::selected_cloud_region() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return cloud_.empty() ? "" : cloud_.front().region;
}

void Auth::set_preferred_region(const std::string &region) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    cloud_unavailable_ = false;
    last_cloud_denied_ = false;
    last_cloud_error_.clear();
    if (preferred_region_ == region) return;
    preferred_region_ = region;
    if (active_sessions_ > 0) {
        LOGI("auth", "Cloud region preference deferred until the active session ends");
        return;
    }
    // Re-login on the next fetch so both Auto and a named region take effect immediately.
    cloud_.clear();
    applied_region_ = region;
}

void Auth::begin_session() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    active_sessions_++;
}

void Auth::end_session() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (active_sessions_ > 0) active_sessions_--;
    if (active_sessions_ == 0 && preferred_region_ != applied_region_) {
        cloud_.clear();
        applied_region_ = preferred_region_;
        LOGI("auth", "Applied deferred cloud region preference: %s",
             preferred_region_.empty() ? "Auto" : preferred_region_.c_str());
    }
}

std::string Auth::transfer_token() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (refresh_token_.empty()) throw std::runtime_error("Not signed in");
    auto r = http::post_form("https://login.live.com/oauth20_token.srf",
                             {{"client_id", client_id()},
                              {"grant_type", "refresh_token"},
                              {"refresh_token", refresh_token_},
                              {"scope", kLptScope}});
    if (!r.ok()) fail("Cloud transfer token", r);
    std::string lpt = r.json_body().value("access_token", "");
    if (lpt.empty()) throw std::runtime_error("Cloud transfer token: empty access_token");
    return lpt;
}

void Auth::restart_console(const ConsoleId &console_id) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (console_id.empty()) throw std::runtime_error("No linked console was found.");
    std::string user_token;
    try {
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
        out.push_back({offering_for(token.offering), token.gs_token, token.base_uri, token.region, token.expires});
    }
    return out;
}

ports::CloudCredential XboxAuthClient::cloud_credential() {
    const CloudToken &token = auth_.cloud();
    return {offering_for(token.offering), token.gs_token, token.base_uri, token.region, token.expires};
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
