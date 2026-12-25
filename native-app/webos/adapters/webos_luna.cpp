#include "webos/adapters/webos_luna.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/application/update_check.hpp"

namespace xs::webos {

using nlohmann::json;

namespace {
nlohmann::json parse_first_json(const std::string &text) {
    size_t a = text.find('{'), b = text.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b <= a) return nullptr;
    return nlohmann::json::parse(text.substr(a, b - a + 1), nullptr, false);
}

std::string luna_send_binary(const char *binary, const std::string &uri, const std::string &json_body,
                             int timeout_ms, int max_responses) {
    int pipefd[2];
    if (pipe(pipefd) != 0) return {};
    const std::string wait = std::to_string(timeout_ms);
    const std::string responses = std::to_string(std::max(1, max_responses));
    char *const argv[] = {const_cast<char *>(binary), const_cast<char *>("-n"),
                          const_cast<char *>(responses.c_str()), const_cast<char *>("-f"), const_cast<char *>("-w"),
                          const_cast<char *>(wait.c_str()), const_cast<char *>(uri.c_str()),
                          const_cast<char *>(json_body.c_str()), nullptr};
    const pid_t child = fork();
    if (child < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return {};
    }
    if (child == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        const int null_fd = open("/dev/null", O_WRONLY);
        if (null_fd >= 0) {
            dup2(null_fd, STDERR_FILENO);
            if (null_fd > STDERR_FILENO) close(null_fd);
        }
        close(pipefd[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pipefd[1]);
    std::string out;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(timeout_ms, 0) + 1000);
    char buf[4096];
    bool done = false;
    while (!done) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) break;
        const int remaining = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        pollfd fd{pipefd[0], POLLIN | POLLHUP, 0};
        const int ready = poll(&fd, 1, remaining);
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) break;
        const ssize_t n = read(pipefd[0], buf, sizeof(buf));
        if (n > 0) out.append(buf, static_cast<size_t>(n));
        else if (n < 0 && errno == EINTR) continue;
        else done = true;
    }
    close(pipefd[0]);
    int status = 0;
    const auto reap_deadline =
        std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(250));
    pid_t waited = 0;
    for (;;) {
        waited = waitpid(child, &status, WNOHANG);
        if (waited == child) break;
        if (waited < 0 && errno != EINTR) break;
        if (std::chrono::steady_clock::now() >= reap_deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (waited == 0) {
        kill(child, SIGKILL);
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    }
    return out;
}
}  // namespace

std::string luna_send(const std::string &uri, const std::string &json_body, int timeout_ms,
                      int max_responses) {
    return luna_send_binary("/usr/bin/luna-send", uri, json_body, timeout_ms, max_responses);
}

std::string luna_send_pub(const std::string &uri, const std::string &json_body, int timeout_ms,
                          int max_responses) {
    const char *const pub = "/usr/bin/luna-send-pub";
    if (access(pub, X_OK) == 0) {
        const std::string raw = luna_send_binary(pub, uri, json_body, timeout_ms, max_responses);
        if (parse_luna_ok(raw, nullptr)) return raw;
    }
    return luna_send(uri, json_body, timeout_ms, max_responses);
}

bool contains_true(const std::string &text) {
    return text.find("\"returnValue\": true") != std::string::npos || text.find("\"returnValue\":true") != std::string::npos;
}

std::string lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool bt_looks_like_gamepad(const std::string &name, int class_of_device) {
    if ((class_of_device & 0x1f00) == 0x0500) return true;  // Peripheral / joystick / gamepad
    std::string n = lower_ascii(name);
    static const char *const keys[] = {"xbox",   "dualsense", "dualshock", "controller", "gamepad",
                                       "8bitdo", "stadia",    "switch pro", "joy-con",   "pro controller"};
    for (const char *k : keys)
        if (n.find(k) != std::string::npos) return true;
    return false;
}

// Parses com.webos.service.bluetooth2/device/getStatus. `want_paired` selects paired or unpaired
// gamepads; `evdev_names` lets a paired controller count as connected even when the BT daemon's
// HID status lags behind the kernel input node.
std::vector<ports::BluetoothDevice> parse_bt_devices(const std::string &raw, bool want_paired,
                                                     const std::vector<std::string> &evdev_names) {
    std::vector<ports::BluetoothDevice> out;
    json j = parse_first_json(raw);
    if (!j.is_object() || !j.contains("devices") || !j["devices"].is_array()) return out;
    std::vector<std::string> ev_lower;
    for (const auto &n : evdev_names) ev_lower.push_back(lower_ascii(n));
    for (const auto &d : j["devices"]) {
        if (!d.is_object()) continue;
        bool paired = d.value("paired", false);
        if (paired != want_paired) continue;
        std::string name = d.value("name", ""), addr = d.value("address", "");
        if (name.empty() || addr.empty()) continue;
        int cls = d.value("classOfDevice", 0);
        if (!bt_looks_like_gamepad(name, cls)) continue;
        bool connected = d.value("connected", false);
        if (!connected && d.contains("connectedProfiles") && d["connectedProfiles"].is_array() &&
            !d["connectedProfiles"].empty())
            connected = true;
        if (!connected && paired) {
            std::string nl = lower_ascii(name);
            for (const auto &e : ev_lower) {
                if (!e.empty() && (e.find(nl) != std::string::npos || nl.find(e) != std::string::npos)) {
                    connected = true;
                    break;
                }
            }
        }
        ports::BluetoothDevice dev;
        dev.name = name;
        dev.address = addr;
        dev.paired = paired;
        dev.connected = connected;
        out.push_back(std::move(dev));
    }
    return out;
}

bool parse_luna_ok(const std::string &raw, std::string *error) {
    json j = parse_first_json(raw);
    if (j.is_object() && j.value("returnValue", false)) return true;
    if (error) {
        if (j.is_object()) *error = j.value("errorText", "The TV's Bluetooth service rejected the request.");
        else *error = "The TV's Bluetooth service did not answer.";
    }
    return false;
}

bool open_browser_url(const std::string &url) {
    if (!application::is_release_page_url(url)) return false;
    const json open_body = json{{"target", url}};
    const std::string open_raw =
        luna_send_pub("luna://com.webos.applicationManager/open", open_body.dump(), 2000);
    if (parse_luna_ok(open_raw, nullptr)) return true;
    const json launch_body = json{{"id", "com.webos.app.browser"}, {"params", {{"target", url}}}};
    const std::string launch_raw =
        luna_send_pub("luna://com.webos.applicationManager/launch", launch_body.dump(), 2000);
    return parse_luna_ok(launch_raw, nullptr);
}

bool open_homebrew_channel() {
    const json launch_body = json{{"id", "org.webosbrew.hbchannel"}};
    const std::string raw =
        luna_send_pub("luna://com.webos.applicationManager/launch", launch_body.dump(), 2000);
    return parse_luna_ok(raw, nullptr);
}


}  // namespace xs::webos
