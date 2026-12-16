// File-backed StoragePort rooted at an app-private directory.
#pragma once

#include <string>
#include <utility>

#include "core/ports/storage_port.hpp"

namespace xs::storage {

class FileStorage : public ports::StoragePort {
public:
    explicit FileStorage(std::string root) : root_(std::move(root)) {}

    Result<std::optional<std::string>> load(const std::string &key) override;
    Result<void> save(const std::string &key, const std::string &value) override;
    Result<void> remove(const std::string &key) override;
    std::string cache_path(const std::string &key) override;

private:
    std::string path_for(const std::string &key) const;
    std::string root_;
};

}  // namespace xs::storage
