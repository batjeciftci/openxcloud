#include "social_client.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "xbox_protocol.hpp"
#include "xbox_wire_internal.hpp"
#include "ports/log_port.hpp"

namespace xs {
namespace {

using nlohmann::json;
using xbox_detail::child_object;
using xbox_detail::string_field;

std::string ascii_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string first_string_field(const json &obj, std::initializer_list<const char *> keys) {
    if (!obj.is_object()) return "";
    for (const char *key : keys) {
        std::string value = string_field(obj, key);
        if (!value.empty()) return value;
    }
    return "";
}

bool bool_field_any(const json &obj, std::initializer_list<const char *> keys, bool &found) {
    found = false;
    if (!obj.is_object()) return false;
    for (const char *key : keys) {
        auto it = obj.find(key);
        if (it == obj.end()) continue;
        if (it->is_boolean()) {
            found = true;
            return it->get<bool>();
        }
        if (it->is_number_integer()) {
            found = true;
            return it->get<long long>() != 0;
        }
    }
    return false;
}

bool parse_double_field(const json &obj, const char *key, double &out) {
    if (!obj.is_object()) return false;
    auto it = obj.find(key);
    if (it == obj.end() || it->is_null() || it->is_boolean()) return false;
    if (it->is_number()) {
        double v = it->get<double>();
        if (!std::isfinite(v)) return false;
        out = v;
        return true;
    }
    if (it->is_string()) {
        const std::string s = it->get<std::string>();
        if (s.empty()) return false;
        char *end = nullptr;
        double v = std::strtod(s.c_str(), &end);
        if (end == s.c_str() || !std::isfinite(v)) return false;
        while (*end && std::isspace(static_cast<unsigned char>(*end))) end++;
        if (*end != '\0') return false;
        out = v;
        return true;
    }
    return false;
}

int clamp_nonneg_int(double v) {
    if (!std::isfinite(v) || v <= 0.0) return 0;
    const double max_i = static_cast<double>(std::numeric_limits<int>::max());
    if (v >= max_i) return std::numeric_limits<int>::max();
    return static_cast<int>(v);
}

int nonneg_int_field(const json &obj, const char *key) {
    double v = 0.0;
    if (!parse_double_field(obj, key, v)) return 0;
    return clamp_nonneg_int(v);
}

std::string id_field(const json &obj, const char *key) {
    if (!obj.is_object()) return "";
    auto it = obj.find(key);
    if (it == obj.end()) return "";
    if (it->is_string()) return it->get<std::string>();
    if (it->is_number_unsigned()) return std::to_string(it->get<uint64_t>());
    if (it->is_number_integer()) {
        const int64_t v = it->get<int64_t>();
        if (v >= 0) return std::to_string(v);
    }
    return "";
}

std::string trim_ascii(std::string s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string trim_presence_text(std::string s) {
    while (!s.empty()) {
        const unsigned char c = static_cast<unsigned char>(s.back());
        if (c != ':' && !std::isspace(c)) break;
        s.pop_back();
    }
    return s;
}

bool parse_playtime_minutes(const json &stat, int &out) {
    auto it = stat.find("value");
    if (it == stat.end()) return false;
    if (it->is_string()) {
        const std::string s = trim_ascii(it->get<std::string>());
        if (s.empty()) return false;
        for (char c : s) {
            if (!(std::isdigit(static_cast<unsigned char>(c)) || c == '.' || c == '+' || c == '-' ||
                  c == 'e' || c == 'E'))
                return false;
        }
    }
    double v = 0.0;
    if (!parse_double_field(stat, "value", v) || !(v > 0.0)) return false;
    const double clamped = std::clamp(v, 0.0, static_cast<double>(std::numeric_limits<int>::max()));
    const int minutes = static_cast<int>(std::lround(clamped));
    if (minutes <= 0) return false;
    out = minutes;
    return true;
}

void collect_playtime_stats(const json &stats, std::vector<PlaytimeSummary> &out,
                            std::map<std::string, size_t> &seen) {
    if (!stats.is_array()) return;
    for (const auto &stat : stats) {
        if (!stat.is_object()) continue;
        const std::string title_id = trim_ascii(id_field(stat, "titleid"));
        if (title_id.empty()) continue;
        int minutes = 0;
        if (!parse_playtime_minutes(stat, minutes)) continue;
        auto it = seen.find(title_id);
        if (it != seen.end()) {
            PlaytimeSummary &existing = out[it->second];
            existing.minutes_played = std::max(existing.minutes_played, minutes);
        } else {
            seen.emplace(title_id, out.size());
            out.push_back({title_id, minutes});
        }
    }
}

void collect_playtime_collection(const json &collection, std::vector<PlaytimeSummary> &out,
                                 std::map<std::string, size_t> &seen) {
    if (!collection.is_array()) return;
    for (const auto &entry : collection) {
        if (!entry.is_object()) continue;
        auto stats = entry.find("stats");
        if (stats != entry.end()) collect_playtime_stats(*stats, out, seen);
    }
}

int presence_rank(const FriendPresence &f) {
    if (f.online && f.in_game) return 0;
    if (f.online) return 1;
    return 2;
}

std::string user_segment(const XblCredential &cred) {
    return cred.xuid.empty() ? std::string("me") : ("xuid(" + cred.xuid + ")");
}

ports::HttpHeaders xbl_headers(const XblCredential &cred, const char *contract_version) {
    return {{"Authorization", cred.authorization_header()},
            {"x-xbl-contract-version", contract_version},
            {"Accept", "application/json"},
            {"Accept-Language", "en-US"}};
}

}  // namespace

std::vector<AchievementSummary> parse_achievements_response(const json &body, int max_items) {
    std::vector<AchievementSummary> out;
    if (max_items <= 0 || !body.is_object()) return out;
    auto titles_it = body.find("titles");
    if (titles_it == body.end() || !titles_it->is_array()) return out;

    const size_t limit = static_cast<size_t>(max_items);
    for (const auto &item : *titles_it) {
        if (out.size() >= limit) break;
        if (!item.is_object()) continue;

        AchievementSummary summary;
        summary.title_id = id_field(item, "titleId");
        if (summary.title_id.empty()) continue;

        summary.title_name = string_field(item, "name");
        if (summary.title_name.empty()) summary.title_name = summary.title_id;

        if (const json *ach = child_object(item, "achievement")) {
            summary.unlocked = nonneg_int_field(*ach, "currentAchievements");
            summary.total = nonneg_int_field(*ach, "totalAchievements");
            if (summary.total > 0 && summary.unlocked > summary.total) {
                summary.unlocked = summary.total;
            }
            summary.current_score = nonneg_int_field(*ach, "currentGamerscore");
            summary.max_score = nonneg_int_field(*ach, "totalGamerscore");
            if (summary.max_score > 0 && summary.current_score > summary.max_score) {
                summary.current_score = summary.max_score;
            }

            double raw_pct = 0.0;
            if (parse_double_field(*ach, "progressPercentage", raw_pct)) {
                summary.progress_pct = static_cast<int>(std::lround(std::clamp(raw_pct, 0.0, 100.0)));
            } else if (summary.total > 0) {
                summary.progress_pct =
                    static_cast<int>((static_cast<int64_t>(summary.unlocked) * 100) / summary.total);
            } else if (summary.max_score > 0) {
                summary.progress_pct = static_cast<int>(
                    (static_cast<int64_t>(summary.current_score) * 100) / summary.max_score);
            }
        }

        if (const json *history = child_object(item, "titleHistory")) {
            const std::string last_played = string_field(*history, "lastTimePlayed");
            if (!last_played.empty()) {
                summary.last_played_epoch = parse_iso8601_utc_epoch(last_played);
            }
        }

        out.push_back(std::move(summary));
    }
    return out;
}

std::vector<FriendPresence> parse_friends_response(const json &body, int max_items) {
    std::vector<FriendPresence> out;
    if (max_items <= 0 || !body.is_object()) return out;
    auto people_it = body.find("people");
    if (people_it == body.end() || !people_it->is_array()) return out;

    for (const auto &person : *people_it) {
        if (!person.is_object()) continue;

        FriendPresence entry;
        entry.id = id_field(person, "xuid");
        if (entry.id.empty()) continue;

        const std::string modern = string_field(person, "modernGamertag");
        const std::string suffix = string_field(person, "modernGamertagSuffix");
        const std::string legacy = string_field(person, "gamertag");
        if (!modern.empty()) {
            entry.gamertag = suffix.empty() ? modern : (modern + "#" + suffix);
        } else {
            entry.gamertag = legacy;
        }

        entry.display_name = string_field(person, "displayName");
        if (entry.display_name.empty()) entry.display_name = entry.gamertag;
        entry.avatar_url = string_field(person, "displayPicRaw");

        const std::string state = ascii_lower(string_field(person, "presenceState"));
        entry.online = (state == "online");
        entry.presence_text = string_field(person, "presenceText");

        std::string fallback_presence_text;
        auto details_it = person.find("presenceDetails");
        if (entry.online && details_it != person.end() && details_it->is_array()) {
            bool best_primary = false;
            std::string best_title;
            for (const auto &detail : *details_it) {
                if (!detail.is_object()) continue;
                bool has_is_game = false;
                const bool is_game = bool_field_any(detail, {"IsGame", "isGame"}, has_is_game);
                if (!is_game) continue;
                const std::string detail_state = ascii_lower(first_string_field(detail, {"State", "state"}));
                if (detail_state == "offline") continue;

                bool has_primary = false;
                const bool is_primary = bool_field_any(detail, {"IsPrimary", "isPrimary"}, has_primary);
                std::string title = first_string_field(detail, {"TitleName", "titleName"});
                std::string rich_text = first_string_field(
                    detail, {"RichPresenceText", "richPresenceText", "PresenceText", "presenceText"});

                if (!entry.in_game || (is_primary && !best_primary) ||
                    (is_primary == best_primary && best_title.empty() && !title.empty())) {
                    entry.in_game = true;
                    best_primary = is_primary;
                    best_title = std::move(title);
                    fallback_presence_text = std::move(rich_text);
                }
            }
            if (entry.in_game) {
                entry.current_title = std::move(best_title);
                if (entry.presence_text.empty()) {
                    entry.presence_text = std::move(fallback_presence_text);
                }
            }
        }
        entry.presence_text = trim_presence_text(std::move(entry.presence_text));

        out.push_back(std::move(entry));
    }

    std::stable_sort(out.begin(), out.end(), [](const FriendPresence &a, const FriendPresence &b) {
        return presence_rank(a) < presence_rank(b);
    });

    const size_t limit = static_cast<size_t>(max_items);
    if (out.size() > limit) out.resize(limit);
    return out;
}

std::vector<PlaytimeSummary> parse_playtimes_response(const json &body) {
    std::vector<PlaytimeSummary> out;
    if (!body.is_object()) return out;
    std::map<std::string, size_t> seen;
    auto top = body.find("statlistscollection");
    if (top != body.end()) collect_playtime_collection(*top, out, seen);
    auto groups = body.find("groups");
    if (groups != body.end() && groups->is_array()) {
        for (const auto &group : *groups) {
            if (!group.is_object()) continue;
            auto collection = group.find("statlistscollection");
            if (collection != group.end()) collect_playtime_collection(*collection, out, seen);
        }
    }
    return out;
}

OwnPresenceStatus parse_own_presence_response(const json &body) {
    if (!body.is_object()) return OwnPresenceStatus::Unknown;
    auto is_cloaked = [&](const char *key) -> bool {
        auto it = body.find(key);
        return it != body.end() && it->is_boolean() && it->get<bool>();
    };
    if (is_cloaked("cloaked") || is_cloaked("Cloaked")) {
        return OwnPresenceStatus::AppearOffline;
    }
    const std::string state = ascii_lower(trim_ascii(first_string_field(body, {"state", "State"})));
    if (state == "cloaked" || state == "appearoffline" || state == "appear_offline" || state == "invisible") {
        return OwnPresenceStatus::AppearOffline;
    }
    if (state == "online" || state == "active") {
        return OwnPresenceStatus::Online;
    }
    if (state == "away") {
        return OwnPresenceStatus::Away;
    }
    if (state == "offline" || state == "inactive") {
        return OwnPresenceStatus::Offline;
    }
    return OwnPresenceStatus::Unknown;
}

XboxSocialClient::XboxSocialClient(ports::HttpPort &http, ports::AuthPort &auth,
                                   CredentialProvider credential_provider)
    : http_(http), auth_(auth), credential_provider_(std::move(credential_provider)) {}

Result<XblCredential> XboxSocialClient::resolve_credential() {
    if (!auth_.has_session()) {
        return Result<XblCredential>::failure({"unauthenticated", "social.unauthenticated"});
    }
    if (!credential_provider_) {
        return Result<XblCredential>::failure({"social.unavailable", "social.token_unavailable"});
    }
    auto cred = credential_provider_();
    if (!cred) return Result<XblCredential>::failure(cred.error());
    if (!cred->valid()) {
        return Result<XblCredential>::failure({"social.unavailable", "social.token_unavailable"});
    }
    return cred;
}

Result<std::vector<AchievementSummary>> XboxSocialClient::fetch_recent_achievements(int max_items) {
    if (max_items <= 0) return std::vector<AchievementSummary>{};
    auto cred = resolve_credential();
    if (!cred) return Result<std::vector<AchievementSummary>>::failure(cred.error());

    ports::HttpRequest request;
    request.method = "GET";
    request.url = "https://titlehub.xboxlive.com/users/" + user_segment(*cred) +
                  "/titles/titlehistory/decoration/achievement";
    request.headers = xbl_headers(*cred, "2");

    auto r = http_.send(request);
    if (!r || !r->ok()) {
        LOGW("social", "Achievements request failed (%ld)", r ? r->status : 0);
        return Result<std::vector<AchievementSummary>>::failure(
            {"social.achievements", "social.achievements_failed"});
    }
    json body = json::parse(r->body, nullptr, false);
    if (body.is_discarded()) {
        LOGW("social", "Achievements response JSON invalid");
        return Result<std::vector<AchievementSummary>>::failure(
            {"social.achievements", "social.achievements_parse_failed"});
    }
    return parse_achievements_response(body, max_items);
}

Result<std::vector<FriendPresence>> XboxSocialClient::fetch_friends(int max_items) {
    if (max_items <= 0) return std::vector<FriendPresence>{};
    auto cred = resolve_credential();
    if (!cred) return Result<std::vector<FriendPresence>>::failure(cred.error());

    ports::HttpRequest request;
    request.method = "GET";
    request.url = "https://peoplehub.xboxlive.com/users/" + user_segment(*cred) +
                  "/people/social/decoration/presenceDetail,preferredColor";
    request.headers = xbl_headers(*cred, "5");

    auto r = http_.send(request);
    if (!r || !r->ok()) {
        LOGW("social", "Friends request failed (%ld)", r ? r->status : 0);
        return Result<std::vector<FriendPresence>>::failure({"social.friends", "social.friends_failed"});
    }
    json body = json::parse(r->body, nullptr, false);
    if (body.is_discarded()) {
        LOGW("social", "Friends response JSON invalid");
        return Result<std::vector<FriendPresence>>::failure(
            {"social.friends", "social.friends_parse_failed"});
    }
    return parse_friends_response(body, max_items);
}

Result<std::vector<PlaytimeSummary>> XboxSocialClient::fetch_playtimes(
    const std::vector<std::string> &title_ids) {
    constexpr size_t kMaxBatchTitles = 32;
    std::vector<std::string> ids;
    ids.reserve(std::min(title_ids.size(), kMaxBatchTitles));
    for (const auto &title_id : title_ids) {
        if (ids.size() >= kMaxBatchTitles) break;
        if (title_id.empty()) continue;
        if (std::find(ids.begin(), ids.end(), title_id) != ids.end()) continue;
        ids.push_back(title_id);
    }
    if (ids.empty()) return std::vector<PlaytimeSummary>{};

    auto cred = resolve_credential();
    if (!cred) return Result<std::vector<PlaytimeSummary>>::failure(cred.error());
    if (cred->xuid.empty()) {
        return Result<std::vector<PlaytimeSummary>>::failure(
            {"social.unavailable", "social.token_unavailable"});
    }

    json stats = json::array();
    for (const auto &title_id : ids) {
        stats.push_back({{"name", "MinutesPlayed"}, {"titleid", title_id}});
    }
    json payload = {{"arrangebyfield", "xuid"},
                    {"xuids", json::array({cred->xuid})},
                    {"stats", std::move(stats)}};

    ports::HttpRequest request;
    request.method = "POST";
    request.url = "https://userstats.xboxlive.com/batch";
    request.headers = xbl_headers(*cred, "2");
    request.headers["Content-Type"] = "application/json";
    request.body = payload.dump();

    auto r = http_.send(request);
    if (!r || !r->ok()) {
        LOGW("social", "Playtimes request failed (%ld)", r ? r->status : 0);
        return Result<std::vector<PlaytimeSummary>>::failure(
            {"social.playtime", "social.playtime_failed"});
    }
    json body = json::parse(r->body, nullptr, false);
    if (body.is_discarded()) {
        LOGW("social", "Playtimes response JSON invalid");
        return Result<std::vector<PlaytimeSummary>>::failure(
            {"social.playtime", "social.playtime_parse_failed"});
    }
    return parse_playtimes_response(body);
}

Result<OwnPresenceStatus> XboxSocialClient::fetch_own_presence() {
    auto cred = resolve_credential();
    if (!cred) return Result<OwnPresenceStatus>::failure(cred.error());

    ports::HttpRequest request;
    request.method = "GET";
    request.url = "https://userpresence.xboxlive.com/users/" + user_segment(*cred) + "?level=user";
    request.headers = xbl_headers(*cred, "3");

    auto r = http_.send(request);
    if (!r || !r->ok()) {
        LOGW("social", "Own presence request failed (%ld)", r ? r->status : 0);
        return Result<OwnPresenceStatus>::failure({"social.presence", "social.presence_failed"});
    }
    json body = json::parse(r->body, nullptr, false);
    if (body.is_discarded()) {
        LOGW("social", "Own presence response JSON invalid");
        return Result<OwnPresenceStatus>::failure({"social.presence", "social.presence_parse_failed"});
    }
    return parse_own_presence_response(body);
}

}  // namespace xs
