#include "xbox_protocol.hpp"
#include "xbox_wire_internal.hpp"

#include <algorithm>
#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif
#include <cctype>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <random>
#include <cstring>
#include <sstream>
#include <string>

namespace xs {
namespace {

using nlohmann::json;
using xbox_detail::child_object;
using xbox_detail::string_field;

constexpr const char *kDeviceTypeNotAllowedMessage =
    "Xbox restricts this title to supported Xbox consoles and certified Samsung TVs. "
    "Remote Play from your own Xbox still works.";

bool number_field(const json &j, const char *key, double &out) {
    if (!j.is_object()) return false;
    auto it = j.find(key);
    if (it == j.end()) return false;
    if (it->is_number()) {
        out = it->get<double>();
        return true;
    }
    if (it->is_string()) {
        try {
            size_t used = 0;
            double v = std::stod(it->get<std::string>(), &used);
            if (used) {
                out = v;
                return true;
            }
        } catch (...) {}
    }
    return false;
}

double field_any(const json &j, std::initializer_list<const char *> keys, bool &found) {
    found = false;
    if (!j.is_object()) return 0;
    for (const char *k : keys) {
        double v = 0;
        if (number_field(j, k, v)) {
            found = true;
            return v;
        }
    }
    return 0;
}

bool bool_field(const json &j, const char *key, bool &out) {
    if (!j.is_object()) return false;
    auto it = j.find(key);
    if (it == j.end()) return false;
    if (it->is_boolean()) {
        out = it->get<bool>();
        return true;
    }
    if (it->is_number_integer()) {
        out = it->get<long long>() != 0;
        return true;
    }
    if (!it->is_string()) return false;
    std::string s = it->get<std::string>();
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (s == "true" || s == "1" || s == "yes" || s == "available" || s == "playable") {
        out = true;
        return true;
    }
    if (s == "false" || s == "0" || s == "no" || s == "unavailable" || s == "notavailable" ||
        s == "unplayable") {
        out = false;
        return true;
    }
    return false;
}

bool cloud_availability_field(const json &j, bool &out) {
    for (const char *key : {"cloudPlayable", "isCloudPlayable", "cloudAvailable", "isCloudAvailable",
                            "isStreamable", "streamable", "canStream"}) {
        if (bool_field(j, key, out)) return true;
    }
    return false;
}

// Account-level cloud play paths from details.userPrograms (psbox codenames):
// CALLISTO/DIA/EUROPA (Game Pass cloud tiers), F2P, BYOG (owned cloud title) and FERDINAND (free ad tier).
std::string normalize_user_program(const std::string &program) {
    size_t begin = 0, end = program.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(program[begin]))) begin++;
    while (end > begin && std::isspace(static_cast<unsigned char>(program[end - 1]))) end--;
    std::string normalized;
    normalized.reserve(end - begin);
    for (size_t i = begin; i < end; i++)
        normalized.push_back(static_cast<char>(
            std::toupper(static_cast<unsigned char>(program[i]))));
    return normalized;
}

void apply_user_program_entitlements(const json &obj, bool &cloud_access, bool &game_pass_access,
                                     Entitlement &entitlement) {
    if (!obj.is_object()) return;
    auto it = obj.find("userPrograms");
    if (it == obj.end() || !it->is_array()) return;
    for (const auto &value : *it) {
        if (!value.is_string()) continue;
        const std::string normalized = normalize_user_program(value.get<std::string>());
        if (normalized == "CALLISTO" || normalized == "DIA" || normalized == "EUROPA") {
            cloud_access = true;
            game_pass_access = true;
        } else if (normalized == "F2P" || normalized == "FERDINAND") {
            cloud_access = true;
            entitlement.free_to_play = true;
        } else if (normalized == "BYOG") {
            cloud_access = true;
            entitlement.owned = true;
        }
    }
}

bool has_user_programs_array(const json &obj) {
    if (!obj.is_object()) return false;
    auto it = obj.find("userPrograms");
    return it != obj.end() && it->is_array();
}

std::string ascii_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trim_clean_text(std::string_view raw, size_t max_bytes) {
    std::string out;
    out.reserve(std::min(raw.size(), max_bytes));
    bool prev_space = true;
    for (unsigned char c : raw) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
            continue;
        }
        out.push_back(static_cast<char>(c));
        prev_space = false;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    if (out.size() > max_bytes) {
        size_t cut = max_bytes;
        // Never slice mid-UTF-8 continuation sequence.
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0u) == 0x80u) cut--;
        out.resize(cut);
        while (!out.empty() && out.back() == ' ') out.pop_back();
    }
    return out;
}

bool parse_fixed_digits(std::string_view s, size_t &pos, size_t count, int &out) {
    if (pos + count > s.size()) return false;
    int value = 0;
    for (size_t i = 0; i < count; i++) {
        const char c = s[pos + i];
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
    }
    pos += count;
    out = value;
    return true;
}

bool is_leap_year(int year) {
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

int days_in_month(int year, int month) {
    static constexpr int kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 0;
    if (month == 2 && is_leap_year(year)) return 29;
    return kDays[month - 1];
}

int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const uint64_t yoe = static_cast<uint64_t>(y - era * 400);
    const uint64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const uint64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

std::string format_content_rating(const json &rating) {
    if (!rating.is_object()) return "";
    std::string system = trim_clean_text(string_field(rating, "RatingSystem"), 32);
    std::string id = trim_clean_text(string_field(rating, "RatingId"), 64);
    if (id.empty()) return "";
    if (!system.empty()) {
        const std::string sys_lower = ascii_lower(system);
        const std::string id_lower = ascii_lower(id);
        if (id_lower.rfind(sys_lower + ":", 0) == 0 || id_lower.rfind(sys_lower + "_", 0) == 0 ||
            id_lower.rfind(sys_lower + " ", 0) == 0) {
            id = id.substr(system.size() + 1);
        }
    }
    for (char &c : id) {
        if (c == ':' || c == '_') c = ' ';
    }
    id = trim_clean_text(id, 32);
    if (id.empty()) return "";
    return system.empty() ? id : (system + " " + id);
}

std::string extract_content_rating(const json &product) {
    auto pick_from = [](const json &ratings) -> std::string {
        if (!ratings.is_array()) return "";
        std::string first;
        std::string esrb;
        for (const auto &entry : ratings) {
            std::string formatted = format_content_rating(entry);
            if (formatted.empty()) continue;
            const std::string lower = ascii_lower(formatted);
            if (lower.rfind("pegi ", 0) == 0) return formatted;
            if (esrb.empty() && lower.rfind("esrb ", 0) == 0) esrb = formatted;
            if (first.empty()) first = std::move(formatted);
        }
        return !esrb.empty() ? esrb : first;
    };
    auto mp = product.find("MarketProperties");
    if (mp != product.end() && mp->is_array() && !mp->empty() && (*mp)[0].is_object()) {
        auto cr = (*mp)[0].find("ContentRatings");
        if (cr != (*mp)[0].end()) {
            std::string picked = pick_from(*cr);
            if (!picked.empty()) return picked;
        }
    }
    if (const json *props = child_object(product, "Properties")) {
        auto cr = props->find("ContentRatings");
        if (cr != props->end()) {
            std::string picked = pick_from(*cr);
            if (!picked.empty()) return picked;
        }
    }
    return "";
}

void apply_capability_token(const std::string &token, GameCapabilities &caps) {
    const std::string lower = ascii_lower(token);
    if (lower.find("gen9optimized") != std::string::npos ||
        lower.find("seriesxsoptimized") != std::string::npos ||
        lower.find("xboxonexenhanced") != std::string::npos ||
        lower.find("capabilityxboxenhanced") != std::string::npos ||
        lower.find("optimizednextgen") != std::string::npos) {
        caps.optimized_nextgen = true;
    }
    if (lower.find("smartdelivery") != std::string::npos ||
        lower.find("consolecrossgen") != std::string::npos) {
        caps.smart_delivery = true;
    }
    if (lower.find("achievement") != std::string::npos) {
        caps.achievements = true;
    }
    if (lower.find("cloudsave") != std::string::npos ||
        lower.find("cloud_save") != std::string::npos) {
        caps.cloud_saves = true;
    }
    if ((lower.find("keyboard") != std::string::npos && lower.find("mouse") != std::string::npos) ||
        lower.find("m&k") != std::string::npos) {
        caps.mouse_keyboard = true;
    }
    if (lower.find("touchcontrol") != std::string::npos ||
        lower.find("directtouch") != std::string::npos ||
        lower.find("touch_control") != std::string::npos) {
        caps.touch_controls = true;
    }
}

void apply_capabilities_array(const json &arr, GameCapabilities &caps) {
    if (!arr.is_array()) return;
    for (const auto &item : arr) {
        if (item.is_string()) {
            apply_capability_token(item.get<std::string>(), caps);
        } else if (item.is_object()) {
            std::string name = string_field(item, "Name");
            if (name.empty()) name = string_field(item, "name");
            if (!name.empty()) apply_capability_token(name, caps);
        }
    }
}

void apply_capabilities_object(const json &obj, GameCapabilities &caps) {
    if (!obj.is_object()) return;
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        bool enabled = false;
        if (it.value().is_boolean()) enabled = it.value().get<bool>();
        else if (it.value().is_number_integer()) enabled = it.value().get<long long>() != 0;
        if (enabled) apply_capability_token(it.key(), caps);
    }
}

int64_t parse_timestamp_field(const json &obj) {
    for (const char *key : {"lastPlayed", "lastPlayedDateTime", "lastPlayedTime"}) {
        std::string raw = string_field(obj, key);
        if (!raw.empty()) {
            const int64_t epoch = parse_iso8601_utc_epoch(raw);
            if (epoch > 0) return epoch;
        }
    }
    return 0;
}

}  // namespace

int64_t parse_iso8601_utc_epoch(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    if (text.size() < 19) return 0;
    size_t pos = 0;
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (!parse_fixed_digits(text, pos, 4, year)) return 0;
    if (pos >= text.size() || text[pos++] != '-') return 0;
    if (!parse_fixed_digits(text, pos, 2, month)) return 0;
    if (pos >= text.size() || text[pos++] != '-') return 0;
    if (!parse_fixed_digits(text, pos, 2, day)) return 0;
    if (pos >= text.size() || (text[pos] != 'T' && text[pos] != 't' && text[pos] != ' ')) return 0;
    pos++;
    if (!parse_fixed_digits(text, pos, 2, hour)) return 0;
    if (pos >= text.size() || text[pos++] != ':') return 0;
    if (!parse_fixed_digits(text, pos, 2, minute)) return 0;
    if (pos >= text.size() || text[pos++] != ':') return 0;
    if (!parse_fixed_digits(text, pos, 2, second)) return 0;
    if (year < 1970 || year > 9999) return 0;
    if (month < 1 || month > 12) return 0;
    if (day < 1 || day > days_in_month(year, month)) return 0;
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) return 0;

    // Optional fractional seconds (e.g. .1234567).
    if (pos < text.size() && text[pos] == '.') {
        pos++;
        size_t frac_start = pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') pos++;
        if (pos == frac_start) return 0;
    }

    int64_t tz_offset_sec = 0;
    if (pos < text.size()) {
        const char tz = text[pos];
        if (tz == 'Z' || tz == 'z') {
            pos++;
        } else if (tz == '+' || tz == '-') {
            const int64_t sign = (tz == '+') ? 1 : -1;
            pos++;
            int tz_h = 0, tz_m = 0;
            if (!parse_fixed_digits(text, pos, 2, tz_h)) return 0;
            if (pos < text.size()) {
                if (text[pos] == ':') pos++;
                if (!parse_fixed_digits(text, pos, 2, tz_m)) return 0;
            }
            if (tz_h > 23 || tz_m > 59) return 0;
            tz_offset_sec = sign * (static_cast<int64_t>(tz_h) * 3600 + static_cast<int64_t>(tz_m) * 60);
        } else {
            return 0;
        }
    }
    if (pos != text.size()) return 0;

    const int64_t days = days_from_civil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
    const int64_t epoch = days * 86400 + static_cast<int64_t>(hour) * 3600 +
                          static_cast<int64_t>(minute) * 60 + static_cast<int64_t>(second) - tz_offset_sec;
    return epoch > 0 ? epoch : 0;
}

RecentlyPlayed parse_recently_played(const json &body) {
    RecentlyPlayed out;
    const json *list = nullptr;
    if (body.is_array()) list = &body;
    else if (body.is_object() && body.contains("results") && body["results"].is_array()) list = &body["results"];
    if (!list) return out;
    int rank = 0;
    for (const auto &item : *list) {
        if (!item.is_object()) continue;
        std::string id = string_field(item, "titleId");
        int64_t ts = parse_timestamp_field(item);
        if (const json *details = child_object(item, "details")) {
            if (id.empty()) id = string_field(*details, "titleId");
            if (ts == 0) ts = parse_timestamp_field(*details);
        }
        if (!id.empty()) out.entries.push_back({std::move(id), rank++, ts});
    }
    return out;
}

void apply_display_catalog_metadata(const json &product, Game &game) {
    if (!product.is_object()) return;
    auto lp = product.find("LocalizedProperties");
    if (lp != product.end() && lp->is_array() && !lp->empty() && (*lp)[0].is_object()) {
        const json &localized = (*lp)[0];
        if (game.publisher.empty())
            game.publisher = trim_clean_text(string_field(localized, "PublisherName"), 128);
        if (game.description.empty()) {
            std::string desc = string_field(localized, "ShortDescription");
            if (desc.empty()) desc = string_field(localized, "Description");
            game.description = trim_clean_text(desc, 512);
        }
        auto langs = localized.find("Languages");
        if (langs != localized.end() && langs->is_array()) {
            const int count = static_cast<int>(langs->size());
            if (count > game.supported_language_count) game.supported_language_count = count;
        }
    }
    if (const json *props = child_object(product, "Properties")) {
        if (game.genre.empty())
            game.genre = trim_clean_text(string_field(*props, "Category"), 64);
        if (game.supported_language_count == 0) {
            auto langs = props->find("Languages");
            if (langs != props->end() && langs->is_array())
                game.supported_language_count = static_cast<int>(langs->size());
        }
        auto attrs = props->find("Attributes");
        if (attrs != props->end()) apply_capabilities_array(*attrs, game.capabilities);
        auto caps = props->find("Capabilities");
        if (caps != props->end()) {
            if (caps->is_array()) apply_capabilities_array(*caps, game.capabilities);
            else if (caps->is_object()) apply_capabilities_object(*caps, game.capabilities);
        }
    }
    if (game.age_rating.empty()) {
        game.age_rating = extract_content_rating(product);
    }
}

uint64_t parse_xsts_xerr(const json &body) {
    if (!body.is_object()) return 0;
    auto it = body.find("XErr");
    if (it == body.end()) it = body.find("xerr");
    if (it == body.end()) return 0;
    if (it->is_number_unsigned()) return it->get<uint64_t>();
    if (it->is_number_integer()) {
        const int64_t v = it->get<int64_t>();
        if (v < 0) return static_cast<uint64_t>(static_cast<uint32_t>(static_cast<int32_t>(v)));
        return static_cast<uint64_t>(v);
    }
    if (it->is_string()) {
        try {
            const std::string s = it->get<std::string>();
            size_t used = 0;
            const unsigned long long v = std::stoull(s, &used, 0);
            if (used == s.size()) return static_cast<uint64_t>(v);
        } catch (...) {}
    }
    return 0;
}

XboxAuthFailure classify_xsts_failure(long http_status, const json &body, const std::string &transport_error) {
    const uint64_t xerr = parse_xsts_xerr(body);
    switch (xerr) {
        case 2148916233ULL:  // 0x8015DC09: account has no Xbox profile / gamertag
            return {"no_xbox_profile",
                    "This Microsoft account doesn't have an Xbox profile yet. Sign in once at xbox.com to create "
                    "a Gamertag, then try again."};
        case 2148916235ULL:  // 0x8015DC0B: Xbox Live unavailable in account region
            return {"xbox_region_unavailable", "Xbox Live isn't available in this account's region."};
        case 2148916236ULL:  // 0x8015DC0C: adult verification required
        case 2148916237ULL:  // 0x8015DC0D: adult verification required
            return {"adult_verification_required",
                    "This account needs adult verification on xbox.com before signing in."};
        case 2148916238ULL:  // 0x8015DC0E: child account needs Microsoft family group
            return {"child_account",
                    "This is a child account and needs to be added to a Microsoft family group before signing in."};
        case 2148916227ULL:  // 0x8015DC03: account restricted / suspended
            return {"account_banned", "This Xbox account is restricted or suspended."};
        default:
            break;
    }
    if (http_status == 0) {
        const std::string lower = ascii_lower(transport_error);
        if (lower.find("ssl") != std::string::npos || lower.find("tls") != std::string::npos ||
            lower.find("certificate") != std::string::npos || lower.find("cert") != std::string::npos)
            return {"tls_error",
                    "Couldn't verify a secure connection to Xbox. Check the TV's date, time and network, then try "
                    "again."};
        return {"network", "Couldn't reach Xbox Live. Check your connection and try again."};
    }
    return {"xsts_failed", "Xbox Live authorization failed. Check your account and try again."};
}

XboxAuthFailure classify_sign_in_transport_failure(long http_status, const std::string &transport_error) {
    if (http_status != 0)
        return {"service_unavailable", "Microsoft sign-in is temporarily unavailable. Try again in a moment."};
    const std::string lower = ascii_lower(transport_error);
    if (lower.find("ssl") != std::string::npos || lower.find("tls") != std::string::npos ||
        lower.find("cert") != std::string::npos)
        return {"tls_error",
                "Couldn't verify a secure connection to Microsoft sign-in. Check the device's date, time and "
                "network, then try again."};
    if (lower.find("timeout") != std::string::npos || lower.find("timed out") != std::string::npos)
        return {"timeout", "Microsoft sign-in timed out. Check your connection and try again."};
    return {"network", "Couldn't reach Microsoft sign-in. Check your connection and try again."};
}

bool is_cloud_offering_denied(long http_status, const std::string &body) {
    if (http_status != 400 && http_status != 401 && http_status != 403) return false;
    const std::string lower = ascii_lower(body);
    for (const char *marker : {"offeringaccessdenied", "invalidcountry", "unsupportedmarket",
                               "missingmarket", "usernotauthorized", "regionnotsupported"})
        if (lower.find(marker) != std::string::npos) return true;
    if (http_status != 403) return false;
    // Empty, plain-text, or HTML 403s can come from transient gateways/WAFs; require a JSON denial.
    const json parsed = json::parse(body, nullptr, false);
    if (!parsed.is_object()) return false;
    const json *sources[] = {&parsed, child_object(parsed, "errorDetails")};
    for (const json *src : sources) {
        if (!src || !src->is_object()) continue;
        for (const char *key : {"code", "error", "errorCode", "reason", "message"}) {
            const std::string val = ascii_lower(string_field(*src, key));
            if (val.empty()) continue;
            for (const char *marker : {"forbidden", "denied", "unauthorized", "notauthorized",
                                       "region", "market", "country", "offering", "entitlement"})
                if (val.find(marker) != std::string::npos) return true;
        }
    }
    return false;
}

std::string trim_trailing_slashes(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

std::vector<Game> parse_titles(const json &body) {
    std::vector<Game> out;
    const json *list = nullptr;
    if (body.is_array()) {
        list = &body;
    } else if (body.is_object()) {
        auto it = body.find("results");
        if (it != body.end() && it->is_array()) list = &*it;
        else {
            auto it2 = body.find("titles");
            if (it2 != body.end() && it2->is_array()) list = &*it2;
        }
    }
    if (!list) return out;
    auto append_strings = [](const json &obj, const char *key, std::vector<std::string> &dest) {
        auto it = obj.find(key);
        if (it == obj.end() || !it->is_array()) return;
        for (const auto &value : *it)
            if (value.is_string()) dest.push_back(value.get<std::string>());
    };
    int arrival_rank = 0;
    for (const auto &item : *list) {
        if (!item.is_object()) continue;
        Game t;
        t.id = string_field(item, "titleId");
        if (t.id.empty()) t.id = string_field(item, "title_id");
        if (t.id.empty()) continue;
        t.added_rank = arrival_rank++;
        bool explicit_cloud = false;
        bool cloud_value = false;
        bool account_cloud_program = false;
        bool account_game_pass_program = false;
        bool user_programs_present = false;
        bool entitlement_known = false;
        bool has_entitlement = false;
        bool free_known = false;
        bool free_store = false;
        auto apply_cloud_availability = [&](const json &obj) {
            bool value = false;
            if (!cloud_availability_field(obj, value)) return;
            // Any explicit negative flag wins, matching the conservative parse.
            cloud_value = explicit_cloud ? (cloud_value && value) : value;
            explicit_cloud = true;
        };
        apply_cloud_availability(item);
        if (has_user_programs_array(item)) user_programs_present = true;
        apply_user_program_entitlements(item, account_cloud_program, account_game_pass_program,
                                        t.entitlement);
        t.last_played_epoch = parse_timestamp_field(item);
        // Only title-level `programs` describes catalog membership; `userSubscriptions`
        // reflects the account's active subscription (e.g. GPU needed to stream BYOG titles)
        // and must never mark a non-Game-Pass BYOG title as Game Pass.
        append_strings(item, "programs", t.programs);
        {
            auto early = item.find("earlyAccessProductIds");
            if (early != item.end() && early->is_array() && !early->empty())
                t.entitlement.early_access = true;
        }
        const json *details = child_object(item, "details");
        if (details) {
            t.product_id = string_field(*details, "productId");
            std::string name = string_field(*details, "name");
            if (name.empty()) name = string_field(*details, "productTitle");
            if (name.empty()) name = string_field(*details, "titleName");
            if (name.empty()) name = string_field(*details, "shortName");
            if (!name.empty()) t.name = name;
            if (t.last_played_epoch == 0) t.last_played_epoch = parse_timestamp_field(*details);
            apply_cloud_availability(*details);
            if (has_user_programs_array(*details)) user_programs_present = true;
            apply_user_program_entitlements(*details, account_cloud_program, account_game_pass_program,
                                            t.entitlement);
            if (bool_field(*details, "hasEntitlement", has_entitlement)) {
                entitlement_known = true;
                t.entitlement.owned = t.entitlement.owned || has_entitlement;
            }
            if (bool_field(*details, "isFreeInStore", free_store)) {
                free_known = true;
                t.entitlement.free_to_play = t.entitlement.free_to_play || free_store;
            }
            append_strings(*details, "programs", t.programs);
            auto early = details->find("earlyAccessProductIds");
            if (early != details->end() && early->is_array() && !early->empty())
                t.entitlement.early_access = true;
        }
        if (t.product_id.empty()) t.product_id = string_field(item, "productId");
        if (t.name.empty()) t.name = string_field(item, "name");
        if (t.name.empty()) t.name = t.id;
        if (!entitlement_known && bool_field(item, "hasEntitlement", has_entitlement)) {
            entitlement_known = true;
            t.entitlement.owned = t.entitlement.owned || has_entitlement;
        }
        if (!free_known && bool_field(item, "isFreeInStore", free_store)) {
            free_known = true;
            t.entitlement.free_to_play = t.entitlement.free_to_play || free_store;
        }
        // When `userPrograms` confirms cloud access exclusively via non-Game-Pass paths (BYOG/F2P)
        // without CALLISTO/DIA/EUROPA, strip subscription-gate GP* tokens so BYOG titles are not
        // mislabeled as Game Pass (neither here nor after merge_game_record across offerings).
        const bool non_gp_user_access_only =
            user_programs_present && account_cloud_program && !account_game_pass_program;
        if (non_gp_user_access_only) {
            t.programs.erase(std::remove_if(t.programs.begin(), t.programs.end(),
                                            [](const std::string &p) { return is_game_pass_program(p); }),
                             t.programs.end());
        }
        if (account_game_pass_program) t.entitlement.game_pass = true;
        for (const auto &p : t.programs) {
            if (is_game_pass_program(p)) t.entitlement.game_pass = true;
            if (is_ea_play_program(p)) t.entitlement.ea_play = true;
            if (is_ubisoft_plus_program(p)) t.entitlement.ubisoft_plus = true;
        }
        // Explicit cloud availability flags win. An account userPrograms array is authoritative:
        // owned titles outside the cloud catalog return hasEntitlement with userPrograms []
        // or an unknown program. Without that array, ownership/free-to-play/account cloud paths
        // confirm availability; static Game Pass membership alone never does.
        t.cloud_playable = explicit_cloud
                               ? cloud_value
                               : (user_programs_present
                                      ? account_cloud_program
                                      : (t.entitlement.owned || t.entitlement.free_to_play ||
                                         account_cloud_program));
        bool merged = false;
        for (auto &existing : out)
            if (existing.id == t.id) {
                merge_game_record(existing, t);
                merged = true;
                break;
            }
        if (!merged) out.push_back(std::move(t));
    }
    return out;
}

std::string format_wait_time(const json &body) {
    if (!body.is_object()) return "";
    const json *nested_wait = child_object(body, "waitTime");
    const json *nested_waiting = child_object(body, "waitingTimes");
    auto find_any = [&](std::initializer_list<const char *> keys, bool &ok) {
        double v = field_any(body, keys, ok);
        if (!ok && nested_wait) v = field_any(*nested_wait, keys, ok);
        if (!ok && nested_waiting) v = field_any(*nested_waiting, keys, ok);
        return v;
    };
    bool found = false;
    double total = find_any(
        {"estimatedTotalWaitTimeInSeconds", "estimatedTotalWaitTime", "totalWaitTimeInSeconds", "waitTimeInSeconds"},
        found);
    if (!found || total <= 0) {
        bool fa = false, fp = false;
        double alloc = find_any({"estimatedAllocationTimeInSeconds"}, fa);
        double prov = find_any({"estimatedProvisioningTimeInSeconds"}, fp);
        if (alloc + prov > 0) {
            total = alloc + prov;
            found = true;
        }
    }
    if (found && total > 0) {
        char buf[64];
        if (total >= 60) {
            int mins = static_cast<int>(std::ceil(total / 60.0));
            snprintf(buf, sizeof buf, "Estimated wait: ~%d min", mins);
        } else if (total >= 5) {
            snprintf(buf, sizeof buf, "Estimated wait: ~%d s", static_cast<int>(std::ceil(total)));
        } else {
            snprintf(buf, sizeof buf, "Estimated wait: < 1 min");
        }
        return buf;
    }
    double pos = 0;
    bool fp = false;
    pos = find_any({"queuePosition", "position"}, fp);
    if (fp && pos > 0) return "Queue position " + std::to_string(static_cast<int>(pos));
    return "";
}

std::string queue_detail(const json &state) {
    if (!state.is_object()) return "";
    const json *nested = child_object(state, "waitTime");
    const json *waiting = child_object(state, "waitingTimes");
    const json *queue = child_object(state, "queue");
    auto find = [&](std::initializer_list<const char *> keys, bool &ok) {
        double v = field_any(state, keys, ok);
        if (!ok && nested) v = field_any(*nested, keys, ok);
        if (!ok && waiting) v = field_any(*waiting, keys, ok);
        if (!ok && queue) v = field_any(*queue, keys, ok);
        return v;
    };
    bool ok = false;
    double total = find(
        {"estimatedTotalWaitTimeInSeconds", "estimatedTotalWaitTime", "totalWaitTimeInSeconds", "waitTimeInSeconds"},
        ok);
    if (!ok) {
        bool a = false, b = false;
        double alloc = find({"estimatedAllocationTimeInSeconds"}, a);
        double prov = find({"estimatedProvisioningTimeInSeconds"}, b);
        if (a || b) {
            total = alloc + prov;
            ok = total > 0;
        }
    }
    bool ok_pos = false;
    double pos = find({"queuePosition", "position"}, ok_pos);

    std::vector<std::string> parts;
    if (ok && total > 0) {
        if (total >= 60) {
            parts.push_back("about " + std::to_string(static_cast<int>(std::ceil(total / 60.0))) + " min");
        } else {
            parts.push_back("about " + std::to_string(static_cast<int>(std::ceil(total))) + " s");
        }
    }
    if (ok_pos && pos > 0) parts.push_back("queue position " + std::to_string(static_cast<int>(pos)));
    std::string out;
    for (const auto &p : parts) {
        if (!out.empty()) out += " \xC2\xB7 ";
        out += p;
    }
    return out;
}

int parse_remaining_playtime_seconds(const json &state) {
    if (!state.is_object()) return 0;
    const json *sources[] = {&state, child_object(state, "waitingTimes"), child_object(state, "errorDetails")};
    for (const json *src : sources) {
        if (!src || !src->is_object()) continue;
        auto it = src->find("remainingPlaytimeInSeconds");
        if (it == src->end()) continue;
        double v = 0.0;
        if (it->is_number()) v = it->get<double>();
        else if (it->is_string()) {
            try {
                v = std::stod(it->get<std::string>());
            } catch (...) {
                continue;
            }
        } else {
            continue;
        }
        if (std::isfinite(v) && v > 0.0) {
            const double max_i = static_cast<double>(std::numeric_limits<int>::max());
            return static_cast<int>(v >= max_i ? max_i : v);
        }
    }
    return 0;
}

std::string describe_session_failure(const json &state, const std::string &raw) {
    std::string code, message;
    if (state.is_object()) {
        const json *d = child_object(state, "errorDetails");
        if (!d) d = &state;
        if (d->contains("code")) {
            const auto &c = (*d)["code"];
            code = c.is_string() ? c.get<std::string>() : (c.is_null() ? "" : c.dump());
        }
        if (d->contains("message")) {
            const auto &m = (*d)["message"];
            message = m.is_string() ? m.get<std::string>() : (m.is_null() ? "" : m.dump());
        }
    }
    std::string lower = code + " " + message;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    std::string text = "The cloud session failed.";
    if (lower.find("sessionnotfound") != std::string::npos || lower.find("not found") != std::string::npos)
        text = "The cloud session expired before it could start.";
    else if (lower.find("devicetypenotallowed") != std::string::npos)
        text = kDeviceTypeNotAllowedMessage;
    else if (lower.find("entitlement") != std::string::npos || lower.find("notavailable") != std::string::npos ||
             lower.find("not available") != std::string::npos)
        text = "This account can't play this title on Xbox Cloud Gaming.";
    else if (lower.find("timeout") != std::string::npos || lower.find("timed out") != std::string::npos)
        text = "The cloud session timed out. Please try again.";
    std::string detail;
    if (!code.empty() || !message.empty()) {
        detail = "(" + code + (code.empty() || message.empty() ? "" : ": ") + message + ")";
    } else if (!raw.empty()) {
        detail = "(" + raw.substr(0, 200) + ")";
    }
    if (!detail.empty()) text += "\n\n" + detail;
    return text;
}

namespace {
void extract_cloud_error_fields(const json &body, std::string &code, std::string &message) {
    if (!body.is_object()) return;
    const json *d = child_object(body, "errorDetails");
    if (!d) d = &body;
    auto read_field = [](const json &obj, const char *key) -> std::string {
        auto it = obj.find(key);
        if (it == obj.end() || it->is_null()) return {};
        return it->is_string() ? it->get<std::string>() : it->dump();
    };
    for (const char *key : {"code", "errorCode", "error", "reason"}) {
        code = read_field(*d, key);
        if (!code.empty()) break;
    }
    if (code.empty() && d != &body) {
        for (const char *key : {"code", "errorCode", "error", "reason"}) {
            code = read_field(body, key);
            if (!code.empty()) break;
        }
    }
    message = read_field(*d, "message");
    if (message.empty() && d != &body) message = read_field(body, "message");
}

bool contains_device_type_not_allowed(const json &body, const std::string &code,
                                      const std::string &message, const std::string &raw) {
    std::string lower = code + " " + message + " " + raw;
    if (body.is_object()) {
        auto append_keys = [&](const json &obj) {
            for (const char *key : {"code", "errorCode", "error", "reason"}) {
                auto it = obj.find(key);
                if (it != obj.end() && it->is_string()) {
                    lower.push_back(' ');
                    lower += it->get<std::string>();
                }
            }
        };
        append_keys(body);
        if (const json *d = child_object(body, "errorDetails")) append_keys(*d);
    }
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower.find("devicetypenotallowed") != std::string::npos;
}
}  // namespace

bool should_retry_cloud_play_1080p(bool modern_web_profile, long http_status, const json &body,
                                   const std::string &raw) {
    if (!modern_web_profile || http_status < 400 || http_status >= 500) return false;
    std::string code, message;
    extract_cloud_error_fields(body, code, message);
    return !contains_device_type_not_allowed(body, code, message, raw);
}

std::string describe_cloud_failure(long http_status, const json &body, const std::string &raw) {
    std::string code, message;
    extract_cloud_error_fields(body, code, message);
    if (contains_device_type_not_allowed(body, code, message, raw)) {
        std::string text = kDeviceTypeNotAllowedMessage;
        text += "\n\n(DeviceTypeNotAllowed";
        if (!message.empty()) text += ": " + message;
        text += ")";
        return text;
    }
    std::string detail;
    if (!code.empty() || !message.empty()) {
        detail = "(" + code + (code.empty() || message.empty() ? "" : ": ") + message + ")";
    } else if (!raw.empty()) {
        detail = "(" + raw.substr(0, 200) + ")";
    }
    std::string text = "Cloud session start failed (" + std::to_string(http_status) + ")";
    if (!detail.empty()) text += ": " + detail;
    return text;
}

json make_device_info(const std::string &os_name, int width, int height, bool modern_web) {
    if (modern_web) {
        // Validated modern Microsoft web identity (CloudNow profile
        // xbox-web-www-29.19.17-sdk-10.6.57) with the caller's requested dimensions.
        return json{
            {"appInfo",
             {{"env",
               {{"clientAppId", "www.xbox.com"},
                {"clientAppType", "browser"},
                {"clientAppVersion", "29.19.17"},
                {"clientSdkVersion", "10.6.57"},
                {"httpEnvironment", "prod"},
                {"sdkInstallId", ""}}}}},
            {"dev",
             {{"displayInfo",
               {{"dimensions", {{"widthInPixels", width}, {"heightInPixels", height}}},
                {"pixelDensity", {{"dpiX", 1}, {"dpiY", 1}}}}},
              {"browser", {{"browserName", "chrome"}, {"browserVersion", "148.0.0.0"}}},
              {"hw", {{"make", "Apple"}, {"model", "unknown"}, {"platformType", "desktop"}, {"sdkType", "web"}}},
              {"os", {{"name", os_name}, {"ver", "10.15.7"}, {"platform", "desktop"}}}}}};
    }
    return json{
        {"appInfo",
         {{"env",
           {{"clientAppId", "www.xbox.com"},
            {"clientAppType", "browser"},
            {"clientSdkVersion", "8.5.3"},
            {"httpEnvironment", "prod"},
            {"sdkInstallId", ""}}}}},
        {"dev",
         {{"hw", {{"make", ""}, {"model", ""}, {"sdkType", "web"}}},
          {"os", {{"name", os_name}, {"ver", "10.0"}, {"platform", "web"}}},
          {"displayInfo",
           {{"dimensions", {{"widthInPixels", width}, {"heightInPixels", height}}},
            {"pixelDensity", {{"dpiX", 2}, {"dpiY", 2}}}}},
          {"browser", {{"browserName", "chrome"}, {"browserVersion", "119.0"}}}}}};
}

const char *modern_web_user_agent() {
    return "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) "
           "Chrome/148.0.0.0 Safari/537.36";
}

namespace {
constexpr const char *kModernWebAppVersion = "29.19.17";
constexpr const char *kModernWebSdkVersion = "10.6.57";

std::mutex g_samsung_identity_mutex;
SamsungTvIdentity g_samsung_identity;

std::string normalize_tizen_os_version(std::string_view raw) {
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t')) raw.remove_prefix(1);
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t')) raw.remove_suffix(1);
    if (raw.empty() || raw.size() > 16) return kSamsungTvDefaultOsVersion;
    bool prev_dot = true;
    for (char ch : raw) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c >= '0' && c <= '9') {
            prev_dot = false;
        } else if (c == '.' && !prev_dot) {
            prev_dot = true;
        } else {
            return kSamsungTvDefaultOsVersion;
        }
    }
    if (prev_dot) return kSamsungTvDefaultOsVersion;
    return std::string(raw);
}

std::string make_samsung_tv_user_agent(const std::string &os_version) {
    const std::string ver = normalize_tizen_os_version(os_version);
    if (ver == kSamsungTvDefaultOsVersion) return kSamsungTvUserAgent;
    return "Mozilla/5.0 (SMART-TV; LINUX; Tizen " + ver +
           ") AppleWebKit/537.36 (KHTML, like Gecko) 85.0.4183.93/" + ver + " TV Safari/537.36";
}

json make_samsung_tv_device_info(int width, int height, const std::string &duid,
                                 const std::string &os_version, bool play_request) {
    const std::string ver = normalize_tizen_os_version(os_version);
    json info = {
        {"appInfo",
         {{"env",
           {{"clientAppId", "www.xbox.com"},
            {"clientAppType", "browser"},
            {"clientAppVersion", kModernWebAppVersion},
            {"clientSdkVersion", kModernWebSdkVersion},
            {"nativeAppVersion", kSamsungTvNativeAppVersion},
            {"httpEnvironment", "prod"},
            {"sdkInstallId", ""}}}}},
        {"dev",
         {{"hw", {{"make", "Samsung"}, {"platformType", "tv"}, {"sdkType", "web"}}},
          {"os", {{"name", "tizen"}, {"ver", ver}, {"platform", "tizen"}}},
          {"displayInfo",
           {{"dimensions", {{"widthInPixels", width}, {"heightInPixels", height}}},
            {"pixelDensity", {{"dpiX", 1}, {"dpiY", 1}}}}}}}};
    if (play_request && !duid.empty()) info["dev"]["hw"]["id"] = duid;
    return info;
}
}  // namespace

SamsungTvIdentity samsung_tv_identity() {
    std::lock_guard<std::mutex> lock(g_samsung_identity_mutex);
    return g_samsung_identity;
}

void set_samsung_tv_identity(bool active, std::string duid, std::string os_version) {
    std::lock_guard<std::mutex> lock(g_samsung_identity_mutex);
    g_samsung_identity.active = active;
    g_samsung_identity.duid = active ? std::move(duid) : std::string();
    g_samsung_identity.os_version = active ? normalize_tizen_os_version(os_version) : std::string();
}

GssvCloudHeaders make_gssv_cloud_login_headers() {
    GssvCloudHeaders out;
    out.native_headers = {{"x-gssv-client", "XboxComBrowser"}, {"Cache-Control", "no-store"}};
    out.headers = out.native_headers;
    const SamsungTvIdentity identity = samsung_tv_identity();
    if (!identity.active) return out;
    out.headers["X-MS-Device-Info"] =
        make_samsung_tv_device_info(1920, 1080, identity.duid, identity.os_version, false).dump();
    out.headers["User-Agent"] = make_samsung_tv_user_agent(identity.os_version);
    out.prefer_system_tls = true;
    return out;
}

GssvCloudHeaders make_gssv_cloud_api_headers(const std::string &bearer_token, const std::string &os_name,
                                             int width, int height, bool modern_web, bool play_request,
                                             bool samsung_cloud_active) {
    GssvCloudHeaders out;
    out.native_headers = make_api_headers(bearer_token, os_name, width, height, modern_web);
    out.headers = out.native_headers;
    const SamsungTvIdentity identity = samsung_tv_identity();
    if (!identity.active || !samsung_cloud_active) return out;
    out.headers["X-MS-Device-Info"] =
        make_samsung_tv_device_info(width, height, identity.duid, identity.os_version, play_request).dump();
    out.headers["User-Agent"] = make_samsung_tv_user_agent(identity.os_version);
    out.prefer_system_tls = true;
    return out;
}

std::string make_modern_client_session_id() {
    std::string raw = uuid4();
    std::string hex;
    hex.reserve(22);
    for (char c : raw) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) continue;
        hex.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        if (hex.size() == 22) break;
    }
    return hex;
}

std::string make_user_requested_resolution_update_message(const std::string &resolution_alias) {
    return json{{"message", "userRequestedResolutionUpdate"}, {"resolutionAlias", resolution_alias}}.dump();
}

std::string cloud_play_os_name(const std::string &os_name, bool samsung_cloud_active) {
    return (samsung_cloud_active && samsung_tv_identity().active) ? std::string("tizen") : os_name;
}

json make_play_body(const std::string &title_id, const std::string &os_name, const std::string &locale,
                    int tz_offset_minutes, bool modern_web, bool samsung_cloud_active) {
    return json{{"titleId", title_id},
                {"systemUpdateGroup", ""},
                {"clientSessionId", modern_web ? make_modern_client_session_id() : std::string()},
                {"settings",
                 {{"nanoVersion", "V3;WebrtcTransport.dll"},
                  {"enableTextToSpeech", false},
                  {"highContrast", 0},
                  {"locale", locale},
                  {"useIceConnection", false},
                  {"timezoneOffsetMinutes", tz_offset_minutes},
                  {"sdkType", "web"},
                  {"osName", cloud_play_os_name(os_name, samsung_cloud_active)}}},
                {"serverId", ""},
                {"fallbackRegionNames", json::array()}};
}

std::string patch_sdp_video_bitrate(const std::string &sdp, unsigned kbps) {
    if (kbps == 0 || sdp.empty()) return sdp;
    const std::string eol = sdp.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    const bool trailing_eol =
        sdp.size() >= eol.size() && sdp.compare(sdp.size() - eol.size(), eol.size(), eol) == 0;
    std::vector<std::string> lines;
    size_t pos = 0;
    while (pos < sdp.size()) {
        size_t nl = sdp.find('\n', pos);
        size_t line_end = nl == std::string::npos ? sdp.size() : nl;
        std::string line = sdp.substr(pos, line_end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    size_t vid = lines.size();
    for (size_t i = 0; i < lines.size(); i++)
        if (lines[i].rfind("m=video", 0) == 0) {
            vid = i;
            break;
        }
    if (vid == lines.size()) return sdp;
    size_t end = lines.size();
    for (size_t i = vid + 1; i < lines.size(); i++)
        if (lines[i].rfind("m=", 0) == 0) {
            end = i;
            break;
        }
    const std::string band = "b=AS:" + std::to_string(kbps);
    bool replaced = false;
    for (size_t i = vid + 1; i < end; i++)
        if (lines[i].rfind("b=AS:", 0) == 0) {
            lines[i] = band;
            replaced = true;
            break;
        }
    if (!replaced) {
        size_t insert_at = vid + 1;
        while (insert_at < end &&
               (lines[insert_at].rfind("i=", 0) == 0 || lines[insert_at].rfind("c=", 0) == 0))
            insert_at++;
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insert_at), band);
    }
    std::string out;
    for (size_t i = 0; i < lines.size(); i++) {
        out += lines[i];
        if (i + 1 < lines.size() || trailing_eol) out += eol;
    }
    return out;
}

}  // namespace xs
