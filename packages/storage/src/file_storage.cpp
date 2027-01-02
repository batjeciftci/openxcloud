#include "file_storage.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <string>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "atomic_file.hpp"
#include "application/account_roster_policy.hpp"

namespace xs::storage {
namespace {

#if !defined(_WIN32)
struct FdGuard {
    int fd = -1;
    explicit FdGuard(int f) : fd(f) {}
    ~FdGuard() {
        if (fd >= 0) ::close(fd);
    }
    FdGuard(const FdGuard &) = delete;
    FdGuard &operator=(const FdGuard &) = delete;
};

// Fail-closed POSIX regular-file reader: O_NOFOLLOW rejects symlinks atomically,
// O_NONBLOCK prevents FIFO opens from hanging before fstat() rejects non-regular nodes,
// and both fstat size and streaming byte count enforce the explicit byte cap.
Result<std::optional<std::string>> read_regular_file_bounded(const std::string &path, size_t limit) {
    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
#ifdef O_NONBLOCK
    flags |= O_NONBLOCK;
#endif
    const FdGuard guard(::open(path.c_str(), flags));
    if (guard.fd < 0) {
        if (errno == ENOENT || errno == ENOTDIR) return std::optional<std::string>{};
        if (errno == ELOOP || errno == EISDIR) {
            return Result<std::optional<std::string>>::failure({"storage.not_regular", "storage.not_regular"});
        }
        return Result<std::optional<std::string>>::failure({"storage.read_failed", "storage.read_failed"});
    }

    struct stat fst {};
    if (::fstat(guard.fd, &fst) != 0 || !S_ISREG(fst.st_mode)) {
        return Result<std::optional<std::string>>::failure({"storage.not_regular", "storage.not_regular"});
    }
    if (fst.st_size < 0 || static_cast<uintmax_t>(fst.st_size) > static_cast<uintmax_t>(limit)) {
        return Result<std::optional<std::string>>::failure({"storage.too_large", "storage.too_large"});
    }

    std::string value;
    if (fst.st_size > 0) value.reserve(static_cast<size_t>(fst.st_size));
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(guard.fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            return Result<std::optional<std::string>>::failure({"storage.read_failed", "storage.read_failed"});
        }
        if (n == 0) break;
        if (static_cast<size_t>(n) > limit - value.size()) {
            return Result<std::optional<std::string>>::failure({"storage.too_large", "storage.too_large"});
        }
        value.append(buf, static_cast<size_t>(n));
    }
    return std::optional<std::string>{std::move(value)};
}
#else
struct HandleGuard {
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit HandleGuard(HANDLE h) : handle(h) {}
    ~HandleGuard() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
    HandleGuard(const HandleGuard &) = delete;
    HandleGuard &operator=(const HandleGuard &) = delete;
};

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

// Fail-closed Win32 regular-file reader: rejects reparse points (symlinks/junctions),
// directories, and non-disk handles, and enforces the explicit byte limit.
Result<std::optional<std::string>> read_regular_file_bounded(const std::string &path, size_t limit) {
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) {
        return Result<std::optional<std::string>>::failure({"storage.read_failed", "storage.read_failed"});
    }
    const DWORD attr = GetFileAttributesW(wpath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return std::optional<std::string>{};
        }
        return Result<std::optional<std::string>>::failure({"storage.read_failed", "storage.read_failed"});
    }
    if ((attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        return Result<std::optional<std::string>>::failure({"storage.not_regular", "storage.not_regular"});
    }
    const HandleGuard guard(CreateFileW(
        wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (guard.handle == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return std::optional<std::string>{};
        }
        return Result<std::optional<std::string>>::failure({"storage.read_failed", "storage.read_failed"});
    }
    if (GetFileType(guard.handle) != FILE_TYPE_DISK) {
        return Result<std::optional<std::string>>::failure({"storage.not_regular", "storage.not_regular"});
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(guard.handle, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        return Result<std::optional<std::string>>::failure({"storage.not_regular", "storage.not_regular"});
    }
    LARGE_INTEGER fsize{};
    if (!GetFileSizeEx(guard.handle, &fsize) || fsize.QuadPart < 0 ||
        static_cast<uint64_t>(fsize.QuadPart) > static_cast<uint64_t>(limit)) {
        return Result<std::optional<std::string>>::failure({"storage.too_large", "storage.too_large"});
    }
    std::string value;
    if (fsize.QuadPart > 0) value.reserve(static_cast<size_t>(fsize.QuadPart));
    char buf[4096];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(guard.handle, buf, static_cast<DWORD>(sizeof(buf)), &n, nullptr)) {
            return Result<std::optional<std::string>>::failure({"storage.read_failed", "storage.read_failed"});
        }
        if (n == 0) break;
        if (static_cast<size_t>(n) > limit - value.size()) {
            return Result<std::optional<std::string>>::failure({"storage.too_large", "storage.too_large"});
        }
        value.append(buf, static_cast<size_t>(n));
    }
    return std::optional<std::string>{std::move(value)};
}
#endif

}  // namespace

std::string FileStorage::path_for(const std::string &key) const {
    if (!application::is_safe_relative_storage_key(key)) return {};
    return root_ + "/" + key;
}

Result<std::optional<std::string>> FileStorage::load(const std::string &key) {
    return load_bounded(key, kMaxStorageFileBytes);
}

Result<std::optional<std::string>> FileStorage::load_bounded(const std::string &key,
                                                             size_t max_bytes) {
    const std::string path = path_for(key);
    if (path.empty()) {
        return Result<std::optional<std::string>>::failure({"storage.invalid_key", "storage.invalid_key"});
    }
    const size_t limit = std::min(max_bytes, kMaxStorageFileBytes);
    return read_regular_file_bounded(path, limit);
}

Result<void> FileStorage::save(const std::string &key, const std::string &value) {
    const std::string path = path_for(key);
    if (path.empty()) return Result<void>::failure({"storage.invalid_key", "storage.invalid_key"});
    std::lock_guard<std::mutex> lock(write_mutex_);
    const AtomicWriteErrorCode st = atomic_write_file_status(path, value, 0600);
    if (st != AtomicWriteErrorCode::Ok) {
        const char *code = atomic_write_error_code(st);
        return Result<void>::failure({code, code});
    }
    write_generation_.fetch_add(1, std::memory_order_release);
    return Result<void>{};
}

Result<void> FileStorage::remove(const std::string &key) {
    const std::string path = path_for(key);
    if (path.empty()) return Result<void>::failure({"storage.invalid_key", "storage.invalid_key"});
    std::lock_guard<std::mutex> lock(write_mutex_);
    if (!remove_file(path)) return Result<void>::failure({"storage.remove_failed", "storage.remove_failed"});
    write_generation_.fetch_add(1, std::memory_order_release);
    return Result<void>{};
}

std::string FileStorage::cache_path(const std::string &key) {
    if (!application::is_safe_relative_storage_key(key)) return {};
    return root_ + "/cache/" + key;
}

}  // namespace xs::storage
