#include "file_storage.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>

#include "atomic_file.hpp"
#include "application/account_roster_policy.hpp"

namespace xs::storage {

std::string FileStorage::path_for(const std::string &key) const {
    if (!application::is_safe_relative_storage_key(key)) return {};
    return root_ + "/" + key;
}

Result<std::optional<std::string>> FileStorage::load(const std::string &key) {
    return load_bounded(key, kMaxFileBytes);
}

Result<std::optional<std::string>> FileStorage::load_bounded(const std::string &key,
                                                             size_t max_bytes) {
    const std::string path = path_for(key);
    if (path.empty()) {
        return Result<std::optional<std::string>>::failure({"storage.invalid_key", "storage.invalid_key"});
    }
    const size_t limit = std::min(max_bytes, kMaxFileBytes);

    struct stat lst {};
    if (::lstat(path.c_str(), &lst) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) return std::optional<std::string>{};
        return Result<std::optional<std::string>>::failure({"storage.read_failed", "storage.read_failed"});
    }
    if (!S_ISREG(lst.st_mode)) {
        return Result<std::optional<std::string>>::failure({"storage.not_regular", "storage.not_regular"});
    }
    if (lst.st_size < 0 || static_cast<uintmax_t>(lst.st_size) > static_cast<uintmax_t>(limit)) {
        return Result<std::optional<std::string>>::failure({"storage.too_large", "storage.too_large"});
    }

    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(path.c_str(), flags);
    if (fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) return std::optional<std::string>{};
        if (errno == ELOOP) {
            return Result<std::optional<std::string>>::failure({"storage.not_regular", "storage.not_regular"});
        }
        return Result<std::optional<std::string>>::failure({"storage.read_failed", "storage.read_failed"});
    }

    struct stat fst {};
    if (::fstat(fd, &fst) != 0 || !S_ISREG(fst.st_mode)) {
        ::close(fd);
        return Result<std::optional<std::string>>::failure({"storage.not_regular", "storage.not_regular"});
    }
    if (fst.st_size < 0 || static_cast<uintmax_t>(fst.st_size) > static_cast<uintmax_t>(limit)) {
        ::close(fd);
        return Result<std::optional<std::string>>::failure({"storage.too_large", "storage.too_large"});
    }

    std::string value;
    if (fst.st_size > 0) value.reserve(static_cast<size_t>(fst.st_size));
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return Result<std::optional<std::string>>::failure({"storage.read_failed", "storage.read_failed"});
        }
        if (n == 0) break;
        if (static_cast<size_t>(n) > limit - value.size()) {
            ::close(fd);
            return Result<std::optional<std::string>>::failure({"storage.too_large", "storage.too_large"});
        }
        value.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return std::optional<std::string>{std::move(value)};
}

Result<void> FileStorage::save(const std::string &key, const std::string &value) {
    const std::string path = path_for(key);
    if (path.empty()) return Result<void>::failure({"storage.invalid_key", "storage.invalid_key"});
    try {
        atomic_write_file(path, value, 0600);
    } catch (...) {
        return Result<void>::failure({"storage.write_failed", "storage.write_failed"});
    }
    write_generation_.fetch_add(1, std::memory_order_release);
    return Result<void>{};
}

Result<void> FileStorage::remove(const std::string &key) {
    const std::string path = path_for(key);
    if (path.empty()) return Result<void>::failure({"storage.invalid_key", "storage.invalid_key"});
    if (!remove_file(path)) return Result<void>::failure({"storage.remove_failed", "storage.remove_failed"});
    write_generation_.fetch_add(1, std::memory_order_release);
    return Result<void>{};
}

std::string FileStorage::cache_path(const std::string &key) {
    if (!application::is_safe_relative_storage_key(key)) return {};
    return root_ + "/cache/" + key;
}

}  // namespace xs::storage
