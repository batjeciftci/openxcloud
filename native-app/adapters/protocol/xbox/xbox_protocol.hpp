// Xbox protocol anti-corruption layer: wire JSON, session endpoints, SDP/ICE/data-channel
// envelopes and URL helpers. All wire vocabulary stays in this adapter; mappings produce
// core domain types.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/domain/console.hpp"
#include "core/domain/game.hpp"
#include "core/domain/input.hpp"
#include "core/domain/recently_played.hpp"
#include "adapters/protocol/xbox/http.hpp"
#include "core/domain/session.hpp"

namespace xs {

using json = nlohmann::json;

// Catalog parsing: GET {base}/v2/titles -> Game entries.
std::vector<Game> parse_titles(const nlohmann::json &body);
// Deterministic UTC ISO-8601 timestamp parser -> Unix seconds (0 if invalid).
int64_t parse_iso8601_utc_epoch(std::string_view text);
// Recently-played parsing: GET {base}/v2/titles/mru -> ordered entries with timestamps.
RecentlyPlayed parse_recently_played(const nlohmann::json &body);
// DisplayCatalog rich metadata parser (no extra network requests).
void apply_display_catalog_metadata(const nlohmann::json &product, Game &game);

// Wait/queue/failure wire detail -> user-facing text.
std::string format_wait_time(const nlohmann::json &body);
std::string queue_detail(const nlohmann::json &state);
std::string describe_session_failure(const nlohmann::json &state, const std::string &raw);
std::string describe_console_disconnect(const std::string &raw);

// Xbox auth (XSTS) failure classification. Wire XErr values and HTTP/transport errors map to
// stable domain-like codes and user-safe messages; no tokens or PII are inspected.
struct XboxAuthFailure {
    std::string code;
    std::string message;
};
uint64_t parse_xsts_xerr(const nlohmann::json &body);
XboxAuthFailure classify_xsts_failure(long http_status, const nlohmann::json &body,
                                      const std::string &transport_error);
// True when xCloud offering login failed because of region or entitlement denial.
bool is_cloud_offering_denied(long http_status, const std::string &body);

// X-MS-Device-Info and /play request body. modern_web selects the validated modern
// Microsoft web identity (CloudNow xbox-web-www-29.19.17-sdk-10.6.57) for 1440p; default
// arguments keep the existing web profile byte-for-byte unchanged.
nlohmann::json make_device_info(const std::string &os_name, int width, int height, bool modern_web = false);
nlohmann::json make_play_body(const std::string &game_id, const std::string &os_name, const std::string &locale,
                              int tz_offset_minutes, bool modern_web = false);
const char *modern_web_user_agent();
std::string make_modern_client_session_id();
std::string make_user_requested_resolution_update_message(const std::string &resolution_alias);

// H.264 Annex B access-unit inspection: IDR must be NAL type 5 (SPS type 7 alone is not a
// keyframe); SPS parsing reports coded dimensions when present.
struct H264AccessUnitInfo {
    bool has_idr = false;
    uint32_t width = 0;
    uint32_t height = 0;
};
H264AccessUnitInfo inspect_h264_access_unit(const uint8_t *data, size_t size);

// Session URL resolution and SDP/ICE/data-channel wire helpers.
std::string trim_trailing_slashes(std::string s);
std::string resolve_session_url(const std::string &base_uri, const std::string &session_path,
                                const std::string &transfer_uri, const std::string &suffix);
std::string patch_sdp_video_bitrate(const std::string &sdp, unsigned kbps);
std::string ensure_rtx_ssrc_lines(const std::string &sdp);
std::string parse_h264_info(const std::string &sdp);
std::string message_envelope(const std::string &target, const nlohmann::json &content);
std::string candidate_endpoint(const std::string &candidate);
std::string candidate_with_priority(const std::string &candidate, uint32_t priority);
std::vector<std::string> teredo_candidates(const std::string &candidate);
nlohmann::json parse_exchange_payload(const nlohmann::json &body);
std::string join_limited(const std::vector<std::string> &items, size_t max_items = 6);
std::string uuid4();

// Session lifecycle / console / channel wire helpers (all wire keys stay in this adapter).
std::vector<Console> parse_consoles(const nlohmann::json &body);
nlohmann::json make_console_play_body(const std::string &console_id, const std::string &os_name,
                                      const std::string &locale, int tz_offset_minutes,
                                      bool modern_web = false);
// SmartGlass console management: reboot command body and response validation.
nlohmann::json make_restart_console_body(const std::string &console_id, const std::string &session_id);
struct RestartConsoleStatus {
    bool ok = false;
    std::string code;
    std::string detail;
};
RestartConsoleStatus parse_restart_console_response(long http_status, const nlohmann::json &body);
std::string parse_session_path(const nlohmann::json &body);
struct SessionStatus {
    SessionPhase phase = SessionPhase::Unknown;
    std::string transfer_uri;
    std::string queue_detail;
    std::string failure;
    int remaining_playtime_seconds = 0;
};
int parse_remaining_playtime_seconds(const nlohmann::json &state);
SessionStatus parse_session_status(const nlohmann::json &state, const std::string &raw);
int parse_keepalive_seconds(const nlohmann::json &configuration, int fallback = 20);
bool keepalive_reports_session_ended(long status, const std::string &body);
// Server /configuration clientStreamingConfigOverrides.inputConfiguration.
struct InputOfferConfig {
    bool use_unreliable = false;
    int max_version = 10;
};
InputOfferConfig parse_input_offer_config(const nlohmann::json &configuration);
// Single-controller sessions use service-offered V2; local co-op keeps the ordered legacy
// channel for per-controller slots.
InputOfferConfig resolve_input_offer(const InputOfferConfig &server_config, bool allow_modern);
nlohmann::json make_sdp_offer_body(const std::string &offer_sdp, const InputOfferConfig &input = {});
nlohmann::json make_connect_body(const std::string &transfer_token);

struct ControlEvent {
    enum class Kind { Other, HandshakeAck, DisconnectWarning, Disconnect, ShowMessageDialog };
    Kind kind = Kind::Other;
    std::string id;
    int seconds_until_kick = 120;
    std::string content;
};
ControlEvent parse_control_message(const std::string &raw);
std::string make_handshake_message();
std::string make_gamepad_changed_message(int index, bool added);
std::string make_transaction_complete_message(const std::string &id, const std::string &content_json);
std::string make_authorization_request_message();
std::vector<std::string> make_handshake_ack_messages(int width, int height, const std::string &install_id);

// Wire headers, endpoint paths and SDP/ICE response parsing.
Headers make_api_headers(const std::string &bearer_token, const std::string &os_name, int width, int height,
                         bool modern_web = false);
namespace endpoints {
inline constexpr const char *kConsoles = "v6/servers/home";
inline constexpr const char *kCloudPlay = "v5/sessions/cloud/play";
inline constexpr const char *kConsolePlay = "v5/sessions/home/play";
inline constexpr const char *kState = "/state";
inline constexpr const char *kConnect = "/connect";
inline constexpr const char *kConfiguration = "/configuration";
inline constexpr const char *kSdp = "/sdp";
inline constexpr const char *kIce = "/ice";
inline constexpr const char *kKeepAlive = "/keepalive";
}  // namespace endpoints
struct SdpAnswer {
    bool ok = false;
    std::string sdp;
    int input_version = 0;
    int unreliable_input_version = 0;
    int reliable_input_version = 0;
};
SdpAnswer parse_sdp_answer(const nlohmann::json &answer);

// Shared Xbox physicality bitmask for legacy and V2 gamepad input reports. Stick axis bits are
// set for each thumb when its normalized hypot exceeds stick_threshold (official fresh sample 0,
// idle settle 0.1); both bits of a stick are set together.
uint32_t gamepad_physicality(const GamepadState &state, double stick_threshold = 0.0);

// Modern V2 input transport: transition-counted frames on the unreliable channel plus one
// reliable metadata packet. Tracks per-pad transition counters and physicality across frames.
struct ModernInputPad {
    uint8_t index = 0;
    uint8_t transition_counters[16] = {};
    uint16_t left_trigger = 0, right_trigger = 0;
    int16_t left_x = 0, left_y = 0, right_x = 0, right_y = 0;
    uint32_t physicality = 0;
    uint32_t virtual_physicality = 0;
};
struct ModernInputFrame {
    uint32_t frame_id = 0;
    uint8_t pad_count = 0;
    ModernInputPad pads[4] = {};
};
struct ModernGamepadSlot {
    bool attached = false;
    GamepadState state;
    uint32_t physicality = 0;
    uint8_t transition_counters[16] = {};
    void attach();
    void detach();
    bool record(const GamepadState &next);
    bool settle_physicality();  // official idle settle h(state, 0.1); true when bits changed
    bool needs_physicality_settle() const;
    ModernInputPad snapshot(uint8_t index) const;
};
std::vector<uint8_t> make_modern_input_client_metadata(int version, uint32_t input_token, double timestamp_ms);
std::vector<uint8_t> make_modern_input_report(int version, uint32_t input_token, double timestamp_ms,
                                              const ModernInputFrame &frame);
bool parse_modern_input_ack(const uint8_t *data, size_t size, uint32_t &frame_id);

struct DecodedRumble {
    uint8_t rumble_type = 0;
    uint8_t gamepad_index = 0;
    RumbleState state;
};
// Decodes an incoming input-channel rumble report (flag 0x80) into normalized RumbleState.
bool parse_input_rumble(const uint8_t *data, size_t size, int version, DecodedRumble &out);

// Negotiated input transport: V2 when both 9..10 channels are offered, otherwise legacy `input`.
struct InputModeSelection {
    bool modern = false;
    int version = 0;           // legacy input version or V2 unreliable/report/metadata version
    int reliable_version = 0;  // V2 reliable channel version
};
InputModeSelection select_input_mode(int input_version, int unreliable_version, int reliable_version,
                                     bool allow_modern = true);

struct LegacyGamepadEntry {
    static constexpr uint32_t kAutoPhysicality = 0xFFFFFFFFu;
    uint8_t index = 0;
    GamepadState state;
    uint32_t physicality = kAutoPhysicality;  // explicit settled physicality, else computed from state
};
// Legacy v1 input channel: 1/2-byte flags + shared input token + timestamp (v>=7), then only the
// supplied changed gamepads (23 bytes each for v>=2, 15 for v1).
std::vector<uint8_t> make_legacy_input_report(int version, uint32_t input_token, double timestamp_ms,
                                              const LegacyGamepadEntry *pads, size_t pad_count);
std::vector<uint8_t> make_legacy_input_client_metadata(int version, uint32_t input_token, double timestamp_ms,
                                                       uint8_t max_touch_points = 0);
struct RemoteCandidate {
    std::string candidate;
    std::string mid;
};
std::vector<RemoteCandidate> parse_remote_candidates(const nlohmann::json &remote);
std::string make_local_candidate_json(const std::string &candidate, const std::string &mid, int mid_index,
                                      const std::string &ufrag);
nlohmann::json make_ice_candidates_body(const std::vector<std::string> &candidates_json);

}  // namespace xs
