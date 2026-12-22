#include "adapters/protocol/xbox/catalog.hpp"

#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "adapters/protocol/xbox/xbox_protocol.hpp"
#include "core/application/catalog_use_case.hpp"
#include "core/ports/log_port.hpp"

namespace xs {
namespace {

using nlohmann::json;

ports::HttpHeaders gssv_headers(const ports::CloudCredential &credential) {
    Headers raw = make_api_headers(credential.token, "android", 1280, 720);
    ports::HttpHeaders out(raw.begin(), raw.end());
    return out;
}

ports::HttpHeaders xhome_headers(const ports::XhomeCredential &credential) {
    Headers raw = make_api_headers(credential.token, "android", 1280, 720);
    ports::HttpHeaders out(raw.begin(), raw.end());
    return out;
}

Result<ports::HttpResponse> get(ports::HttpPort &http, const std::string &url,
                                const ports::HttpHeaders &headers) {
    ports::HttpRequest request;
    request.method = "GET";
    request.url = url;
    request.headers = headers;
    return http.send(request);
}

}  // namespace

Result<std::vector<Game>> XboxCatalogClient::list_games(CatalogOffering offering) {
    std::vector<std::vector<Game>> scopes;
    long last_status = 0;
    std::string last_error;
    bool any_ok = false;
    size_t matching = 0;
    for (const auto &credential : auth_.cloud_credentials()) {
        if (credential.offering != offering) continue;
        matching++;
        std::string base = trim_trailing_slashes(credential.base_uri);
        auto r = get(http_, base + "/v2/titles", gssv_headers(credential));
        if (!r || !r->ok()) {
            last_status = r ? r->status : 0;
            last_error = r ? (r->error.empty() ? r->body.substr(0, 200) : r->error) : r.error().message_key;
            LOGW("catalog", "v2/titles via %s failed (%ld)", base.c_str(), last_status);
            continue;
        }
        any_ok = true;
        auto titles = parse_titles(json::parse(r->body, nullptr, false));
        LOGI("catalog", "v2/titles via %s: %zu titles", base.c_str(), titles.size());
        scopes.push_back(std::move(titles));
    }
    if (matching == 0) return std::vector<Game>{};
    if (!any_ok)
        return Result<std::vector<Game>>::failure(
            {"catalog.failed", "Cloud catalog request failed (" + std::to_string(last_status) + "): " + last_error});
    return application::merge_games(std::move(scopes));
}

Result<RecentlyPlayed> XboxCatalogClient::recently_played(int max) {
    RecentlyPlayed out;
    try {
        const auto credential = auth_.cloud_credential();
        std::string base = trim_trailing_slashes(credential.base_uri);
        auto r = get(http_, base + "/v2/titles/mru?mr=" + std::to_string(max), gssv_headers(credential));
        if (!r || !r->ok()) {
            LOGW("catalog", "v2/titles/mru failed (%ld)", r ? r->status : 0);
            return Result<RecentlyPlayed>::failure({"catalog.recent", "catalog.recent_failed"});
        }
        json body = json::parse(r->body, nullptr, false);
        const json *list = nullptr;
        if (body.is_array()) list = &body;
        else if (body.is_object() && body.contains("results") && body["results"].is_array()) list = &body["results"];
        if (!list) return out;
        int rank = 0;
        for (const auto &item : *list) {
            if (!item.is_object()) continue;
            std::string id = item.value("titleId", "");
            if (id.empty() && item.contains("details") && item["details"].is_object())
                id = item["details"].value("titleId", "");
            if (!id.empty()) out.entries.push_back({id, rank++});
        }
        LOGI("catalog", "Recently played: %zu titles", out.entries.size());
    } catch (const std::exception &e) {
        LOGW("catalog", "MRU failed: %s", e.what());
        return Result<RecentlyPlayed>::failure({"catalog.recent", "catalog.recent_failed"});
    }
    return out;
}

Result<std::vector<Console>> XboxCatalogClient::list_consoles() {
    try {
        const auto credential = auth_.xhome_credential();
        std::string base = trim_trailing_slashes(credential.base_uri);
        auto r = get(http_, base + "/v6/servers/home", xhome_headers(credential));
        if (!r || !r->ok())
            return Result<std::vector<Console>>::failure(
                {"catalog.consoles", "Console list request failed (" +
                                         std::to_string(r ? r->status : 0) + ")"});
        return parse_consoles(json::parse(r->body, nullptr, false));
    } catch (const std::exception &e) {
        LOGW("catalog", "Console list unavailable: %s", e.what());
        return Result<std::vector<Console>>::failure({"catalog.consoles", "catalog.consoles_failed"});
    }
}

ports::HomeCatalogData XboxCatalogClient::home_catalog(int recent_limit) {
    ports::HomeCatalogData data;
    std::optional<Result<std::vector<Game>>> game_pass;
    std::optional<Result<std::vector<Game>>> owned;
    std::optional<Result<RecentlyPlayed>> recent;
    auto failed = [](const std::string &detail) {
        return Result<std::vector<Game>>::failure(
            {"catalog.failed", detail.empty() ? "Cloud catalog request failed" : detail});
    };
    const auto cancel = http::current_cancel_check();
    std::thread game_pass_thread([&, cancel] {
        http::CancelScope cancel_scope(cancel);
        try {
            game_pass = list_games(CatalogOffering::GamePass);
        } catch (const std::exception &e) {
            game_pass = failed(e.what());
        } catch (...) {
            game_pass = failed("Cloud catalog request failed");
        }
    });
    std::thread owned_thread([&, cancel] {
        http::CancelScope cancel_scope(cancel);
        try {
            owned = list_games(CatalogOffering::OwnedAndFree);
        } catch (const std::exception &e) {
            owned = failed(e.what());
        } catch (...) {
            owned = failed("Cloud catalog request failed");
        }
    });
    std::thread recent_thread([&, cancel] {
        http::CancelScope cancel_scope(cancel);
        try {
            recent = recently_played(recent_limit);
        } catch (const std::exception &) {
            recent = Result<RecentlyPlayed>::failure({"catalog.recent", "catalog.recent_failed"});
        } catch (...) {
            recent = Result<RecentlyPlayed>::failure({"catalog.recent", "catalog.recent_failed"});
        }
    });
    game_pass_thread.join();
    owned_thread.join();
    recent_thread.join();
    if (!game_pass || !*game_pass) {
        data.game_pass_error =
            game_pass ? game_pass->error() : DomainError{"catalog.failed", "Cloud catalog request failed"};
        return data;
    }
    data.game_pass_ok = true;
    data.game_pass = **game_pass;
    if (owned && *owned) {
        data.owned_and_free_ok = true;
        data.owned_and_free = **owned;
    }
    if (recent && *recent) data.recent = (**recent).entries;
    return data;
}

Result<std::string> XboxCatalogClient::wait_text(const GameId &game_id) {
    try {
        const auto credential = auth_.cloud_credential();
        std::string base = trim_trailing_slashes(credential.base_uri);
        auto r = get(http_, base + "/v1/waittime/" + game_id, gssv_headers(credential));
        if (!r || !r->ok()) {
            LOGD("catalog", "waittime %s -> %ld", game_id.c_str(), r ? r->status : 0);
            return Result<std::string>::failure({"catalog.wait", "catalog.wait_failed"});
        }
        std::string text = format_wait_time(json::parse(r->body, nullptr, false));
        if (!text.empty()) LOGI("catalog", "waittime %s: %s", game_id.c_str(), text.c_str());
        return text;
    } catch (const std::exception &e) {
        LOGW("catalog", "waittime failed: %s", e.what());
        return Result<std::string>::failure({"catalog.wait", "catalog.wait_failed"});
    }
}

}  // namespace xs
