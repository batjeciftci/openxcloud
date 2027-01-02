#include "atomic_file.hpp"

#include <cerrno>
#include <string>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace xs::storage {

const char *atomic_write_error_code(AtomicWriteErrorCode code) noexcept {
    switch (code) {
        case AtomicWriteErrorCode::Ok: return "";
        case AtomicWriteErrorCode::Enospc: return "storage.write_failed.enospc";
        case AtomicWriteErrorCode::Eacces: return "storage.write_failed.eacces";
        case AtomicWriteErrorCode::Enoent: return "storage.write_failed.enoent";
        case AtomicWriteErrorCode::Erofs: return "storage.write_failed.erofs";
        case AtomicWriteErrorCode::Eexist: return "storage.write_failed.eexist";
        case AtomicWriteErrorCode::Symlink: return "storage.write_failed.symlink";
        case AtomicWriteErrorCode::Io: return "storage.write_failed.io";
        case AtomicWriteErrorCode::Other: return "storage.write_failed";
    }
    return "storage.write_failed";
}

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

AtomicWriteErrorCode classify_win32_error(DWORD err, AtomicWriteErrorCode fallback) noexcept {
    switch (err) {
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL:
            return AtomicWriteErrorCode::Enospc;
        case ERROR_ACCESS_DENIED:
        case ERROR_SHARING_VIOLATION:
        case ERROR_LOCK_VIOLATION:
            return AtomicWriteErrorCode::Eacces;
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_DIRECTORY:
            return AtomicWriteErrorCode::Enoent;
        case ERROR_WRITE_PROTECT:
            return AtomicWriteErrorCode::Erofs;
        case ERROR_FILE_EXISTS:
        case ERROR_ALREADY_EXISTS:
            return AtomicWriteErrorCode::Eexist;
        case ERROR_IO_DEVICE:
        case ERROR_CRC:
        case ERROR_WRITE_FAULT:
            return AtomicWriteErrorCode::Io;
        default:
            return fallback;
    }
}

}  // namespace

void ensure_parent_dirs(const std::string &path) {
    for (size_t i = 1; i < path.size(); ++i) {
        if (!is_path_sep(path[i])) continue;
        if (i == 2 && path[1] == ':') continue;
        const std::wstring wdir = utf8_to_wide(path.substr(0, i));
        if (!wdir.empty()) (void)CreateDirectoryW(wdir.c_str(), nullptr);
    }
}

AtomicWriteErrorCode atomic_write_file_status(const std::string &path, const std::string &contents,
                                              int mode) noexcept {
    (void)mode;
    ensure_parent_dirs(path);
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) return AtomicWriteErrorCode::Enoent;

    const DWORD dst_attr = GetFileAttributesW(wpath.c_str());
    if (dst_attr != INVALID_FILE_ATTRIBUTES &&
        (dst_attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        return AtomicWriteErrorCode::Symlink;
    }

    const std::string tmp = path + ".tmp";
    const std::wstring wtmp = utf8_to_wide(tmp);
    if (wtmp.empty()) return AtomicWriteErrorCode::Enoent;

    const DWORD tmp_attr = GetFileAttributesW(wtmp.c_str());
    if (tmp_attr != INVALID_FILE_ATTRIBUTES) {
        if ((tmp_attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
            return AtomicWriteErrorCode::Symlink;
        }
        if (!DeleteFileW(wtmp.c_str())) {
            const DWORD err = GetLastError();
            if (err != ERROR_FILE_NOT_FOUND) {
                return classify_win32_error(err, AtomicWriteErrorCode::Other);
            }
        }
    }

    HANDLE h = CreateFileW(wtmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return classify_win32_error(GetLastError(), AtomicWriteErrorCode::Other);
    }

    size_t off = 0;
    bool ok = true;
    DWORD io_err = ERROR_SUCCESS;
    while (off < contents.size()) {
        const size_t chunk = (contents.size() - off) > (1u << 20) ? (1u << 20) : (contents.size() - off);
        DWORD written = 0;
        if (!WriteFile(h, contents.data() + off, static_cast<DWORD>(chunk), &written, nullptr)) {
            io_err = GetLastError();
            ok = false;
            break;
        }
        if (written == 0) {
            ok = false;
            break;
        }
        off += static_cast<size_t>(written);
    }
    if (ok && FlushFileBuffers(h) == 0) {
        io_err = GetLastError();
        ok = false;
    }
    CloseHandle(h);
    if (!ok) {
        (void)DeleteFileW(wtmp.c_str());
        return io_err != ERROR_SUCCESS ? classify_win32_error(io_err, AtomicWriteErrorCode::Io)
                                       : AtomicWriteErrorCode::Io;
    }
    if (!MoveFileExW(wtmp.c_str(), wpath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD err = GetLastError();
        (void)DeleteFileW(wtmp.c_str());
        return classify_win32_error(err, AtomicWriteErrorCode::Io);
    }
    return AtomicWriteErrorCode::Ok;
}

bool remove_file(const std::string &path) {
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) return false;
    if (DeleteFileW(wpath.c_str()) != 0) return true;
    const DWORD err = GetLastError();
    return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
}
#else
namespace {

AtomicWriteErrorCode classify_posix_error(int err, AtomicWriteErrorCode fallback) noexcept {
    switch (err) {
        case ENOSPC:
#ifdef EDQUOT
        case EDQUOT:
#endif
            return AtomicWriteErrorCode::Enospc;
        case EACCES:
        case EPERM:
            return AtomicWriteErrorCode::Eacces;
        case ENOENT:
        case ENOTDIR:
            return AtomicWriteErrorCode::Enoent;
        case EROFS:
            return AtomicWriteErrorCode::Erofs;
        case EEXIST:
            return AtomicWriteErrorCode::Eexist;
        case ELOOP:
            return AtomicWriteErrorCode::Symlink;
        case EIO:
            return AtomicWriteErrorCode::Io;
        default:
            return fallback;
    }
}

}  // namespace

void ensure_parent_dirs(const std::string &path) {
    for (size_t i = 1; i < path.size(); i++)
        if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0700);
}

AtomicWriteErrorCode atomic_write_file_status(const std::string &path, const std::string &contents,
                                              int mode) noexcept {
    ensure_parent_dirs(path);
    struct stat dst_st {};
    if (lstat(path.c_str(), &dst_st) == 0 && (S_ISLNK(dst_st.st_mode) || !S_ISREG(dst_st.st_mode))) {
        return AtomicWriteErrorCode::Symlink;
    }

    const std::string tmp = path + ".tmp";
    struct stat tmp_st {};
    if (lstat(tmp.c_str(), &tmp_st) == 0) {
        if (S_ISLNK(tmp_st.st_mode) || !S_ISREG(tmp_st.st_mode)) {
            return AtomicWriteErrorCode::Symlink;
        }
        if (unlink(tmp.c_str()) != 0 && errno != ENOENT) {
            return classify_posix_error(errno, AtomicWriteErrorCode::Other);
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
    if (fd < 0) {
        return classify_posix_error(errno, AtomicWriteErrorCode::Other);
    }
    size_t off = 0;
    bool ok = true;
    int io_err = 0;
    while (off < contents.size()) {
        ssize_t n = write(fd, contents.data() + off, contents.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            io_err = errno;
            ok = false;
            break;
        }
        if (n == 0) {
            ok = false;
            break;
        }
        off += static_cast<size_t>(n);
    }
    if (ok && fsync(fd) != 0) {
        io_err = errno;
        ok = false;
    }
    close(fd);
    if (!ok) {
        unlink(tmp.c_str());
        return io_err != 0 ? classify_posix_error(io_err, AtomicWriteErrorCode::Io)
                           : AtomicWriteErrorCode::Io;
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        const int err = errno;
        unlink(tmp.c_str());
        return classify_posix_error(err, AtomicWriteErrorCode::Io);
    }
    return AtomicWriteErrorCode::Ok;
}

bool remove_file(const std::string &path) {
    if (unlink(path.c_str()) == 0) return true;
    return errno == ENOENT;
}
#endif

void atomic_write_file(const std::string &path, const std::string &contents, int mode) {
    const AtomicWriteErrorCode status = atomic_write_file_status(path, contents, mode);
    if (status != AtomicWriteErrorCode::Ok) {
        throw AtomicWriteError(status, atomic_write_error_code(status));
    }
}

}  // namespace xs::storage
