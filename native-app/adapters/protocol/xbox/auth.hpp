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

#include "adapters/protocol/xbox/http.hpp"
#include "adapters/protocol/xbox/xbl_credential.hpp"
#include "core/domain/console.hpp"
#include "core/domain/player_profile.hpp"
#include "core/ports/auth_port.hpp"
#include "core/ports/console_control_port.hpp"
#include "core/ports/session_auth_port.hpp"
#include "core/ports/storage_port.hpp"

namespace xs {

struct CloudToken {
    std::string offering;   // xgpuweb or xgpuwebf2p
    std::string gs_token;   // Bearer token for the xCloud GSSV REST API
    std::string base_uri;   // e.g. https://weu.core.gssv-play-prod.xboxlive.com
    std::string region;     // e.g. weu
    double expires = 0;     // unix time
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

    explicit Auth(ports::StoragePort &storage, std::string token_key = "tokens.json");

    bool has_refresh_token() const;

    // Interactive sign-in; blocks until the user enters the code. Throws Expired, Cancelled or on failure.
    void login(const CodeCallback &on_code, const CancelCheck &cancelled = {});

    // Validate the saved sign-in and refresh cloud/xHome tokens. Succeeds when cloud or Remote Play
    // (xHome) works; Remote Play-only accounts report cloud_available() == false.
    void ensure_session();

    // Forget the account: deletes the token file.
    void sign_out();

    // Returns a valid xCloud token (prefers xgpuweb, falls back to xgpuwebf2p). Throws on failure.
    const CloudToken &cloud();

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
    const XhomeToken &xhome();

    // Preferred xCloud region name (empty = Auto/default). Changing it drops cached cloud tokens
    // so the next catalog/session login selects the chosen region (or the offering default).
    void set_preferred_region(const std::string &region);
    std::vector<std::string> cloud_regions() const;
    std::string selected_cloud_region() const;
    std::string console_region() const { return xhome_.region; }
    bool cloud_available() const;
    bool cloud_region_unavailable() const;
    // Keep cached cloud tokens pinned while a live session still uses them; a region change
    // requested during the session is applied when the last session ends.
    void begin_session();
    void end_session();

private:
    void load();
    void save();
    std::string refresh_msa();                 // returns MSA access token, rotates refresh token
    std::string xbl_user_token(const std::string &msa_access_token);
    std::string gssv_xsts_token(const std::string &xbl_user_token);
    void fetch_cloud(const std::string &msa_access_token);
    void fetch_cloud_with_user_token(const std::string &xbl_user_token);
    void fetch_cloud_with_xsts(const std::string &xsts_token);
    void fetch_xhome(const std::string &msa_access_token);
    void fetch_xhome_with_user_token(const std::string &xbl_user_token);
    void fetch_xhome_with_xsts(const std::string &xsts_token);
    bool xhome_valid() const;
    bool login_offering(const std::string &offering, const std::string &xsts_token, CloudToken &out,
                        std::string &err, bool &denied);

    json id_claims_;                           // claims of the last ID token (name, email)
    ports::StoragePort &storage_;
    std::string token_key_;
    std::string refresh_token_;
    uint64_t session_epoch_ = 0;               // bumped whenever sign-out/login replaces session state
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
    bool cloud_unavailable_ = false;    // all cloud offerings denied; Remote Play-only session
    bool last_cloud_denied_ = false;
    std::string last_cloud_error_;
    int active_sessions_ = 0;           // live streams pinning cloud_
    mutable std::recursive_mutex mutex_;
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
    std::vector<std::string> cloud_regions() const override { return auth_.cloud_regions(); }
    std::string selected_cloud_region() const override { return auth_.selected_cloud_region(); }
    std::string selected_console_region() const override { return auth_.console_region(); }
    void set_preferred_region(const std::string &region) override { auth_.set_preferred_region(region); }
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
