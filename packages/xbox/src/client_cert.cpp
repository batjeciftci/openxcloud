#include "client_cert.hpp"

#include <cerrno>
#include <string_view>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace xs::http {
namespace {

enum class ReadStatus { Missing, Invalid, Ok };

#if defined(_WIN32)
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

ReadStatus read_regular_file_bounded(const std::string &path, std::string *out) {
    const std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty()) return ReadStatus::Invalid;
    const DWORD attr = GetFileAttributesW(wpath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        const DWORD err = GetLastError();
        return (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
                   ? ReadStatus::Missing
                   : ReadStatus::Invalid;
    }
    if ((attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        return ReadStatus::Invalid;
    }
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return ReadStatus::Invalid;
    if (GetFileType(h) != FILE_TYPE_DISK) {
        CloseHandle(h);
        return ReadStatus::Invalid;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER fsize{};
    if (!GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0 ||
        !GetFileSizeEx(h, &fsize) || fsize.QuadPart <= 0 ||
        static_cast<unsigned long long>(fsize.QuadPart) > kMaxClientCertFileBytes) {
        CloseHandle(h);
        return ReadStatus::Invalid;
    }
    std::string content;
    content.reserve(static_cast<size_t>(fsize.QuadPart));
    char buf[4096];
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(h, buf, static_cast<DWORD>(sizeof(buf)), &n, nullptr)) {
            CloseHandle(h);
            return ReadStatus::Invalid;
        }
        if (n == 0) break;
        if (content.size() + static_cast<size_t>(n) > kMaxClientCertFileBytes) {
            CloseHandle(h);
            return ReadStatus::Invalid;
        }
        content.append(buf, static_cast<size_t>(n));
    }
    CloseHandle(h);
    if (content.empty()) return ReadStatus::Invalid;
    *out = std::move(content);
    return ReadStatus::Ok;
}
#else
ReadStatus read_regular_file_bounded(const std::string &path, std::string *out) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0) {
        return errno == ENOENT || errno == ENOTDIR ? ReadStatus::Missing : ReadStatus::Invalid;
    }
    if (!S_ISREG(st.st_mode) || st.st_size <= 0) return ReadStatus::Invalid;
    if (static_cast<unsigned long long>(st.st_size) > kMaxClientCertFileBytes)
        return ReadStatus::Invalid;

    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(path.c_str(), flags);
    if (fd < 0) return ReadStatus::Invalid;

    struct stat fst {};
    if (::fstat(fd, &fst) != 0 || !S_ISREG(fst.st_mode) || fst.st_size <= 0 ||
        static_cast<unsigned long long>(fst.st_size) > kMaxClientCertFileBytes) {
        ::close(fd);
        return ReadStatus::Invalid;
    }

    std::string content;
    content.reserve(static_cast<size_t>(fst.st_size));
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            return ReadStatus::Invalid;
        }
        if (n == 0) break;
        if (content.size() + static_cast<size_t>(n) > kMaxClientCertFileBytes) {
            ::close(fd);
            return ReadStatus::Invalid;
        }
        content.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    if (content.empty()) return ReadStatus::Invalid;
    *out = std::move(content);
    return ReadStatus::Ok;
}
#endif

bool has_ordered_pem_markers(const std::string &content, std::string_view begin,
                             std::string_view end) {
    const size_t begin_pos = content.find(begin);
    if (begin_pos == std::string::npos) return false;
    return content.find(end, begin_pos + begin.size()) != std::string::npos;
}

bool has_pem_certificate_marker(const std::string &content) {
    return has_ordered_pem_markers(content, "-----BEGIN CERTIFICATE-----",
                                   "-----END CERTIFICATE-----");
}

bool is_encrypted_pem_private_key(const std::string &content) {
    if (content.find("-----BEGIN ENCRYPTED PRIVATE KEY-----") != std::string::npos) return true;
    if (content.find("Proc-Type: 4,ENCRYPTED") != std::string::npos) return true;
    size_t pos = 0;
    while ((pos = content.find("Proc-Type:", pos)) != std::string::npos) {
        const size_t line_end = content.find('\n', pos);
        const std::string_view line(content.data() + pos,
                                    (line_end == std::string::npos ? content.size() : line_end) - pos);
        if (line.find("ENCRYPTED") != std::string_view::npos) return true;
        if (line_end == std::string::npos) break;
        pos = line_end + 1;
    }
    return false;
}

bool has_pem_private_key_marker(const std::string &content) {
    if (is_encrypted_pem_private_key(content)) return false;
    const size_t begin = content.find("-----BEGIN ");
    if (begin == std::string::npos) return false;
    const size_t begin_key = content.find("PRIVATE KEY-----", begin + 11);
    if (begin_key == std::string::npos) return false;
    const size_t end = content.find("-----END ", begin_key + 15);
    if (end == std::string::npos) return false;
    return content.find("PRIVATE KEY-----", end + 9) != std::string::npos;
}

}  // namespace

ClientCertLookup load_client_cert_from_dir(const std::string &conf_dir) {
    ClientCertLookup result;
    if (conf_dir.empty()) return result;

    const std::string cert_path = conf_dir + "/samsung_mtls.pem";
    const std::string key_path = conf_dir + "/samsung_mtls.key";
    std::string cert_content;
    std::string key_content;
    const ReadStatus cert_read = read_regular_file_bounded(cert_path, &cert_content);
    const ReadStatus key_read = read_regular_file_bounded(key_path, &key_content);

    if (cert_read == ReadStatus::Missing && key_read == ReadStatus::Missing) {
        result.status = ClientCertStatus::Absent;
        return result;
    }
    if (cert_read == ReadStatus::Missing || key_read == ReadStatus::Missing) {
        result.status = ClientCertStatus::Incomplete;
        return result;
    }
    if (cert_read != ReadStatus::Ok || key_read != ReadStatus::Ok ||
        !has_pem_certificate_marker(cert_content) ||
        !has_pem_private_key_marker(key_content)) {
        result.status = ClientCertStatus::Invalid;
        return result;
    }
    result.status = ClientCertStatus::Valid;
    result.config.cert_path = cert_path;
    result.config.key_path = key_path;
    return result;
}

}  // namespace xs::http
