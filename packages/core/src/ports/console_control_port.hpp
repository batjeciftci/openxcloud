// Console management port: power actions on a linked console.
#pragma once

#include "domain/console.hpp"
#include "domain/errors.hpp"

namespace xs::ports {

class ConsoleControlPort {
public:
    virtual ~ConsoleControlPort() = default;
    virtual Result<void> restart_console(const ConsoleId &console_id) = 0;
};

}  // namespace xs::ports
