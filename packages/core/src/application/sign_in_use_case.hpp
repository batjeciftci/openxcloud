// Sign-in lifecycle use case over AuthPort: begin device-code sign-in, restore, profile, sign out.
#pragma once

#include "domain/auth.hpp"
#include "domain/errors.hpp"
#include "domain/player_profile.hpp"
#include "ports/auth_port.hpp"

namespace xs::application {

// DomainError.message_key is either an internal i18n key (e.g. "auth.failed", "profile.failed")
// or a ready-to-show user message. Internal keys keep the caller's generic fallback text.
inline bool is_internal_error_key(const std::string &message_key) {
    if (message_key.empty()) return true;
    for (unsigned char c : message_key) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') return false;
        const bool ident = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ident) return false;
    }
    return true;
}

inline std::string user_facing_error_message(const DomainError &error, const std::string &fallback) {
    return is_internal_error_key(error.message_key) ? fallback : error.message_key;
}

// Remote Play-only Home notice: accurate toast source when Cloud Gaming is unavailable and
// there are no cloud titles while linked consoles still make the Home screen usable.
inline const char *remote_play_only_notice(bool cloud_available, bool cloud_region_unavailable, bool has_titles) {
    if (cloud_available || has_titles) return nullptr;
    return cloud_region_unavailable
               ? "Xbox Cloud Gaming isn't available in your region. Remote Play is ready."
               : "Xbox Cloud Gaming is temporarily unavailable. Remote Play is ready.";
}

// One-shot gate for the Home cloud-unavailable toast so periodic refreshes do not re-spam an
// already-empty catalog while still notifying once on initial empty load or when titles drop.
inline bool should_show_cloud_unavailable_notice(bool cloud_available, bool had_cloud_titles,
                                                 bool notice_shown) {
    if (cloud_available) return false;
    return had_cloud_titles || !notice_shown;
}

// Home notice text: points to Bypass region lock when region lock leaves the initial catalog empty.
inline const char *cloud_unavailable_notice_for_home(bool cloud_available, bool cloud_region_unavailable,
                                                     bool has_titles, bool had_cloud_titles) {
    if (cloud_available || has_titles) return nullptr;
    if (cloud_region_unavailable && !had_cloud_titles) {
        return "Xbox Cloud Gaming isn't available in your region. Try Settings -> Bypass region lock.";
    }
    return remote_play_only_notice(cloud_available, cloud_region_unavailable, has_titles);
}

// A transient cloud catalog failure can degrade to linked consoles instead of failing startup.
inline bool startup_catalog_failure_degradable(bool has_consoles) {
    return has_consoles;
}

class SignInUseCase {
public:
    explicit SignInUseCase(ports::AuthPort &auth) : auth_(auth) {}

    bool has_session() const { return auth_.has_session(); }
    bool cloud_available() const { return auth_.cloud_available(); }
    bool cloud_region_unavailable() const { return auth_.cloud_region_unavailable(); }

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

    void reload_session() {
        auth_.reload_session();
        signed_in_ = false;
        session_ = {};
        profile_ = {};
    }

    void switch_storage_scope(const std::function<void()> &retarget) {
        auth_.switch_storage_scope(retarget);
        signed_in_ = false;
        session_ = {};
        profile_ = {};
    }

    void retarget_storage_scope(const std::function<void()> &retarget) {
        auth_.retarget_storage_scope(retarget);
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
