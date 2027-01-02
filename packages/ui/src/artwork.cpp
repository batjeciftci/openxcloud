#include "artwork.hpp"

#if defined(_WIN32)
#include <windows.h>
#include <filesystem>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

#include <nlohmann/json.hpp>

#include "ports/log_port.hpp"

namespace xs {
namespace {

using nlohmann::json;

#if defined(_WIN32)
std::wstring utf8_to_wide(const std::string &utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                           static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                            static_cast<int>(utf8.size()), out.data(), needed) <= 0) {
        return {};
    }
    return out;
}

std::string wide_to_utf8(const wchar_t *wide) {
    if (!wide || wide[0] == L'\0') return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr) <= 0) {
        return {};
    }
    return out;
}

void ensure_dirs(const std::string &path) {
    std::string cur;
    for (size_t i = 0; i < path.size(); i++) {
        cur.push_back(path[i]);
        if ((path[i] == '/' || path[i] == '\\') && cur.size() > 1) {
            if (cur.size() == 3 && cur[1] == ':') continue;
            const std::wstring wdir = utf8_to_wide(cur);
            if (!wdir.empty()) (void)CreateDirectoryW(wdir.c_str(), nullptr);
        }
    }
    if (!cur.empty()) {
        const std::wstring wdir = utf8_to_wide(cur);
        if (!wdir.empty()) (void)CreateDirectoryW(wdir.c_str(), nullptr);
    }
}

std::filesystem::path open_fs_path(const std::string &path) {
    const std::wstring wpath = utf8_to_wide(path);
    return wpath.empty() ? std::filesystem::path(path) : std::filesystem::path(wpath);
}

bool remove_cache_file(const std::string &path) {
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) return false;
    return DeleteFileW(wpath.c_str()) != 0;
}

bool replace_cache_file(const std::string &tmp, const std::string &dst) {
    const std::wstring wtmp = utf8_to_wide(tmp);
    const std::wstring wdst = utf8_to_wide(dst);
    if (wtmp.empty() || wdst.empty()) return false;
    return MoveFileExW(wtmp.c_str(), wdst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}
#else
void ensure_dirs(const std::string &path) {
    std::string cur;
    for (size_t i = 0; i < path.size(); i++) {
        cur.push_back(path[i]);
        if (path[i] == '/' && cur.size() > 1) mkdir(cur.c_str(), 0700);
    }
    if (!cur.empty()) mkdir(cur.c_str(), 0700);
}

bool remove_cache_file(const std::string &path) { return unlink(path.c_str()) == 0; }

bool replace_cache_file(const std::string &tmp, const std::string &dst) {
    return rename(tmp.c_str(), dst.c_str()) == 0;
}
#endif

uint64_t fnv1a(const std::string &s) {
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

template <typename AbortingFn>
bool write_chunked(std::ofstream &f, const std::string &data, AbortingFn &&aborting) {
    constexpr size_t kChunk = 64u * 1024u;
    if (aborting()) return false;
    for (size_t offset = 0; offset < data.size(); offset += kChunk) {
        if (aborting()) return false;
        const size_t count = std::min(kChunk, data.size() - offset);
        f.write(data.data() + offset, static_cast<std::streamsize>(count));
        if (!f) return false;
    }
    return true;
}

}  // namespace

ArtService::ArtService(ports::ArtworkPort &artwork, std::string cache_path, size_t image_cache_bytes)
    : artwork_(artwork), cache_path_(std::move(cache_path)), image_cache_bytes_(image_cache_bytes) {
    size_t slash = cache_path_.find_last_of("/\\");
    image_dir_ = (slash == std::string::npos ? std::string(".") : cache_path_.substr(0, slash)) + "/art-cache";
}

ArtService::~ArtService() { stop(); }

bool ArtService::aborting() const {
    return suspended_.load(std::memory_order_acquire) || stopping_.load(std::memory_order_acquire) ||
           !running_.load(std::memory_order_acquire);
}

void ArtService::start() {
    if (running_.load(std::memory_order_acquire)) return;
    stopping_.store(false, std::memory_order_release);
    if (running_.exchange(true)) return;
    artwork_.set_cancel_check([this] { return aborting(); });
#if defined(__EMSCRIPTEN__)
    constexpr int kWorkerCount = 1;
#else
    constexpr int kWorkerCount = 3;
#endif
    for (int i = 0; i < kWorkerCount; i++) threads_.emplace_back([this] { loop(); });
}

void ArtService::stop() {
    bool was_running = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        was_running = running_.exchange(false, std::memory_order_acq_rel);
        stopping_.store(true, std::memory_order_release);
        if (was_running) cv_.notify_all();
    }
    if (was_running) {
        for (auto &t : threads_)
            if (t.joinable()) t.join();
        threads_.clear();
    }
    artwork_.set_cancel_check({});
    // Graceful shutdown may flush accumulated metadata, but never while suspended by an active
    // session; workers themselves never save or publish while aborting.
    if (was_running && !suspended_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> save_lock(cache_write_mutex_);
        std::string text;
        bool have = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (cache_dirty_ && cache_loaded_) {
                text = serialize_cache_locked();
                cache_dirty_ = false;
                have = true;
            }
        }
        if (have && !write_cache_file(text, false)) {
            std::lock_guard<std::mutex> lock(mutex_);
            cache_dirty_ = true;
        }
    }
}

void ArtService::suspend() {
    suspended_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &pid : meta_queue_) {
            pending_meta_.erase(pid);
            if (cache_.count(pid) == 0) attempted_meta_.erase(pid);
        }
        meta_queue_.clear();
        for (const auto &item : image_queue_) requested_images_.erase(item.first);
        image_queue_.clear();
        for (const auto &result : image_results_) requested_images_.erase(result.key);
        image_results_.clear();
    }
    // Wait only for a short filesystem critical section, never network/prune scans, so no
    // cache/image mutation can start or finish after suspend() returns.
    {
        std::lock_guard<std::mutex> mutation_lock(fs_mutation_mutex_);
    }
    cv_.notify_all();
}

void ArtService::resume() {
    std::lock_guard<std::mutex> lock(mutex_);
    suspended_.store(false, std::memory_order_release);
    cv_.notify_all();
}

void ArtService::load_cache() {
    std::map<std::string, TitleMeta> loaded;
#if defined(_WIN32)
    std::ifstream f(open_fs_path(cache_path_));
#else
    std::ifstream f(cache_path_);
#endif
    if (f) {
        json j = json::parse(f, nullptr, false);
        if (j.is_object()) {
            for (auto it = j.begin(); it != j.end(); ++it) {
                if (!it.value().is_object()) continue;
                TitleMeta m;
                m.product_id = it.key();
                m.name = it.value().value("n", "");
                m.tile_url = it.value().value("t", "");
                m.hero_url = it.value().value("h", "");
                m.publisher = it.value().value("p", "");
                m.description = it.value().value("d", "");
                m.genre = it.value().value("g", "");
                m.age_rating = it.value().value("a", "");
                m.supported_language_count = it.value().value("l", 0);
                const unsigned caps = it.value().value("c", 0u);
                m.capabilities.optimized_nextgen = (caps & 1u) != 0;
                m.capabilities.smart_delivery = (caps & 2u) != 0;
                m.capabilities.achievements = (caps & 4u) != 0;
                m.capabilities.cloud_saves = (caps & 8u) != 0;
                m.capabilities.mouse_keyboard = (caps & 16u) != 0;
                m.capabilities.touch_controls = (caps & 32u) != 0;
                const bool stale_art = m.tile_url.find("w=480&h=360") != std::string::npos ||
                                       m.hero_url.find("w=500&h=750") != std::string::npos;
                if (!stale_art && (!m.name.empty() || !m.tile_url.empty()))
                    loaded[m.product_id] = std::move(m);
            }
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const bool quiet = aborting();
    for (auto &[pid, meta] : loaded) {
        auto existing = cache_.find(pid);
        if (existing != cache_.end()) continue;
        cache_[pid] = meta;
        attempted_meta_.insert(pid);
        if (quiet) continue;  // no result publication while suspended or stopping
        meta_updates_.push_back({pid, std::move(meta)});
    }
    if (!quiet && !loaded.empty()) {
        // Visible requests queued before the disk cache finished loading are already satisfied.
        meta_queue_.erase(std::remove_if(meta_queue_.begin(), meta_queue_.end(),
                                         [&](const std::string &pid) { return cache_.count(pid) != 0; }),
                          meta_queue_.end());
    }
    cache_loaded_ = true;
    LOGI("art", "Loaded %zu cached title metadata entries", loaded.size());
}

std::string ArtService::serialize_cache_locked() const {
    json j = json::object();
    for (const auto &[pid, m] : cache_) {
        if (m.name.empty() && m.tile_url.empty()) continue;
        unsigned caps = 0;
        if (m.capabilities.optimized_nextgen) caps |= 1u;
        if (m.capabilities.smart_delivery) caps |= 2u;
        if (m.capabilities.achievements) caps |= 4u;
        if (m.capabilities.cloud_saves) caps |= 8u;
        if (m.capabilities.mouse_keyboard) caps |= 16u;
        if (m.capabilities.touch_controls) caps |= 32u;
        json entry = {{"n", m.name}, {"t", m.tile_url}, {"h", m.hero_url}};
        if (!m.publisher.empty()) entry["p"] = m.publisher;
        if (!m.description.empty()) entry["d"] = m.description;
        if (!m.genre.empty()) entry["g"] = m.genre;
        if (!m.age_rating.empty()) entry["a"] = m.age_rating;
        if (m.supported_language_count > 0) entry["l"] = m.supported_language_count;
        if (caps != 0) entry["c"] = caps;
        j[pid] = std::move(entry);
    }
    return j.dump();
}

bool ArtService::write_cache_file(const std::string &text, bool require_live) {
    std::lock_guard<std::mutex> mutation_lock(fs_mutation_mutex_);
    if (require_live && aborting()) return false;
    const size_t slash = cache_path_.find_last_of("/\\");
    if (slash != std::string::npos) {
        ensure_dirs(cache_path_.substr(0, slash));
    }
    std::string tmp = cache_path_ + ".tmp";
#if defined(_WIN32)
    std::ofstream f(open_fs_path(tmp), std::ios::binary | std::ios::trunc);
#else
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
#endif
    if (!f) return false;
    const bool written = write_chunked(f, text, [this, require_live] { return require_live && aborting(); });
    f.close();
    if (!written || !f || (require_live && aborting())) {
        (void)remove_cache_file(tmp);
        return false;
    }
    if (!replace_cache_file(tmp, cache_path_)) {
        (void)remove_cache_file(tmp);
        return false;
    }
    return true;
}

void ArtService::request_meta(const std::vector<std::string> &product_ids) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (aborting()) return;
    for (const auto &pid : product_ids) {
        if (pid.empty() || attempted_meta_.count(pid)) continue;
        attempted_meta_.insert(pid);
        pending_meta_.insert(pid);
        meta_queue_.push_back(pid);
    }
    if (!meta_queue_.empty()) cv_.notify_all();
}

void ArtService::request_image(const std::string &key, const std::string &url) {
    if (key.empty() || url.empty()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (aborting()) return;
        if (!requested_images_.insert(key).second) return;
        image_queue_.emplace_back(key, url);
    }
    cv_.notify_all();
}

void ArtService::release_image(const std::string &key) {
    std::lock_guard<std::mutex> lock(mutex_);
    requested_images_.erase(key);
}

void ArtService::clear_images() {
    std::lock_guard<std::mutex> lock(mutex_);
    requested_images_.clear();
    image_queue_.clear();
    image_results_.clear();
}

std::vector<MetaUpdate> ArtService::take_meta_updates() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<MetaUpdate> out;
    out.swap(meta_updates_);
    return out;
}

std::vector<ImageResult> ArtService::take_image_results() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ImageResult> out;
    out.swap(image_results_);
    return out;
}

bool ArtService::has_meta(const std::string &product_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return cache_.count(product_id) != 0;
}

TitleMeta ArtService::meta(const std::string &product_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = cache_.find(product_id);
    return it == cache_.end() ? TitleMeta{} : it->second;
}

bool ArtService::did_attempt_meta(const std::string &product_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return attempted_meta_.count(product_id) != 0;
}

bool ArtService::is_meta_pending(const std::string &product_id) const {
    if (product_id.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return pending_meta_.count(product_id) != 0;
}

void ArtService::loop() {
    using namespace std::chrono_literals;
    if (!cache_load_started_.exchange(true)) {
        load_cache();
        cv_.notify_all();
    } else {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return cache_loaded_ || !running_; });
    }
    auto last_save = std::chrono::steady_clock::now();
    while (running_) {
        std::vector<std::string> meta_batch;
        std::pair<std::string, std::string> image;
        bool have_image = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (suspended_.load(std::memory_order_acquire)) {
                cv_.wait(lock, [this] { return !running_ || !suspended_.load(std::memory_order_acquire); });
                if (!running_) break;
            }
            cv_.wait_for(lock, 200ms, [this] {
                return !running_ || stopping_.load(std::memory_order_acquire) ||
                       suspended_.load(std::memory_order_acquire) || !image_queue_.empty() ||
                       !meta_queue_.empty();
            });
            if (!running_ || stopping_.load(std::memory_order_acquire)) break;
            if (suspended_.load(std::memory_order_acquire)) continue;
            if (!image_queue_.empty()) {
                image = image_queue_.front();
                image_queue_.pop_front();
                have_image = true;
            } else if (!meta_queue_.empty()) {
                while (!meta_queue_.empty() && meta_batch.size() < 12) {
                    meta_batch.push_back(meta_queue_.front());
                    meta_queue_.pop_front();
                }
            }
        }
        if (have_image) {
            fetch_one_image(image.first, image.second);
        } else if (!meta_batch.empty()) {
            fetch_meta_batch(meta_batch);
        }
        if (aborting()) continue;
        auto now = std::chrono::steady_clock::now();
        if (now - last_save > 30s) {
            std::lock_guard<std::mutex> save_lock(cache_write_mutex_);
            std::string text;
            bool have = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!aborting() && cache_dirty_ && cache_loaded_) {
                    text = serialize_cache_locked();
                    cache_dirty_ = false;
                    have = true;
                }
            }
            if (have && !write_cache_file(text, true)) {
                std::lock_guard<std::mutex> lock(mutex_);
                cache_dirty_ = true;
            }
            last_save = now;
        }
    }
}

std::vector<MetaUpdate> ArtService::fetch_meta_for(const std::vector<std::string> &ids) {
    std::vector<MetaUpdate> updates;
    auto fetched = artwork_.fetch_meta(ids);
    if (!fetched) {
        LOGD("art", "Store metadata batch failed: %s", fetched.error().message_key.c_str());
        return updates;
    }
    for (const auto &meta : *fetched) {
        TitleMeta update;
        update.product_id = meta.id;
        update.name = meta.name;
        update.tile_url = meta.tile_url;
        update.hero_url = meta.hero_url;
        update.publisher = meta.publisher;
        update.description = meta.description;
        update.genre = meta.genre;
        update.age_rating = meta.age_rating;
        update.supported_language_count = meta.supported_language_count;
        update.capabilities = meta.capabilities;
        updates.push_back({update.product_id, std::move(update)});
    }
    LOGD("art", "Metadata batch: %zu products, %zu updated", ids.size(), updates.size());
    return updates;
}

void ArtService::fetch_meta_batch(const std::vector<std::string> &ids) {
    if (aborting()) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &id : ids) {
            pending_meta_.erase(id);
            if (cache_.count(id) == 0) attempted_meta_.erase(id);
        }
        return;
    }
    auto updates = fetch_meta_for(ids);
    std::lock_guard<std::mutex> lock(mutex_);
    if (aborting()) {
        for (const auto &id : ids) {
            pending_meta_.erase(id);
            if (cache_.count(id) == 0) attempted_meta_.erase(id);
        }
        return;
    }
    std::set<std::string> returned_ids;
    for (const auto &u : updates) {
        cache_[u.product_id] = u.meta;
        cache_dirty_ = true;
        returned_ids.insert(u.product_id);
    }
    meta_updates_.insert(meta_updates_.end(), updates.begin(), updates.end());
    // Always clear pending state and publish a settled empty update for failed/missing IDs
    // without polluting the on-disk metadata cache.
    for (const auto &id : ids) {
        pending_meta_.erase(id);
        if (!returned_ids.count(id)) {
            meta_updates_.push_back({id, TitleMeta{}});
        }
    }
}

std::string ArtService::image_path(const std::string &key, const std::string &url) const {
    char buf[32];
    snprintf(buf, sizeof buf, "%016llx.img", static_cast<unsigned long long>(fnv1a(key + "|" + url)));
    return image_dir_ + "/" + buf;
}

void ArtService::prune_images() {
    if (aborting()) return;
    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> schedule_lock(prune_mutex_);
        if (now - last_prune_ < std::chrono::seconds(20)) return;
        last_prune_ = now;
    }
    struct Entry {
        std::string path;
        long long mtime;
        size_t size;
    };
    std::vector<Entry> files;
    size_t total = 0;
#if defined(_WIN32)
    {
        const std::wstring pattern = utf8_to_wide(image_dir_ + "\\*");
        WIN32_FIND_DATAW fd{};
        HANDLE h = pattern.empty() ? INVALID_HANDLE_VALUE : FindFirstFileW(pattern.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (aborting()) break;
                if (fd.cFileName[0] == L'.') continue;
                if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) continue;
                const std::string name = wide_to_utf8(fd.cFileName);
                if (name.empty()) continue;
                const uint64_t fsize = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
                const uint64_t ft = (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) |
                                    fd.ftLastWriteTime.dwLowDateTime;
                files.push_back({image_dir_ + "/" + name, static_cast<long long>(ft),
                                 static_cast<size_t>(fsize)});
                total += static_cast<size_t>(fsize);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
#else
    if (DIR *d = opendir(image_dir_.c_str())) {
        while (struct dirent *de = readdir(d)) {
            if (aborting()) break;
            if (de->d_name[0] == '.') continue;
            std::string path = image_dir_ + "/" + de->d_name;
            struct stat st {};
            if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                files.push_back({path, static_cast<long long>(st.st_mtime), static_cast<size_t>(st.st_size)});
                total += static_cast<size_t>(st.st_size);
            }
        }
        closedir(d);
    }
#endif
    if (total <= image_cache_bytes_ || aborting()) return;
    std::sort(files.begin(), files.end(), [](const Entry &a, const Entry &b) { return a.mtime < b.mtime; });
    size_t target = image_cache_bytes_ * 9 / 10;
    size_t pruned = 0;
    for (const auto &f : files) {
        if (total <= target) break;
        std::lock_guard<std::mutex> mutation_lock(fs_mutation_mutex_);
        if (aborting()) break;
        if (remove_cache_file(f.path)) {
            total = total > f.size ? total - f.size : 0;
            pruned++;
        }
    }
    LOGD("art", "Pruned image cache to %zu bytes (%zu files)", total, pruned);
}
void ArtService::fetch_one_image(const std::string &key, const std::string &url) {
    const auto drop = [&] {
        std::lock_guard<std::mutex> lock(mutex_);
        requested_images_.erase(key);
    };
    if (aborting()) {
        drop();
        return;
    }
    ImageResult out;
    out.key = key;
    std::string path = image_path(key, url);
    std::string body;
    {
#if defined(_WIN32)
        std::ifstream f(open_fs_path(path), std::ios::binary);
#else
        std::ifstream f(path, std::ios::binary);
#endif
        if (f) {
            std::stringstream ss;
            ss << f.rdbuf();
            body = ss.str();
            if (!body.empty()) LOGD("art", "Image %s from disk cache (%zu bytes)", key.c_str(), body.size());
        }
    }
    if (aborting()) {
        drop();
        return;
    }
    if (body.empty()) {
        auto fetched = artwork_.fetch_image(key, url);
        if (aborting()) {
            drop();
            return;
        }
        if (fetched && fetched->ok && !fetched->bytes.empty()) {
            body = std::move(fetched->bytes);
            LOGD("art", "Image %s downloaded (%zu bytes)", key.c_str(), body.size());
            bool stored = false;
            {
                std::lock_guard<std::mutex> mutation_lock(fs_mutation_mutex_);
                if (!aborting()) {
                    ensure_dirs(image_dir_);
                    std::string tmp = path + ".tmp";
                    bool written = false;
#if defined(_WIN32)
                    std::ofstream f(open_fs_path(tmp), std::ios::binary | std::ios::trunc);
#else
                    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
#endif
                    if (f) {
                        written = write_chunked(f, body, [this] { return aborting(); });
                        f.close();
                        written = written && static_cast<bool>(f);
                    }
                    if (written && !aborting())
                        stored = replace_cache_file(tmp, path);
                    if (!stored) (void)remove_cache_file(tmp);
                }
            }
            if (!stored) {
                drop();
                return;
            }
            prune_images();
        } else {
            LOGD("art", "Image %s failed", key.c_str());
        }
    }
    out.ok = !body.empty();
    out.bytes = std::move(body);
    std::lock_guard<std::mutex> lock(mutex_);
    if (aborting()) {
        requested_images_.erase(key);
        return;
    }
    if (image_results_.size() >= 64) {
        requested_images_.erase(image_results_.front().key);
        image_results_.erase(image_results_.begin());
    }
    image_results_.push_back(std::move(out));
}
}  // namespace xs
