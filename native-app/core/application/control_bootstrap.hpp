// Verified control-channel bootstrap ordering: on the modern 1440p profile the preferred
// resolution update is queued once before authorization on each control-channel open.
#pragma once

namespace xs::application {

struct ControlBootstrapState {
    bool resolution_required = false;
    bool resolution_sent = false;
    bool authorization_sent = false;

    bool should_send_resolution() const { return resolution_required && !resolution_sent; }
    bool should_send_authorization() const {
        return !authorization_sent && (!resolution_required || resolution_sent);
    }
    void mark_resolution_sent() {
        if (should_send_resolution()) resolution_sent = true;
    }
    void mark_authorization_sent() {
        if (should_send_authorization()) authorization_sent = true;
    }
    void channel_closed() {
        resolution_sent = false;
        authorization_sent = false;
    }
    void configure(bool require_resolution_update) {
        resolution_required = require_resolution_update;
        channel_closed();
    }
};

}  // namespace xs::application
