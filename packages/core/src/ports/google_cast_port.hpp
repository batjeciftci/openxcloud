// Native Google Cast sender port: device discovery, session control, and gamepad routing.
// Pure C++17: no OS, socket, OpenSSL, JSON, thread, chrono, atomic or wire headers.
#pragma once

#include <functional>
#include <vector>

#include "domain/errors.hpp"
#include "domain/google_cast.hpp"
#include "domain/input.hpp"

namespace xs::ports {

class GoogleCastPort {
public:
    using CancelCheck = std::function<bool()>;
    using StatusCallback = std::function<void(const cast::CastSessionStatus &)>;
    using RumbleCallback = std::function<void(const RumbleState &)>;

    virtual ~GoogleCastPort() = default;

    // Blocking LAN mDNS scan for video-capable Google Cast receivers; call off the UI thread.
    virtual std::vector<cast::CastDevice> discover_devices(int timeout_ms = 2500,
                                                           CancelCheck cancelled = {}) = 0;

    // Starts a Cast session and direct media stream on the target receiver; call off the UI thread.
    virtual Result<void> start_session(const cast::CastSessionRequest &request,
                                       const cast::CastConfig &config,
                                       CancelCheck cancelled = {}) = 0;

    // Pushes the latest controller snapshot to the active receiver (Route B UDP or Route A fallback).
    virtual void send_input(const GamepadState &state, bool request_keyframe = false) = 0;

    // Stops the active receiver session and releases network resources promptly.
    virtual void stop_session() = 0;

    virtual cast::CastSessionStatus status() const = 0;
    virtual bool active() const = 0;

    virtual void set_status_callback(StatusCallback cb) = 0;
    virtual void set_rumble_callback(RumbleCallback cb) = 0;
};

}  // namespace xs::ports
