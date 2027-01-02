// Authentication port: sign-in lifecycle, session restore and profile.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "domain/auth.hpp"
#include "domain/errors.hpp"
#include "domain/player_profile.hpp"

namespace xs::ports {

class AuthPort {
public:
    using CodeCallback = std::function<void(const SignInRequest &)>;
    using CancelCheck = std::function<bool()>;

    virtual ~AuthPort() = default;
    virtual bool has_session() const = 0;
    // Interactive device-code sign-in; returns the completed session or a domain error.
    virtual Result<AuthSession> sign_in(const CodeCallback &on_code, const CancelCheck &cancelled) = 0;
    virtual Result<AuthSession> restore_session() = 0;
    virtual Result<PlayerProfile> profile() = 0;
    virtual void sign_out() = 0;
    // Clears in-memory credentials and reloads the persisted session for the current storage scope.
    virtual void reload_session() {}
    // Atomically invalidates in-memory credentials, retargets storage scope via `retarget`,
    // and reloads the persisted session for the new scope without racing concurrent refreshes.
    virtual void switch_storage_scope(const std::function<void()> &retarget) {
        if (retarget) retarget();
        reload_session();
    }
    // Atomically retargets storage scope for the same signed-in account without clearing
    // live in-memory session tokens or region/denial state, serialized against refreshes.
    virtual void retarget_storage_scope(const std::function<void()> &retarget) {
        if (retarget) retarget();
    }
    // False when the account/region can only use Remote Play (xHome) without Cloud Gaming.
    virtual bool cloud_available() const { return true; }
    // True only when Cloud Gaming is confirmed unavailable for this account's region.
    virtual bool cloud_region_unavailable() const { return false; }
    // Cloud region preference used by settings; defaults are no-ops for accounts without regions.
    virtual std::vector<std::string> cloud_regions() const { return {}; }
    virtual std::string selected_cloud_region() const { return {}; }
    virtual std::string selected_console_region() const { return {}; }
    virtual void set_preferred_region(const std::string &) {}
    virtual void set_region_bypass(const std::string &) {}
};

}  // namespace xs::ports
