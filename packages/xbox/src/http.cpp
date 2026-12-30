#include "http.hpp"

#include <strings.h>

#include <limits>
#include <mutex>

#include <curl/curl.h>

namespace xs {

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

namespace http {
namespace {

std::string g_ca_bundle;
std::string g_ca_dir;
std::mutex g_client_cert_mutex;
ClientCertConfig g_client_cert;

bool snapshot_client_cert(ClientCertConfig *out) {
    std::lock_guard<std::mutex> lock(g_client_cert_mutex);
    if (g_client_cert.cert_path.empty() || g_client_cert.key_path.empty()) return false;
    if (out) *out = g_client_cert;
    return true;
}

// Microsoft's Azure gateway rejects some bare/non-browser user agents (403); use a normal Chrome UA.
const char *kUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/119.0.0.0 Safari/537.36";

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
        return 0;  // abort libcurl transfer immediately on overflow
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

CURL *thread_curl() {
    static thread_local ThreadCurlHandle cached;
    return cached.reset();
}

struct ActiveCancel {
    const std::function<bool()> *option = nullptr;
    const std::function<bool()> *thread = nullptr;
};

std::function<bool()> &thread_cancel() {
    static thread_local std::function<bool()> cancelled;
    return cancelled;
}

int progress_cb(void *userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    const auto *active = static_cast<const ActiveCancel *>(userdata);
    if (!active) return 0;
    if (active->option && *active->option && (*active->option)()) return 1;
    if (active->thread && *active->thread && (*active->thread)()) return 1;
    return 0;
}

std::string urlencode(CURL *curl, const std::string &s) {
    char *e = curl_easy_escape(curl, s.c_str(), static_cast<int>(s.size()));
    std::string out = e ? e : "";
    curl_free(e);
    return out;
}

}  // namespace

CancelScope::CancelScope(std::function<bool()> cancelled) : previous_(std::move(thread_cancel())) {
    thread_cancel() = std::move(cancelled);
}

CancelScope::~CancelScope() { thread_cancel() = std::move(previous_); }

std::function<bool()> current_cancel_check() { return thread_cancel(); }

void global_init() { curl_global_init(CURL_GLOBAL_DEFAULT); }

void set_ca_bundle(const std::string &path) { g_ca_bundle = path; }
void set_ca_dir(const std::string &path) { g_ca_dir = path; }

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
    if ((options.cancelled && options.cancelled()) || (thread_cancel() && thread_cancel()())) {
        res.error = "cancelled";
        return res;
    }
    BodySink sink;
    CURL *curl = thread_curl();
    if (!curl) {
        res.error = "curl_easy_init failed";
        return res;
    }
    ClientCertConfig client_cert;
    const bool use_client_cert =
        options.prefer_system_tls && snapshot_client_cert(&client_cert);
    const Headers &effective_headers =
        (options.prefer_system_tls && !use_client_cert && !options.fallback_headers.empty())
            ? options.fallback_headers
            : headers;
    curl_slist *hdrs = nullptr;
    bool has_ua = false;
    for (const auto &[k, v] : effective_headers) {
        hdrs = curl_slist_append(hdrs, (k + ": " + v).c_str());
        if (strcasecmp(k.c_str(), "User-Agent") == 0) has_ua = true;
    }
    if (!has_ua) curl_easy_setopt(curl, CURLOPT_USERAGENT, kUserAgent);
    // Don't let curl add "Expect: 100-continue" on POSTs.
    hdrs = curl_slist_append(hdrs, "Expect:");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
    if (method == "POST" || !body.empty()) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    }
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
    else if (!g_ca_dir.empty()) curl_easy_setopt(curl, CURLOPT_CAPATH, g_ca_dir.c_str());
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

    CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK) {
        res.error = sink.overflow ? "HTTP response body exceeds 16 MiB limit" : curl_easy_strerror(rc);
    } else {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &res.status);
    }
    curl_slist_free_all(hdrs);
    res.body = std::move(sink.body);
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
    CURL *curl = thread_curl();
    if (!curl) {
        Response res;
        res.error = "curl_easy_init failed";
        return res;
    }
    std::string body;
    for (const auto &[k, v] : fields) {
        if (!body.empty()) body += '&';
        body += urlencode(curl, k) + '=' + urlencode(curl, v);
    }
    headers.emplace("Content-Type", "application/x-www-form-urlencoded");
    return request("POST", url, headers, body, options);
}

}  // namespace http
}  // namespace xs
