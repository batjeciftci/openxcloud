#include "auth_internal.hpp"

#include <algorithm>
#include <map>
#include <stdexcept>

#include "http.hpp"
#include "xbox_protocol.hpp"
#include "ports/log_port.hpp"

namespace xs {

using namespace auth_detail;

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

}  // namespace xs
