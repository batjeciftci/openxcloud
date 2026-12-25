// Tizen/Emscripten HTTPS client backed by browser fetch() on the main thread, driven
// asynchronously from background pthreads to avoid main-thread deadlocks.
#if defined(__EMSCRIPTEN__)

#include "adapters/protocol/xbox/http.hpp"
#include "tizen/adapters/tizen_http_policy.hpp"

#include <emscripten.h>
#include <emscripten/threading.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace xs {

static_assert(tizen::kMaxHttpResponseBytes == http::kMaxHttpResponseBytes,
              "Tizen HTTP body cap must match shared kMaxHttpResponseBytes");

Result<ports::HttpResponse> CurlHttpClient::send(const ports::HttpRequest &request) {
    http::RequestOptions options;
    options.cancelled = request.cancelled;
    Response raw = http::request(request.method, request.url, request.headers, request.body, options);
    if (raw.status == 0 && !raw.error.empty())
        return Result<ports::HttpResponse>::failure({"http.transport", "http.transport"});
    return ports::HttpResponse{raw.status, raw.body, raw.error};
}

json Response::json_body() const {
    if (body.empty()) return nullptr;
    return json::parse(body, nullptr, /*allow_exceptions=*/false);
}

namespace tizen {

void set_http_debug_proxy_allowed(bool allowed);

}  // namespace tizen

namespace http {
namespace {

const char *kDefaultUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/119.0.0.0 Safari/537.36";

std::atomic<bool> g_debug_proxy_allowed{false};
std::atomic<uint32_t> g_next_request_id{1};

struct PendingHttp {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    Response response;
};

std::mutex g_pending_mutex;
std::unordered_map<uint32_t, std::shared_ptr<PendingHttp>> g_pending;

std::function<bool()> &thread_cancel() {
    static thread_local std::function<bool()> cancelled;
    return cancelled;
}

bool is_cancelled(const RequestOptions &options) {
    if (options.cancelled && options.cancelled()) return true;
    const auto &tc = thread_cancel();
    return tc && tc();
}

char *dup_cstr(const std::string &s) {
    char *p = static_cast<char *>(std::malloc(s.size() + 1));
    if (!p) return nullptr;
    if (!s.empty()) std::memcpy(p, s.data(), s.size());
    p[s.size()] = '\0';
    return p;
}

uint8_t *dup_bytes(const std::string &s) {
    if (s.empty()) return nullptr;
    uint8_t *p = static_cast<uint8_t *>(std::malloc(s.size()));
    if (!p) return nullptr;
    std::memcpy(p, s.data(), s.size());
    return p;
}

void abort_in_js(uint32_t request_id) {
    MAIN_THREAD_ASYNC_EM_ASM({
        if (typeof window !== "undefined" && typeof window.xcFetchAbort === "function") {
            window.xcFetchAbort($0 >>> 0);
        }
    }, request_id);
}

void start_in_js(uint32_t request_id, const std::string &method, const std::string &url,
                 const std::string &headers_json, const std::string &body, long timeout_ms) {
    char *method_p = dup_cstr(method);
    char *url_p = dup_cstr(url);
    char *headers_p = dup_cstr(headers_json);
    const int body_len = static_cast<int>(body.size());
    uint8_t *body_p = body_len > 0 ? dup_bytes(body) : nullptr;
    if (!method_p || !url_p || !headers_p || (body_len > 0 && !body_p)) {
        std::free(method_p);
        std::free(url_p);
        std::free(headers_p);
        std::free(body_p);
        std::shared_ptr<PendingHttp> entry;
        {
            std::lock_guard<std::mutex> lock(g_pending_mutex);
            auto it = g_pending.find(request_id);
            if (it != g_pending.end()) {
                entry = it->second;
                g_pending.erase(it);
            }
        }
        if (entry) {
            std::lock_guard<std::mutex> elock(entry->mutex);
            entry->response.error = "out of memory";
            entry->done = true;
            entry->cv.notify_all();
        }
        return;
    }

    const int timeout_i = static_cast<int>(timeout_ms > 0 ? timeout_ms : 30000L);
    MAIN_THREAD_ASYNC_EM_ASM({
        var reqId = $0 >>> 0;
        var mPtr = $1;
        var uPtr = $2;
        var hPtr = $3;
        var bPtr = $4;
        var bLen = $5 | 0;
        var tMs = $6 | 0;
        var methodStr = "";
        var urlStr = "";
        var headersStr = "{}";
        var bodyCopy = null;
        try {
            methodStr = UTF8ToString(mPtr);
            urlStr = UTF8ToString(uPtr);
            headersStr = UTF8ToString(hPtr);
            if (bPtr && bLen > 0) {
                // Copy out of SharedArrayBuffer-backed HEAPU8 so fetch() accepts the body.
                bodyCopy = HEAPU8.slice(bPtr, bPtr + bLen);
            }
        } finally {
            if (mPtr) _free(mPtr);
            if (uPtr) _free(uPtr);
            if (hPtr) _free(hPtr);
            if (bPtr) _free(bPtr);
        }

        var finished = false;
        function complete(status, bytes, errText) {
            if (finished) return;
            finished = true;
            var outPtr = 0;
            var outLen = 0;
            var errPtr = 0;
            try {
                if (bytes && bytes.byteLength > 0) {
                    var view = (bytes instanceof Uint8Array) ? bytes : new Uint8Array(bytes);
                    if (view.byteLength > 4194304) {
                        status = 0;
                        errText = "HTTP response body exceeds 4 MiB limit";
                    } else {
                        outPtr = _malloc(view.byteLength);
                        if (outPtr) {
                            HEAPU8.set(view, outPtr);
                            outLen = view.byteLength;
                        } else {
                            status = 0;
                            errText = "WASM allocation failed";
                        }
                    }
                }
                if (errText) {
                    var s = String(errText);
                    var n = lengthBytesUTF8(s) + 1;
                    errPtr = _malloc(n);
                    if (errPtr) stringToUTF8(s, errPtr, n);
                }
                if (typeof _xc_tizen_http_complete === "function") {
                    _xc_tizen_http_complete(reqId, status | 0, outPtr, outLen | 0, errPtr);
                } else if (typeof Module !== "undefined" && typeof Module._xc_tizen_http_complete === "function") {
                    Module._xc_tizen_http_complete(reqId, status | 0, outPtr, outLen | 0, errPtr);
                }
            } finally {
                if (outPtr) _free(outPtr);
                if (errPtr) _free(errPtr);
            }
        }

        if (typeof window === "undefined" || typeof window.xcFetchBridge !== "function") {
            complete(0, null, "xcFetchBridge unavailable");
            return;
        }
        try {
            window.xcFetchBridge(reqId, methodStr, urlStr, headersStr, bodyCopy, tMs, complete);
        } catch (e) {
            complete(0, null, e && e.message ? e.message : String(e));
        }
    }, request_id, method_p, url_p, headers_p, body_p, body_len, timeout_i);
}

}  // namespace

CancelScope::CancelScope(std::function<bool()> cancelled) : previous_(std::move(thread_cancel())) {
    thread_cancel() = std::move(cancelled);
}

CancelScope::~CancelScope() { thread_cancel() = std::move(previous_); }

std::function<bool()> current_cancel_check() { return thread_cancel(); }

void global_init() {}

void set_ca_bundle(const std::string &) {}

Response request(const std::string &method, const std::string &url, const Headers &headers,
                 const std::string &body, const RequestOptions &options) {
    Response res;
    if (is_cancelled(options)) {
        res.error = "cancelled";
        return res;
    }
    if (emscripten_is_main_runtime_thread()) {
        res.error = "HTTP request blocked on main thread";
        return res;
    }

    const bool allow_full_headers = g_debug_proxy_allowed.load(std::memory_order_acquire);
    Headers effective_headers = allow_full_headers ? headers : tizen::filter_browser_headers(headers);
    if (allow_full_headers) {
        bool has_ua = false;
        for (const auto &[k, v] : effective_headers) {
            if (tizen::ascii_iequals(k, "User-Agent")) {
                has_ua = true;
                break;
            }
        }
        if (!has_ua) effective_headers.emplace("User-Agent", kDefaultUserAgent);
    }

    json hjson = json::object();
    for (const auto &[k, v] : effective_headers) {
        hjson[k] = v;
    }
    const std::string headers_json = hjson.dump();

    uint32_t id = g_next_request_id.fetch_add(1, std::memory_order_relaxed);
    if (id == 0) id = g_next_request_id.fetch_add(1, std::memory_order_relaxed);

    auto entry = std::make_shared<PendingHttp>();
    {
        std::lock_guard<std::mutex> lock(g_pending_mutex);
        g_pending.emplace(id, entry);
    }

    const long timeout_ms = options.timeout_ms > 0 ? options.timeout_ms : 30000L;
    start_in_js(id, method, url, headers_json, body, timeout_ms);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::unique_lock<std::mutex> lock(entry->mutex);
    for (;;) {
        if (entry->done) {
            res = std::move(entry->response);
            return res;
        }
        if (is_cancelled(options)) {
            lock.unlock();
            {
                std::lock_guard<std::mutex> plock(g_pending_mutex);
                g_pending.erase(id);
            }
            abort_in_js(id);
            res.error = "cancelled";
            return res;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            lock.unlock();
            {
                std::lock_guard<std::mutex> plock(g_pending_mutex);
                g_pending.erase(id);
            }
            abort_in_js(id);
            res.error = "timeout";
            return res;
        }
        const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const auto wait_for_ms = rem < std::chrono::milliseconds(50) ? rem : std::chrono::milliseconds(50);
        entry->cv.wait_for(lock, wait_for_ms > std::chrono::milliseconds(0) ? wait_for_ms : std::chrono::milliseconds(1));
    }
}

Response get(const std::string &url, const Headers &headers, const RequestOptions &options) {
    return request("GET", url, headers, {}, options);
}

Response post_json(const std::string &url, const json &body, Headers headers, const RequestOptions &options) {
    headers.emplace("Content-Type", "application/json");
    return request("POST", url, headers, body.is_null() ? std::string() : body.dump(), options);
}

Response post_form(const std::string &url, const std::map<std::string, std::string> &fields,
                   Headers headers, const RequestOptions &options) {
    const std::string body = tizen::encode_form_fields(fields);
    headers.emplace("Content-Type", "application/x-www-form-urlencoded");
    return request("POST", url, headers, body, options);
}

}  // namespace http

namespace tizen {

void set_http_debug_proxy_allowed(bool allowed) {
    http::g_debug_proxy_allowed.store(allowed, std::memory_order_release);
}

}  // namespace tizen
}  // namespace xs

extern "C" EMSCRIPTEN_KEEPALIVE void xc_tizen_http_complete(uint32_t request_id, int status,
                                                            const uint8_t *body_ptr, int body_len,
                                                            const char *err_ptr) {
    std::shared_ptr<xs::http::PendingHttp> entry;
    {
        std::lock_guard<std::mutex> lock(xs::http::g_pending_mutex);
        auto it = xs::http::g_pending.find(request_id);
        if (it == xs::http::g_pending.end()) return;
        entry = it->second;
        xs::http::g_pending.erase(it);
    }

    std::lock_guard<std::mutex> elock(entry->mutex);
    if (body_len < 0 || !xs::tizen::response_size_allowed(static_cast<size_t>(body_len))) {
        entry->response.status = 0;
        entry->response.error = "HTTP response body exceeds 4 MiB limit";
    } else {
        entry->response.status = status;
        if (body_ptr && body_len > 0) {
            entry->response.body.assign(reinterpret_cast<const char *>(body_ptr),
                                        static_cast<size_t>(body_len));
        }
        if (err_ptr && err_ptr[0] != '\0') {
            entry->response.error = err_ptr;
        }
    }
    entry->done = true;
    entry->cv.notify_all();
}

#endif  // defined(__EMSCRIPTEN__)
