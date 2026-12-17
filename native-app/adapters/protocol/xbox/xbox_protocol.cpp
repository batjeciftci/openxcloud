#include "adapters/protocol/xbox/xbox_protocol.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <random>
#include <cstring>
#include <sstream>
#include <string>

namespace xs {
namespace {

using nlohmann::json;

const json *child_object(const json &j, const char *key) {
    if (!j.is_object()) return nullptr;
    auto it = j.find(key);
    return it != j.end() && it->is_object() ? &*it : nullptr;
}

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

std::string string_field(const json &j, const char *key) {
    if (!j.is_object()) return "";
    auto it = j.find(key);
    if (it != j.end() && it->is_string()) return it->get<std::string>();
    return "";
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

}  // namespace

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
    for (const auto &item : *list) {
        if (!item.is_object()) continue;
        Game t;
        t.id = string_field(item, "titleId");
        if (t.id.empty()) t.id = string_field(item, "title_id");
        if (t.id.empty()) continue;
        bool explicit_cloud = false;
        bool cloud_value = false;
        bool entitlement_known = false;
        bool has_entitlement = false;
        bool free_known = false;
        bool free_store = false;
        if (cloud_availability_field(item, cloud_value)) explicit_cloud = true;
        append_strings(item, "programs", t.programs);
        append_strings(item, "userSubscriptions", t.programs);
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
            if (cloud_availability_field(*details, cloud_value)) explicit_cloud = true;
            if (bool_field(*details, "hasEntitlement", has_entitlement)) {
                entitlement_known = true;
                t.entitlement.owned = has_entitlement;
            }
            if (bool_field(*details, "isFreeInStore", free_store)) {
                free_known = true;
                t.entitlement.free_to_play = free_store;
            }
            append_strings(*details, "programs", t.programs);
            append_strings(*details, "userSubscriptions", t.programs);
            auto early = details->find("earlyAccessProductIds");
            if (early != details->end() && early->is_array() && !early->empty())
                t.entitlement.early_access = true;
        }
        if (t.product_id.empty()) t.product_id = string_field(item, "productId");
        if (t.name.empty()) t.name = string_field(item, "name");
        if (t.name.empty()) t.name = t.id;
        if (!entitlement_known && bool_field(item, "hasEntitlement", has_entitlement)) {
            entitlement_known = true;
            t.entitlement.owned = has_entitlement;
        }
        if (!free_known && bool_field(item, "isFreeInStore", free_store)) {
            free_known = true;
            t.entitlement.free_to_play = free_store;
        }
        for (const auto &p : t.programs)
            if (is_game_pass_program(p)) {
                t.entitlement.game_pass = true;
                break;
            }
        // Explicit cloud availability flags win. Otherwise cloud-catalog access facts
        // (Game Pass program/entitlement, ownership or free-to-play) confirm availability;
        // absent or false-only rows stay unconfirmed and cannot launch a cloud stream.
        t.cloud_playable = explicit_cloud
                               ? cloud_value
                               : (t.entitlement.game_pass || t.entitlement.owned ||
                                  t.entitlement.free_to_play);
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
    double total = 0;
    bool found = false;
    total = field_any(body, {"estimatedTotalWaitTimeInSeconds", "estimatedTotalWaitTime", "waitTimeInSeconds"}, found);
    if (!found) {
        if (const json *w = child_object(body, "waitTime"))
            total = field_any(*w, {"estimatedTotalWaitTimeInSeconds", "estimatedTotalWaitTime", "totalWaitTimeInSeconds"},
                              found);
    }
    if (!found || total <= 0) {
        bool fa = false, fp = false;
        double alloc = field_any(body, {"estimatedAllocationTimeInSeconds"}, fa);
        double prov = field_any(body, {"estimatedProvisioningTimeInSeconds"}, fp);
        if (alloc + prov > 0) {
            total = alloc + prov;
            found = true;
        }
    }
    if (found && total >= 5) {
        char buf[64];
        if (total >= 60) {
            int mins = static_cast<int>(std::ceil(total / 60.0));
            snprintf(buf, sizeof buf, "Estimated wait: ~%d min", mins);
        } else {
            snprintf(buf, sizeof buf, "Estimated wait: ~%d s", static_cast<int>(std::ceil(total)));
        }
        return buf;
    }
    double pos = 0;
    bool fp = false;
    pos = field_any(body, {"queuePosition", "position"}, fp);
    if (fp && pos > 0) return "Queue position " + std::to_string(static_cast<int>(pos));
    return "";
}

std::string queue_detail(const json &state) {
    if (!state.is_object()) return "";
    const json *nested = child_object(state, "waitTime");
    const json *queue = child_object(state, "queue");
    auto find = [&](std::initializer_list<const char *> keys, bool &ok) {
        double v = field_any(state, keys, ok);
        if (!ok && nested) v = field_any(*nested, keys, ok);
        if (!ok && queue) v = field_any(*queue, keys, ok);
        return v;
    };
    bool ok = false;
    double total = find({"estimatedTotalWaitTimeInSeconds", "estimatedTotalWaitTime", "totalWaitTimeInSeconds"}, ok);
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
    bool ok_rem = false;
    double rem = find({"remainingPlaytimeInSeconds"}, ok_rem);
    if (ok_rem && rem > 0) {
        parts.push_back("playtime remaining " + std::to_string(static_cast<int>(std::ceil(rem / 60.0))) + " min");
    }
    std::string out;
    for (const auto &p : parts) {
        if (!out.empty()) out += " \xC2\xB7 ";
        out += p;
    }
    return out;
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

json make_device_info(const std::string &os_name, int width, int height) {
    return json{
        {"appInfo",
         {{"env",
           {{"clientAppId", "www.xbox.com"},
            {"clientAppType", "browser"},
            {"clientSdkVersion", "8.5.3"},
            {"httpEnvironment", "prod"},
            {"sdkInstallId", ""}}}}},
        {"dev",
         {{"hw", {{"make", ""}, {"model", ""}, {"sdktype", "web"}}},
          {"os", {{"name", os_name}, {"ver", "10.0"}, {"platform", "web"}}},
          {"displayInfo",
           {{"dimensions", {{"widthInPixels", width}, {"heightInPixels", height}}},
            {"pixelDensity", {{"dpiX", 2}, {"dpiY", 2}}}}},
          {"browser", {{"browserName", "chrome"}, {"browserVersion", "119.0"}}}}}};
}

json make_play_body(const std::string &title_id, const std::string &os_name, const std::string &locale,
                    int tz_offset_minutes) {
    return json{{"titleId", title_id},
                {"systemUpdateGroup", ""},
                {"clientSessionId", ""},
                {"settings",
                 {{"nanoVersion", "V3;WebrtcTransport.dll"},
                  {"enableTextToSpeech", false},
                  {"highContrast", 0},
                  {"locale", locale},
                  {"useIceConnection", false},
                  {"timezoneOffsetMinutes", tz_offset_minutes},
                  {"sdkType", "web"},
                  {"osName", os_name}}},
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

namespace {

bool starts_with(const std::string &s, const char *prefix) {
    size_t n = 0;
    while (prefix[n]) n++;
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

void split_origin_path(const std::string &url, std::string &origin, std::string &path) {
    size_t scheme = url.find("://");
    size_t host_start = scheme == std::string::npos ? 0 : scheme + 3;
    size_t slash = url.find('/', host_start);
    if (slash == std::string::npos) {
        origin = url;
        path.clear();
    } else {
        origin = url.substr(0, slash);
        path = url.substr(slash);
    }
}

std::string trim_leading_slashes(std::string s) {
    size_t i = 0;
    while (i < s.size() && s[i] == '/') i++;
    return s.substr(i);
}

}  // namespace

std::string resolve_session_url(const std::string &base_uri, const std::string &session_path,
                                const std::string &transfer_uri, const std::string &suffix) {
    std::string base = trim_trailing_slashes(base_uri);
    std::string sp = session_path;
    std::string transfer = trim_trailing_slashes(transfer_uri);
    std::string session_base;
    if (!transfer.empty()) {
        std::string origin, path;
        split_origin_path(transfer, origin, path);
        if (!path.empty() && path != "/") {
            session_base = transfer;  // full session URL replaces host + path
        } else {
            std::string sp_path = sp;
            if (starts_with(sp_path, "http://") || starts_with(sp_path, "https://")) {
                std::string o, p;
                split_origin_path(sp_path, o, p);
                sp_path = p;
            }
            session_base = origin + "/" + trim_leading_slashes(sp_path);
        }
    } else if (starts_with(sp, "http://") || starts_with(sp, "https://")) {
        session_base = sp;
    } else {
        session_base = base + "/" + trim_leading_slashes(sp);
    }
    if (suffix.empty()) return session_base;
    if (suffix[0] == '/') return session_base + suffix;
    return session_base + "/" + suffix;
}

std::string uuid4() {
    static std::mt19937_64 rng{std::random_device{}()};
    uint64_t a = rng(), b = rng();
    a = (a & 0xffffffffffff0fffULL) | 0x0000000000004000ULL;
    b = (b & 0x3fffffffffffffffULL) | 0x8000000000000000ULL;
    char s[37];
    snprintf(s, sizeof(s), "%08x-%04x-%04x-%04x-%012llx", static_cast<unsigned>(a >> 32),
             static_cast<unsigned>((a >> 16) & 0xffff), static_cast<unsigned>(a & 0xffff),
             static_cast<unsigned>(b >> 48), static_cast<unsigned long long>(b & 0xffffffffffffULL));
    return s;
}

std::string message_envelope(const std::string &target, const json &content) {
    return json{{"type", "Message"}, {"content", content.dump()}, {"id", uuid4()},
                {"target", target}, {"cv", ""}}.dump();
}

// xHome console candidates can be Teredo IPv6 addresses; decode the embedded client IPv4/port
// into host candidates as the reference clients do.
std::string candidate_endpoint(const std::string &cand) {
    std::vector<std::string> parts;
    size_t pos = 0, next;
    while ((next = cand.find(' ', pos)) != std::string::npos) {
        parts.push_back(cand.substr(pos, next - pos));
        pos = next + 1;
    }
    parts.push_back(cand.substr(pos));
    if (parts.size() >= 8) return parts[4] + ":" + parts[5] + "/" + parts[7];
    return cand.substr(0, 48);
}

std::string join_limited(const std::vector<std::string> &items, size_t max_items) {
    std::string out;
    for (size_t i = 0; i < items.size() && i < max_items; i++) {
        if (!out.empty()) out += ", ";
        out += items[i];
    }
    if (items.size() > max_items) out += ", +" + std::to_string(items.size() - max_items) + " more";
    return out;
}

std::vector<std::string> teredo_candidates(const std::string &cand) {
    std::vector<std::string> parts;
    size_t pos = 0, next;
    while ((next = cand.find(' ', pos)) != std::string::npos) {
        parts.push_back(cand.substr(pos, next - pos));
        pos = next + 1;
    }
    parts.push_back(cand.substr(pos));
    if (parts.size() <= 4 || parts[4].rfind("2001:", 0) != 0) return {};
    in6_addr a6{};
    if (inet_pton(AF_INET6, parts[4].c_str(), &a6) != 1) return {};
    const uint8_t *b = a6.s6_addr;
    in_addr a4{};
    uint8_t client[4] = {static_cast<uint8_t>(~b[12]), static_cast<uint8_t>(~b[13]),
                         static_cast<uint8_t>(~b[14]), static_cast<uint8_t>(~b[15])};
    memcpy(&a4, client, 4);
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &a4, ip, sizeof(ip));
    unsigned port = (static_cast<unsigned>(b[10]) << 8 | b[11]) ^ 0xffff;
    return {std::string("candidate:10 1 UDP 1 ") + ip + " 9002 typ host",
            std::string("candidate:11 1 UDP 1 ") + ip + " " + std::to_string(port) + " typ host"};
}

// Exchange responses are usually a JSON string inside exchangeResponse, sometimes the object/array
// directly, and some endpoints return the answer straight from POST. Returns null when pending/empty.
json parse_exchange_payload(const json &body) {
    if (!body.is_object() && !body.is_array()) return nullptr;
    if (body.is_array()) return body;
    auto it = body.find("exchangeResponse");
    if (it != body.end()) {
        if (it->is_string()) {
            const std::string &s = it->get_ref<const std::string &>();
            if (s.empty()) return nullptr;
            json parsed = json::parse(s, nullptr, false);
            if (parsed.is_discarded() || parsed.is_null()) return nullptr;
            return parsed;
        }
        if (it->is_object() || it->is_array()) {
            if (it->is_object() && it->empty()) return nullptr;
            return *it;
        }
        return nullptr;
    }
    if (body.contains("sdp") || body.contains("status") || body.contains("candidates")) return body;
    return nullptr;
}


// Extract a compact H.264 profile/level label from the SDP answer (e.g. "H.264 Main L4.2").
std::string parse_h264_info(const std::string &sdp) {
    size_t pos = 0;
    while ((pos = sdp.find("profile-level-id=", pos)) != std::string::npos) {
        pos += 17;
        if (pos + 6 > sdp.size()) break;
        std::string id = sdp.substr(pos, 6);
        bool hex = true;
        for (char c : id)
            if (!std::isxdigit(static_cast<unsigned char>(c))) hex = false;
        if (!hex) continue;
        unsigned long val = 31;
        try {
            val = std::stoul(id.substr(4, 2), nullptr, 16);
        } catch (...) {
        }
        const std::string prefix = id.substr(0, 2);
        std::string profile = prefix == "64" ? "High" : prefix == "4d" ? "Main" : "Baseline";
        unsigned level = static_cast<unsigned>(val);
        char lv[16];
        snprintf(lv, sizeof lv, "L%u.%u", level / 10, level % 10);
        return "H.264 " + profile + " " + lv;
    }
    return "H.264";
}


// Short readable form of the console's disconnect message content (JSON fields flattened).
std::string describe_console_disconnect(const std::string &raw) {
    if (raw.empty() || raw == "\"\"" || raw == "{}") return "";
    json j = json::parse(raw, nullptr, false);
    if (j.is_object() && j.contains("reason") && j["reason"].is_string()) {
        // Reasons seen so far; anything else is shown as the console sent it.
        static const std::pair<const char *, const char *> known[] = {
            {"KickByNewSession", "another device started streaming from this Xbox."},
            {"KickForNoClientConnection", "the Xbox stopped hearing from this TV."},
            {"KickForStopCommand", "the stream was stopped."},
            {"KickForBeingIdle", "no controller input for a while."},
            {"KickForServerShutdown", "the Xbox was turned off."},
        };
        std::string code = j["reason"];
        for (const auto &[k, text] : known)
            if (code == k) return std::string(text) + " (" + code + ")";
    }
    std::string out;
    if (j.is_object()) {
        for (auto it = j.begin(); it != j.end(); ++it) {
            if (!out.empty()) out += ", ";
            out += it.key() + " " + (it->is_string() ? it->get<std::string>() : it->dump());
        }
    } else {
        out = raw;
    }
    if (out.size() > 160) out = out.substr(0, 157) + "...";
    return out;
}




std::string candidate_with_priority(const std::string &candidate, uint32_t priority) {
    std::istringstream iss(candidate);
    std::vector<std::string> fields;
    for (std::string field; iss >> field;) fields.push_back(std::move(field));
    if (fields.size() < 5) return candidate;
    fields[3] = std::to_string(priority);
    std::string out;
    for (size_t i = 0; i < fields.size(); i++) {
        if (i) out += ' ';
        out += fields[i];
    }
    return out;
}


std::vector<Console> parse_consoles(const json &body) {
    std::vector<Console> out;
    if (!body.is_object() || !body.contains("results") || !body["results"].is_array()) return out;
    for (const auto &c : body["results"]) {
        if (!c.is_object()) continue;
        std::string name = c.value("deviceName", "");
        std::string power = c.value("powerState", "");
        ConsoleStatus status = ConsoleStatus::Unavailable;
        if (power.find("On") != std::string::npos) status = ConsoleStatus::Online;
        else if (power.find("Standby") != std::string::npos) status = ConsoleStatus::Standby;
        else if (power.find("Off") != std::string::npos) status = ConsoleStatus::Offline;
        out.push_back({c.value("serverId", ""), name, c.value("consoleType", ""), status});
    }
    return out;
}

json make_console_play_body(const std::string &console_id, const std::string &os_name, const std::string &locale,
                            int tz_offset_minutes) {
    return json{{"titleId", ""},
                {"systemUpdateGroup", ""},
                {"clientSessionId", ""},
                {"settings", {{"nanoVersion", "V3;WebrtcTransport.dll"}, {"enableTextToSpeech", false},
                              {"highContrast", 0}, {"locale", locale}, {"useIceConnection", false},
                              {"timezoneOffsetMinutes", tz_offset_minutes}, {"sdkType", "web"},
                              {"osName", os_name}}},
                {"serverId", console_id},
                {"fallbackRegionNames", json::array()}};
}

json make_restart_console_body(const std::string &console_id, const std::string &session_id) {
    return json{{"destination", "Xbox"},
                {"type", "Power"},
                {"command", "Reboot"},
                {"sessionId", session_id},
                {"sourceId", "com.microsoft.smartglass"},
                {"parameters", json::array({json::object()})},
                {"linkedXboxId", console_id}};
}

RestartConsoleStatus parse_restart_console_response(long http_status, const json &body) {
    RestartConsoleStatus out;
    const json *status = child_object(body, "status");
    std::string code = status ? string_field(*status, "errorCode") : "";
    if (code.empty() && status) code = string_field(*status, "error_code");
    if (code.empty()) code = string_field(body, "errorCode");
    if (code.empty()) code = string_field(body, "error_code");
    std::string message = status ? string_field(*status, "errorMessage") : "";
    if (message.empty() && status) message = string_field(*status, "error_message");
    if (message.empty() && status) message = string_field(*status, "message");
    if (message.empty()) message = string_field(body, "errorMessage");
    if (message.empty()) message = string_field(body, "error_message");
    if (message.empty()) message = string_field(body, "message");
    out.code = code;
    auto fail_with = [&](std::string detail) {
        if (detail.size() > 240) detail = detail.substr(0, 237) + "...";
        out.detail = std::move(detail);
        return out;
    };
    if (http_status < 200 || http_status >= 300) {
        if (http_status == 0)
            return fail_with("Xbox did not respond. Check the connection and try again.");
        std::string detail = "Xbox returned HTTP " + std::to_string(http_status) +
                             (code.empty() ? "." : " (" + code + ").");
        if (!message.empty()) detail += " " + message;
        return fail_with(std::move(detail));
    }
    if (http_status == 204) {
        out.ok = true;
        return out;
    }
    if (!body.is_object() || code.empty()) return fail_with("Xbox returned an unexpected response.");
    if (code.size() == 2 && (code[0] == 'O' || code[0] == 'o') && (code[1] == 'K' || code[1] == 'k')) {
        out.ok = true;
        return out;
    }
    std::string detail = "Xbox declined the restart (" + code + ")";
    detail += message.empty() ? "." : ": " + message;
    return fail_with(std::move(detail));
}

std::string parse_session_path(const json &body) {
    return body.is_object() ? body.value("sessionPath", "") : "";
}

SessionStatus parse_session_status(const json &state, const std::string &raw) {
    SessionStatus out;
    if (!state.is_object()) return out;
    std::string wire_state = state.value("state", "");
    if (wire_state == "Provisioning") out.phase = SessionPhase::Starting;
    else if (wire_state == "WaitingForResources") {
        out.phase = SessionPhase::Queued;
        out.queue_detail = queue_detail(state);
    } else if (wire_state == "ReadyToConnect") out.phase = SessionPhase::Connecting;
    else if (wire_state == "Provisioned") out.phase = SessionPhase::Ready;
    else if (wire_state == "Failed") {
        out.phase = SessionPhase::Failed;
        out.failure = describe_session_failure(state, raw);
    }
    if (state.contains("transferUri") && state["transferUri"].is_string())
        out.transfer_uri = state["transferUri"].get<std::string>();
    return out;
}

int parse_keepalive_seconds(const json &configuration, int fallback) {
    if (!configuration.is_object() || !configuration.contains("keepAlivePulseInSeconds")) return fallback;
    int ka = fallback;
    const auto &v = configuration["keepAlivePulseInSeconds"];
    if (v.is_number()) ka = v.get<int>();
    else if (v.is_string()) {
        try {
            ka = std::stoi(v.get<std::string>());
        } catch (...) {
        }
    }
    return std::min(120, std::max(5, ka));
}

bool keepalive_reports_session_ended(long status, const std::string &body) {
    return status == 404 || body.find("SessionNotActive") != std::string::npos ||
           body.find("SessionNotFound") != std::string::npos;
}

json make_sdp_offer_body(const std::string &offer_sdp) {
    static const json configuration = {
        {"chatConfiguration", {{"bytesPerSample", 2}, {"expectedClipDurationMs", 20},
                               {"format", {{"codec", "opus"}, {"container", "webm"}}},
                               {"numChannels", 1}, {"sampleFrequencyHz", 24000}}},
        {"chat", {{"minVersion", 1}, {"maxVersion", 1}}},
        {"control", {{"minVersion", 1}, {"maxVersion", 3}}},
        {"input", {{"minVersion", 1}, {"maxVersion", 9}}},
        {"message", {{"minVersion", 1}, {"maxVersion", 1}}},
        {"reliableinput", {{"minVersion", 9}, {"maxVersion", 9}}},
        {"unreliableinput", {{"minVersion", 9}, {"maxVersion", 9}}}};
    return {{"messageType", "offer"}, {"sdp", offer_sdp}, {"requestId", "1"}, {"configuration", configuration}};
}

json make_connect_body(const std::string &transfer_token) {
    return json{{"userToken", transfer_token}};
}

ControlEvent parse_control_message(const std::string &raw) {
    ControlEvent event;
    json data = json::parse(raw, nullptr, false);
    if (!data.is_object()) return event;
    std::string type = data.value("type", ""), target = data.value("target", "");
    event.id = data.value("id", "");
    if (type == "HandshakeAck") {
        event.kind = ControlEvent::Kind::HandshakeAck;
    } else if (type == "TransactionStart" && target.find("serverInitiatedDisconnect") != std::string::npos) {
        event.content = data.contains("content")
                            ? (data["content"].is_string() ? data["content"].get<std::string>() : data["content"].dump())
                            : "";
        json reason = json::parse(event.content, nullptr, false);
        if (reason.is_object() && reason.value("reason", "").rfind("WarningFor", 0) == 0) {
            event.kind = ControlEvent::Kind::DisconnectWarning;
            event.seconds_until_kick = reason.value("secondsUntilKick", 120);
        } else {
            event.kind = ControlEvent::Kind::Disconnect;
        }
    } else if (type == "TransactionStart" && target.find("ShowMessageDialog") != std::string::npos) {
        event.kind = ControlEvent::Kind::ShowMessageDialog;
    }
    return event;
}

std::string make_handshake_message() {
    return json{{"type", "Handshake"}, {"version", "messageV1"}, {"id", uuid4()}, {"cv", "0"}}.dump();
}

std::string make_gamepad_changed_message(int index, bool added) {
    return json{{"message", "gamepadChanged"}, {"gamepadIndex", index}, {"wasAdded", added}}.dump();
}

std::string make_transaction_complete_message(const std::string &id, const std::string &content_json) {
    return json{{"type", "TransactionComplete"}, {"content", content_json}, {"id", id}, {"cv", ""}}.dump();
}

std::string make_authorization_request_message() {
    return json{{"message", "authorizationRequest"}, {"accessKey", "4BDB3609-C1F1-4195-9B37-FEFF45DA8B8E"}}.dump();
}

std::vector<std::string> make_handshake_ack_messages(int width, int height, const std::string &install_id) {
    return {
        message_envelope("/streaming/systemUi/configuration",
                         {{"version", {0, 2, 0}}, {"systemUis", json::array()}}),
        message_envelope("/streaming/properties/clientappinstallidchanged", {{"clientAppInstallId", install_id}}),
        message_envelope("/streaming/characteristics/orientationchanged", {{"orientation", 0}}),
        message_envelope("/streaming/characteristics/touchinputenabledchanged", {{"touchInputEnabled", false}}),
        message_envelope("/streaming/characteristics/clientdevicecapabilities", json::object()),
        message_envelope("/streaming/characteristics/dimensionschanged",
                         {{"horizontal", width}, {"vertical", height}, {"preferredWidth", width},
                          {"preferredHeight", height}, {"safeAreaLeft", 0}, {"safeAreaTop", 0},
                          {"safeAreaRight", width}, {"safeAreaBottom", height},
                          {"supportsCustomResolution", true}}),
    };
}


Headers make_api_headers(const std::string &bearer_token, const std::string &os_name, int width, int height) {
    return {{"Authorization", "Bearer " + bearer_token},
            {"Accept", "application/json"},
            {"X-Gssv-Client", "XboxComBrowser"},
            {"X-MS-Device-Info", make_device_info(os_name, width, height).dump()}};
}

SdpAnswer parse_sdp_answer(const json &answer) {
    SdpAnswer out;
    if (!answer.is_object()) return out;
    out.ok = !answer.contains("status") || answer["status"] == "success";
    out.sdp = answer.value("sdp", "");
    return out;
}

std::vector<RemoteCandidate> parse_remote_candidates(const json &remote) {
    std::vector<RemoteCandidate> out;
    json list = remote;
    if (list.is_object() && list.contains("candidates") && list["candidates"].is_array()) list = list["candidates"];
    if (!list.is_array()) return out;
    for (const auto &c : list) {
        RemoteCandidate rc;
        rc.mid = "0";
        if (c.is_string()) {
            std::string s = c.get<std::string>();
            json parsed = json::parse(s, nullptr, false);
            if (parsed.is_object()) {
                rc.candidate = parsed.value("candidate", "");
                if (parsed.contains("sdpMid"))
                    rc.mid = parsed["sdpMid"].is_string() ? parsed["sdpMid"].get<std::string>() : parsed["sdpMid"].dump();
            } else {
                rc.candidate = s;
            }
        } else if (c.is_object()) {
            rc.candidate = c.value("candidate", "");
            if (c.contains("sdpMid"))
                rc.mid = c["sdpMid"].is_string() ? c["sdpMid"].get<std::string>() : c["sdpMid"].dump();
        }
        if (rc.candidate.empty() || rc.candidate.find("end-of-candidates") != std::string::npos) continue;
        if (rc.candidate.rfind("a=", 0) == 0) rc.candidate = rc.candidate.substr(2);
        out.push_back(std::move(rc));
    }
    return out;
}


std::string make_local_candidate_json(const std::string &candidate, const std::string &mid, int mid_index,
                                      const std::string &ufrag) {
    return json{{"candidate", candidate}, {"sdpMid", mid}, {"sdpMLineIndex", mid_index},
                {"usernameFragment", ufrag}}.dump();
}

json make_ice_candidates_body(const std::vector<std::string> &candidates_json) {
    return json{{"candidates", candidates_json}};
}

}  // namespace xs
