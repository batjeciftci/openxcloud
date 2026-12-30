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

// Human-readable product label for known console types; unknown/empty types fall back to the
// localized "Xbox console" label instead of leaking raw protocol strings.
inline const char *console_type_display_name(const std::string &type) {
    if (type == "XboxSeriesX") return "Xbox Series X";
    if (type == "XboxSeriesS") return "Xbox Series S";
    if (type == "XboxOneX") return "Xbox One X";
    if (type == "XboxOneS") return "Xbox One S";
    if (type == "XboxOne") return "Xbox One";
    return "Xbox console";
}

}  // namespace xs
