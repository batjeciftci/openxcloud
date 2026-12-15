// Pure xCloud protocol model helpers (no HTTP, SDL, NDL or libdatachannel dependencies).
// Keeps the cloud-specific JSON shapes and URL/state rules unit-testable on the host.
#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace xs {

struct CloudTitle {
    std::string title_id;
    std::string product_id;
    std::string name;              // display name (titleId until Store metadata loads)
    bool has_entitlement = false;  // owned / entitled
    bool game_pass = false;        // in Game Pass (programs/userSubscriptions)
    bool free_to_play = false;     // isFreeInStore
    bool early_access = false;     // earlyAccessProductIds non-empty
    bool cloud_playable = true;    // present in the xCloud catalog
    bool recent = false;           // in the account's recently-played (MRU) list
    int recent_rank = 0;           // 0 = most recent
    bool meta_loaded = false;      // Store display name/art metadata loaded
    std::vector<std::string> programs;
};

enum class TitleFilter { Recent = 0, All = 1, GamePass = 2, FreeToPlay = 3, Owned = 4 };
bool title_matches_filter(const CloudTitle &t, TitleFilter f);
// Marks titles from an MRU id list (order preserved via recent_rank); clears previous marks.
void mark_recent_titles(std::vector<CloudTitle> &titles, const std::vector<std::string> &ids);
// Normalised (lowercase alphanumeric) substring match against title id or supplied display name.
bool title_matches_query(const CloudTitle &t, const std::string &display_name, const std::string &query);
std::string normalize_search(const std::string &s);

// Title catalog: GET {base}/v2/titles (or /v2/titles/mru) -> results[] {titleId, details{productId, name}}.
std::vector<CloudTitle> parse_titles(const nlohmann::json &body);

// GET {base}/v1/waittime/{titleId} -> short human line ("Estimated wait: ~1 min"), empty if unknown.
std::string format_wait_time(const nlohmann::json &body);

// WaitingForResources state fields -> detail line ("about 1 min · queue position 3").
std::string queue_detail(const nlohmann::json &state);

// Failed session state -> user-facing message with errorDetails.code/message.
std::string describe_session_failure(const nlohmann::json &state, const std::string &raw);

// Browser/xbox.com device-info shape (PROTOCOL.md §2.1); os_name "windows" = 1080p, "android" = 720p.
nlohmann::json make_device_info(const std::string &os_name, int width, int height);

// POST /v5/sessions/cloud/play body (PROTOCOL.md §2.3).
nlohmann::json make_play_body(const std::string &title_id, const std::string &os_name, const std::string &locale,
                              int tz_offset_minutes);

// Session URL resolution: relative sessionPath appended to region base, absolute kept, transferUri replaces host.
std::string resolve_session_url(const std::string &base_uri, const std::string &session_path,
                                const std::string &transfer_uri, const std::string &suffix);

std::string trim_trailing_slashes(std::string s);

// Random RFC 4122 v4 UUID (handshake ids, client app install id).
std::string uuid4();

}  // namespace xs
