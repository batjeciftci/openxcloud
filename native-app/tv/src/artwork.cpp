#include "artwork.hpp"

#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "http.hpp"
#include "log.hpp"

namespace xs {
namespace {

std::vector<MetaUpdate> fetch_meta_http(const std::vector<std::string> &ids);

std::string pick_image(const json &images, std::initializer_list<const char *> purposes, int w, int h) {
    if (!images.is_array()) return "";
    for (const char *want : purposes) {
        for (const auto &im : images) {
            if (!im.is_object()) continue;
            if (im.value("ImagePurpose", "") != want) continue;
            std::string uri = im.value("Uri", "");
            if (uri.empty()) continue;
            if (uri.rfind("//", 0) == 0) uri = "https:" + uri;
            char params[96];
            snprintf(params, sizeof params, "?w=%d&h=%d&format=jpg&q=85", w, h);
            return uri + params;
        }
    }
    return "";
}

}  // namespace

ArtService::ArtService(std::string cache_path) : cache_path_(std::move(cache_path)) { load_cache(); }

ArtService::~ArtService() { stop(); }

void ArtService::start() {
    if (running_.exchange(true)) return;
    for (int i = 0; i < 3; i++) threads_.emplace_back([this] { loop(); });
}

void ArtService::stop() {
    if (running_.exchange(false)) {
        cv_.notify_all();
        for (auto &t : threads_)
            if (t.joinable()) t.join();
        threads_.clear();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (cache_dirty_) save_cache_locked();
}

void ArtService::load_cache() {
    std::ifstream f(cache_path_);
    if (!f) return;
    json j = json::parse(f, nullptr, false);
    if (!j.is_object()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (!it.value().is_object()) continue;
        TitleMeta m;
        m.product_id = it.key();
        m.name = it.value().value("n", "");
        m.tile_url = it.value().value("t", "");
        m.hero_url = it.value().value("h", "");
        if (!m.name.empty() || !m.tile_url.empty()) {
            cache_[m.product_id] = std::move(m);
            attempted_meta_.insert(it.key());
        }
    }
    LOGI("art", "Loaded %zu cached title metadata entries", cache_.size());
}

void ArtService::save_cache_locked() {
    json j = json::object();
    for (const auto &[pid, m] : cache_) {
        if (m.name.empty() && m.tile_url.empty()) continue;
        j[pid] = {{"n", m.name}, {"t", m.tile_url}, {"h", m.hero_url}};
    }
    std::string dir = cache_path_.substr(0, cache_path_.find_last_of('/'));
    if (!dir.empty()) {
        for (size_t i = 1; i < dir.size(); i++)
            if (dir[i] == '/') mkdir(dir.substr(0, i).c_str(), 0700);
        mkdir(dir.c_str(), 0700);
    }
    std::string tmp = cache_path_ + ".tmp";
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) return;
    std::string s = j.dump();
    f.write(s.data(), static_cast<std::streamsize>(s.size()));
    f.close();
    if (f) rename(tmp.c_str(), cache_path_.c_str());
    cache_dirty_ = false;
}

void ArtService::request_meta(const std::vector<std::string> &product_ids) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &pid : product_ids) {
        if (pid.empty() || attempted_meta_.count(pid)) continue;
        attempted_meta_.insert(pid);
        meta_queue_.push_back(pid);
    }
    if (!meta_queue_.empty()) cv_.notify_all();
}

void ArtService::request_image(const std::string &key, const std::string &url) {
    if (key.empty() || url.empty()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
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

std::vector<MetaUpdate> ArtService::prefetch_meta(const std::vector<std::string> &product_ids) {
    std::vector<MetaUpdate> out;
    std::vector<std::string> todo;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &pid : product_ids) {
            if (pid.empty() || attempted_meta_.count(pid)) continue;
            if (cache_.count(pid)) {
                attempted_meta_.insert(pid);
                continue;
            }
            attempted_meta_.insert(pid);
            todo.push_back(pid);
        }
    }
    if (!todo.empty()) {
        out = fetch_meta_http(todo);
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto &mu : out) {
            cache_[mu.product_id] = mu.meta;
            cache_dirty_ = true;
        }
    }
    return out;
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

void ArtService::loop() {
    using namespace std::chrono_literals;
    auto last_save = std::chrono::steady_clock::now();
    while (running_) {
        std::vector<std::string> meta_batch;
        std::pair<std::string, std::string> image;
        bool have_image = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait_for(lock, 200ms, [this] { return !running_ || !image_queue_.empty() || !meta_queue_.empty(); });
            if (!running_) break;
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
        auto now = std::chrono::steady_clock::now();
        if (now - last_save > 30s) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (cache_dirty_) save_cache_locked();
            last_save = now;
        }
    }
}

namespace {

std::vector<MetaUpdate> fetch_meta_http(const std::vector<std::string> &ids) {
    std::vector<MetaUpdate> updates;
    if (ids.empty()) return updates;
    std::string url = "https://displaycatalog.mp.microsoft.com/v7.0/products?bigIds=";
    for (size_t i = 0; i < ids.size(); i++) {
        if (i) url += ",";
        url += ids[i];
    }
    url += "&market=US&languages=en-US";
    Response r = http::get(url, {{"Accept", "application/json"}});
    if (!r.ok()) {
        LOGD("art", "Store metadata batch failed (%ld): %s", r.status, r.error.c_str());
        return updates;
    }
    json body = r.json_body();
    if (!body.is_object() || !body.contains("Products") || !body["Products"].is_array()) return updates;
    for (const auto &p : body["Products"]) {
        if (!p.is_object()) continue;
        TitleMeta m;
        m.product_id = p.value("ProductId", "");
        if (m.product_id.empty()) continue;
        std::string name, tile, hero;
        if (p.contains("LocalizedProperties") && p["LocalizedProperties"].is_array() &&
            !p["LocalizedProperties"].empty() && p["LocalizedProperties"][0].is_object()) {
            const json &lp = p["LocalizedProperties"][0];
            name = lp.value("ProductTitle", "");
            if (name.empty()) name = lp.value("ShortTitle", "");
            if (lp.contains("Images")) {
                tile = pick_image(lp["Images"], {"BoxArt", "FeaturePromotionalSquareArt", "Poster", "SuperHeroArt"}, 480, 360);
                hero = pick_image(lp["Images"], {"Poster", "BrandedKeyArt", "TitledHeroArt", "SuperHeroArt"}, 500, 750);
            }
        }
        m.name = name;
        m.tile_url = tile;
        m.hero_url = hero;
        if (!name.empty() || !tile.empty()) updates.push_back({m.product_id, m});
    }
    LOGD("art", "Metadata batch: %zu products, %zu updated", ids.size(), updates.size());
    return updates;
}

}  // namespace

void ArtService::fetch_meta_batch(const std::vector<std::string> &ids) {
    auto updates = fetch_meta_http(ids);
    if (updates.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto &u : updates) {
        cache_[u.product_id] = u.meta;
        cache_dirty_ = true;
    }
    meta_updates_.insert(meta_updates_.end(), updates.begin(), updates.end());
}

void ArtService::fetch_one_image(const std::string &key, const std::string &url) {
    Response r = http::get(url, {{"Accept", "image/*"}});
    ImageResult out;
    out.key = key;
    out.ok = r.ok() && !r.body.empty();
    if (out.ok) {
        LOGD("art", "Image %s downloaded (%zu bytes)", key.c_str(), r.body.size());
        out.bytes = std::move(r.body);
    } else {
        LOGD("art", "Image %s failed (%ld)", key.c_str(), r.status);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    image_results_.push_back(std::move(out));
}

}  // namespace xs
