// webOS network diagnostics: one-time startup UDP receive-buffer probe and optional link hint.
// The link hint prefers the TV's connectionmanager Luna service; when unavailable it falls back
// to LinkHint::Unknown (uses the Ethernet Auto ceiling: 21 Mbit/s on 1080p60, 30 Mbit/s on
// 1440p, 15 Mbit/s on legacy profiles) without affecting streaming.
#pragma once

#include <string>

#include "core/domain/stats.hpp"

namespace xs::webos {

struct ReceiveBufferProbe {
    bool ok = false;
    int requested_bytes = 0;
    int effective_bytes = 0;  // raw getsockopt(SO_RCVBUF) value (Linux reports ~2x requested)
    int effective_kib = 0;
};

// Creates a throwaway UDP socket, requests 1 MiB SO_RCVBUF, reads it back and logs once.
// No per-packet or per-session socket changes are performed.
ReceiveBufferProbe probe_receive_buffer();
int receive_buffer_kib();
LinkHint detect_link_hint();
LinkHint parse_connection_manager_link(const std::string &raw);

}  // namespace xs::webos
