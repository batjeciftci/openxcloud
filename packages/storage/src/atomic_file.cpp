#include "atomic_file.hpp"

#include <cerrno>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace xs::storage {

#if defined(_WIN32)
namespace {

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

bool is_path_sep(char c) { return c == '/' || c == '\\'; }

}  // namespace

void ensure_parent_dirs(const std::string &path) {
    for (size_t i = 1; i < path.size(); ++i) {
        if (!is_path_sep(path[i])) continue;
        if (i == 2 && path[1] == ':') continue;
        const std::wstring wdir = utf8_to_wide(path.substr(0, i));
        if (!wdir.empty()) (void)CreateDirectoryW(wdir.c_str(), nullptr);
    }
}

void atomic_write_file(const std::string &path, const std::string &contents, int mode) {
    (void)mode;
    ensure_parent_dirs(path);
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) throw std::runtime_error("Invalid path " + path);

    const DWORD dst_attr = GetFileAttributesW(wpath.c_str());
    if (dst_attr != INVALID_FILE_ATTRIBUTES &&
        (dst_attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        throw std::runtime_error("Refusing to overwrite unsafe path " + path);
    }

    const std::string tmp = path + ".tmp";
    const std::wstring wtmp = utf8_to_wide(tmp);
    if (wtmp.empty()) throw std::runtime_error("Invalid temp path " + tmp);

    const DWORD tmp_attr = GetFileAttributesW(wtmp.c_str());
    if (tmp_attr != INVALID_FILE_ATTRIBUTES) {
        if ((tmp_attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
            throw std::runtime_error("Refusing unsafe temp path " + tmp);
        }
        if (!DeleteFileW(wtmp.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
            throw std::runtime_error("Can't clear temp path " + tmp);
        }
    }

    HANDLE h = CreateFileW(wtmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) throw std::runtime_error("Can't write " + path);

    size_t off = 0;
    bool ok = true;
    while (off < contents.size()) {
        const size_t chunk = (contents.size() - off) > (1u << 20) ? (1u << 20) : (contents.size() - off);
        DWORD written = 0;
        if (!WriteFile(h, contents.data() + off, static_cast<DWORD>(chunk), &written, nullptr) ||
            written == 0) {
            ok = false;
            break;
        }
        off += static_cast<size_t>(written);
    }
    if (ok) ok = (FlushFileBuffers(h) != 0);
    CloseHandle(h);
    if (!ok) {
        (void)DeleteFileW(wtmp.c_str());
        throw std::runtime_error("Short write to " + path);
    }
    if (!MoveFileExW(wtmp.c_str(), wpath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        (void)DeleteFileW(wtmp.c_str());
        throw std::runtime_error("Can't replace " + path);
    }
}

bool remove_file(const std::string &path) {
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) return false;
    if (DeleteFileW(wpath.c_str()) != 0) return true;
    const DWORD err = GetLastError();
    return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
}
#else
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
#endif

}  // namespace xs::storage
