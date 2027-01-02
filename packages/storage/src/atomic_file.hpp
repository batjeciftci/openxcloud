// Atomic app-private file persistence: temp + fsync + rename, mode 0600.
#pragma once

#include <stdexcept>
#include <string>

namespace xs::storage {

enum class AtomicWriteErrorCode {
    Ok = 0,
    Enospc,
    Eacces,
    Enoent,
    Erofs,
    Eexist,
    Symlink,
    Io,
    Other,
};

class AtomicWriteError : public std::runtime_error {
public:
    AtomicWriteError(AtomicWriteErrorCode code, const char *what)
        : std::runtime_error(what), code_(code) {}
    AtomicWriteErrorCode code() const noexcept { return code_; }

private:
    AtomicWriteErrorCode code_;
};

// Maps a non-Ok AtomicWriteErrorCode to an allowlisted, path-free DomainError code.
const char *atomic_write_error_code(AtomicWriteErrorCode code) noexcept;
// Creates parent directories (0700) for `path`.
void ensure_parent_dirs(const std::string &path);
// Non-throwing atomic write (temp + fsync + rename, default mode 0600).
AtomicWriteErrorCode atomic_write_file_status(const std::string &path, const std::string &contents,
                                              int mode = 0600) noexcept;
// Writes `contents` atomically with the requested mode (default 0600); throws AtomicWriteError on failure.
void atomic_write_file(const std::string &path, const std::string &contents, int mode = 0600);
// Removes a file if present; returns false when unlink failed for a reason other than ENOENT.
bool remove_file(const std::string &path);

}  // namespace xs::storage
