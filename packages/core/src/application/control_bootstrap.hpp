// Verified control-channel bootstrap ordering: when a Cloud session requests a resolution alias
// (the modern 1440p profile or a 1080p-capped sink), userRequestedResolutionUpdate is queued once
// before authorization on each control-channel open. Remote Play also requests its stream size
// (video preference, then preferred resolution) after authorization because the console ignores
// dimension-only updates.
#pragma once

namespace xs::application {

struct ControlBootstrapState {
    bool resolution_required = false;
    bool resolution_sent = false;
    bool authorization_sent = false;
    bool video_preference_required = false;
    bool video_preference_sent = false;
    bool preferred_resolution_sent = false;

    bool should_send_resolution() const { return resolution_required && !resolution_sent; }
    bool should_send_authorization() const {
        return !authorization_sent && (!resolution_required || resolution_sent);
    }
    bool should_send_video_preference() const {
        return video_preference_required && authorization_sent && !video_preference_sent;
    }
    bool should_send_preferred_resolution() const {
        return video_preference_required && authorization_sent && video_preference_sent &&
               !preferred_resolution_sent;
    }
    void mark_resolution_sent() {
        if (should_send_resolution()) resolution_sent = true;
    }
    void mark_authorization_sent() {
        if (should_send_authorization()) authorization_sent = true;
    }
    void mark_video_preference_sent() {
        if (should_send_video_preference()) video_preference_sent = true;
    }
    void mark_preferred_resolution_sent() {
        if (should_send_preferred_resolution()) preferred_resolution_sent = true;
    }
    void channel_closed() {
        resolution_sent = false;
        authorization_sent = false;
        video_preference_sent = false;
        preferred_resolution_sent = false;
    }
    void configure(bool require_resolution_update, bool require_video_preference = false) {
        resolution_required = require_resolution_update;
        video_preference_required = require_video_preference;
        channel_closed();
    }
};

}  // namespace xs::application
