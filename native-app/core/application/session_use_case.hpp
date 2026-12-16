// Session use case over SessionPort/SignalingPort/TransportPort: cloud/console start,
// signaling answer hand-off, stop, background and PiP state. No direct I/O.
#pragma once

#include <string>

#include "domain/console.hpp"
#include "domain/errors.hpp"
#include "domain/game.hpp"
#include "domain/session.hpp"
#include "ports/session_port.hpp"
#include "ports/signaling_port.hpp"
#include "ports/transport_port.hpp"

namespace xs::application {

class SessionUseCase {
public:
    SessionUseCase(ports::SessionPort &session, ports::SignalingPort &signaling, ports::TransportPort &transport)
        : session_port_(session), signaling_(signaling), transport_(transport) {}

    Result<Session> start_cloud(const GameId &game_id, const ports::TransportConfig &config) {
        auto started = session_port_.start_cloud(game_id);
        if (!started) return started;
        auto connected = transport_.connect(config);
        if (!connected) return Result<Session>::failure(connected.error());
        session_ = *started;
        session_.state = SessionState::Connecting;
        active_ = true;
        background_ = false;
        pip_ = false;
        transport_.set_background(false);
        transport_.set_picture_in_picture(false);
        return session_;
    }

    Result<Session> start_console(const ConsoleId &console_id, const ports::TransportConfig &config) {
        auto started = session_port_.start_console(console_id);
        if (!started) return started;
        auto connected = transport_.connect(config);
        if (!connected) return Result<Session>::failure(connected.error());
        session_ = *started;
        session_.state = SessionState::Connecting;
        active_ = true;
        background_ = false;
        pip_ = false;
        transport_.set_background(false);
        transport_.set_picture_in_picture(false);
        return session_;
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

    Result<void> stop() {
        if (!active_) return Result<void>{};
        transport_.disconnect();
        active_ = false;
        background_ = false;
        pip_ = false;
        transport_.set_background(false);
        transport_.set_picture_in_picture(false);
        session_.state = SessionState::Failed;
        auto stopped = session_port_.stop(session_.id);
        if (!stopped) return stopped;
        return Result<void>{};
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

private:
    ports::SessionPort &session_port_;
    ports::SignalingPort &signaling_;
    ports::TransportPort &transport_;
    Session session_;
    bool active_ = false;
    bool background_ = false;
    bool pip_ = false;
};

}  // namespace xs::application
