#include "adapters/desktop_platform_port.hpp"

#include <SDL2/SDL.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

#include "adapters/desktop_platform_info.hpp"
#include "ports/log_port.hpp"

extern char **environ;

namespace xs::desktop {

namespace {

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
    return classify_linux_link_hint(wired_up, wireless_up);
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

}  // namespace

DesktopPlatformPort::DesktopPlatformPort() : caps_(desktop_capabilities()) {
    const std::string vendor = read_small_text_file("/sys/devices/virtual/dmi/id/sys_vendor", 256);
    const std::string product = read_small_text_file("/sys/devices/virtual/dmi/id/product_name", 256);
    const std::string os_release = read_small_text_file("/etc/os-release", 4096);
    const std::string pretty = parse_os_release_pretty_name(os_release);
    device_model_ = format_desktop_device_model(vendor, product, pretty);
    release_ = !pretty.empty() ? pretty : "Linux Desktop";
}

bool DesktopPlatformPort::is_wifi() const { return link_hint() == LinkHint::Wifi; }

bool DesktopPlatformPort::open_url(const std::string &url) {
    if (!is_valid_https_url(url)) {
        LOGW("main", "Refused to open non-HTTPS or malformed URL");
        return false;
    }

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
    for (const char *var : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        if (const char *val = std::getenv(var); val && val[0] != '\0') {
            const std::string parsed = parse_locale_env(val);
            if (parsed != "en-US" || std::string_view(val).rfind("en", 0) == 0) return parsed;
        }
    }
    return "en-US";
}

int DesktopPlatformPort::tz_offset_minutes() const {
    const time_t now = std::time(nullptr);
    tm t{};
    localtime_r(&now, &t);
    return static_cast<int>(t.tm_gmtoff / 60);
}

LinkHint DesktopPlatformPort::link_hint() const { return probe_linux_link_hint(); }

int DesktopPlatformPort::receive_buffer_kib() const {
    static const int cached_kib = []() -> int {
        constexpr int kWantBytes = 2 * 1024 * 1024;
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
        LOGI("net", "Desktop UDP receive buffer probe: requested %d KiB, effective %d KiB",
             kWantBytes / 1024, effective_kib);
        return effective_kib;
    }();
    return cached_kib;
}

}  // namespace xs::desktop
