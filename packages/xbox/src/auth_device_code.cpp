#include "auth_internal.hpp"

#include <stdexcept>

#include "http.hpp"
#include "xbox_protocol.hpp"
#include "ports/log_port.hpp"

namespace xs {

using namespace auth_detail;

namespace {

constexpr size_t kMaxOAuthErrorCodeLen = 40;

// Strict allowlist for OAuth wire "error" codes: [a-zA-Z0-9_-], 1..40 chars.
// Rejects emails, URLs, spaces, JWTs, paths, control chars, or long opaque tokens.
std::string sanitize_oauth_error_code(const std::string &raw) {
    if (raw.empty() || raw.size() > kMaxOAuthErrorCodeLen) return {};
    for (unsigned char c : raw) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return {};
    }
    return raw;
}

[[noreturn]] void throw_device_code_request_failure(long status) {
    LOGW("auth", "Device code request failed (HTTP %ld)", status);
    throw Auth::AuthError(
        "device_code_failed",
        "Couldn't request a sign-in code (HTTP " + std::to_string(status) +
            "). Check your connection and try again.");
}

[[noreturn]] void throw_oauth_token_error(long status, const std::string &raw_error) {
    const std::string code = sanitize_oauth_error_code(raw_error);
    LOGW("auth", "Device-code token request failed (HTTP %ld, error=%s)", status,
         code.empty() ? "unknown" : code.c_str());
    if (code == "authorization_declined" || code == "access_denied") {
        throw Auth::AuthError(
            "authorization_declined",
            "Sign-in was declined on Microsoft (authorization_declined). Try again and approve the request.");
    }
    if (code == "bad_verification_code") {
        throw Auth::AuthError(
            "bad_verification_code",
            "Sign-in code was not recognized (bad_verification_code). Try again with a new code.");
    }
    if (code == "invalid_grant") {
        throw Auth::AuthError(
            "invalid_grant",
            "Microsoft rejected the sign-in code (invalid_grant). Try again with a new code.");
    }
    if (code == "consent_required" || code == "interaction_required") {
        throw Auth::AuthError(
            "consent_required",
            "Additional Microsoft account approval is required (consent_required). Check your account on "
            "microsoft.com and try again.");
    }
    if (!code.empty()) {
        throw Auth::AuthError(
            "oauth_" + code,
            "Sign-in failed (HTTP " + std::to_string(status) + ": " + code +
                "). Check the code and your connection, then try again.");
    }
    throw Auth::AuthError(
        "oauth_failed",
        "Sign-in failed (HTTP " + std::to_string(status) +
            "). Check the code and your connection, then try again.");
}

}  // namespace

void Auth::login(const CodeCallback &on_code, const CancelCheck &cancelled) {
    auto r = http::post_form("https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode",
                             {{"client_id", client_id()}, {"scope", kScope}});
    if (!r.ok()) {
        if (is_transient_status(r.status)) throw_sign_in_transport_failure("Device code request", r);
        throw_device_code_request_failure(r.status);
    }
    const json dc = r.json_body();
    if (!dc.is_object()) throw_device_code_request_failure(r.status);
    const int expires_in = json_seconds_int(dc, "expires_in", 900, 1, 86400);
    const std::string verification_uri = json_string(dc, "verification_uri");
    const std::string user_code = json_string(dc, "user_code");
    const std::string device_code = json_string(dc, "device_code");
    if (device_code.empty()) throw_device_code_request_failure(r.status);
    on_code(verification_uri.empty() ? "https://www.microsoft.com/link" : verification_uri, user_code, expires_in);

    // Clamp to at least 1s so interval=0 cannot spin without sleeping or skip cancellation checks.
    int interval = json_seconds_int(dc, "interval", 5, 1, 60);
    const double deadline = current_time() + expires_in;
    int transient_errors = 0;
    while (current_time() < deadline) {
        // Sleep in short steps so a cancel is noticed quickly.
        for (int i = 0; i < interval * 5; i++) {
            if (cancelled && cancelled()) throw Cancelled();
            sleep_ms(200);
        }
        auto t = http::post_form(kMsaToken, {{"grant_type", "urn:ietf:params:oauth:grant-type:device_code"},
                                             {"client_id", client_id()},
                                             {"device_code", device_code}});
        const json tok = t.json_body();
        if (t.ok()) {
            if (!tok.is_object()) {
                LOGW("auth", "Device-code token response was not valid JSON");
                throw AuthError("missing_refresh_token",
                                "Sign-in response was incomplete. Please try again.");
            }
            const std::string refresh_token = json_string(tok, "refresh_token");
            if (refresh_token.empty()) {
                LOGW("auth", "Device-code token response missing refresh_token");
                throw AuthError("missing_refresh_token",
                                "Sign-in response was incomplete. Please try again.");
            }
            std::lock_guard<std::recursive_mutex> refresh_lock(refresh_mutex_);
            uint64_t epoch = 0;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                ++session_epoch_;
                ++cloud_config_epoch_;
                epoch = session_epoch_;
                clear_tokens_locked(false);
                refresh_token_ = refresh_token;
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
        } else if (err == "expired_token") {
            throw Expired();
        } else if (is_transient_status(t.status)) {
            // The user may be in the browser entering the code; keep polling through short network drops.
            if (++transient_errors > kMaxTransientPollErrors) throw_sign_in_transport_failure("Sign-in", t);
            LOGW("auth", "Device-code poll transient failure %d/%d (HTTP %ld)", transient_errors,
                 kMaxTransientPollErrors, t.status);
        } else {
            throw_oauth_token_error(t.status, err);
        }
    }
    throw Expired();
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

}  // namespace xs
