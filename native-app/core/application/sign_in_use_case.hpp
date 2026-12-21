// Sign-in lifecycle use case over AuthPort: begin device-code sign-in, restore, profile, sign out.
#pragma once

#include "domain/auth.hpp"
#include "domain/errors.hpp"
#include "domain/player_profile.hpp"
#include "ports/auth_port.hpp"

namespace xs::application {

class SignInUseCase {
public:
    explicit SignInUseCase(ports::AuthPort &auth) : auth_(auth) {}

    bool has_session() const { return auth_.has_session(); }

    Result<PlayerProfile> sign_in(const ports::AuthPort::CodeCallback &on_code,
                                  const ports::AuthPort::CancelCheck &cancelled = {}) {
        auto session = auth_.sign_in(on_code, cancelled);
        if (!session) return Result<PlayerProfile>::failure(session.error());
        session_ = *session;
        signed_in_ = true;
        auto profile = auth_.profile();
        if (!profile) return Result<PlayerProfile>::failure(profile.error());
        profile_ = *profile;
        return profile_;
    }

    Result<AuthSession> restore_session() {
        auto session = auth_.restore_session();
        if (!session) return Result<AuthSession>::failure(session.error());
        session_ = *session;
        signed_in_ = true;
        return session_;
    }

    Result<PlayerProfile> refresh_profile() {
        auto profile = auth_.profile();
        if (!profile) return Result<PlayerProfile>::failure(profile.error());
        profile_ = *profile;
        return profile_;
    }

    Result<PlayerProfile> restore() {
        auto session = restore_session();
        if (!session) return Result<PlayerProfile>::failure(session.error());
        return refresh_profile();
    }

    void sign_out() {
        auth_.sign_out();
        signed_in_ = false;
        session_ = {};
        profile_ = {};
    }

    bool signed_in() const { return signed_in_; }
    const AuthSession &session() const { return session_; }
    const PlayerProfile &profile() const { return profile_; }

private:
    ports::AuthPort &auth_;
    bool signed_in_ = false;
    AuthSession session_;
    PlayerProfile profile_;
};

}  // namespace xs::application
