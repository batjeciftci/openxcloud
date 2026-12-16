// Streaming session vocabulary shared by cloud and console play.
#pragma once

#include <optional>
#include <string>

#include "domain/console.hpp"
#include "domain/game.hpp"

namespace xs {

using SessionId = std::string;
using SessionHost = std::string;

enum class PlaySource { Cloud, Console };

enum class SessionState { Starting, Queued, Connecting, Streaming, Failed };

// Wire-independent session lifecycle phases mapped by the protocol adapter.
enum class SessionPhase { Unknown, Starting, Queued, Connecting, Ready, Failed };

struct QueueInfo {
    int wait_seconds = 0;
    int position = 0;
    int remaining_playtime_seconds = 0;
};

struct Session {
    SessionId id;
    SessionHost host;
    PlaySource source = PlaySource::Cloud;
    std::optional<GameId> game_id;
    std::optional<ConsoleId> console_id;
    SessionState state = SessionState::Starting;
    QueueInfo queue;
};

}  // namespace xs
