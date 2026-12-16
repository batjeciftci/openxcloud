// Atomic app-private file persistence: temp + fsync + rename, mode 0600.
#pragma once

#include <string>

namespace xs::storage {

// Creates parent directories (0700) for `path`.
void ensure_parent_dirs(const std::string &path);
// Writes `contents` atomically with the requested mode (default 0600).
void atomic_write_file(const std::string &path, const std::string &contents, int mode = 0600);
// Removes a file if present; returns false when unlink failed for a reason other than ENOENT.
bool remove_file(const std::string &path);

}  // namespace xs::storage
