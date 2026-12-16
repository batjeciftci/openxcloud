// Xbox protocol anti-corruption layer: wire JSON, session endpoints, SDP/ICE/data-channel
// envelopes and URL helpers. All wire vocabulary stays in this adapter; mappings produce
// core domain types.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/domain/console.hpp"
#include "core/domain/game.hpp"
#include "adapters/protocol/xbox/http.hpp"
#include "core/domain/session.hpp"

namespace xs {

using json = nlohmann::json;

// Catalog parsing: GET {base}/v2/titles -> Game entries.
std::vector<Game> parse_titles(const nlohmann::json &body);

// Wait/queue/failure wire detail -> user-facing text.
std::string format_wait_time(const nlohmann::json &body);
std::string queue_detail(const nlohmann::json &state);
std::string describe_session_failure(const nlohmann::json &state, const std::string &raw);
std::string describe_console_disconnect(const std::string &raw);

// X-MS-Device-Info and /play request body.
nlohmann::json make_device_info(const std::string &os_name, int width, int height);
nlohmann::json make_play_body(const std::string &game_id, const std::string &os_name, const std::string &locale,
                              int tz_offset_minutes);

// Session URL resolution and SDP/ICE/data-channel wire helpers.
std::string trim_trailing_slashes(std::string s);
std::string resolve_session_url(const std::string &base_uri, const std::string &session_path,
                                const std::string &transfer_uri, const std::string &suffix);
std::string patch_sdp_video_bitrate(const std::string &sdp, unsigned kbps);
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
                                      const std::string &locale, int tz_offset_minutes);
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
};
SessionStatus parse_session_status(const nlohmann::json &state, const std::string &raw);
int parse_keepalive_seconds(const nlohmann::json &configuration, int fallback = 20);
bool keepalive_reports_session_ended(long status, const std::string &body);
nlohmann::json make_sdp_offer_body(const std::string &offer_sdp);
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
Headers make_api_headers(const std::string &bearer_token, const std::string &os_name, int width, int height);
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
};
SdpAnswer parse_sdp_answer(const nlohmann::json &answer);
struct RemoteCandidate {
    std::string candidate;
    std::string mid;
};
std::vector<RemoteCandidate> parse_remote_candidates(const nlohmann::json &remote);
std::string make_local_candidate_json(const std::string &candidate, const std::string &mid, int mid_index,
                                      const std::string &ufrag);
nlohmann::json make_ice_candidates_body(const std::vector<std::string> &candidates_json);

}  // namespace xs
