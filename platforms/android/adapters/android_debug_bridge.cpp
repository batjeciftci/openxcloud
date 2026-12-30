#include "adapters/android_debug_bridge.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <utility>

namespace xs::android {
namespace {

constexpr size_t kMaxRequestBytes = 16384;

bool send_all(int fd, const std::string &data) {
    size_t off = 0;
    while (off < data.size()) {
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags |= MSG_NOSIGNAL;
#endif
        const ssize_t n = ::send(fd, data.data() + off, data.size() - off, flags);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

std::string http_response(int status, const char *reason, const std::string &body) {
    std::ostringstream out;
    out << "HTTP/1.1 " << status << ' ' << reason << "\r\n"
        << "Content-Type: application/json\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Cache-Control: no-store\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    return out.str();
}

std::string json_escape(const std::string &s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (const unsigned char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(static_cast<char>(c));
        } else if (c >= 0x20) {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

std::string query_param(const std::string &query, const std::string &key) {
    size_t pos = 0;
    while (pos < query.size()) {
        size_t amp = query.find('&', pos);
        if (amp == std::string::npos) amp = query.size();
        const size_t eq = query.find('=', pos);
        if (eq != std::string::npos && eq < amp) {
            if (query.compare(pos, eq - pos, key) == 0) {
                return query.substr(eq + 1, amp - eq - 1);
            }
        }
        pos = amp + 1;
    }
    return {};
}

bool is_http_prefix(const std::string &buf) {
    return buf.rfind("GET ", 0) == 0 || buf.rfind("POST ", 0) == 0 || buf.rfind("HEAD ", 0) == 0 ||
           buf.rfind("OPTIONS ", 0) == 0;
}

std::string trim_ascii(const std::string &s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n')) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string inject_cmd_field(const std::string &body, const char *cmd) {
    const std::string trimmed = trim_ascii(body);
    if (trimmed.empty()) return std::string("{\"cmd\":\"") + cmd + "\"}";
    if (trimmed.find("\"cmd\"") != std::string::npos) return trimmed;
    if (trimmed.front() == '{' && trimmed.back() == '}') {
        const std::string inner = trim_ascii(trimmed.substr(1, trimmed.size() - 2));
        if (inner.empty()) return std::string("{\"cmd\":\"") + cmd + "\"}";
        return std::string("{\"cmd\":\"") + cmd + "\"," + inner + "}";
    }
    return trimmed;
}

}  // namespace

AndroidDebugBridge::AndroidDebugBridge(std::string unix_socket_path, uint16_t port)
    : unix_socket_path_(std::move(unix_socket_path)), port_(port) {}

AndroidDebugBridge::~AndroidDebugBridge() { stop(); }

bool AndroidDebugBridge::start(std::string *error) {
    auto set_err = [&](const std::string &msg) {
        if (error) *error = msg;
    };
    if (running_.load(std::memory_order_acquire)) return true;

    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        set_err(std::string("socket: ") + std::strerror(errno));
        return false;
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // Strictly 127.0.0.1 only
    addr.sin_port = htons(port_);
    if (::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        set_err(std::string("bind 127.0.0.1:") + std::to_string(port_) + ": " + std::strerror(errno));
        ::close(fd);
        return false;
    }
    if (::listen(fd, 8) != 0) {
        set_err(std::string("listen: ") + std::strerror(errno));
        ::close(fd);
        return false;
    }

    listen_fd_.store(fd, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    server_thread_ = std::thread([this] { serve_loop(); });
    return true;
}

void AndroidDebugBridge::stop() {
    running_.store(false, std::memory_order_release);
    const int fd = listen_fd_.exchange(-1, std::memory_order_acq_rel);
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }
    if (server_thread_.joinable()) server_thread_.join();
}

void AndroidDebugBridge::serve_loop() {
    while (running_.load(std::memory_order_acquire)) {
        const int fd = listen_fd_.load(std::memory_order_acquire);
        if (fd < 0) break;
        pollfd pfd{fd, POLLIN, 0};
        const int pr = ::poll(&pfd, 1, 100);
        if (pr <= 0) continue;
        if (!(pfd.revents & POLLIN)) continue;

        const int client_fd = ::accept(fd, nullptr, nullptr);
        if (client_fd < 0) continue;
        fcntl(client_fd, F_SETFD, FD_CLOEXEC);
        timeval tv{10, 0};
        setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(client_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        handle_client(client_fd);
        ::close(client_fd);
    }
}

std::string AndroidDebugBridge::relay_ndjson(const std::string &request_line) {
    sockaddr_un addr{};
    if (unix_socket_path_.empty() || unix_socket_path_.size() >= sizeof(addr.sun_path)) {
        return "{\"id\":0,\"ok\":false,\"error\":\"unavailable\",\"message\":\"invalid diagnostics socket\"}";
    }
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return "{\"id\":0,\"ok\":false,\"error\":\"io_error\",\"message\":\"unix socket creation failed\"}";
    }
    timeval tv{10, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, unix_socket_path_.c_str(), unix_socket_path_.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return "{\"id\":0,\"ok\":false,\"error\":\"unavailable\",\"message\":\"diagnostics bridge unavailable\"}";
    }

    std::string wire = request_line;
    while (!wire.empty() && (wire.back() == '\n' || wire.back() == '\r')) wire.pop_back();
    wire.push_back('\n');
    if (!send_all(fd, wire)) {
        ::close(fd);
        return "{\"id\":0,\"ok\":false,\"error\":\"io_error\",\"message\":\"diagnostics write failed\"}";
    }

    std::string response;
    char buf[4096];
    while (true) {
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;
        response.append(buf, static_cast<size_t>(n));
        const size_t nl = response.find('\n');
        if (nl != std::string::npos) {
            response.resize(nl);
            break;
        }
        if (response.size() > 8u * 1024u * 1024u) break;
    }
    ::close(fd);
    if (response.empty()) {
        return "{\"id\":0,\"ok\":false,\"error\":\"io_error\",\"message\":\"empty diagnostics response\"}";
    }
    return response;
}

void AndroidDebugBridge::handle_client(int client_fd) {
    std::string buf;
    char chunk[4096];
    while (true) {
        const ssize_t n = ::recv(client_fd, chunk, sizeof(chunk), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return;
        }
        if (n == 0) break;
        buf.append(chunk, static_cast<size_t>(n));
        if (buf.size() > kMaxRequestBytes) {
            if (is_http_prefix(buf)) {
                send_all(client_fd, http_response(413, "Payload Too Large",
                                                  "{\"ok\":false,\"error\":\"frame_too_large\"}"));
            } else {
                send_all(client_fd,
                         "{\"id\":0,\"ok\":false,\"error\":\"frame_too_large\",\"message\":\"request too large\"}\n");
            }
            return;
        }

        if (!is_http_prefix(buf)) {
            // Raw LocalDiagnostics NDJSON line protocol (supports multiple lines per connection).
            size_t nl = buf.find('\n');
            while (nl != std::string::npos) {
                std::string line = buf.substr(0, nl);
                buf.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const std::string reply = relay_ndjson(line) + "\n";
                if (!send_all(client_fd, reply)) return;
                nl = buf.find('\n');
            }
            continue;
        }

        // HTTP/1.1 request: wait for header terminator and full Content-Length body.
        const size_t hdr_end = buf.find("\r\n\r\n");
        if (hdr_end == std::string::npos) continue;

        size_t content_length = 0;
        const std::string headers = buf.substr(0, hdr_end);
        std::istringstream hss(headers);
        std::string req_line;
        std::getline(hss, req_line);
        if (!req_line.empty() && req_line.back() == '\r') req_line.pop_back();
        const size_t body_start = hdr_end + 4;
        std::string hline;
        while (std::getline(hss, hline)) {
            if (!hline.empty() && hline.back() == '\r') hline.pop_back();
            std::string lower = hline;
            std::transform(lower.begin(), lower.end(), lower.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower.rfind("content-length:", 0) == 0) {
                content_length = static_cast<size_t>(std::strtoull(lower.c_str() + 15, nullptr, 10));
                if (content_length > kMaxRequestBytes || body_start + content_length > kMaxRequestBytes) {
                    send_all(client_fd, http_response(413, "Payload Too Large",
                                                      "{\"ok\":false,\"error\":\"frame_too_large\"}"));
                    return;
                }
            }
        }
        if (buf.size() - body_start < content_length) continue;

        std::istringstream rl(req_line);
        std::string method, target;
        rl >> method >> target;
        std::string path = target;
        std::string query;
        const size_t qpos = target.find('?');
        if (qpos != std::string::npos) {
            path = target.substr(0, qpos);
            query = target.substr(qpos + 1);
        }
        const std::string body = buf.substr(body_start, content_length);

        std::string cmd_json;
        if (method == "GET" && (path == "/state" || path == "/ui/state")) {
            cmd_json = "{\"id\":0,\"cmd\":\"state\"}";
        } else if (method == "GET" && (path == "/ping" || path == "/health")) {
            cmd_json = "{\"id\":0,\"cmd\":\"ping\"}";
        } else if (method == "GET" && path == "/logs") {
            std::ostringstream js;
            js << "{\"id\":0,\"cmd\":\"logs\"";
            const std::string since = query_param(query, "since");
            const std::string limit = query_param(query, "limit");
            const std::string level = query_param(query, "level");
            const std::string tag = query_param(query, "tag");
            const std::string grep = query_param(query, "grep");
            if (!since.empty()) js << ",\"since\":" << std::strtoll(since.c_str(), nullptr, 10);
            if (!limit.empty()) js << ",\"limit\":" << std::strtoll(limit.c_str(), nullptr, 10);
            if (!level.empty()) js << ",\"level\":\"" << json_escape(level) << "\"";
            if (!tag.empty()) js << ",\"tag\":\"" << json_escape(tag) << "\"";
            if (!grep.empty()) js << ",\"grep\":\"" << json_escape(grep) << "\"";
            js << "}";
            cmd_json = js.str();
        } else if (method == "GET" && (path == "/screenshot" || path == "/ui/screenshot")) {
            const std::string mode = query_param(query, "mode");
            cmd_json = "{\"id\":0,\"cmd\":\"screenshot\",\"mode\":\"" +
                       json_escape(mode.empty() ? "ui" : mode) + "\"}";
        } else if (method == "POST" && (path == "/rpc" || path == "/")) {
            cmd_json = body;
        } else if (method == "POST" && (path == "/act" || path == "/ui/act")) {
            cmd_json = inject_cmd_field(body, "act");
        } else if (method == "POST" && path == "/panic") {
            cmd_json = "{\"id\":0,\"cmd\":\"panic\"}";
        } else if (method == "POST" && path == "/resume") {
            cmd_json = "{\"id\":0,\"cmd\":\"resume\"}";
        } else if (method == "POST" && path == "/marker") {
            cmd_json = inject_cmd_field(body, "marker");
        } else {
            send_all(client_fd, http_response(404, "Not Found", "{\"ok\":false,\"error\":\"not_found\"}"));
            return;
        }

        const std::string reply = relay_ndjson(cmd_json);
        send_all(client_fd, http_response(200, "OK", reply));
        return;
    }
}

}  // namespace xs::android
