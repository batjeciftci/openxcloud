#include "auth_internal.hpp"

#include <algorithm>
#include <stdexcept>

#include "http.hpp"
#include "xbox_protocol.hpp"
#include "ports/log_port.hpp"

namespace xs {

using namespace auth_detail;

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
