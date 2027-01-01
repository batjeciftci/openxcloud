#include "adapters/desktop_platform_port.hpp"

#include <SDL2/SDL.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>

#include "adapters/desktop_platform_info.hpp"
#include "ports/log_port.hpp"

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
    // Double-fork + execvp("xdg-open", ...) without shell invocation or zombie accumulation.
    const pid_t first = ::fork();
    if (first < 0) return false;
    if (first == 0) {
        const pid_t second = ::fork();
        if (second < 0) _exit(127);
        if (second > 0) _exit(0);
        const int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)::dup2(devnull, STDIN_FILENO);
            (void)::dup2(devnull, STDOUT_FILENO);
            (void)::dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) ::close(devnull);
        }
        char prog[] = "xdg-open";
        std::string url_copy = url;
        char *argv[] = {prog, url_copy.data(), nullptr};
        ::execvp(prog, argv);
        _exit(127);
    }
    int status = 0;
    while (::waitpid(first, &status, 0) < 0) {
        if (errno != EINTR) break;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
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
