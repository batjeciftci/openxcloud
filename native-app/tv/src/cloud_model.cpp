#include "cloud_model.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <random>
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

}  // namespace

std::string trim_trailing_slashes(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

std::vector<CloudTitle> parse_titles(const json &body) {
    std::vector<CloudTitle> out;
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
    for (const auto &item : *list) {
        if (!item.is_object()) continue;
        CloudTitle t;
        t.title_id = string_field(item, "titleId");
        if (t.title_id.empty()) t.title_id = string_field(item, "title_id");
        if (t.title_id.empty()) continue;
        const json *details = child_object(item, "details");
        if (details) {
            t.product_id = string_field(*details, "productId");
            std::string name = string_field(*details, "name");
            if (name.empty()) name = string_field(*details, "productTitle");
            if (name.empty()) name = string_field(*details, "titleName");
            if (name.empty()) name = string_field(*details, "shortName");
            if (!name.empty()) t.name = name;
            auto ent = details->find("hasEntitlement");
            if (ent != details->end() && ent->is_boolean()) t.has_entitlement = ent->get<bool>();
            auto free_store = details->find("isFreeInStore");
            if (free_store != details->end() && free_store->is_boolean()) t.free_to_play = free_store->get<bool>();
            auto programs = details->find("programs");
            if (programs != details->end() && programs->is_array()) {
                for (const auto &p : *programs)
                    if (p.is_string()) t.programs.push_back(p.get<std::string>());
            }
            auto subs = details->find("userSubscriptions");
            if (subs != details->end() && subs->is_array()) {
                for (const auto &p : *subs)
                    if (p.is_string()) t.programs.push_back(p.get<std::string>());
            }
            auto early = details->find("earlyAccessProductIds");
            if (early != details->end() && early->is_array() && !early->empty()) t.early_access = true;
            for (const auto &p : t.programs) {
                if (p.rfind("GP", 0) == 0 || p.rfind("XGP", 0) == 0) {
                    t.game_pass = true;
                    break;
                }
            }
        }
        if (t.product_id.empty()) t.product_id = string_field(item, "productId");
        if (t.name.empty()) t.name = string_field(item, "name");
        if (t.name.empty()) t.name = t.title_id;
        bool dup = false;
        for (const auto &e : out)
            if (e.title_id == t.title_id) {
                dup = true;
                break;
            }
        if (!dup) out.push_back(std::move(t));
    }
    return out;
}

std::string normalize_search(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s)
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

bool title_matches_filter(const CloudTitle &t, TitleFilter f) {
    switch (f) {
        case TitleFilter::Recent: return t.recent;
        case TitleFilter::GamePass: return t.game_pass;
        case TitleFilter::FreeToPlay: return t.free_to_play;
        case TitleFilter::Owned: return t.has_entitlement;
        case TitleFilter::All:
        default: return true;
    }
}

void mark_recent_titles(std::vector<CloudTitle> &titles, const std::vector<std::string> &ids) {
    for (auto &t : titles) {
        t.recent = false;
        t.recent_rank = 0;
    }
    int rank = 0;
    for (const auto &id : ids) {
        for (auto &t : titles) {
            if (t.title_id == id && !t.recent) {
                t.recent = true;
                t.recent_rank = rank++;
                break;
            }
        }
    }
}

bool title_matches_query(const CloudTitle &t, const std::string &display_name, const std::string &query) {
    std::string q = normalize_search(query);
    if (q.empty()) return true;
    std::string n = normalize_search(display_name.empty() ? t.name : display_name);
    std::string id = normalize_search(t.title_id);
    return n.find(q) != std::string::npos || id.find(q) != std::string::npos;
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

}  // namespace xs
