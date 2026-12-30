#include "adapters/webos_luna.hpp"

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

#include "application/update_check.hpp"
#include "ports/log_port.hpp"

namespace xs::webos {

using nlohmann::json;

namespace {
constexpr size_t kMaxStderrBytes = 512;

bool is_hex_char(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool is_mac_at(const std::string &s, size_t pos) {
    if (pos + 17 > s.size()) return false;
    const char sep = s[pos + 2];
    if (sep != ':' && sep != '-') return false;
    for (size_t i = 0; i < 6; i++) {
        const size_t pair = pos + i * 3;
        if (!is_hex_char(s[pair]) || !is_hex_char(s[pair + 1])) return false;
        if (i < 5 && s[pair + 2] != sep) return false;
    }
    const bool left_ok = (pos == 0) || !is_hex_char(s[pos - 1]);
    const bool right_ok = (pos + 17 == s.size()) || !is_hex_char(s[pos + 17]);
    return left_ok && right_ok;
}

nlohmann::json parse_first_json(const std::string &text) {
    size_t a = text.find('{'), b = text.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b <= a) return nullptr;
    return nlohmann::json::parse(text.substr(a, b - a + 1), nullptr, false);
}

std::string luna_send_binary(const char *binary, const std::string &uri, const std::string &json_body,
                             int timeout_ms, int max_responses) {
    int out_pipe[2];
    int err_pipe[2];
    if (pipe(out_pipe) != 0) return {};
    if (pipe(err_pipe) != 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        return {};
    }
    const std::string wait = std::to_string(timeout_ms);
    const std::string responses = std::to_string(std::max(1, max_responses));
    char *const argv[] = {const_cast<char *>(binary), const_cast<char *>("-n"),
                          const_cast<char *>(responses.c_str()), const_cast<char *>("-f"), const_cast<char *>("-w"),
                          const_cast<char *>(wait.c_str()), const_cast<char *>(uri.c_str()),
                          const_cast<char *>(json_body.c_str()), nullptr};
    const pid_t child = fork();
    if (child < 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(err_pipe[0]);
        close(err_pipe[1]);
        return {};
    }
    if (child == 0) {
        close(out_pipe[0]);
        close(err_pipe[0]);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);
        close(out_pipe[1]);
        close(err_pipe[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(out_pipe[1]);
    close(err_pipe[1]);
    std::string out;
    std::string err;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(timeout_ms, 0) + 1000);
    char buf[4096];
    bool out_open = true;
    bool err_open = true;
    while (out_open || err_open) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) break;
        const int remaining = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        pollfd fds[2];
        nfds_t nfds = 0;
        const int out_idx = out_open ? static_cast<int>(nfds) : -1;
        if (out_open) fds[nfds++] = {out_pipe[0], POLLIN | POLLHUP, 0};
        const int err_idx = err_open ? static_cast<int>(nfds) : -1;
        if (err_open) fds[nfds++] = {err_pipe[0], POLLIN | POLLHUP, 0};
        const int ready = poll(fds, nfds, remaining);
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) break;
        if (out_idx >= 0 && (fds[out_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            const ssize_t n = read(out_pipe[0], buf, sizeof(buf));
            if (n > 0) out.append(buf, static_cast<size_t>(n));
            else if (n < 0 && errno == EINTR) continue;
            else out_open = false;
        }
        if (err_idx >= 0 && (fds[err_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            const ssize_t n = read(err_pipe[0], buf, sizeof(buf));
            if (n > 0) {
                if (err.size() < kMaxStderrBytes) {
                    const size_t keep = std::min(static_cast<size_t>(n), kMaxStderrBytes - err.size());
                    err.append(buf, keep);
                }
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else {
                err_open = false;
            }
        }
    }
    close(out_pipe[0]);
    close(err_pipe[0]);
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
    const int exit_code = (waited == child && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
    if (!err.empty()) {
        const std::string safe_err = sanitize_luna_stderr(err);
        if (!safe_err.empty()) {
            if (out.empty() || exit_code != 0)
                LOGW("luna", "%s %s failed (exit=%d): %s", binary, uri.c_str(), exit_code, safe_err.c_str());
            else
                LOGD("luna", "%s %s stderr: %s", binary, uri.c_str(), safe_err.c_str());
        }
    } else if (out.empty() && exit_code != 0) {
        LOGD("luna", "%s %s returned empty output (exit=%d)", binary, uri.c_str(), exit_code);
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

std::string luna_send_bt(const std::string &uri, const std::string &json_body, int timeout_ms,
                         int max_responses) {
    const char *const priv = "/usr/bin/luna-send";
    const char *const pub = "/usr/bin/luna-send-pub";
    std::string priv_raw;
    bool priv_json = false;
    if (access(priv, X_OK) == 0) {
        priv_raw = luna_send_binary(priv, uri, json_body, timeout_ms, max_responses);
        priv_json = parse_first_json(priv_raw).is_object();
        if (priv_json && !is_luna_access_denied(priv_raw)) return priv_raw;
    }
    if (access(pub, X_OK) == 0) {
        const std::string pub_raw = luna_send_binary(pub, uri, json_body, timeout_ms, max_responses);
        if (parse_first_json(pub_raw).is_object()) return pub_raw;
    }
    return priv_json ? priv_raw : std::string{};
}

std::string sanitize_luna_stderr(const std::string &raw, size_t max_bytes) {
    std::string redacted;
    redacted.reserve(std::min(raw.size(), max_bytes));
    bool prev_space = true;
    for (size_t i = 0; i < raw.size() && redacted.size() < max_bytes; i++) {
        if (is_mac_at(raw, i)) {
            static const char kMask[] = "<mac>";
            const size_t avail = max_bytes - redacted.size();
            redacted.append(kMask, std::min(avail, sizeof(kMask) - 1));
            i += 16;
            prev_space = false;
            continue;
        }
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c < 0x20 || c == 0x7f || c == ' ') {
            if (!prev_space) {
                redacted.push_back(' ');
                prev_space = true;
            }
            continue;
        }
        redacted.push_back(static_cast<char>(c));
        prev_space = false;
    }
    while (!redacted.empty() && redacted.back() == ' ') redacted.pop_back();
    return redacted;
}

bool is_luna_access_denied(const std::string &raw) {
    if (raw.empty()) return false;
    const std::string lower = lower_ascii(raw);
    static const char *const kMarkers[] = {
        "permission denied", "denied method call", "not permitted",
        "access denied",     "not allowed",        "service does not exist",
        "unknown service",
    };
    for (const char *m : kMarkers)
        if (lower.find(m) != std::string::npos) return true;
    return false;
}

BtAdapterStatus parse_bt_adapter_status(const std::string &raw) {
    BtAdapterStatus out;
    json j = parse_first_json(raw);
    if (!j.is_object()) {
        out.state = BtAdapterState::Unavailable;
        out.error = "The TV's Bluetooth service did not answer.";
        return out;
    }
    if (!j.value("returnValue", false)) {
        out.state = BtAdapterState::Unavailable;
        out.error = j.value("errorText", "The TV's Bluetooth service rejected the request.");
        return out;
    }
    auto powered = j.find("powered");
    if (powered != j.end() && powered->is_boolean()) {
        if (powered->get<bool>()) {
            out.state = BtAdapterState::Available;
        } else {
            out.state = BtAdapterState::PoweredOff;
            out.error = "Turn on Bluetooth in TV Settings, then scan again.";
        }
        return out;
    }
    auto adapters = j.find("adapters");
    if (adapters != j.end() && adapters->is_array()) {
        if (adapters->empty()) {
            out.state = BtAdapterState::Unavailable;
            out.error = "The TV's Bluetooth service did not report an adapter.";
            return out;
        }
        bool saw_powered_field = false;
        for (const auto &adapter : *adapters) {
            if (!adapter.is_object()) continue;
            auto ap = adapter.find("powered");
            if (ap != adapter.end() && ap->is_boolean()) {
                saw_powered_field = true;
                if (ap->get<bool>()) {
                    out.state = BtAdapterState::Available;
                    return out;
                }
            }
        }
        if (saw_powered_field) {
            out.state = BtAdapterState::PoweredOff;
            out.error = "Turn on Bluetooth in TV Settings, then scan again.";
            return out;
        }
    }
    out.state = BtAdapterState::Available;
    return out;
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
