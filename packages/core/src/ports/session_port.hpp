// Session port: create, observe, authorize and tear down a streaming session.
#pragma once

#include <functional>
#include <optional>

#include "domain/auth.hpp"
#include "domain/console.hpp"
#include "domain/errors.hpp"
#include "domain/game.hpp"
#include "domain/input.hpp"
#include "domain/session.hpp"

namespace xs::ports {

class SessionPort {
public:
    using RumbleCallback = std::function<void(int gamepad_index, const RumbleState &rumble)>;

    virtual ~SessionPort() = default;
    virtual Result<Session> start_cloud(const GameId &game_id) = 0;
    virtual Result<Session> start_console(const ConsoleId &console_id) = 0;
    virtual Result<Session> poll_state(const SessionId &id) = 0;
    virtual Result<void> authorize_transfer(const SessionId &id, const AuthToken &transfer_token) = 0;
    virtual Result<void> keep_alive(const SessionId &id) = 0;
    virtual Result<void> stop(const SessionId &id, bool delete_session = true) = 0;
    virtual void set_rumble_callback(RumbleCallback cb) { (void)cb; }
};

}  // namespace xs::ports
