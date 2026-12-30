// Cross-platform LAN IPv4 address and broadcast target enumeration.
// webOS/Linux: getifaddrs; Android: dlsym("getifaddrs") + SIOCGIFCONF fallback (minSdk 21 safe);
// Tizen/Emscripten: connected UDP probe to 192.0.2.1:9 + getsockname().
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace xs::companion {

struct LanInterface {
    std::string ipv4;
    std::string broadcast;
    bool is_private = false;
    bool is_virtual = false;
};

std::vector<LanInterface> enumerate_lan_ipv4_interfaces();
#if !defined(__EMSCRIPTEN__)
// Exposed for deterministic host testing of the Android API 21-23 SIOCGIFCONF fallback.
std::vector<LanInterface> enumerate_lan_ipv4_via_ioctl();
#endif
std::optional<LanInterface> probe_default_route_ipv4();
std::string select_primary_lan_ipv4();
std::vector<std::string> discovery_broadcast_targets();

}  // namespace xs::companion
