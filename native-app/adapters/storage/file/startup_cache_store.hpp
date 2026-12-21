// Versioned, bounded, atomic persistence for the minimal warm-start Home snapshot.
// Account data only: tokens stay in conf/tokens.json and are never serialized here.
#pragma once

#include <optional>
#include <string>

#include "core/application/startup_cache.hpp"
#include "core/ports/storage_port.hpp"

namespace xs::storage {

class StartupCacheStore {
public:
    static constexpr const char *kSnapshotKey = "cache/startup.json";
    static constexpr const char *kAvatarKey = "cache/startup-avatar.bin";

    explicit StartupCacheStore(ports::StoragePort &storage) : storage_(storage) {}

    std::optional<application::StartupSnapshot> load_snapshot();
    bool save_snapshot(const application::StartupSnapshot &snapshot);

    std::optional<std::string> load_avatar();
    bool save_avatar(const std::string &bytes);

    void clear();

private:
    ports::StoragePort &storage_;
};

}  // namespace xs::storage
