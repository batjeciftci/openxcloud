// Storage port: app-private persistence; no raw paths leak into core/application.
#pragma once

#include <optional>
#include <string>

#include "domain/errors.hpp"

namespace xs::ports {

class StoragePort {
public:
    virtual ~StoragePort() = default;
    virtual Result<std::optional<std::string>> load(const std::string &key) = 0;
    virtual Result<void> save(const std::string &key, const std::string &value) = 0;
    virtual Result<void> remove(const std::string &key) = 0;
    virtual std::string cache_path(const std::string &key) = 0;
};

}  // namespace xs::ports
