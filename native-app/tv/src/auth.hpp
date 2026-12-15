// Microsoft account / Xbox Live sign-in and xCloud GSSV token chain.
//
// Chain: device code (microsoft.com/link) -> MSA token -> Xbox user token -> XSTS (gssv RP)
//        -> xgpuweb / xgpuwebf2p offering login -> gsToken + region baseUri.
// Sessions also need a Long Play Token (LPT) from login.live.com for their /connect step.
// (Forked from xbStreamTV's xHome auth; see PROTOCOL.md §1.3-1.4.)
#pragma once

#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

#include "http.hpp"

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

struct Profile {
    std::string gamertag;     // e.g. "Name#1234" style modern gamertag, or classic
    std::string display_name; // Xbox display name (may equal the gamertag)
    std::string real_name;    // Microsoft account name (from the sign-in ID token), may be empty
    std::string email;        // Microsoft account sign-in name, may be empty
    std::string picture_url;  // gamerpic (PNG), may be empty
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

    explicit Auth(std::string token_file);

    bool has_refresh_token() const;

    // Interactive sign-in; blocks until the user enters the code. Throws Expired, Cancelled or on failure.
    void login(const CodeCallback &on_code, const CancelCheck &cancelled = {});

    // Forget the account: deletes the token file.
    void sign_out();

    // Returns a valid xCloud token (prefers xgpuweb, falls back to xgpuwebf2p). Throws on failure.
    const CloudToken &cloud();

    // All logged-in offering tokens (primary first) so catalogs from xgpuweb and xgpuwebf2p can be merged.
    std::vector<CloudToken> cloud_tokens();

    // Signed-in account's details (Microsoft account + Xbox profile). Also refreshes cloud tokens.
    Profile profile();

    // Long Play Token (Passport console-transfer token) for POST {session}/connect. Throws on failure.
    std::string transfer_token();

    // xHome (Remote Play) token; refreshed via the saved refresh token when needed.
    const XhomeToken &xhome();

private:
    void load();
    void save();
    std::string refresh_msa();                 // returns MSA access token, rotates refresh token
    std::string xbl_user_token(const std::string &msa_access_token);
    void fetch_cloud(const std::string &msa_access_token);
    void fetch_cloud_with_user_token(const std::string &xbl_user_token);
    void fetch_xhome(const std::string &msa_access_token);
    void fetch_xhome_with_user_token(const std::string &xbl_user_token);
    bool login_offering(const std::string &offering, const std::string &xsts_token, CloudToken &out,
                        std::string &err);

    json id_claims_;                           // claims of the last ID token (name, email)
    std::string token_file_;
    std::string refresh_token_;
    std::vector<CloudToken> cloud_;
    XhomeToken xhome_;
    mutable std::recursive_mutex mutex_;
};

}  // namespace xs
