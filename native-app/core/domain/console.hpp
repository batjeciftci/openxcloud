// Linked console and its availability for Remote Play.
#pragma once

#include <string>

namespace xs {

using ConsoleId = std::string;

enum class ConsoleStatus { Online, Standby, Offline, Unavailable };

struct Console {
    ConsoleId id;
    std::string name;
    std::string type;
    ConsoleStatus status = ConsoleStatus::Unavailable;
};

}  // namespace xs
