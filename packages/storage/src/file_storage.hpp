// File-backed StoragePort rooted at an app-private directory.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>

#include "atomic64.hpp"
#include "ports/storage_port.hpp"

namespace xs::storage {

class FileStorage : public ports::StoragePort {
public:
    explicit FileStorage(std::string root) : root_(std::move(root)) {}

    static constexpr size_t kMaxStorageFileBytes = 8u * 1024u * 1024u;
    static constexpr size_t kMaxFileBytes = kMaxStorageFileBytes;

    Result<std::optional<std::string>> load(const std::string &key) override;
    Result<std::optional<std::string>> load_bounded(const std::string &key,
                                                    size_t max_bytes) override;
    Result<void> save(const std::string &key, const std::string &value) override;
    Result<void> remove(const std::string &key) override;
    std::string cache_path(const std::string &key) override;
    uint64_t write_generation() const { return write_generation_.load(std::memory_order_acquire); }

private:
    std::string path_for(const std::string &key) const;
    std::string root_;
    std::mutex write_mutex_;
    AtomicU64 write_generation_{0};
};

}  // namespace xs::storage
