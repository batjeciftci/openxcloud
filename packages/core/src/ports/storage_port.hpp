// Storage port: app-private persistence; no raw paths leak into core/application.
#pragma once

#include <cstddef>
#include <optional>
#include <string>

#include "domain/errors.hpp"

namespace xs::ports {

class StoragePort {
public:
    virtual ~StoragePort() = default;
    virtual Result<std::optional<std::string>> load(const std::string &key) = 0;
    virtual Result<std::optional<std::string>> load_bounded(const std::string &key,
                                                            size_t max_bytes) {
        auto loaded = load(key);
        if (!loaded || !loaded->has_value()) return loaded;
        if ((*loaded)->size() > max_bytes) {
            return Result<std::optional<std::string>>::failure(
                {"storage.too_large", "storage.too_large"});
        }
        return loaded;
    }
    virtual Result<void> save(const std::string &key, const std::string &value) = 0;
    virtual Result<void> remove(const std::string &key) = 0;
    virtual std::string cache_path(const std::string &key) = 0;
};

}  // namespace xs::ports
