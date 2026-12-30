// Lazy title metadata and cover-art loader (Microsoft Store display catalog + image CDN).
// Metadata and image bytes are fetched on a background worker; the SDL main thread decodes only
// artworks that are actually visible, then caches them in an LRU texture map.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "ports/artwork_port.hpp"

namespace xs {

struct TitleMeta {
    std::string product_id;
    std::string name;
    std::string tile_url;  // portrait 2:3 cover art
    std::string hero_url;  // 16:9 key/hero art for full-bleed backdrops
    std::string publisher;
    std::string description;
    std::string genre;
    std::string age_rating;
    int supported_language_count = 0;
    GameCapabilities capabilities;
};

struct MetaUpdate {
    std::string product_id;
    TitleMeta meta;
};

struct ImageResult {
    std::string key;
    std::string bytes;
    bool ok = false;
};

class ArtService {
public:
    ArtService(ports::ArtworkPort &artwork, std::string cache_path,
               size_t image_cache_bytes = 48u * 1024u * 1024u);
    ~ArtService();

    ArtService(const ArtService &) = delete;
    ArtService &operator=(const ArtService &) = delete;

    void start();
    // Stops workers, cancels in-flight fetches and joins them. A graceful stop flushes dirty
    // metadata only when not suspended by gameplay; workers never save or publish while aborting.
    void stop();
    // Active-session gate: suspends worker HTTP/disk work and clears pending requests. Queued
    // keys become requestable again after resume(); cached metadata and textures are preserved.
    void suspend();
    void resume();
    bool suspended() const { return suspended_.load(std::memory_order_acquire); }

    // Queue metadata lookups for visible/new product ids (deduplicated, persisted to cache_path).
    void request_meta(const std::vector<std::string> &product_ids);
    // Queue one image download (deduplicated per key).
    void request_image(const std::string &key, const std::string &url);
    // Allow a key to be requested again (after texture eviction / sign-out).
    void release_image(const std::string &key);
    void clear_images();

    // Main-thread polling helpers.
    std::vector<MetaUpdate> take_meta_updates();
    std::vector<ImageResult> take_image_results();

    bool has_meta(const std::string &product_id) const;
    TitleMeta meta(const std::string &product_id) const;  // empty fields when unknown
    bool did_attempt_meta(const std::string &product_id) const;
    bool is_meta_pending(const std::string &product_id) const;

private:
    bool aborting() const;
    void loop();
    void load_cache();
    std::string serialize_cache_locked() const;
    bool write_cache_file(const std::string &text, bool require_live);
    void fetch_meta_batch(const std::vector<std::string> &ids);
    std::vector<MetaUpdate> fetch_meta_for(const std::vector<std::string> &ids);
    void fetch_one_image(const std::string &key, const std::string &url);
    ports::ArtworkPort &artwork_;

    std::string image_path(const std::string &key, const std::string &url) const;
    void prune_images();

    std::string cache_path_;
    std::string image_dir_;
    size_t image_cache_bytes_ = 24u * 1024u * 1024u;
    std::mutex prune_mutex_;
    std::mutex fs_mutation_mutex_;
    std::mutex cache_write_mutex_;
    std::chrono::steady_clock::time_point last_prune_{};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::atomic<bool> running_{false};
    std::atomic<bool> suspended_{false};
    std::atomic<bool> stopping_{false};
    std::vector<std::thread> threads_;

    std::map<std::string, TitleMeta> cache_;
    std::set<std::string> attempted_meta_;
    std::set<std::string> pending_meta_;
    std::set<std::string> requested_images_;
    std::deque<std::string> meta_queue_;
    std::deque<std::pair<std::string, std::string>> image_queue_;
    std::vector<MetaUpdate> meta_updates_;
    std::vector<ImageResult> image_results_;
    std::atomic<bool> cache_load_started_{false};
    bool cache_loaded_ = false;
    bool cache_dirty_ = false;
};

}  // namespace xs
