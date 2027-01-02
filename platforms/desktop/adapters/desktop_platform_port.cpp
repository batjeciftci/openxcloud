#include "adapters/desktop_platform_port.hpp"

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <shellapi.h>
#include <winreg.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <net/if.h>
#include <net/if_media.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <unistd.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <SDL2/SDL.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

#include "adapters/desktop_platform_info.hpp"
#include "adapters/desktop_video_upscaler_policy.hpp"
#include "ports/log_port.hpp"

#if !defined(_WIN32)
extern char **environ;
#endif

namespace xs::desktop {

namespace {

#if defined(_WIN32)

std::wstring utf8_to_wide(std::string_view utf8) {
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

std::string wide_to_utf8(const wchar_t *wide) {
    if (!wide || wide[0] == L'\0') return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr) <= 0) {
        return {};
    }
    return out;
}

std::string read_hklm_string(const wchar_t *subkey, const wchar_t *value_name) {
    wchar_t buf[256] = {};
    DWORD bytes = sizeof(buf);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, subkey, value_name, RRF_RT_REG_SZ, nullptr, buf, &bytes) !=
        ERROR_SUCCESS) {
        return {};
    }
    buf[(sizeof(buf) / sizeof(buf[0])) - 1] = L'\0';
    return wide_to_utf8(buf);
}

std::string probe_windows_release() {
    using RtlGetVersionFn = LONG(WINAPI *)(OSVERSIONINFOW *);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        auto fn = reinterpret_cast<RtlGetVersionFn>(
            reinterpret_cast<void *>(GetProcAddress(ntdll, "RtlGetVersion")));
        if (fn) {
            OSVERSIONINFOW vi{};
            vi.dwOSVersionInfoSize = sizeof(vi);
            if (fn(&vi) == 0 && vi.dwMajorVersion > 0) {
                if (vi.dwMajorVersion == 10 && vi.dwBuildNumber >= 22000) {
                    return "Windows 11 (Build " + std::to_string(vi.dwBuildNumber) + ")";
                }
                if (vi.dwMajorVersion == 10) {
                    return "Windows 10 (Build " + std::to_string(vi.dwBuildNumber) + ")";
                }
                return "Windows " + std::to_string(vi.dwMajorVersion) + "." +
                       std::to_string(vi.dwMinorVersion) + " (Build " +
                       std::to_string(vi.dwBuildNumber) + ")";
            }
        }
    }
    return "Windows Desktop";
}

LinkHint probe_windows_link_hint() {
    ULONG buf_len = 16384;
    std::vector<uint8_t> buf(buf_len);
    const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG rc = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr,
                                    reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()), &buf_len);
    if (rc == ERROR_BUFFER_OVERFLOW && buf_len > 0 && buf_len <= 1024u * 1024u) {
        buf.resize(buf_len);
        rc = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr,
                                  reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data()), &buf_len);
    }
    if (rc != NO_ERROR) return LinkHint::Unknown;

    bool wired_up = false;
    bool wireless_up = false;
    for (const IP_ADAPTER_ADDRESSES *cur =
             reinterpret_cast<const IP_ADAPTER_ADDRESSES *>(buf.data());
         cur != nullptr; cur = cur->Next) {
        if (cur->OperStatus != IfOperStatusUp) continue;
        if (cur->IfType == IF_TYPE_SOFTWARE_LOOPBACK || cur->IfType == IF_TYPE_TUNNEL) continue;
        if (cur->IfType == IF_TYPE_IEEE80211) {
            wireless_up = true;
        } else if (cur->IfType == IF_TYPE_ETHERNET_CSMACD) {
            wired_up = true;
        }
    }
    return classify_desktop_link_hint(wired_up, wireless_up);
}

#elif defined(__APPLE__)

std::string read_sysctl_string(const char *name) {
    size_t len = 0;
    if (::sysctlbyname(name, nullptr, &len, nullptr, 0) != 0 || len == 0 || len > 512) return {};
    std::string out(len, '\0');
    if (::sysctlbyname(name, out.data(), &len, nullptr, 0) != 0) return {};
    while (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

LinkHint probe_macos_link_hint() {
    struct ifaddrs *ifap = nullptr;
    if (::getifaddrs(&ifap) != 0 || !ifap) return LinkHint::Unknown;
    const int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    bool wired_up = false;
    bool wireless_up = false;
    if (sock >= 0) {
        for (const struct ifaddrs *cur = ifap; cur != nullptr; cur = cur->ifa_next) {
            if (!cur->ifa_name || !cur->ifa_addr) continue;
            const int family = cur->ifa_addr->sa_family;
            if (family != AF_INET && family != AF_INET6) continue;
            if ((cur->ifa_flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) continue;
            if ((cur->ifa_flags & IFF_LOOPBACK) != 0) continue;
            if (is_virtual_net_interface(cur->ifa_name)) continue;

            struct ifmediareq ifmr {};
            std::strncpy(ifmr.ifm_name, cur->ifa_name, sizeof(ifmr.ifm_name) - 1);
            if (::ioctl(sock, SIOCGIFMEDIA, &ifmr) == 0 && (ifmr.ifm_status & IFM_ACTIVE) != 0) {
                const int mtype = IFM_TYPE(ifmr.ifm_active);
                if (mtype == IFM_IEEE80211) {
                    wireless_up = true;
                } else if (mtype == IFM_ETHER) {
                    wired_up = true;
                }
            }
        }
        ::close(sock);
    }
    ::freeifaddrs(ifap);
    return classify_desktop_link_hint(wired_up, wireless_up);
}

#else

std::string read_small_text_file(const char *path, size_t max_bytes = 4096) {
    int fd = ::open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return {};
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return {};
    }
    std::string out;
    char buf[512];
    while (out.size() < max_bytes) {
        const size_t want = std::min(sizeof(buf), max_bytes - out.size());
        const ssize_t n = ::read(fd, buf, want);
        if (n <= 0) break;
        out.append(buf, static_cast<size_t>(n));
    }
    ::close(fd);
    return out;
}

LinkHint probe_linux_link_hint() {
    DIR *dir = ::opendir("/sys/class/net");
    if (!dir) return LinkHint::Unknown;
    bool wired_up = false;
    bool wireless_up = false;
    while (struct dirent *ent = ::readdir(dir)) {
        const std::string name(ent->d_name);
        if (name == "." || name == ".." || is_virtual_net_interface(name)) continue;
        const std::string base = "/sys/class/net/" + name;
        const std::string state = read_small_text_file((base + "/operstate").c_str(), 64);
        if (state.rfind("up", 0) != 0) continue;
        struct stat wst {};
        const std::string wireless_path = base + "/wireless";
        if (::stat(wireless_path.c_str(), &wst) == 0 && S_ISDIR(wst.st_mode)) {
            wireless_up = true;
        } else {
            const std::string type = read_small_text_file((base + "/type").c_str(), 32);
            if (type.rfind("1", 0) == 0) wired_up = true;
        }
    }
    ::closedir(dir);
    return classify_desktop_link_hint(wired_up, wireless_up);
}

std::string resolve_executable_on_path(std::string_view exe_name) {
    const char *path_raw = std::getenv("PATH");
    const std::string_view path_sv = path_raw ? std::string_view(path_raw) : std::string_view{};
    for (const std::string &candidate : path_search_candidates(exe_name, path_sv)) {
        struct stat st {};
        if (::stat(candidate.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
            ::access(candidate.c_str(), X_OK) == 0) {
            return candidate;
        }
    }
    return {};
}

#endif

}  // namespace

DesktopPlatformPort::DesktopPlatformPort() : caps_(desktop_capabilities()) {
#if defined(_WIN32)
    const std::string vendor =
        read_hklm_string(L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemManufacturer");
    const std::string product =
        read_hklm_string(L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemProductName");
    release_ = probe_windows_release();
    device_model_ = format_desktop_device_model(vendor, product, release_, "Windows Desktop");
#elif defined(__APPLE__)
    const std::string model = read_sysctl_string("hw.model");
    const std::string os_ver = read_sysctl_string("kern.osproductversion");
    release_ = os_ver.empty() ? "macOS" : ("macOS " + os_ver);
    device_model_ = format_desktop_device_model("Apple", model, release_, "macOS Desktop");
#else
    const std::string vendor = read_small_text_file("/sys/devices/virtual/dmi/id/sys_vendor", 256);
    const std::string product = read_small_text_file("/sys/devices/virtual/dmi/id/product_name", 256);
    const std::string os_release = read_small_text_file("/etc/os-release", 4096);
    const std::string pretty = parse_os_release_pretty_name(os_release);
    device_model_ = format_desktop_device_model(vendor, product, pretty, "Linux Desktop");
    release_ = !pretty.empty() ? pretty : "Linux Desktop";
#endif
}

bool DesktopPlatformPort::is_wifi() const { return link_hint() == LinkHint::Wifi; }

bool DesktopPlatformPort::video_upscaling_requires_restart(int target_mode) const {
    return desktop_video_upscaling_requires_restart(current_desktop_os(), target_mode,
                                                    active_renderer_name_);
}

bool DesktopPlatformPort::open_url(const std::string &url) {
    if (!is_valid_https_url(url)) {
        LOGW("main", "Refused to open non-HTTPS or malformed URL");
        return false;
    }

#if defined(_WIN32)
    const std::wstring wurl = utf8_to_wide(url);
    if (wurl.empty()) return false;
    HINSTANCE res = ShellExecuteW(nullptr, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    const bool ok = reinterpret_cast<intptr_t>(res) > 32;
    if (!ok) {
        LOGW("main", "open_url ShellExecuteW failed (code=%lld)",
             static_cast<long long>(reinterpret_cast<intptr_t>(res)));
    }
    return ok;
#elif defined(__APPLE__)
    std::string open_bin = "/usr/bin/open";
    std::string url_copy = url;
    char *argv[] = {open_bin.data(), url_copy.data(), nullptr};

    posix_spawn_file_actions_t actions;
    if (::posix_spawn_file_actions_init(&actions) != 0) return false;
    ::posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDWR, 0);
    ::posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_RDWR, 0);
    ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_RDWR, 0);

    posix_spawnattr_t attr;
    if (::posix_spawnattr_init(&attr) != 0) {
        ::posix_spawn_file_actions_destroy(&actions);
        return false;
    }
    ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);

    pid_t pid = -1;
    const int spawn_rc = ::posix_spawn(&pid, open_bin.c_str(), &actions, &attr, argv, environ);
    ::posix_spawnattr_destroy(&attr);
    ::posix_spawn_file_actions_destroy(&actions);
    if (spawn_rc != 0 || pid <= 0) {
        LOGW("main", "open_url posix_spawn(/usr/bin/open) failed (rc=%d)", spawn_rc);
        return false;
    }
    int status = 0;
    pid_t waited = -1;
    do {
        waited = ::waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    return waited == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
#else
    // Prepare executable path, argv, sanitized envp, and O_CLOEXEC error pipe strictly
    // BEFORE fork() so the post-fork child executes only async-signal-safe syscalls.
    std::string xdg_path = resolve_executable_on_path("xdg-open");
    if (xdg_path.empty()) {
        LOGW("main", "open_url failed: xdg-open not found on PATH");
        return false;
    }

    std::string url_copy = url;
    char *argv[] = {xdg_path.data(), url_copy.data(), nullptr};

    std::vector<std::string> parent_env;
    if (environ) {
        for (char **ep = environ; *ep != nullptr; ++ep) {
            parent_env.emplace_back(*ep);
        }
    }
    std::vector<std::string> child_env = build_sanitized_child_env(parent_env);
    std::vector<char *> child_envp;
    child_envp.reserve(child_env.size() + 1u);
    for (std::string &entry : child_env) {
        child_envp.push_back(entry.data());
    }
    child_envp.push_back(nullptr);

    long open_max = ::sysconf(_SC_OPEN_MAX);
    if (open_max < 64) open_max = 1024;
    if (open_max > 65536) open_max = 65536;
    const int max_fd = static_cast<int>(open_max);

    int err_pipe[2] = {-1, -1};
    if (::pipe2(err_pipe, O_CLOEXEC) != 0) {
        LOGW("main", "open_url failed: pipe2 error (%d)", errno);
        return false;
    }
    // Ensure both pipe ends live above STDERR_FILENO so redirecting stdio to /dev/null
    // and close_range(3, ...) in the grandchild can never overwrite err_pipe[1] or close stderr.
    for (int i = 0; i < 2; ++i) {
        if (err_pipe[i] <= STDERR_FILENO) {
            const int relocated = ::fcntl(err_pipe[i], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
            if (relocated < 0) {
                LOGW("main", "open_url failed: fcntl(F_DUPFD_CLOEXEC) error (%d)", errno);
                ::close(err_pipe[0]);
                ::close(err_pipe[1]);
                return false;
            }
            ::close(err_pipe[i]);
            err_pipe[i] = relocated;
        }
    }

    // Double-fork + execve(xdg_path, ...) without shell invocation, heap allocs, FD leaks,
    // AppImage LD_LIBRARY_PATH poisoning, or zombie accumulation.
    const pid_t first = ::fork();
    if (first < 0) {
        ::close(err_pipe[0]);
        ::close(err_pipe[1]);
        return false;
    }
    if (first == 0) {
        ::close(err_pipe[0]);
        const pid_t second = ::fork();
        if (second < 0) {
            const int fork_err = errno != 0 ? errno : EAGAIN;
            const ssize_t ignored = ::write(err_pipe[1], &fork_err, sizeof(fork_err));
            (void)ignored;
            ::close(err_pipe[1]);
            _exit(127);
        }
        if (second > 0) _exit(0);

        const int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            if (::dup2(devnull, STDIN_FILENO) < 0) {}
            if (::dup2(devnull, STDOUT_FILENO) < 0) {}
            if (::dup2(devnull, STDERR_FILENO) < 0) {}
            if (devnull > STDERR_FILENO && devnull != err_pipe[1]) ::close(devnull);
        }

        // Close all inherited FDs >= 3 except the O_CLOEXEC error pipe write end.
        bool closed_via_range = false;
#if defined(__linux__) && defined(SYS_close_range)
        closed_via_range = true;
        if (err_pipe[1] > 3) {
            if (::syscall(SYS_close_range, 3u, static_cast<unsigned int>(err_pipe[1] - 1), 0u) != 0) {
                closed_via_range = false;
            }
        }
        if (closed_via_range) {
            if (::syscall(SYS_close_range, static_cast<unsigned int>(err_pipe[1] + 1), ~0u, 0u) != 0) {
                closed_via_range = false;
            }
        }
#endif
        if (!closed_via_range) {
            for (int fd = 3; fd < max_fd; ++fd) {
                if (fd != err_pipe[1]) ::close(fd);
            }
        }

        ::execve(xdg_path.c_str(), argv, child_envp.data());
        const int exec_err = errno != 0 ? errno : ENOENT;
        const ssize_t ignored = ::write(err_pipe[1], &exec_err, sizeof(exec_err));
        (void)ignored;
        ::close(err_pipe[1]);
        _exit(127);
    }

    ::close(err_pipe[1]);
    int status = 0;
    pid_t waited = -1;
    do {
        waited = ::waitpid(first, &status, 0);
    } while (waited < 0 && errno == EINTR);

    int child_errno = 0;
    ssize_t nread = -1;
    do {
        nread = ::read(err_pipe[0], &child_errno, sizeof(child_errno));
    } while (nread < 0 && errno == EINTR);
    ::close(err_pipe[0]);

    if (nread > 0) {
        LOGW("main", "open_url execve(xdg-open) failed (errno=%d)", child_errno);
        return false;
    }
    return waited == first && WIFEXITED(status) && WEXITSTATUS(status) == 0 && nread == 0;
#endif
}

bool DesktopPlatformPort::copy_to_clipboard(const std::string &text) {
    return SDL_SetClipboardText(text.c_str()) == 0;
}

UiAction DesktopPlatformPort::map_key(int scancode, int keycode) const {
    return map_desktop_key(scancode, keycode);
}

uint16_t DesktopPlatformPort::map_stream_pad_key(int scancode, int keycode) const {
    return map_desktop_stream_pad_key(scancode, keycode);
}

bool DesktopPlatformPort::is_stream_menu_key(int scancode, int keycode) const {
    return is_desktop_stream_menu_key(scancode, keycode);
}

std::string DesktopPlatformPort::system_locale() const {
#if defined(_WIN32)
    wchar_t loc[LOCALE_NAME_MAX_LENGTH] = {};
    if (GetUserDefaultLocaleName(loc, LOCALE_NAME_MAX_LENGTH) > 0) {
        const std::string utf8 = wide_to_utf8(loc);
        if (!utf8.empty()) return parse_locale_env(utf8);
    }
    return "en-US";
#elif defined(__APPLE__)
    CFArrayRef langs = CFLocaleCopyPreferredLanguages();
    if (langs) {
        std::string result;
        if (CFArrayGetCount(langs) > 0) {
            const void *first = CFArrayGetValueAtIndex(langs, 0);
            if (first && CFGetTypeID(first) == CFStringGetTypeID()) {
                char buf[128] = {};
                if (CFStringGetCString(static_cast<CFStringRef>(first), buf, sizeof(buf),
                                       kCFStringEncodingUTF8)) {
                    result = parse_locale_env(buf);
                }
            }
        }
        CFRelease(langs);
        if (!result.empty()) return result;
    }
    if (const char *lang = std::getenv("LANG"); lang && lang[0] != '\0') {
        return parse_locale_env(lang);
    }
    return "en-US";
#else
    for (const char *var : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        if (const char *val = std::getenv(var); val && val[0] != '\0') {
            const std::string parsed = parse_locale_env(val);
            if (parsed != "en-US" || std::string_view(val).rfind("en", 0) == 0) return parsed;
        }
    }
    return "en-US";
#endif
}

int DesktopPlatformPort::tz_offset_minutes() const {
#if defined(_WIN32)
    TIME_ZONE_INFORMATION tzi{};
    const DWORD mode = GetTimeZoneInformation(&tzi);
    LONG bias = tzi.Bias;
    if (mode == TIME_ZONE_ID_DAYLIGHT) {
        bias += tzi.DaylightBias;
    } else if (mode == TIME_ZONE_ID_STANDARD) {
        bias += tzi.StandardBias;
    }
    // Windows Bias satisfies UTC = local + bias, so local - UTC = -bias.
    return static_cast<int>(-bias);
#else
    const time_t now = std::time(nullptr);
    tm t{};
    localtime_r(&now, &t);
    return static_cast<int>(t.tm_gmtoff / 60);
#endif
}

LinkHint DesktopPlatformPort::link_hint() const {
#if defined(_WIN32)
    return probe_windows_link_hint();
#elif defined(__APPLE__)
    return probe_macos_link_hint();
#else
    return probe_linux_link_hint();
#endif
}

int DesktopPlatformPort::receive_buffer_kib() const {
    static const int cached_kib = []() -> int {
        constexpr int kWantBytes = 2 * 1024 * 1024;
#if defined(_WIN32)
        WSADATA wsa{};
        const bool wsa_ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
        SOCKET fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd == INVALID_SOCKET) {
            if (wsa_ok) WSACleanup();
            LOGW("net", "Desktop UDP receive buffer probe: socket() failed");
            return 0;
        }
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF,
                           reinterpret_cast<const char *>(&kWantBytes), sizeof(kWantBytes));
        int effective = 0;
        int len = sizeof(effective);
        int effective_kib = 0;
        if (::getsockopt(fd, SOL_SOCKET, SO_RCVBUF,
                         reinterpret_cast<char *>(&effective), &len) == 0 &&
            effective > 0) {
            effective_kib = effective / 1024;
        }
        ::closesocket(fd);
        if (wsa_ok) WSACleanup();
#elif defined(__APPLE__)
        int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) {
            LOGW("net", "Desktop UDP receive buffer probe: socket() failed");
            return 0;
        }
        (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &kWantBytes, sizeof(kWantBytes));
        int effective = 0;
        socklen_t len = sizeof(effective);
        int effective_kib = 0;
        if (::getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &effective, &len) == 0 && effective > 0) {
            effective_kib = effective / 1024;
        }
        ::close(fd);
#else
        int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0) fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) {
            LOGW("net", "Desktop UDP receive buffer probe: socket() failed");
            return 0;
        }
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &kWantBytes, sizeof(kWantBytes));
        int effective = 0;
        socklen_t len = sizeof(effective);
        int effective_kib = 0;
        if (::getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &effective, &len) == 0 && effective > 0) {
            effective_kib = effective / 1024;
        }
        ::close(fd);
#endif
        LOGI("net", "Desktop UDP receive buffer probe: requested %d KiB, effective %d KiB",
             kWantBytes / 1024, effective_kib);
        return effective_kib;
    }();
    return cached_kib;
}

bool execute_desktop_self_restart(const std::vector<std::string> &orig_argv) {
#if defined(_WIN32)
    std::wstring exe_w(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, exe_w.data(), static_cast<DWORD>(exe_w.size()));
        if (len == 0) return false;
        if (len < exe_w.size() - 1) {
            exe_w.resize(len);
            break;
        }
        if (exe_w.size() >= 32768) return false;
        exe_w.resize(exe_w.size() * 2);
    }
    const std::string exe_utf8 = wide_to_utf8(exe_w.c_str());
    if (exe_utf8.empty()) return false;

    std::vector<std::string> restart_argv;
    restart_argv.reserve(orig_argv.empty() ? 1u : orig_argv.size());
    restart_argv.push_back(exe_utf8);
    for (size_t i = 1; i < orig_argv.size(); ++i) {
        restart_argv.push_back(orig_argv[i]);
    }
    std::wstring cmdline_w = utf8_to_wide(format_win32_command_line(restart_argv));
    if (cmdline_w.empty()) return false;
    cmdline_w.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe_w.c_str(), cmdline_w.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        nullptr, &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#elif defined(__APPLE__)
    uint32_t size = 0;
    (void)_NSGetExecutablePath(nullptr, &size);
    if (size == 0 || size > 16384) return false;
    std::string raw(size, '\0');
    if (_NSGetExecutablePath(raw.data(), &size) != 0) return false;
    char resolved[PATH_MAX];
    std::string exe_path = ::realpath(raw.c_str(), resolved) ? std::string(resolved)
                                                             : std::string(raw.c_str());
    if (exe_path.empty()) return false;

    std::vector<std::string> argv_storage;
    argv_storage.reserve(orig_argv.empty() ? 1u : orig_argv.size());
    argv_storage.push_back(exe_path);
    for (size_t i = 1; i < orig_argv.size(); ++i) {
        argv_storage.push_back(orig_argv[i]);
    }
    std::vector<char *> argv_ptrs;
    argv_ptrs.reserve(argv_storage.size() + 1u);
    for (std::string &arg : argv_storage) argv_ptrs.push_back(arg.data());
    argv_ptrs.push_back(nullptr);

    ::execv(exe_path.c_str(), argv_ptrs.data());

    // Fallback when direct execv fails: launch a fresh instance via /usr/bin/open -n.
    std::string open_target = exe_path;
    const std::string_view bundle_marker = ".app/Contents/MacOS/";
    const size_t marker_pos = exe_path.find(bundle_marker);
    if (marker_pos != std::string::npos) {
        open_target = exe_path.substr(0, marker_pos + 4u);
    }

    std::vector<std::string> open_storage;
    open_storage.push_back("/usr/bin/open");
    open_storage.push_back("-n");
    open_storage.push_back(open_target);
    if (orig_argv.size() > 1) {
        open_storage.push_back("--args");
        for (size_t i = 1; i < orig_argv.size(); ++i) {
            open_storage.push_back(orig_argv[i]);
        }
    }
    std::vector<char *> open_argv;
    open_argv.reserve(open_storage.size() + 1u);
    for (std::string &arg : open_storage) open_argv.push_back(arg.data());
    open_argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    if (::posix_spawn_file_actions_init(&actions) != 0) return false;
    ::posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDWR, 0);
    ::posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_RDWR, 0);
    ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_RDWR, 0);

    posix_spawnattr_t attr;
    if (::posix_spawnattr_init(&attr) != 0) {
        ::posix_spawn_file_actions_destroy(&actions);
        return false;
    }
    ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);

    pid_t pid = -1;
    const int spawn_rc = ::posix_spawn(&pid, "/usr/bin/open", &actions, &attr, open_argv.data(),
                                       environ);
    ::posix_spawnattr_destroy(&attr);
    ::posix_spawn_file_actions_destroy(&actions);
    return spawn_rc == 0 && pid > 0;
#else
    const char *appimage_raw = std::getenv("APPIMAGE");
    const std::string_view appimage_sv =
        appimage_raw ? std::string_view(appimage_raw) : std::string_view{};

    std::string proc_self_exe;
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0 && n < static_cast<ssize_t>(sizeof(buf) - 1)) {
        buf[n] = '\0';
        proc_self_exe.assign(buf, static_cast<size_t>(n));
    }

    auto is_exec_regular = [](std::string_view p) -> bool {
        const std::string path(p);
        struct stat st {};
        return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
               ::access(path.c_str(), X_OK) == 0;
    };
    const LinuxRestartTarget target =
        resolve_linux_restart_target(appimage_sv, proc_self_exe, is_exec_regular);
    if (target.executable_path.empty()) return false;

    std::vector<std::string> argv_storage;
    argv_storage.reserve(orig_argv.empty() ? 1u : orig_argv.size());
    argv_storage.push_back(target.executable_path);
    for (size_t i = 1; i < orig_argv.size(); ++i) {
        argv_storage.push_back(orig_argv[i]);
    }
    std::vector<char *> argv_ptrs;
    argv_ptrs.reserve(argv_storage.size() + 1u);
    for (std::string &arg : argv_storage) argv_ptrs.push_back(arg.data());
    argv_ptrs.push_back(nullptr);

    if (target.use_sanitized_env) {
        std::vector<std::string> parent_env;
        if (environ) {
            for (char **ep = environ; *ep != nullptr; ++ep) {
                parent_env.emplace_back(*ep);
            }
        }
        std::vector<std::string> child_env = build_sanitized_child_env(parent_env);
        std::vector<char *> child_envp;
        child_envp.reserve(child_env.size() + 1u);
        for (std::string &entry : child_env) child_envp.push_back(entry.data());
        child_envp.push_back(nullptr);
        ::execve(target.executable_path.c_str(), argv_ptrs.data(), child_envp.data());
        return false;
    }

    ::execv(target.executable_path.c_str(), argv_ptrs.data());
    return false;
#endif
}

}  // namespace xs::desktop
