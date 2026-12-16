// Session port: create, observe, authorize and tear down a streaming session.
#pragma once

#include <optional>

#include "domain/auth.hpp"
#include "domain/console.hpp"
#include "domain/errors.hpp"
#include "domain/game.hpp"
#include "domain/session.hpp"

namespace xs::ports {

class SessionPort {
public:
    virtual ~SessionPort() = default;
    virtual Result<Session> start_cloud(const GameId &game_id) = 0;
    virtual Result<Session> start_console(const ConsoleId &console_id) = 0;
    virtual Result<Session> poll_state(const SessionId &id) = 0;
    virtual Result<void> authorize_transfer(const SessionId &id, const AuthToken &transfer_token) = 0;
    virtual Result<void> keep_alive(const SessionId &id) = 0;
    virtual Result<void> stop(const SessionId &id) = 0;
};

}  // namespace xs::ports
