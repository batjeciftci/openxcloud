// Xbox HTTP API helpers, exchange polling, DELETE queueing, and dedicated /keepalive + late /ice worker.
#include "google_cast_service.hpp"

#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "cast_service_internal.hpp"
#include "ports/log_port.hpp"
#include "xbox_protocol.hpp"

namespace xs::cast {
namespace {

using json = nlohmann::json;

}  // namespace

Response GoogleCastService::perform_http(const std::string &method, const std::string &url,
                                         const Headers &headers, const std::string &body,
                                         const http::RequestOptions &options) const {
    if (options_.http_fn) {
        return options_.http_fn(method, url, headers, body, options);
    }
    return http::request(method, url, headers, body, options);
}

Response GoogleCastService::xbox_api(const ActiveSessionContext &ctx, const std::string &method,
                                     const std::string &path, const json &body,
                                     const CancelCheck &cancelled) const {
    const bool play = !ctx.home_mode && path == endpoints::kCloudPlay;
    GssvCloudHeaders gh;
    if (!ctx.home_mode) {
        const ports::CloudCredential cred = auth_.cloud_credential();
        gh = make_gssv_cloud_api_headers(cred.token, ctx.os_name, ctx.request.width,
                                         ctx.request.height, ctx.modern_web, play,
                                         cred.prefer_system_tls);
    } else {
        const std::string token = auth_.xhome_credential().token;
        gh.headers = make_api_headers(token, ctx.os_name, ctx.request.width, ctx.request.height,
                                      ctx.modern_web);
        gh.native_headers = gh.headers;
    }
    std::string rel = path;
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
    const std::string url = ctx.base_uri + "/" + rel;
    http::RequestOptions opt;
    opt.timeout_ms = 20000;
    opt.connect_timeout_ms = 5000;
    opt.cancelled = [this, &cancelled]() {
        return stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled());
    };
    gh.apply(opt);
    if (method == "POST") {
        Headers h = std::move(gh.headers);
        h["Content-Type"] = "application/json";
        if (opt.prefer_system_tls && !opt.fallback_headers.empty()) {
            opt.fallback_headers["Content-Type"] = "application/json";
        }
        const std::string payload = (body.is_null() ? json::object() : body).dump();
        return perform_http("POST", url, h, payload, opt);
    }
    return perform_http(method, url, gh.headers, {}, opt);
}

Response GoogleCastService::xbox_session_api(const ActiveSessionContext &ctx,
                                             const std::string &method,
                                             const std::string &suffix, const json &body,
                                             const CancelCheck &cancelled) const {
    GssvCloudHeaders gh;
    if (!ctx.home_mode) {
        const ports::CloudCredential cred = auth_.cloud_credential();
        gh = make_gssv_cloud_api_headers(cred.token, ctx.os_name, ctx.request.width,
                                         ctx.request.height, ctx.modern_web, false,
                                         cred.prefer_system_tls);
    } else {
        const std::string token = auth_.xhome_credential().token;
        gh.headers = make_api_headers(token, ctx.os_name, ctx.request.width, ctx.request.height,
                                      ctx.modern_web);
        gh.native_headers = gh.headers;
    }
    const std::string url = resolve_session_url(ctx.base_uri, ctx.session_path, ctx.transfer_uri, suffix);
    http::RequestOptions opt;
    opt.timeout_ms = 15000;
    opt.connect_timeout_ms = 5000;
    opt.cancelled = [this, &cancelled]() {
        return stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled());
    };
    gh.apply(opt);
    if (method == "POST") {
        Headers h = std::move(gh.headers);
        h["Content-Type"] = "application/json";
        if (opt.prefer_system_tls && !opt.fallback_headers.empty()) {
            opt.fallback_headers["Content-Type"] = "application/json";
        }
        const std::string payload = (body.is_null() ? json::object() : body).dump();
        return perform_http("POST", url, h, payload, opt);
    }
    return perform_http(method, url, gh.headers, {}, opt);
}

json GoogleCastService::poll_xbox_exchange(const ActiveSessionContext &ctx,
                                           const std::string &suffix, int timeout_ms,
                                           const CancelCheck &cancelled) {
    const int64_t deadline = detail::steady_now_ms() + std::max(500, timeout_ms);
    while (detail::steady_now_ms() < deadline) {
        if (stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled())) {
            return nullptr;
        }
        const Response r = xbox_session_api(ctx, "GET", suffix, nullptr, cancelled);
        if (stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled())) {
            return nullptr;
        }
        if (r.status == 200 && !r.body.empty()) {
            json payload = parse_exchange_payload(r.json_body());
            if (!payload.is_null()) return payload;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_for(lock, std::chrono::milliseconds(50), [this, &cancelled]() {
            return stop_requested_.load(std::memory_order_acquire) || (cancelled && cancelled());
        });
    }
    return nullptr;
}

void GoogleCastService::enqueue_session_delete(const ActiveSessionContext &ctx) {
    if (ctx.session_path.empty() || ctx.base_uri.empty()) return;
    SessionDeleteRequest req;
    req.url = resolve_session_url(ctx.base_uri, ctx.session_path, ctx.transfer_uri, "");
    req.home = ctx.home_mode;
    if (!ctx.home_mode) {
        const ports::CloudCredential cred = auth_.cloud_credential();
        GssvCloudHeaders gh = make_gssv_cloud_api_headers(
            cred.token, ctx.os_name, ctx.request.width, ctx.request.height, ctx.modern_web, false,
            cred.prefer_system_tls);
        req.headers = std::move(gh.headers);
        req.fallback_headers = std::move(gh.native_headers);
        req.prefer_system_tls = gh.prefer_system_tls;
    } else {
        const std::string token = auth_.xhome_credential().token;
        req.headers = make_api_headers(token, ctx.os_name, ctx.request.width, ctx.request.height,
                                       ctx.modern_web);
    }
    teardown_.enqueue(std::move(req));
}

void GoogleCastService::activate_http_worker(const ActiveSessionContext &ctx,
                                             const std::string &ice_ufrag) {
    const int64_t cadence_ms =
        options_.keepalive_interval_override_ms > 0
            ? static_cast<int64_t>(options_.keepalive_interval_override_ms)
            : static_cast<int64_t>(std::max(5, ctx.keepalive_s)) * 1000;
    {
        std::lock_guard<std::mutex> hlock(http_mutex_);
        http_gen_.fetch_add(1u, std::memory_order_acq_rel);
        http_ctx_ = ctx;
        http_ice_ufrag_ = ice_ufrag;
        http_next_keepalive_ms_ = detail::steady_now_ms() + cadence_ms;
        http_session_active_ = true;
    }
    http_cv_.notify_all();
}

void GoogleCastService::deactivate_http_worker() {
    {
        std::lock_guard<std::mutex> hlock(http_mutex_);
        http_session_active_ = false;
        http_late_ice_.clear();
    }
    http_gen_.fetch_add(1u, std::memory_order_acq_rel);
    http_cv_.notify_all();
}

void GoogleCastService::http_worker_loop() {
    for (;;) {
        ActiveSessionContext ctx;
        std::string ufrag;
        uint32_t my_gen = 0;
        std::vector<LocalIceCandidate> late_ice;
        bool run_keepalive = false;

        {
            std::unique_lock<std::mutex> hlock(http_mutex_);
            if (http_shutdown_) return;
            if (!http_session_active_) {
                http_cv_.wait(hlock, [this]() { return http_shutdown_ || http_session_active_; });
                continue;
            }
            my_gen = http_gen_.load(std::memory_order_acquire);
            const int64_t now = detail::steady_now_ms();
            if (http_late_ice_.empty() && now < http_next_keepalive_ms_) {
                const int64_t wait_ms = std::max<int64_t>(1, http_next_keepalive_ms_ - now);
                http_cv_.wait_for(hlock, std::chrono::milliseconds(wait_ms), [this, my_gen]() {
                    return http_shutdown_ || !http_session_active_ || !http_late_ice_.empty() ||
                           http_gen_.load(std::memory_order_acquire) != my_gen;
                });
                continue;
            }
            if (http_shutdown_ || !http_session_active_ ||
                http_gen_.load(std::memory_order_acquire) != my_gen) {
                continue;
            }
            ctx = http_ctx_;
            ufrag = http_ice_ufrag_;
            if (!http_late_ice_.empty()) {
                late_ice.assign(http_late_ice_.begin(), http_late_ice_.end());
                http_late_ice_.clear();
            } else {
                const int64_t cadence_ms =
                    options_.keepalive_interval_override_ms > 0
                        ? static_cast<int64_t>(options_.keepalive_interval_override_ms)
                        : static_cast<int64_t>(std::max(5, ctx.keepalive_s)) * 1000;
                http_next_keepalive_ms_ = detail::steady_now_ms() + cadence_ms;
                run_keepalive = true;
            }
        }

        CancelCheck http_cancelled = [this, my_gen]() {
            return stop_requested_.load(std::memory_order_acquire) ||
                   http_gen_.load(std::memory_order_acquire) != my_gen;
        };

        if (!late_ice.empty()) {
            std::vector<std::string> cands_json;
            cands_json.reserve(late_ice.size());
            for (const auto &c : late_ice) {
                cands_json.push_back(
                    make_local_candidate_json(c.candidate, c.sdp_mid, c.sdp_mline_index, ufrag));
            }
            (void)xbox_session_api(ctx, "POST", endpoints::kIce,
                                   make_ice_candidates_body(cands_json), http_cancelled);
            continue;
        }

        if (run_keepalive && !http_cancelled()) {
            const Response kr =
                xbox_session_api(ctx, "POST", endpoints::kKeepAlive, json::object(), http_cancelled);
            if (!http_cancelled() && keepalive_reports_session_ended(kr.status, kr.body)) {
                LOGW("cast", "Xbox Cast session keepalive reported session ended (HTTP %ld)",
                     kr.status);
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    remote_disconnected_ = true;
                    if (remote_disconnect_reason_.empty()) {
                        remote_disconnect_reason_ = "Xbox session ended";
                    }
                }
                cv_.notify_all();
            }
        }
    }
}

}  // namespace xs::cast
