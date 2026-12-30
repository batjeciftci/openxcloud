// Tizen/Emscripten HTTPS client:
//  - On real Samsung TVs, pthread Workers with Samsung's Tizen Sockets runtime
//    (tizentvwasm.SocketsManager + HostResolverSync) use native libcurl + OpenSSL over POSIX
//    sockets. Capability is probed on the calling Worker, never on the browser main thread.
//  - When native sockets are absent on that Worker, real Tizen TV widgets fall back to a
//    direct main-thread fetch() bridge. Desktop Chromium E2E debug mode uses the binary-safe
//    local proxy bridge when __xcHttpProxy is explicitly active.
//  - Desktop Chromium release mode never calls fetch(); it fails cleanly without touching
//    Emscripten libcurl/tizentvwasm JS glue.
#if defined(__EMSCRIPTEN__)

#include "http.hpp"
#include "xbox_protocol.hpp"
#include "ports/log_port.hpp"
#include "adapters/tizen_http_policy.hpp"

#include <curl/curl.h>
#include <emscripten.h>
#include <emscripten/threading.h>
#include <pthread.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace xs {

static_assert(tizen::kMaxHttpResponseBytes == http::kMaxHttpResponseBytes,
              "Tizen HTTP body cap must match shared kMaxHttpResponseBytes");

Result<ports::HttpResponse> CurlHttpClient::send(const ports::HttpRequest &request) {
    http::RequestOptions options;
    options.cancelled = request.cancelled;
    options.prefer_system_tls = request.prefer_system_tls;
    options.allow_native_fallback = request.allow_native_fallback;
    if (request.prefer_system_tls) options.fallback_headers = request.fallback_headers;
    Response raw = http::request(request.method, request.url, request.headers, request.body, options);
    if (raw.status == 0 && !raw.error.empty())
        return Result<ports::HttpResponse>::failure(
            {"http.transport", http::format_transport_error(raw.error)});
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

std::string g_ca_bundle;
std::mutex g_client_cert_mutex;
ClientCertConfig g_client_cert;
std::atomic<bool> g_debug_proxy_allowed{false};
std::atomic<uint32_t> g_next_request_id{1};

bool snapshot_client_cert(ClientCertConfig *out) {
    std::lock_guard<std::mutex> lock(g_client_cert_mutex);
    if (g_client_cert.cert_path.empty() || g_client_cert.key_path.empty()) return false;
    if (out) *out = g_client_cert;
    return true;
}

struct PendingHttp {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    Response response;
    std::string via;
};

std::mutex g_pending_mutex;
std::unordered_map<uint32_t, std::shared_ptr<PendingHttp>> g_pending;

void destroy_thread_cancel(void *ptr) {
    delete static_cast<std::function<bool()> *>(ptr);
}

// Emscripten 1.39.4.7 fastcomp collapses C++ TLS into process-global storage, so concurrent
// pthread Workers would otherwise share one cancellation callback. Use POSIX TSD instead.
std::function<bool()> &thread_cancel() {
    static pthread_key_t key;
    static std::once_flag once;
    std::call_once(once, [] {
        if (pthread_key_create(&key, destroy_thread_cancel) != 0) std::abort();
    });
    auto *cancelled = static_cast<std::function<bool()> *>(pthread_getspecific(key));
    if (!cancelled) {
        cancelled = new std::function<bool()>();
        if (pthread_setspecific(key, cancelled) != 0) {
            delete cancelled;
            std::abort();
        }
    }
    return *cancelled;
}

bool is_cancelled(const RequestOptions &options) {
    if (options.cancelled && options.cancelled()) return true;
    const auto &tc = thread_cancel();
    return tc && tc();
}

// Probes are inlined into xcloud-tizen.js via --pre-js and evaluated on the calling thread.
bool detect_native_tizen_sockets() {
    return EM_ASM_INT({
        if (typeof self !== "undefined" && typeof self.xcTizenHasNativeSockets === "function")
            return self.xcTizenHasNativeSockets() ? 1 : 0;
        return 0;
    }) != 0;
}

bool detect_tizen_tv_fetch_fallback() {
    return EM_ASM_INT({
        if (typeof self !== "undefined" && typeof self.xcTizenIsTvUserAgent === "function")
            return self.xcTizenIsTvUserAgent() ? 1 : 0;
        return 0;
    }) != 0;
}

// curl_global_init() probes IPv6 by creating a socket, so on Tizen it must run on the
// pthread Worker that first uses native sockets and never on the browser main thread.
CURLcode global_init_once() {
    static std::once_flag once;
    static CURLcode result = CURLE_OK;
    std::call_once(once, [] { result = curl_global_init(CURL_GLOBAL_DEFAULT); });
    return result;
}

struct BodySink {
    std::string body;
    bool overflow = false;
};

size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    auto *sink = static_cast<BodySink *>(userdata);
    if (size != 0 && nmemb > (std::numeric_limits<size_t>::max)() / size) {
        sink->overflow = true;
        return 0;
    }
    const size_t bytes = size * nmemb;
    if (!append_http_body(sink->body, ptr, bytes, kMaxHttpResponseBytes)) {
        sink->overflow = true;
        return 0;
    }
    return bytes;
}

struct ThreadCurlHandle {
    CURL *handle = nullptr;
    ~ThreadCurlHandle() {
        if (handle) curl_easy_cleanup(handle);
    }
    CURL *reset() {
        if (!handle) handle = curl_easy_init();
        if (handle) curl_easy_reset(handle);
        return handle;
    }
};

void destroy_thread_curl(void *ptr) {
    delete static_cast<ThreadCurlHandle *>(ptr);
}

CURL *thread_curl() {
    static pthread_key_t key;
    static std::once_flag once;
    std::call_once(once, [] {
        if (pthread_key_create(&key, destroy_thread_curl) != 0) std::abort();
    });
    auto *cached = static_cast<ThreadCurlHandle *>(pthread_getspecific(key));
    if (!cached) {
        cached = new ThreadCurlHandle();
        if (pthread_setspecific(key, cached) != 0) {
            delete cached;
            std::abort();
        }
    }
    return cached->reset();
}

struct ActiveCancel {
    const std::function<bool()> *option = nullptr;
    const std::function<bool()> *thread = nullptr;
};

int progress_cb(void *userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    const auto *active = static_cast<const ActiveCancel *>(userdata);
    if (!active) return 0;
    if (active->option && *active->option && (*active->option)()) return 1;
    if (active->thread && *active->thread && (*active->thread)()) return 1;
    return 0;
}

Response native_curl_request(const std::string &method, const std::string &url, const Headers &headers,
                             const std::string &body, const RequestOptions &options,
                             bool *overflow_out = nullptr) {
    if (overflow_out) *overflow_out = false;
    Response res;
    ClientCertConfig client_cert;
    const bool use_client_cert =
        options.prefer_system_tls && snapshot_client_cert(&client_cert);
    if (global_init_once() != CURLE_OK) {
        res.error = "curl_global_init failed";
        return res;
    }
    BodySink sink;
    CURL *curl = thread_curl();
    if (!curl) {
        res.error = "curl_easy_init failed";
        return res;
    }
    curl_slist *hdrs = nullptr;
    bool has_ua = false;
    for (const auto &[k, v] : headers) {
        hdrs = curl_slist_append(hdrs, (k + ": " + v).c_str());
        if (tizen::ascii_iequals(k, "User-Agent")) has_ua = true;
    }
    if (!has_ua) curl_easy_setopt(curl, CURLOPT_USERAGENT, kDefaultUserAgent);
    hdrs = curl_slist_append(hdrs, "Expect:");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    if (method == "POST" || !body.empty()) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    }
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
#endif
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, options.timeout_ms > 0 ? options.timeout_ms : 30000L);
    if (options.connect_timeout_ms > 0)
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, options.connect_timeout_ms);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    ActiveCancel active_cancel;
    active_cancel.option = &options.cancelled;
    active_cancel.thread = &thread_cancel();
    if (options.cancelled || thread_cancel()) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &active_cancel);
    }
    if (!g_ca_bundle.empty()) curl_easy_setopt(curl, CURLOPT_CAINFO, g_ca_bundle.c_str());
    if (use_client_cert) {
        curl_easy_setopt(curl, CURLOPT_SSLCERT, client_cert.cert_path.c_str());
        curl_easy_setopt(curl, CURLOPT_SSLCERTTYPE, "PEM");
        curl_easy_setopt(curl, CURLOPT_SSLKEY, client_cert.key_path.c_str());
        curl_easy_setopt(curl, CURLOPT_SSLKEYTYPE, "PEM");
#ifdef CURL_SSLVERSION_MAX_TLSv1_2
        curl_easy_setopt(
            curl, CURLOPT_SSLVERSION,
            static_cast<long>(CURL_SSLVERSION_TLSv1_2 | CURL_SSLVERSION_MAX_TLSv1_2));
#else
        curl_easy_setopt(curl, CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2));
#endif
        if (options.require_fresh_tls) {
            curl_easy_setopt(curl, CURLOPT_FORBID_REUSE, 1L);
            curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 1L);
            curl_easy_setopt(curl, CURLOPT_SSL_SESSIONID_CACHE, 0L);
        }
    }

    const CURLcode rc = curl_easy_perform(curl);
    if (overflow_out) *overflow_out = sink.overflow;
    if (rc != CURLE_OK) {
        res.error = sink.overflow ? "HTTP response body exceeds 16 MiB limit" : curl_easy_strerror(rc);
    } else {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &res.status);
    }
    curl_slist_free_all(hdrs);
    res.body = std::move(sink.body);
    return res;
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
                 const std::string &headers_json, const std::string &body, long timeout_ms,
                 bool include_credentials) {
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
        var withCredentials = ($7 | 0) !== 0;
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
        function complete(status, bytes, errText, viaText) {
            if (finished) return;
            finished = true;
            var outPtr = 0;
            var outLen = 0;
            var errPtr = 0;
            var viaPtr = 0;
            try {
                if (bytes && bytes.byteLength > 0) {
                    var view = (bytes instanceof Uint8Array) ? bytes : new Uint8Array(bytes);
                    if (view.byteLength > 16777216) {
                        status = 0;
                        errText = "HTTP response body exceeds 16 MiB limit";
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
                if (viaText) {
                    var vs = String(viaText);
                    var vn = lengthBytesUTF8(vs) + 1;
                    viaPtr = _malloc(vn);
                    if (viaPtr) stringToUTF8(vs, viaPtr, vn);
                }
                if (typeof _xc_tizen_http_complete === "function") {
                    _xc_tizen_http_complete(reqId, status | 0, outPtr, outLen | 0, errPtr, viaPtr);
                } else if (typeof Module !== "undefined" && typeof Module._xc_tizen_http_complete === "function") {
                    Module._xc_tizen_http_complete(reqId, status | 0, outPtr, outLen | 0, errPtr, viaPtr);
                }
            } finally {
                if (outPtr) _free(outPtr);
                if (errPtr) _free(errPtr);
                if (viaPtr) _free(viaPtr);
            }
        }

        if (typeof window === "undefined" || typeof window.xcFetchBridge !== "function") {
            complete(0, null, "xcFetchBridge unavailable", "none");
            return;
        }
        try {
            window.xcFetchBridge(reqId, methodStr, urlStr, headersStr, bodyCopy, tMs, complete, withCredentials);
        } catch (e) {
            complete(0, null, e && e.message ? e.message : String(e), "none");
        }
    }, request_id, method_p, url_p, headers_p, body_p, body_len, timeout_i, include_credentials ? 1 : 0);
}

// Runs the JS fetch bridge on the browser main thread. Debug proxy requests keep full
// headers; direct Tizen TV fetch strips browser-forbidden headers (UA/Origin/Referer/etc.).
Response fetch_bridge_request(const std::string &method, const std::string &url, const Headers &headers,
                              const std::string &body, const RequestOptions &options,
                              bool direct_tizen_fetch, std::string *via_out = nullptr) {
    if (via_out) *via_out = direct_tizen_fetch ? "fetch" : "proxy";
    Response res;
    if (emscripten_is_main_runtime_thread()) {
        res.error = "HTTP request blocked on main thread";
        return res;
    }

    Headers effective_headers = direct_tizen_fetch ? tizen::filter_browser_headers(headers) : headers;
    if (!direct_tizen_fetch) {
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
    const bool include_credentials = options.prefer_system_tls && direct_tizen_fetch;
    start_in_js(id, method, url, headers_json, body, timeout_ms, include_credentials);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    std::unique_lock<std::mutex> lock(entry->mutex);
    for (;;) {
        if (entry->done) {
            res = std::move(entry->response);
            if (via_out && !entry->via.empty()) *via_out = entry->via;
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

}  // namespace

CancelScope::CancelScope(std::function<bool()> cancelled) : previous_(std::move(thread_cancel())) {
    thread_cancel() = std::move(cancelled);
}

CancelScope::~CancelScope() { thread_cancel() = std::move(previous_); }

std::function<bool()> current_cancel_check() { return thread_cancel(); }

void global_init() {
    // Native Tizen curl is initialized lazily on the first Worker request; see global_init_once().
}

void set_ca_bundle(const std::string &path) { g_ca_bundle = path; }

void set_client_cert(const ClientCertConfig &config) {
    std::lock_guard<std::mutex> lock(g_client_cert_mutex);
    g_client_cert = config;
}

bool has_client_cert() {
    std::lock_guard<std::mutex> lock(g_client_cert_mutex);
    return !g_client_cert.cert_path.empty() && !g_client_cert.key_path.empty();
}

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
    const bool native_sockets = detect_native_tizen_sockets();
    const bool real_tizen_tv = detect_tizen_tv_fetch_fallback();
    const bool byo_client_cert = has_client_cert();
    const bool use_client_cert = options.prefer_system_tls && byo_client_cert;
    if (tizen::should_prefer_tizen_webview(options.prefer_system_tls, real_tizen_tv,
                                           byo_client_cert, native_sockets)) {
        std::string via;
        Response web = fetch_bridge_request(method, url, headers, body, options,
                                            /*direct_tizen_fetch=*/true, &via);
        const bool cancelled = is_cancelled(options);
        if (web.status > 0) {
            LOGI("tizen-http", "Samsung WebView %s %s -> %ld", method.c_str(),
                 tizen::format_tizen_transport_tag(native_sockets, via.empty() ? "fetch" : via).c_str(),
                 web.status);
            return web;
        }
        const std::string fetch_via = via.empty() ? std::string("fetch") : via;
        if (tizen::should_fallback_tizen_webview_to_native_curl(
                web.status, web.error, native_sockets, cancelled, options.allow_native_fallback)) {
            bool overflow = false;
            Response native = native_curl_request(method, url, options.fallback_headers, body, options,
                                                   &overflow);
            if (native.status > 0) {
                LOGI("tizen-http", "Samsung WebView %s failed (%s); native curl fallback %s -> %ld",
                     method.c_str(),
                     tizen::format_tizen_transport_tag(native_sockets, fetch_via).c_str(),
                     tizen::format_tizen_transport_tag(native_sockets, "fetch->curl").c_str(),
                     native.status);
                return native;
            }
            const std::string combined =
                web.error.empty() ? native.error
                                  : (native.error.empty() ? web.error : web.error + "; " + native.error);
            res = native;
            res.status = 0;
            res.error = tizen::format_tizen_transport_error(native_sockets, "fetch->curl", combined);
            LOGW("tizen-http", "Samsung WebView %s and native curl fallback failed (%s) %.160s",
                 method.c_str(),
                 tizen::format_tizen_transport_tag(native_sockets, "fetch->curl").c_str(),
                 http::sanitize_transport_error(combined).c_str());
            return res;
        }
        if (tizen::should_retry_tizen_tv_fetch(web.status, web.error, native_sockets, real_tizen_tv,
                                               cancelled, options.allow_native_fallback)) {
            std::string fb_via;
            http::RequestOptions fallback_options = options;
            fallback_options.prefer_system_tls = false;
            Response fb = fetch_bridge_request(method, url, options.fallback_headers, body,
                                               fallback_options, /*direct_tizen_fetch=*/true, &fb_via);
            if (fb.status > 0) {
                LOGI("tizen-http", "Samsung WebView %s failed (%s); TV fetch fallback %s -> %ld",
                     method.c_str(),
                     tizen::format_tizen_transport_tag(native_sockets, fetch_via).c_str(),
                     tizen::format_tizen_transport_tag(native_sockets,
                                                       fb_via.empty() ? "fetch" : fb_via)
                         .c_str(),
                     fb.status);
                return fb;
            }
            const std::string combined =
                web.error.empty() ? fb.error : (fb.error.empty() ? web.error : web.error + "; " + fb.error);
            res = fb;
            res.status = 0;
            res.error = tizen::format_tizen_transport_error(native_sockets, "fetch->fetch", combined);
            return res;
        }
        res = web;
        res.status = 0;
        if (res.error.empty()) res.error = "Samsung WebView request failed";
        res.error = tizen::format_tizen_transport_error(native_sockets, fetch_via, res.error);
        LOGW("tizen-http", "Samsung WebView %s failed (%s) %.160s", method.c_str(),
             tizen::format_tizen_transport_tag(native_sockets, fetch_via).c_str(),
             http::sanitize_transport_error(res.error).c_str());
        return res;
    }
    // BYO mTLS uses the Samsung headers over native libcurl; the clean fallback keeps the
    // non-Samsung fallback_headers.
    const Headers &direct_headers =
        (options.prefer_system_tls && !use_client_cert) ? options.fallback_headers : headers;
    if (native_sockets) {
        bool overflow = false;
        res = native_curl_request(method, url, direct_headers, body, options, &overflow);
        if (res.status == 0 && !res.error.empty()) {
            LOGW("tizen-http", "Native HTTPS %s failed: %.160s", method.c_str(), res.error.c_str());
            if (tizen::should_fallback_native_curl_to_fetch(
                    res.status, res.error, overflow, is_cancelled(options), real_tizen_tv,
                    options.allow_native_fallback && !use_client_cert)) {
                std::string fb_via;
                Response fb = fetch_bridge_request(method, url, direct_headers, body, options,
                                                   /*direct_tizen_fetch=*/true, &fb_via);
                if (fb.status > 0) {
                    LOGI("tizen-http", "Tizen TV %s fallback %s succeeded (%ld)",
                         fb_via.c_str(), method.c_str(), fb.status);
                    return fb;
                }
                if (!fb.error.empty()) {
                    LOGW("tizen-http", "Tizen TV %s fallback %s failed: %.160s",
                         fb_via.c_str(), method.c_str(), fb.error.c_str());
                }
                const std::string via = "curl->" + (fb_via.empty() ? std::string("fetch") : fb_via);
                const std::string combined =
                    fb.error.empty() ? res.error : (res.error + "; " + fb.error);
                res.error = tizen::format_tizen_transport_error(true, via, combined);
                return res;
            }
            res.error = tizen::format_tizen_transport_error(true, "curl", res.error);
        }
        return res;
    }
    if (g_debug_proxy_allowed.load(std::memory_order_acquire)) {
        std::string via;
        res = fetch_bridge_request(method, url, direct_headers, body, options, /*direct_tizen_fetch=*/false,
                                   &via);
        if (res.status == 0 && !res.error.empty()) {
            LOGW("tizen-http", "Fetch proxy %s failed: %.160s", method.c_str(), res.error.c_str());
            res.error = tizen::format_tizen_transport_error(false, via.empty() ? "proxy" : via, res.error);
        }
        return res;
    }
    if (real_tizen_tv) {
        std::string via;
        res = fetch_bridge_request(method, url, direct_headers, body, options,
                                   /*direct_tizen_fetch=*/true, &via);
        if (res.status == 0 && !res.error.empty()) {
            LOGW("tizen-http", "Tizen TV %s %s failed: %.160s",
                 via.c_str(), method.c_str(), res.error.c_str());
            res.error = tizen::format_tizen_transport_error(false, via.empty() ? "fetch" : via, res.error);
        }
        return res;
    }
    LOGW("tizen-http", "No Tizen HTTP transport available for %s request", method.c_str());
    res.error = tizen::format_tizen_transport_error(false, "none", "Tizen native socket runtime unavailable");
    return res;
}

Response get(const std::string &url, const Headers &headers, const RequestOptions &options) {
    return request("GET", url, headers, {}, options);
}

Response post_json(const std::string &url, const json &body, Headers headers, const RequestOptions &options) {
    headers.emplace("Content-Type", "application/json");
    RequestOptions effective = options;
    if (effective.prefer_system_tls && !effective.fallback_headers.empty())
        effective.fallback_headers.emplace("Content-Type", "application/json");
    return request("POST", url, headers, body.is_null() ? std::string() : body.dump(), effective);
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

void configure_samsung_tv_identity(bool active, std::string duid, std::string os_version) {
    set_samsung_tv_identity(active, std::move(duid), std::move(os_version));
}

bool native_sockets_available_here() { return http::detect_native_tizen_sockets(); }

bool tizen_tv_fetch_fallback_supported() { return http::detect_tizen_tv_fetch_fallback(); }

}  // namespace tizen
}  // namespace xs

extern "C" EMSCRIPTEN_KEEPALIVE void xc_tizen_http_complete(uint32_t request_id, int status,
                                                            const uint8_t *body_ptr, int body_len,
                                                            const char *err_ptr,
                                                            const char *via_ptr) {
    std::shared_ptr<xs::http::PendingHttp> entry;
    {
        std::lock_guard<std::mutex> lock(xs::http::g_pending_mutex);
        auto it = xs::http::g_pending.find(request_id);
        if (it == xs::http::g_pending.end()) return;
        entry = it->second;
        xs::http::g_pending.erase(it);
    }

    std::lock_guard<std::mutex> elock(entry->mutex);
    if (via_ptr && via_ptr[0] != '\0') {
        entry->via = via_ptr;
    }
    if (body_len < 0 || !xs::tizen::response_size_allowed(static_cast<size_t>(body_len))) {
        entry->response.status = 0;
        entry->response.error = "HTTP response body exceeds 16 MiB limit";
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
