// Microsoft account / Xbox Live sign-in and xCloud GSSV token chain.
//
// Chain: device code (microsoft.com/link) -> MSA token -> Xbox user token -> XSTS (gssv RP)
//        -> xgpuweb / xgpuwebf2p offering login -> gsToken + region baseUri.
// Sessions also need a Long Play Token (LPT) from login.live.com for their /connect step.
// (Forked from xbStreamTV's xHome auth; see PROTOCOL.md §1.3-1.4.)
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "http.hpp"
#include "xbl_credential.hpp"
#include "domain/console.hpp"
#include "domain/player_profile.hpp"
#include "ports/auth_port.hpp"
#include "ports/console_control_port.hpp"
#include "ports/session_auth_port.hpp"
#include "ports/storage_port.hpp"

namespace xs {

struct CloudToken {
    std::string offering;   // xgpuweb or xgpuwebf2p
    std::string gs_token;   // Bearer token for the xCloud GSSV REST API
    std::string base_uri;   // e.g. https://weu.core.gssv-play-prod.xboxlive.com
    std::string region;     // e.g. weu
    double expires = 0;     // unix time
    // Verified Samsung CSE login served by the TV system TLS stack; false for clean GSSV logins.
    bool prefer_system_tls = false;
};

struct XhomeToken {
    std::string gs_token;   // Bearer token for xHome (Remote Play) REST
    std::string base_uri;   // e.g. https://uks.core.gssv-play-prodxhome.xboxlive.com
    std::string region;
    double expires = 0;
};

class Auth {
public:
    // Called with (verification_uri, user_code, seconds until the code expires) when the user needs to sign in.
    using CodeCallback = std::function<void(const std::string &uri, const std::string &code, int expires_in)>;
    // Polled while waiting; return true to abandon sign-in (login() then throws Cancelled).
    using CancelCheck = std::function<bool()>;
    struct Cancelled : std::runtime_error {
        Cancelled() : std::runtime_error("Sign-in cancelled") {}
    };
    // The saved sign-in was rejected by Microsoft (revoked or expired): sign in again.
    struct SignInRejected : std::runtime_error {
        SignInRejected() : std::runtime_error("Your sign-in has expired. Please sign in again.") {}
    };
    struct Expired : std::runtime_error {
        Expired() : std::runtime_error("Sign-in code expired") {}
    };
    // Classified Xbox auth failure: stable code plus a user-safe message (never tokens/PII).
    struct AuthError : std::runtime_error {
        AuthError(std::string error_code, std::string error_message)
            : std::runtime_error(error_message), code(std::move(error_code)),
              user_message(std::move(error_message)) {}
        std::string code;
        std::string user_message;
    };

    using Clock = std::function<double()>;
    using Sleeper = std::function<void(int milliseconds)>;
    static constexpr double kCloudDenialCooldownSeconds = 300.0;

    explicit Auth(ports::StoragePort &storage, std::string token_key = "tokens.json",
                  Clock clock = {}, Sleeper sleeper = {});

    bool has_refresh_token() const;

    // Interactive sign-in; blocks until the user enters the code. Throws Expired, Cancelled or on failure.
    void login(const CodeCallback &on_code, const CancelCheck &cancelled = {});

    // Validate the saved sign-in and refresh cloud/xHome tokens. Succeeds when cloud or Remote Play
    // (xHome) works; Remote Play-only accounts report cloud_available() == false.
    void ensure_session();

    // Forget the account: deletes the token file.
    void sign_out();

    // Clears all in-memory tokens/claims and reloads tokens.json from the current storage scope.
    void reload();

    // Atomically invalidates in-memory credentials, retargets storage via `retarget`, and reloads
    // tokens.json from the new storage scope while blocking concurrent token refreshes.
    // `retarget` must only retarget storage (never call back into Auth).
    void switch_storage_scope(const std::function<void()> &retarget);

    // Atomically retargets storage for the same signed-in account while blocking concurrent
    // token refreshes, without clearing live in-memory credentials or cloud-denial state.
    // `retarget` must only touch storage (never call back into Auth).
    void retarget_storage_scope(const std::function<void()> &retarget);

    // Returns a valid xCloud token (prefers xgpuweb, falls back to xgpuwebf2p). Throws on failure.
    CloudToken cloud();

    // All logged-in offering tokens (primary first) so catalogs from xgpuweb and xgpuwebf2p can be merged.
    std::vector<CloudToken> cloud_tokens();

    // Signed-in account's details (Microsoft account + Xbox profile). Also refreshes cloud tokens.
    PlayerProfile profile();

    // Cached XBL3.0 credential for http://xboxlive.com services; refreshes via XSTS when expired.
    Result<XblCredential> xbl_credential();

    // Long Play Token (Passport console-transfer token) for POST {session}/connect. Throws on failure.
    std::string transfer_token();

    // Send the SmartGlass power/reboot command to the linked console. Throws a user-safe reason on failure.
    void restart_console(const ConsoleId &console_id);

    // xHome (Remote Play) token; refreshed via the saved refresh token when needed.
    XhomeToken xhome();

    // Preferred xCloud region name (empty = Auto/default). Changing it drops cached cloud tokens
    // so the next catalog/session login selects the chosen region (or the offering default).
    void set_preferred_region(const std::string &region);
    // Optional region-lock bypass country code ("off" or br/jp/kr/pl/us). Changing it drops
    // cached cloud tokens so the next offering login sends the bypass country IP.
    void set_region_bypass(const std::string &code);
    std::vector<std::string> cloud_regions() const;
    std::string selected_cloud_region() const;
    std::string console_region() const;
    bool cloud_available() const;
    bool cloud_region_unavailable() const;
    // Keep cached cloud tokens pinned while a live session still uses them; a region change
    // requested during the session is applied when the last session ends.
    void begin_session();
    void end_session();

private:
    struct CloudFetchResult {
        std::vector<CloudToken> tokens;
        std::vector<std::string> regions;
        bool all_denied = false;
        std::string last_error;
    };

    void load_locked();
    void save_locked();
    void clear_tokens_locked(bool clear_regions);
    void merge_regions_locked(const std::vector<std::string> &discovered);
    std::string refresh_msa();                 // returns MSA access token, rotates refresh token
    std::string xbl_user_token(const std::string &msa_access_token);
    std::string gssv_xsts_token(const std::string &xbl_user_token);
    double current_time() const;
    void sleep_ms(int milliseconds) const;
    void reconcile_samsung_cloud_tokens_locked();
    bool needs_byo_mtls_refresh_locked() const;
    bool cloud_valid_locked(double now_ts) const;
    void prune_expired_cloud_locked(double now_ts);
    bool cloud_denial_active_locked(double now_ts) const;
    bool xhome_valid_locked() const;
    static bool login_offering(const std::string &offering, const std::string &xsts_token,
                               const std::string &preferred_region, const std::string &applied_region_bypass,
                               double now_ts, CloudToken &out, std::vector<std::string> &regions_out,
                               std::string &err, bool &denied);
    static CloudFetchResult fetch_cloud_with_xsts(const std::string &xsts_token,
                                                  const std::string &preferred_region,
                                                  const std::string &applied_region_bypass,
                                                  double now_ts);
    static XhomeToken fetch_xhome_with_xsts(const std::string &xsts_token, double now_ts);

    Clock clock_;
    Sleeper sleeper_;
    json id_claims_;                           // claims of the last ID token (name, email)
    ports::StoragePort &storage_;
    std::string token_key_;
    std::string refresh_token_;
    uint64_t session_epoch_ = 0;               // bumped whenever sign-out/login replaces session state
    uint64_t cloud_config_epoch_ = 0;          // bumped whenever region/bypass invalidates cloud_
    std::string msa_access_;
    double msa_access_expires_ = 0;
    std::string xbl_user_token_;
    double xbl_user_token_expires_ = 0;
    std::string gssv_xsts_;
    double gssv_xsts_expires_ = 0;
    std::string xbl_xuid_;
    std::string xbl_uhs_;
    std::string xbl_xsts_;
    double xbl_xsts_expires_ = 0;
    std::vector<CloudToken> cloud_;
    XhomeToken xhome_;
    std::vector<std::string> regions_;  // xCloud region names discovered from offering login
    std::string preferred_region_;      // empty = Auto (offering default)
    std::string applied_region_;        // region cached cloud_ credentials belong to
    std::string region_bypass_ = "off";         // requested bypass country code ("off" = disabled)
    std::string applied_region_bypass_ = "off"; // bypass code cached cloud_ credentials belong to
    bool cloud_unavailable_ = false;    // all cloud offerings denied; Remote Play-only session
    double cloud_unavailable_until_ = 0;  // cooldown deadline before retrying denied cloud offerings
    bool last_cloud_denied_ = false;
    std::string last_cloud_error_;
    int active_sessions_ = 0;           // live streams pinning cloud_
    bool byo_mtls_refresh_attempted_ = false;  // one-shot refresh when BYO cert is added after sign-in
    // Lock order: refresh_mutex_ -> mutex_. mutex_ is never held across network I/O;
    // refresh_mutex_ is only acquired by worker-side token refreshes, never by UI getters/setters.
    mutable std::mutex mutex_;
    mutable std::recursive_mutex refresh_mutex_;
};

// AuthPort + SessionAuthPort + ConsoleControlPort adapter over the Xbox wire client.
class XboxAuthClient : public ports::AuthPort, public ports::SessionAuthPort, public ports::ConsoleControlPort {
public:
    explicit XboxAuthClient(Auth &auth) : auth_(auth) {}
    bool has_session() const override { return auth_.has_refresh_token(); }
    Result<AuthSession> sign_in(const CodeCallback &on_code, const CancelCheck &cancelled) override;
    Result<AuthSession> restore_session() override;
    Result<PlayerProfile> profile() override;
    void sign_out() override { auth_.sign_out(); }
    void reload_session() override { auth_.reload(); }
    void switch_storage_scope(const std::function<void()> &retarget) override {
        auth_.switch_storage_scope(retarget);
    }
    void retarget_storage_scope(const std::function<void()> &retarget) override {
        auth_.retarget_storage_scope(retarget);
    }
    std::vector<std::string> cloud_regions() const override { return auth_.cloud_regions(); }
    std::string selected_cloud_region() const override { return auth_.selected_cloud_region(); }
    std::string selected_console_region() const override { return auth_.console_region(); }
    void set_preferred_region(const std::string &region) override { auth_.set_preferred_region(region); }
    void set_region_bypass(const std::string &code) override { auth_.set_region_bypass(code); }
    bool cloud_available() const override { return auth_.cloud_available(); }
    bool cloud_region_unavailable() const override { return auth_.cloud_region_unavailable(); }

    std::vector<ports::CloudCredential> cloud_credentials() override;
    ports::CloudCredential cloud_credential() override;
    ports::XhomeCredential xhome_credential() override;
    Result<XblCredential> xbl_credential();
    std::string transfer_token() override { return auth_.transfer_token(); }
    void begin_session() override { auth_.begin_session(); }
    void end_session() override { auth_.end_session(); }
    Result<void> restart_console(const ConsoleId &console_id) override;

private:
    Auth &auth_;
};

}  // namespace xs
