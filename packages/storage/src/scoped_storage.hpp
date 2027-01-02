// Scoped StoragePort adapter isolating per-account persistence under "accounts/<id>/".
#pragma once

#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "application/account_roster_policy.hpp"
#include "ports/storage_port.hpp"

namespace xs::storage {

class ScopedStoragePort : public ports::StoragePort {
public:
    explicit ScopedStoragePort(ports::StoragePort &root, std::string account_id = {})
        : root_(root), account_id_(std::move(account_id)) {}

    bool set_account_id(std::string account_id) {
        if (!application::is_valid_account_id(account_id)) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        account_id_ = std::move(account_id);
        return true;
    }

    std::string account_id() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return account_id_;
    }

    Result<std::optional<std::string>> load(const std::string &key) override {
        const std::string scoped = scoped_key(key);
        if (scoped.empty()) {
            return Result<std::optional<std::string>>::failure({"storage.invalid_key", "storage.invalid_key"});
        }
        return root_.load(scoped);
    }

    Result<void> save(const std::string &key, const std::string &value) override {
        const std::string scoped = scoped_key(key);
        if (scoped.empty()) {
            return Result<void>::failure({"storage.invalid_key", "storage.invalid_key"});
        }
        return root_.save(scoped, value);
    }

    Result<void> remove(const std::string &key) override {
        const std::string scoped = scoped_key(key);
        if (scoped.empty()) {
            return Result<void>::failure({"storage.invalid_key", "storage.invalid_key"});
        }
        return root_.remove(scoped);
    }

    std::string cache_path(const std::string &key) override {
        const std::string scoped = scoped_key(key);
        if (scoped.empty()) return {};
        return root_.cache_path(scoped);
    }

private:
    std::string scoped_key(std::string_view key) const {
        std::lock_guard<std::mutex> lock(mutex_);
        if (account_id_.empty()) return {};
        return application::account_storage_key(account_id_, key);
    }

    ports::StoragePort &root_;
    mutable std::mutex mutex_;
    std::string account_id_;
};

}  // namespace xs::storage
