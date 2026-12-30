#include "update_client.hpp"

#include <string>

#if defined(__EMSCRIPTEN__)
#include "http.hpp"
#else
#include <curl/curl.h>
#endif

#include "homebrew_manifest.hpp"

namespace xs::update {
namespace {

constexpr size_t kMaxManifestBytes = 512u * 1024u;

#if !defined(__EMSCRIPTEN__)
struct BodyBuffer {
    std::string bytes;
    bool overflow = false;
};

size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    auto *buffer = static_cast<BodyBuffer *>(userdata);
    const size_t count = size * nmemb;
    if (buffer->bytes.size() + count > kMaxManifestBytes) {
        buffer->overflow = true;
        return 0;
    }
    buffer->bytes.append(ptr, count);
    return count;
}
#endif

Result<ports::LatestRelease> failure(const char *code) {
    return Result<ports::LatestRelease>::failure({code, code});
}

#if !defined(__EMSCRIPTEN__)
int progress_cb(void *clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto *cancel = static_cast<std::atomic<bool> *>(clientp);
    return cancel && cancel->load() ? 1 : 0;
}
#endif

}  // namespace

Result<ports::LatestRelease> HomebrewUpdateClient::fetch_latest_release() {
    if (cancel_.load()) return failure("update.cancelled");
#if defined(__EMSCRIPTEN__)
    http::RequestOptions options;
    options.timeout_ms = 8000;
    options.connect_timeout_ms = 5000;
    options.cancelled = [this] { return cancel_.load(); };
    Headers headers = {
        {"Accept", "application/json"},
        {"User-Agent", "OpenXCloud-Updater"},
    };
    const std::string url =
        channel_ == ports::UpdateChannel::Preview ? kPreviewAppsUrl : kHomebrewAppsUrl;
    const Response r = http::get(url, headers, options);
    if (cancel_.load() || r.error == "cancelled") return failure("update.cancelled");
    if (r.status == 0 || !r.error.empty()) return failure("update.network");
    if (r.body.size() > kMaxManifestBytes) return failure("update.network");
    if (r.status < 200 || r.status >= 300) return failure("update.http");
    return parse_homebrew_apps_json(r.body, channel_);
#else
    CURL *curl = curl_easy_init();
    if (!curl) return failure("update.network");
    curl_slist *headers = nullptr;
    headers = curl_slist_append(headers, "Accept: application/json");
    headers = curl_slist_append(headers, "User-Agent: OpenXCloud-Updater");
    BodyBuffer body;
    curl_easy_setopt(curl, CURLOPT_URL,
                     channel_ == ports::UpdateChannel::Preview ? kPreviewAppsUrl : kHomebrewAppsUrl);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancel_);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, static_cast<long>(CURLPROTO_HTTPS));
#endif
    if (!ca_bundle_.empty()) curl_easy_setopt(curl, CURLOPT_CAINFO, ca_bundle_.c_str());
    else if (!ca_dir_.empty()) curl_easy_setopt(curl, CURLOPT_CAPATH, ca_dir_.c_str());

    const CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    if (rc == CURLE_OK) curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK || body.overflow) return failure("update.network");
    if (status < 200 || status >= 300) return failure("update.http");
    return parse_homebrew_apps_json(body.bytes, channel_);
#endif
}

}  // namespace xs::update
