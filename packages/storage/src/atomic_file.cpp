#include "atomic_file.hpp"

#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <stdexcept>
#include <string>

namespace xs::storage {

void ensure_parent_dirs(const std::string &path) {
    for (size_t i = 1; i < path.size(); i++)
        if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0700);
}

void atomic_write_file(const std::string &path, const std::string &contents, int mode) {
    ensure_parent_dirs(path);
    struct stat dst_st {};
    if (lstat(path.c_str(), &dst_st) == 0 && S_ISLNK(dst_st.st_mode)) {
        throw std::runtime_error("Refusing to overwrite symlink " + path);
    }

    std::string tmp = path + ".tmp";
    struct stat tmp_st {};
    if (lstat(tmp.c_str(), &tmp_st) == 0) {
        if (S_ISLNK(tmp_st.st_mode) || !S_ISREG(tmp_st.st_mode)) {
            throw std::runtime_error("Refusing unsafe temp path " + tmp);
        }
        if (unlink(tmp.c_str()) != 0 && errno != ENOENT) {
            throw std::runtime_error("Can't clear temp path " + tmp);
        }
    }

    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    int fd = open(tmp.c_str(), flags, mode);
    if (fd < 0) throw std::runtime_error("Can't write " + path);
    size_t off = 0;
    bool ok = true;
    while (off < contents.size()) {
        ssize_t n = write(fd, contents.data() + off, contents.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (n == 0) {
            ok = false;
            break;
        }
        off += static_cast<size_t>(n);
    }
    if (ok) ok = fsync(fd) == 0;
    close(fd);
    if (!ok) {
        unlink(tmp.c_str());
        throw std::runtime_error("Short write to " + path);
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        throw std::runtime_error("Can't replace " + path);
    }
}

bool remove_file(const std::string &path) {
    if (unlink(path.c_str()) == 0) return true;
    return errno == ENOENT;
}

}  // namespace xs::storage
