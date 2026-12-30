// Diagnostics port: app-facing boundary for sanitized snapshots and events.
// No sockets, files, threads or platform headers here; a local debug adapter implements it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "ports/log_port.hpp"

namespace xs::ports {

// One visible semantic action in the current UI state. IDs are stable and safe to automate.
struct DiagnosticActionView {
    std::string id;
    std::string label;
    std::string kind;
    bool selected = false;
    bool focused = false;
};

struct DiagnosticFocus {
    std::string path;
    std::string kind;
    std::string id;
    std::string label;
};

struct DiagnosticSettingsView {
    int resolution = 0;
    int fps_mode = 0;
    int bitrate = 0;
    int audio = 0;
    int locale = 0;
    int hud = 0;
    int layout = 0;
    int deadzone = 0;
    int logs = 0;
    int codec_profile = 0;
    int prefer_ipv6 = 0;
    int local_coop = 0;
    std::string resolution_label;
    std::string fps_label;
    std::string bitrate_label;
    std::string audio_label;
    std::string locale_label;
    std::string codec_label;
    std::string layout_label;
    std::string deadzone_label;
    std::string region;
    std::string region_bypass;
};

struct DiagnosticUpdateView {
    std::string current_version;
    bool auto_check = false;
    bool checking = false;
    std::string dialog = "none";  // none/checking/up_to_date/available/network_error/server_error/browser_error
    std::string latest_version;
    std::string release_url;
    int toast_count = 0;
    bool toast_visible = false;
    std::string toast_text;
};

struct DiagnosticStreamView {
    bool active = false;
    bool streaming_screen = false;
    bool menu_open = false;
    bool pip = false;
    bool pip_live = false;
    bool pip_paused = false;
    bool background = false;
    bool cloud = true;
    std::string item;
    std::string region;
    int width = 0;
    int height = 0;
    int max_fps = 0;
    uint64_t video_frames = 0;
    uint64_t video_bytes = 0;
    uint64_t keyframes = 0;
    uint64_t audio_packets = 0;
    uint64_t video_queue_overflows = 0;
    uint64_t video_queue_oversize = 0;
    uint64_t audio_queue_drops = 0;
    uint64_t resync_dropped_frames = 0;
    uint64_t resync_keyframe_requests = 0;
    uint64_t resync_keyframe_request_attempts = 0;
    uint64_t decoded_frames = 0;
    uint64_t decode_errors = 0;
    uint64_t audio_dropped_samples = 0;
    uint64_t audio_feed_errors = 0;
    uint64_t rtp_packets = 0;
    uint64_t rtp_lost = 0;
    uint64_t rtp_recovered = 0;
    uint64_t rtp_nacks = 0;
    uint64_t rtp_plis = 0;
    unsigned bitrate_cap_kbps = 0;
    std::string codec;
};

struct DiagnosticInputView {
    std::vector<std::string> capabilities;
    bool physical_gamepad = false;
    std::string pad_name;
    std::string transport = "idle";    // idle/v2/legacy
    std::string aggregation = "none";  // none/shared_slot0/per_controller
    int physical_pads = 0;
    bool local_coop = false;            // persisted setting
    bool local_coop_requested = false;  // active session requested co-op setting
    bool local_coop_effective = false;  // negotiated per-controller legacy slots active
    std::string fallback_reason = "none";  // none/legacy_input_unavailable/v2_input_unavailable
    bool pointer_active = false;
    bool pointer_visible = false;
    int pointer_x = 0;
    int pointer_y = 0;
    bool virtual_input = false;
    size_t pending_virtual = 0;
};

// Sanitized snapshot of the live app. No tokens, auth/device codes, emails, gamertags,
// account identifiers, IPs, serials or query strings may be placed in these fields.
struct DiagnosticState {
    std::string screen = "busy";
    std::string modal = "none";
    bool idle = false;
    bool busy = false;
    bool loading = false;
    std::string busy_title;
    std::string busy_detail;
    bool has_error = false;
    std::string error_title;
    std::string error_message;
    std::string error_ok_label;
    DiagnosticFocus focus;
    std::vector<DiagnosticActionView> actions;
    DiagnosticSettingsView settings;
    DiagnosticUpdateView update;
    DiagnosticStreamView stream;
    DiagnosticInputView input;
    bool signin_waiting = false;
    bool signin_code_ready = false;
    int signin_seconds_left = 0;
    std::string signin_error;
    std::string search_query;
    int search_results = 0;
    int search_scroll_row = 0;
    int search_visible_rows = 0;
    bool pair_can_pair = false;
    bool pair_scanning = false;
    bool pair_busy = false;
    size_t pair_paired = 0;
    size_t pair_devices = 0;
    std::string pair_status;
    std::string webos_release;
    bool modern_tv = false;
    bool cloudgame_capable = false;
};

// A sanitized event/marker (screen change, error snapshot, session/PiP transition, panic).
struct DiagnosticEvent {
    std::string kind;
    std::string name;
    std::string detail;
};

class DiagnosticsPort {
public:
    virtual ~DiagnosticsPort() = default;
    virtual void record_log(LogLevel level, const char *tag, const std::string &message) = 0;
    virtual void record_event(const DiagnosticEvent &event) = 0;
};

}  // namespace xs::ports
