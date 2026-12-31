// Session use case over SessionPort/SignalingPort/TransportPort: cloud/console start,
// signaling answer hand-off, stop, background and PiP state. No direct I/O.
#pragma once

#include <optional>
#include <string>

#include "domain/console.hpp"
#include "domain/errors.hpp"
#include "domain/game.hpp"
#include "domain/session.hpp"
#include "ports/session_port.hpp"
#include "ports/signaling_port.hpp"
#include "ports/transport_port.hpp"

namespace xs::application {

// Session identity is the play source plus the opaque game/console id. Display names never
// participate so catalog metadata refreshes cannot masquerade as a different target.
struct SessionTarget {
    PlaySource source = PlaySource::Cloud;
    std::string id;
};

inline bool operator==(const SessionTarget &a, const SessionTarget &b) {
    return a.source == b.source && a.id == b.id;
}

inline bool operator!=(const SessionTarget &a, const SessionTarget &b) { return !(a == b); }

enum class SessionAction { StartNew, ResumeExisting, ReplaceExisting };

inline SessionAction resolve_session_intent(const std::optional<SessionTarget> &active,
                                            const SessionTarget &requested) {
    if (!active || active->id.empty() || requested.id.empty()) return SessionAction::StartNew;
    if (*active == requested) return SessionAction::ResumeExisting;
    return SessionAction::ReplaceExisting;
}

class SessionUseCase {
public:
    SessionUseCase(ports::SessionPort &session, ports::SignalingPort &signaling, ports::TransportPort &transport)
        : session_port_(session), signaling_(signaling), transport_(transport) {}

    Result<Session> start_cloud(const GameId &game_id, const ports::TransportConfig &config) {
        return start(PlaySource::Cloud, game_id, config);
    }

    Result<Session> start_console(const ConsoleId &console_id, const ports::TransportConfig &config) {
        return start(PlaySource::Console, console_id, config);
    }

    Result<void> negotiate(const std::string &sdp_offer) {
        if (!active_) return Result<void>::failure({"session.idle", "session.not_running"});
        auto answer = signaling_.exchange_offer(session_.id, sdp_offer);
        if (!answer) return Result<void>::failure(answer.error());
        if (!transport_.send_control(*answer)) return Result<void>::failure({"transport.send_failed", "signaling.failed"});
        session_.state = SessionState::Streaming;
        return Result<void>{};
    }

    Result<void> keep_alive() {
        if (!active_) return Result<void>::failure({"session.idle", "session.not_running"});
        return session_port_.keep_alive(session_.id);
    }

    Result<void> stop(bool delete_session = true) {
        const SessionId id = session_.id;
        const bool was_active = active_;
        transport_.disconnect();
        active_ = false;
        background_ = false;
        pip_ = false;
        target_.reset();
        session_ = {};
        session_.state = SessionState::Failed;
        transport_.set_background(false);
        transport_.set_picture_in_picture(false);
        if (!was_active) return Result<void>{};
        return session_port_.stop(id, delete_session);
    }

    void set_background(bool enabled) {
        background_ = enabled;
        transport_.set_background(enabled);
    }
    void set_picture_in_picture(bool enabled) {
        pip_ = enabled;
        transport_.set_picture_in_picture(enabled);
    }
    bool background() const { return background_; }
    bool picture_in_picture() const { return pip_; }
    bool active() const { return active_; }
    const Session &session() const { return session_; }
    std::optional<SessionTarget> target() const { return active_ ? target_ : std::nullopt; }

private:
    Result<Session> start(PlaySource source, const std::string &id, const ports::TransportConfig &config) {
        if (active_) {
            auto stopped = stop();
            if (!stopped) return Result<Session>::failure(stopped.error());
        }
        auto started = source == PlaySource::Cloud ? session_port_.start_cloud(id)
                                                   : session_port_.start_console(id);
        if (!started) return started;
        auto connected = transport_.connect(config);
        if (!connected) {
            // Roll back the session created by the port so a failed connect never leaks it.
            transport_.disconnect();
            background_ = false;
            pip_ = false;
            transport_.set_background(false);
            transport_.set_picture_in_picture(false);
            session_port_.stop(started->id);
            return Result<Session>::failure(connected.error());
        }
        session_ = *started;
        session_.source = source;
        if (source == PlaySource::Cloud) {
            session_.game_id = id;
            session_.console_id.reset();
        } else {
            session_.console_id = id;
            session_.game_id.reset();
        }
        session_.state = SessionState::Connecting;
        target_ = SessionTarget{source, id};
        active_ = true;
        background_ = false;
        pip_ = false;
        transport_.set_background(false);
        transport_.set_picture_in_picture(false);
        return session_;
    }

    ports::SessionPort &session_port_;
    ports::SignalingPort &signaling_;
    ports::TransportPort &transport_;
    Session session_;
    std::optional<SessionTarget> target_;
    bool active_ = false;
    bool background_ = false;
    bool pip_ = false;
};

}  // namespace xs::application
