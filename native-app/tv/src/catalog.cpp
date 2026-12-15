#include "catalog.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>

#include "http.hpp"
#include "log.hpp"

namespace xs {
namespace {

Headers gssv_headers(const CloudToken &t) {
    return {{"Authorization", "Bearer " + t.gs_token},
            {"Accept", "application/json"},
            {"X-Gssv-Client", "XboxComBrowser"}};
}

std::string lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

}  // namespace

std::vector<CloudTitle> list_cloud_titles(Auth &auth) {
    std::vector<CloudTitle> merged;
    std::vector<std::string> seen;
    long last_status = 0;
    std::string last_error;
    bool any_ok = false;
    for (const auto &token : auth.cloud_tokens()) {
        std::string base = trim_trailing_slashes(token.base_uri);
        Response r = http::get(base + "/v2/titles", gssv_headers(token));
        if (!r.ok()) {
            last_status = r.status;
            last_error = r.error.empty() ? r.body.substr(0, 200) : r.error;
            LOGW("catalog", "v2/titles via %s failed (%ld)", token.offering.c_str(), r.status);
            continue;
        }
        any_ok = true;
        auto titles = parse_titles(r.json_body());
        LOGI("catalog", "v2/titles via %s: %zu titles", token.offering.c_str(), titles.size());
        for (auto &t : titles) {
            if (std::find(seen.begin(), seen.end(), t.title_id) != seen.end()) continue;
            seen.push_back(t.title_id);
            merged.push_back(std::move(t));
        }
    }
    if (!any_ok)
        throw std::runtime_error("Cloud catalog request failed (" + std::to_string(last_status) + "): " + last_error);
    std::sort(merged.begin(), merged.end(), [](const CloudTitle &a, const CloudTitle &b) {
        std::string la = lower_copy(a.name), lb = lower_copy(b.name);
        if (la != lb) return la < lb;
        return a.title_id < b.title_id;
    });
    return merged;
}

std::vector<std::string> list_recent_title_ids(Auth &auth, int max) {
    std::vector<std::string> out;
    try {
        const CloudToken &token = auth.cloud();
        std::string base = trim_trailing_slashes(token.base_uri);
        Response r = http::get(base + "/v2/titles/mru?mr=" + std::to_string(max), gssv_headers(token));
        if (!r.ok()) {
            LOGW("catalog", "v2/titles/mru failed (%ld)", r.status);
            return out;
        }
        json body = r.json_body();
        const json *list = nullptr;
        if (body.is_array()) list = &body;
        else if (body.is_object() && body.contains("results") && body["results"].is_array()) list = &body["results"];
        if (!list) return out;
        for (const auto &item : *list) {
            if (!item.is_object()) continue;
            std::string id = item.value("titleId", "");
            if (id.empty() && item.contains("details") && item["details"].is_object())
                id = item["details"].value("titleId", "");
            if (!id.empty()) out.push_back(id);
        }
        LOGI("catalog", "Recently played: %zu titles", out.size());
    } catch (const std::exception &e) {
        LOGW("catalog", "MRU failed: %s", e.what());
    }
    return out;
}

std::string fetch_wait_time(Auth &auth, const std::string &title_id) {
    try {
        const CloudToken &token = auth.cloud();
        std::string base = trim_trailing_slashes(token.base_uri);
        Response r = http::get(base + "/v1/waittime/" + title_id, gssv_headers(token));
        if (!r.ok()) {
            LOGD("catalog", "waittime %s -> %ld", title_id.c_str(), r.status);
            return "";
        }
        std::string text = format_wait_time(r.json_body());
        if (!text.empty()) LOGI("catalog", "waittime %s: %s", title_id.c_str(), text.c_str());
        return text;
    } catch (const std::exception &e) {
        LOGW("catalog", "waittime failed: %s", e.what());
        return "";
    }
}

}  // namespace xs
