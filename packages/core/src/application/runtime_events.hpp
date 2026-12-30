// Typed event mailbox shared between the game/session runtime and the shell runtime. The
// host side merges event bits atomically and wakes the shell; the shell drains and dispatches
// them on its own thread. No shell state or pointers cross this boundary.
#pragma once

#include <cstdint>

namespace xs::application {

enum class ShellEvent : uint32_t {
    None = 0,
    SessionEvent = 1u << 0,     // ended/failed, idle warning or decoder failure
    ShellOpenRequest = 1u << 1, // dedicated Guide/Home long-hold detector crossed 650 ms
    CoopEvent = 1u << 2,        // physical pad presence or local co-op mode changed
    StreamStarted = 1u << 3,    // session published; shell resets per-session notices
    CompanionEvent = 1u << 4,   // incoming phone controller command or companion RPC completion
    GoogleCastEvent = 1u << 5,  // Google Cast discovery/session status update or RPC completion
};

constexpr uint32_t shell_event_bit(ShellEvent event) { return static_cast<uint32_t>(event); }

inline uint32_t merge_shell_events(uint32_t pending, ShellEvent event) {
    return pending | shell_event_bit(event);
}

inline bool has_shell_event(uint32_t pending, ShellEvent event) {
    return (pending & shell_event_bit(event)) != 0;
}

inline uint32_t take_shell_events(uint32_t &pending) {
    const uint32_t taken = pending;
    pending = 0;
    return taken;
}

}  // namespace xs::application
