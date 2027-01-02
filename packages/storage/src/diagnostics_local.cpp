#include "diagnostics_local.hpp"

#if defined(_WIN32)
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace xs::diagnostics {

struct LocalDiagnostics::Impl {
    LocalDiagnosticsOptions options_;
    DiagnosticHooks hooks_;
    std::atomic<bool> running_{false};

    Impl(LocalDiagnosticsOptions options, DiagnosticHooks hooks)
        : options_(std::move(options)), hooks_(std::move(hooks)) {}

    bool start(std::string *error) {
        if (error) *error = "local Unix diagnostics socket is not supported on Windows";
        return false;
    }
    void stop() { running_.store(false, std::memory_order_release); }
    void poll_main() {}
    void set_wake(std::function<void()>) {}
    void record_log_impl(ports::LogLevel, const char *, const std::string &) {}
    void record_event_impl(const ports::DiagnosticEvent &) {}
    void add_terms_impl(const std::vector<std::string> &) {}
};

#else
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "diagnostics_protocol.hpp"
#include "diagnostics_ring.hpp"
#include "application/diagnostics_redaction.hpp"

namespace xs::diagnostics {
namespace {

constexpr size_t kMaxMainQueue = 16;

const char *level_name(ports::LogLevel level) {
    switch (level) {
        case ports::LogLevel::Debug: return "debug";
        case ports::LogLevel::Info: return "info";
        case ports::LogLevel::Warn: return "warn";
        case ports::LogLevel::Error: return "error";
    }
    return "info";
}

int64_t mono_ms() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

int64_t wall_ms() {
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

std::string format_time(int64_t epoch_ms) {
    time_t sec = static_cast<time_t>(epoch_ms / 1000);
    int ms = static_cast<int>(epoch_ms % 1000);
    if (ms < 0) ms += 1000;
    tm t{};
    gmtime_r(&sec, &t);
    char buf[80];
    snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", t.tm_year + 1900, t.tm_mon + 1,
             t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, ms);
    return buf;
}

bool json_error_extra(int64_t id, const std::string &code, const std::string &message,
                      const std::string &extra, std::string &out) {
    out = "{\"id\":" + std::to_string(id) + ",\"ok\":false,\"error\":" + json_quote(code) +
          ",\"message\":" + json_quote(message);
    if (!extra.empty()) {
        out += ",";
        out += extra;
    }
    out += "}";
    return true;
}

bool only_fields(const JsonObject &obj, std::initializer_list<const char *> allowed, std::string &error) {
    for (const auto &kv : obj) {
        bool ok = false;
        for (const char *k : allowed) {
            if (kv.first == k) {
                ok = true;
                break;
            }
        }
        if (!ok) {
            error = "unknown_field:" + kv.first;
            return false;
        }
    }
    return true;
}

bool opt_string(const JsonObject &obj, const char *key, std::string &out, bool &present, std::string &error) {
    present = false;
    auto it = obj.find(key);
    if (it == obj.end()) return true;
    if (!it->second.is_string()) {
        error = std::string("invalid_string:") + key;
        return false;
    }
    out = it->second.str;
    present = true;
    return true;
}

bool opt_int(const JsonObject &obj, const char *key, int64_t &out, bool &present, std::string &error) {
    present = false;
    auto it = obj.find(key);
    if (it == obj.end()) return true;
    if (!it->second.is_integer()) {
        error = std::string("invalid_integer:") + key;
        return false;
    }
    out = it->second.integer;
    present = true;
    return true;
}

std::string make_token(uint64_t counter) {
    char buf[64];
    snprintf(buf, sizeof buf, "%llx-%llx-%llx", static_cast<unsigned long long>(wall_ms()),
             static_cast<unsigned long long>(mono_ms()),
             static_cast<unsigned long long>(counter ^ (static_cast<uint64_t>(getpid()) << 16)));
    return buf;
}

bool send_all(int fd, const std::string &data) {
    size_t off = 0;
    while (off < data.size()) {
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags |= MSG_NOSIGNAL;
#endif
        ssize_t n = send(fd, data.data() + off, data.size() - off, flags);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

}  // namespace

struct LocalDiagnostics::Impl {
    struct MainTask {
        enum class Kind { State, UiScreenshot, FullScreenshot, Panic };
        Kind kind = Kind::State;
        int64_t id = 0;
        std::mutex mutex;
        std::condition_variable cv;
        bool completed = false;
        bool ok = false;
        std::string error_code;
        std::string error_message;
        ports::DiagnosticState state;
        DiagnosticImage image;

        void complete_state(ports::DiagnosticState s) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                state = std::move(s);
                ok = true;
                completed = true;
            }
            cv.notify_all();
        }
        void complete_image(DiagnosticImage img) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                image = std::move(img);
                ok = true;
                completed = true;
            }
            cv.notify_all();
        }
        void complete_error(const std::string &code, const std::string &message) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                error_code = code;
                error_message = message;
                ok = false;
                completed = true;
            }
            cv.notify_all();
        }
        void complete_ok() {
            {
                std::lock_guard<std::mutex> lock(mutex);
                ok = true;
                completed = true;
            }
            cv.notify_all();
        }
        bool wait_for(int timeout_ms, const std::atomic<bool> &running) {
            auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
            std::unique_lock<std::mutex> lock(mutex);
            while (!completed) {
                if (!running.load()) return false;
                auto now = std::chrono::steady_clock::now();
                if (now >= deadline) return false;
                auto remain = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
                cv.wait_for(lock, std::min(remain, std::chrono::milliseconds(50)));
            }
            return completed;
        }
    };

    struct Client {
        int fd = -1;
        std::string inbuf;
    };

    LocalDiagnosticsOptions options_;
    DiagnosticHooks hooks_;
    DiagnosticLogRing ring_;
    mutable std::mutex ring_mutex_;
    std::vector<std::string> private_terms_;
    mutable std::mutex terms_mutex_;

    mutable std::mutex state_mutex_;
    application::DriverLease lease_;
    application::ActionRateLimiter limiter_;
    bool panic_latch_ = false;
    uint64_t token_counter_ = 0;

    std::mutex main_mutex_;
    std::deque<std::shared_ptr<MainTask>> main_queue_;
    std::atomic<bool> main_pending_{false};
    std::mutex main_wake_mutex_;
    std::condition_variable main_wake_done_;
    int main_wake_inflight_ = 0;
    std::function<void()> main_wake_;

    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};
    std::thread server_thread_;
    int listen_fd_ = -1;

    Impl(LocalDiagnosticsOptions options, DiagnosticHooks hooks)
        : options_(std::move(options)),
          hooks_(std::move(hooks)),
          ring_(options_.ring_capacity, options_.max_message_bytes),
          limiter_(options_.action_min_interval_ms) {}

    ~Impl() { stop(); }

    bool start(std::string *error) {
        auto set_error = [&](const std::string &msg) {
            if (error) *error = msg;
        };
        if (running_.load()) return true;
        if (options_.socket_path.empty()) {
            set_error("socket path is empty");
            return false;
        }
        sockaddr_un addr{};
        if (options_.socket_path.size() >= sizeof(addr.sun_path)) {
            set_error("socket path too long for AF_UNIX");
            return false;
        }
        int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            set_error(std::string("socket: ") + std::strerror(errno));
            return false;
        }
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        ::unlink(options_.socket_path.c_str());
        addr.sun_family = AF_UNIX;
        std::memcpy(addr.sun_path, options_.socket_path.c_str(), options_.socket_path.size());
        addr.sun_path[options_.socket_path.size()] = '\0';
        if (::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
            set_error(std::string("bind: ") + std::strerror(errno));
            ::close(fd);
            return false;
        }
        if (::chmod(options_.socket_path.c_str(), 0600) != 0) {
            set_error(std::string("chmod: ") + std::strerror(errno));
            ::close(fd);
            ::unlink(options_.socket_path.c_str());
            return false;
        }
        if (::listen(fd, 8) != 0) {
            set_error(std::string("listen: ") + std::strerror(errno));
            ::close(fd);
            ::unlink(options_.socket_path.c_str());
            return false;
        }
        listen_fd_ = fd;
        stopping_.store(false);
        running_.store(true);
        try {
            server_thread_ = std::thread([this] { server_loop(); });
        } catch (const std::exception &e) {
            running_.store(false);
            ::close(listen_fd_);
            listen_fd_ = -1;
            ::unlink(options_.socket_path.c_str());
            set_error(std::string("thread: ") + e.what());
            return false;
        }
        return true;
    }

    void stop() {
        bool was_running = running_.exchange(false);
        stopping_.store(true);
        if (server_thread_.joinable()) server_thread_.join();
        if (listen_fd_ >= 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        if (was_running && !options_.socket_path.empty()) ::unlink(options_.socket_path.c_str());
        std::deque<std::shared_ptr<MainTask>> pending;
        {
            std::lock_guard<std::mutex> lock(main_mutex_);
            pending.swap(main_queue_);
            main_pending_.store(false, std::memory_order_release);
        }
        for (auto &task : pending) task->complete_error("stopped", "diagnostics bridge stopped");
    }

    void poll_main() {
        if (!main_pending_.load(std::memory_order_acquire)) return;
        std::deque<std::shared_ptr<MainTask>> batch;
        {
            std::lock_guard<std::mutex> lock(main_mutex_);
            batch.swap(main_queue_);
            main_pending_.store(false, std::memory_order_release);
        }
        for (auto &task : batch) {
            try {
                switch (task->kind) {
                    case MainTask::Kind::State: {
                        if (!hooks_.get_state) {
                            task->complete_error("unavailable", "state provider is not configured");
                            break;
                        }
                        task->complete_state(
                            application::sanitize_diagnostic_state(hooks_.get_state(), terms_copy()));
                        break;
                    }
                    case MainTask::Kind::UiScreenshot: {
                        if (!hooks_.request_ui_screenshot) {
                            task->complete_error("unavailable", "UI screenshot provider is not configured");
                            break;
                        }
                        auto shared = task;
                        hooks_.request_ui_screenshot([shared](DiagnosticImage img, std::string err) {
                            if (!err.empty()) shared->complete_error("capture_failed", err);
                            else shared->complete_image(std::move(img));
                        });
                        break;
                    }
                    case MainTask::Kind::FullScreenshot: {
                        if (!hooks_.capture_full_screenshot) {
                            task->complete_error("unavailable", "full screenshot provider is not configured");
                            break;
                        }
                        std::string err;
                        DiagnosticImage img = hooks_.capture_full_screenshot(err);
                        if (!err.empty()) task->complete_error("capture_failed", err);
                        else task->complete_image(std::move(img));
                        break;
                    }
                    case MainTask::Kind::Panic:
                        if (hooks_.panic) hooks_.panic();
                        task->complete_ok();
                        break;
                }
            } catch (const std::exception &e) {
                task->complete_error("internal_error", e.what());
            } catch (...) {
                task->complete_error("internal_error", "diagnostics hook failed");
            }
        }
    }

    std::shared_ptr<MainTask> enqueue_main(MainTask::Kind kind, int64_t id) {
        auto task = std::make_shared<MainTask>();
        task->kind = kind;
        task->id = id;
        bool queued = false;
        {
            std::lock_guard<std::mutex> lock(main_mutex_);
            if (main_queue_.size() >= kMaxMainQueue) {
                task->complete_error("busy", "main thread request queue is full");
                return task;
            }
            main_queue_.push_back(task);
            main_pending_.store(true, std::memory_order_release);
            queued = true;
        }
        if (queued) invoke_wake();
        return task;
    }

    std::vector<std::string> terms_copy() const {
        std::lock_guard<std::mutex> lock(terms_mutex_);
        return private_terms_;
    }

    void invoke_wake() {
        std::function<void()> wake;
        {
            std::lock_guard<std::mutex> lock(main_wake_mutex_);
            wake = main_wake_;
            if (!wake) return;
            main_wake_inflight_++;
        }
        try {
            wake();
        } catch (...) {
        }
        {
            std::lock_guard<std::mutex> lock(main_wake_mutex_);
            if (--main_wake_inflight_ == 0) main_wake_done_.notify_all();
        }
    }

    void set_wake(std::function<void()> cb) {
        std::unique_lock<std::mutex> lock(main_wake_mutex_);
        // Clearing/replacing must wait for any already-copied callback to finish so no callback
        // can run after teardown returns from set_wake_callback({}).
        main_wake_done_.wait(lock, [this] { return main_wake_inflight_ == 0; });
        main_wake_ = std::move(cb);
    }

    void add_terms_impl(const std::vector<std::string> &terms) {
        std::lock_guard<std::mutex> lock(terms_mutex_);
        for (const auto &term : terms) {
            if (term.size() < 3 || term.size() > 256) continue;
            if (std::find(private_terms_.begin(), private_terms_.end(), term) != private_terms_.end()) continue;
            if (private_terms_.size() >= 64) break;
            private_terms_.push_back(term);
        }
    }

    void record_log_impl(ports::LogLevel level, const char *tag, const std::string &message) {
        auto terms = terms_copy();
        std::lock_guard<std::mutex> lock(ring_mutex_);
        ring_.add(format_time(wall_ms()), level_name(level), tag ? tag : "", message, terms);
    }

    void record_event_impl(const ports::DiagnosticEvent &event) {
        std::string message = event.kind;
        if (!event.name.empty()) {
            if (!message.empty()) message += " ";
            message += event.name;
        }
        if (!event.detail.empty()) {
            if (!message.empty()) message += ": ";
            message += event.detail;
        }
        auto terms = terms_copy();
        std::lock_guard<std::mutex> lock(ring_mutex_);
        ring_.add(format_time(wall_ms()), "info", "event", message, terms);
    }

    bool handle_client(Client &client, bool &keep) {
        keep = true;
        char buf[4096];
        ssize_t n = ::read(client.fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) return true;
            keep = false;
            return false;
        }
        if (n == 0) {
            keep = false;
            return false;
        }
        client.inbuf.append(buf, static_cast<size_t>(n));
        while (true) {
            std::string line;
            FrameStatus st = take_frame_line(client.inbuf, options_.max_frame_bytes, line);
            if (st == FrameStatus::NeedMore) break;
            if (st == FrameStatus::TooLarge) {
                send_all(client.fd, json_error(0, "frame_too_large", "request line exceeds the frame limit") + "\n");
                keep = false;
                return false;
            }
            std::string response;
            if (line.empty()) {
                response = json_error(0, "empty_frame", "empty request frame");
            } else {
                response = handle_request(line);
            }
            if (!send_all(client.fd, response + "\n")) {
                keep = false;
                return false;
            }
        }
        if (client.inbuf.size() > options_.max_frame_bytes) {
            send_all(client.fd, json_error(0, "frame_too_large", "request line exceeds the frame limit") + "\n");
            keep = false;
            return false;
        }
        return true;
    }

    void server_loop() {
        std::vector<Client> clients;
        while (running_.load()) {
            std::vector<pollfd> pfds;
            pfds.push_back({listen_fd_, POLLIN, 0});
            for (const auto &c : clients) pfds.push_back({c.fd, POLLIN, 0});
            int pr = ::poll(pfds.data(), pfds.size(), 100);
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pr == 0) continue;
            if (pfds[0].revents & POLLIN) {
                int cfd = ::accept(listen_fd_, nullptr, nullptr);
                if (cfd >= 0) {
                    fcntl(cfd, F_SETFD, FD_CLOEXEC);
                    if (clients.size() >= options_.max_clients) {
                        send_all(cfd, json_error(0, "busy", "too many diagnostics clients") + "\n");
                        ::close(cfd);
                    } else {
                        timeval tv{30, 0};
                        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
                        Client c;
                        c.fd = cfd;
                        clients.push_back(std::move(c));
                    }
                }
            }
            for (size_t p = 1; p < pfds.size(); p++) {
                if (!(pfds[p].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                int fd = pfds[p].fd;
                auto it = std::find_if(clients.begin(), clients.end(),
                                       [fd](const Client &c) { return c.fd == fd; });
                if (it == clients.end()) continue;
                bool keep = true;
                handle_client(*it, keep);
                if (!keep) {
                    ::close(it->fd);
                    clients.erase(it);
                }
            }
        }
        for (auto &c : clients) ::close(c.fd);
        if (listen_fd_ >= 0) {
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        if (!options_.socket_path.empty()) ::unlink(options_.socket_path.c_str());
    }

    std::string handle_request(const std::string &line) {
        JsonObject req;
        std::string parse_error;
        if (!parse_json_object(line, req, parse_error)) {
            return json_error(0, "invalid_json", parse_error);
        }
        int64_t id = 0;
        {
            auto it = req.find("id");
            if (it != req.end()) {
                if (!it->second.is_integer()) return json_error(0, "invalid_field", "id must be an integer");
                id = it->second.integer;
            }
        }
        auto cmd_it = req.find("cmd");
        if (cmd_it == req.end() || !cmd_it->second.is_string()) {
            return json_error(id, "missing_command", "cmd must be a string");
        }
        const std::string cmd = cmd_it->second.str;
        if (cmd == "ping") {
            std::string err;
            if (!only_fields(req, {"id", "cmd"}, err)) return json_error(id, "unknown_field", err);
            return json_ok_fields(id, "\"pong\":true,\"protocol\":1");
        }
        if (cmd == "state") {
            std::string err;
            if (!only_fields(req, {"id", "cmd"}, err)) return json_error(id, "unknown_field", err);
            return handle_state(id);
        }
        if (cmd == "act") {
            return handle_act(id, req, false);
        }
        if (cmd == "screenshot") {
            return handle_screenshot(id, req, false);
        }
        if (cmd == "logs") {
            return handle_logs(id, req);
        }
        if (cmd == "marker") {
            return handle_marker(id, req);
        }
        if (cmd == "lock") {
            return handle_lock(id, req);
        }
        if (cmd == "unlock") {
            return handle_unlock(id, req);
        }
        if (cmd == "panic") {
            std::string err;
            if (!only_fields(req, {"id", "cmd"}, err)) return json_error(id, "unknown_field", err);
            return handle_panic(id);
        }
        if (cmd == "resume") {
            std::string err;
            if (!only_fields(req, {"id", "cmd"}, err)) return json_error(id, "unknown_field", err);
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                panic_latch_ = false;
            }
            return json_ok_fields(id, "\"panic\":false");
        }
        if (cmd == "ui") {
            auto op_it = req.find("op");
            if (op_it == req.end() || !op_it->second.is_string())
                return json_error(id, "missing_field", "ui requires op");
            const std::string &op = op_it->second.str;
            if (op == "state") {
                std::string err;
                if (!only_fields(req, {"id", "cmd", "op"}, err)) return json_error(id, "unknown_field", err);
                return handle_state(id);
            }
            if (op == "act") return handle_act(id, req, true);
            if (op == "screenshot") return handle_screenshot(id, req, true);
            return json_error(id, "unknown_op", "op must be state, act or screenshot");
        }
        return json_error(id, "unknown_command", "unknown diagnostics command");
    }

    std::string handle_state(int64_t id) {
        auto task = enqueue_main(MainTask::Kind::State, id);
        if (!task->wait_for(options_.main_task_timeout_ms, running_))
            return json_error(id, "timeout", "state request timed out");
        std::lock_guard<std::mutex> lock(task->mutex);
        if (!task->ok) return json_error(id, task->error_code.empty() ? "error" : task->error_code,
                                         task->error_message.empty() ? "state request failed" : task->error_message);
        return json_ok_fields(id, "\"state\":" + json_state(task->state));
    }

    std::string handle_screenshot(int64_t id, const JsonObject &req, bool ui_cmd) {
        std::string err;
        if (!only_fields(req, {"id", "cmd", "op", "mode"}, err)) return json_error(id, "unknown_field", err);
        std::string mode = "ui";
        bool has_mode = false;
        if (!ui_cmd && req.find("op") != req.end())
            return json_error(id, "unknown_field", "op is only valid for ui requests");
        if (!opt_string(req, "mode", mode, has_mode, err)) return json_error(id, "invalid_field", err);
        if (mode != "ui" && mode != "full") return json_error(id, "invalid_value", "mode must be ui or full");
        bool full = mode == "full";
        auto task = enqueue_main(full ? MainTask::Kind::FullScreenshot : MainTask::Kind::UiScreenshot, id);
        int timeout = full ? options_.full_screenshot_timeout_ms : options_.main_task_timeout_ms;
        if (!task->wait_for(timeout, running_))
            return json_error(id, "timeout", "screenshot request timed out");
        std::lock_guard<std::mutex> lock(task->mutex);
        if (!task->ok) {
            return json_error(id, task->error_code.empty() ? "error" : task->error_code,
                              task->error_message.empty() ? "screenshot failed" : task->error_message);
        }
        const DiagnosticImage &img = task->image;
        if (img.bytes.empty()) return json_error(id, "empty_image", "screenshot provider returned no bytes");
        std::string fields = "\"image\":{";
        fields += "\"mode\":" + json_quote(img.mode);
        fields += ",\"mime\":" + json_quote(img.mime);
        fields += ",\"width\":" + std::to_string(img.width);
        fields += ",\"height\":" + std::to_string(img.height);
        fields += ",\"size\":" + std::to_string(img.bytes.size());
        fields += ",\"data_b64\":" + json_quote(base64_encode(img.bytes));
        if (!img.note.empty()) fields += ",\"note\":" + json_quote(img.note);
        fields += "}";
        return json_ok_fields(id, fields);
    }

    std::string handle_act(int64_t id, const JsonObject &req, bool ui_cmd) {
        std::string err;
        if (!only_fields(req, {"id", "cmd", "op", "action", "value", "x", "y", "lease"}, err))
            return json_error(id, "unknown_field", err);
        bool has_op = false;
        std::string op;
        if (!opt_string(req, "op", op, has_op, err)) return json_error(id, "invalid_field", err);
        if (ui_cmd != has_op || (ui_cmd && op != "act"))
            return json_error(id, "invalid_field", "op must be act for ui act requests");
        std::string action;
        bool has_action = false;
        if (!opt_string(req, "action", action, has_action, err)) return json_error(id, "invalid_field", err);
        if (!has_action || action.empty()) return json_error(id, "missing_field", "action is required");
        std::string value;
        bool has_value = false;
        if (!opt_string(req, "value", value, has_value, err)) return json_error(id, "invalid_field", err);
        int64_t x = 0, y = 0;
        bool has_x = false, has_y = false;
        if (!opt_int(req, "x", x, has_x, err)) return json_error(id, "invalid_field", err);
        if (!opt_int(req, "y", y, has_y, err)) return json_error(id, "invalid_field", err);
        std::string lease;
        bool has_lease = false;
        if (!opt_string(req, "lease", lease, has_lease, err)) return json_error(id, "invalid_field", err);
        if (has_lease && lease.empty()) return json_error(id, "invalid_value", "lease must not be empty");
        if (has_x && (x < INT32_MIN || x > INT32_MAX)) return json_error(id, "diag.out_of_bounds", "x out of bounds");
        if (has_y && (y < INT32_MIN || y > INT32_MAX)) return json_error(id, "diag.out_of_bounds", "y out of bounds");

        int64_t now = mono_ms();
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (panic_latch_) return json_error(id, "panic_active", "panic is active; send resume first");
            if (has_lease) {
                if (!lease_.validate(lease, now)) return json_error(id, "lease_invalid", "lease is not active");
                lease_.touch(lease, now);
            } else if (lease_.active(now)) {
                return json_error(id, "lease_busy", "another worker holds the TV automation lease");
            }
        }
        application::UiActInput input;
        input.action = action;
        input.has_value = has_value;
        input.value = value;
        input.has_x = has_x;
        input.has_y = has_y;
        input.x = static_cast<int>(x);
        input.y = static_cast<int>(y);
        auto validated = application::validate_ui_act(input);
        if (!validated) return json_error(id, validated.error().code, validated.error().message_key);
        application::UiAct act = *validated;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            if (!limiter_.allow(now)) {
                std::string extra = "\"retry_ms\":" + std::to_string(std::max<int64_t>(1, limiter_.retry_after_ms(now)));
                std::string out;
                json_error_extra(id, "rate_limited", "actions are rate limited", extra, out);
                return out;
            }
        }
        if (!hooks_.inject) return json_error(id, "injection_unavailable", "virtual input is not configured");
        if (!hooks_.inject(act)) return json_error(id, "queue_full", "virtual input queue is full");
        std::string fields = "\"accepted\":true,\"action\":" + json_quote(application::ui_act_name(act.kind));
        if (act.kind == application::UiActKind::Tab || act.kind == application::UiActKind::Filter)
            fields += ",\"value\":" + json_quote(act.value);
        return json_ok_fields(id, fields);
    }

    std::string handle_logs(int64_t id, const JsonObject &req) {
        std::string err;
        if (!only_fields(req, {"id", "cmd", "since", "limit", "level", "tag", "grep"}, err))
            return json_error(id, "unknown_field", err);
        int64_t since = 0, limit = static_cast<int64_t>(kDefaultLogLimit);
        bool has = false;
        if (!opt_int(req, "since", since, has, err)) return json_error(id, "invalid_field", err);
        if (has && since < 0) return json_error(id, "invalid_value", "since must be >= 0");
        has = false;
        if (!opt_int(req, "limit", limit, has, err)) return json_error(id, "invalid_field", err);
        if (has && limit < 0) return json_error(id, "invalid_value", "limit must be >= 0");
        if (limit <= 0) limit = 1;
        if (limit > static_cast<int64_t>(DiagnosticLogRing::kMaxQueryLimit))
            limit = static_cast<int64_t>(DiagnosticLogRing::kMaxQueryLimit);
        std::string level, tag, grep;
        bool pl = false, pt = false, pg = false;
        if (!opt_string(req, "level", level, pl, err)) return json_error(id, "invalid_field", err);
        if (!opt_string(req, "tag", tag, pt, err)) return json_error(id, "invalid_field", err);
        if (!opt_string(req, "grep", grep, pg, err)) return json_error(id, "invalid_field", err);
        if (pl && !level.empty() && level != "debug" && level != "info" && level != "warn" && level != "error")
            return json_error(id, "invalid_value", "level must be debug, info, warn or error");
        if (tag.size() > 64) return json_error(id, "invalid_value", "tag is too long");
        if (grep.size() > 256) return json_error(id, "invalid_value", "grep is too long");
        LogQuery q;
        q.since = static_cast<uint64_t>(since);
        q.limit = static_cast<size_t>(limit);
        q.level = level;
        q.tag = tag;
        q.contains = grep;
        std::vector<DiagnosticLogRecord> records;
        uint64_t latest = 0;
        {
            std::lock_guard<std::mutex> lock(ring_mutex_);
            records = ring_.query(q);
            latest = ring_.latest_seq();
        }
        std::string logs = "[";
        uint64_t next = static_cast<uint64_t>(since);
        for (size_t i = 0; i < records.size(); i++) {
            if (i) logs += ",";
            const auto &r = records[i];
            logs += "{\"seq\":" + std::to_string(r.seq);
            logs += ",\"time\":" + json_quote(r.time);
            logs += ",\"level\":" + json_quote(r.level);
            logs += ",\"tag\":" + json_quote(r.tag);
            logs += ",\"message\":" + json_quote(r.message) + "}";
            next = r.seq;
        }
        logs += "]";
        return json_ok_fields(id, "\"logs\":" + logs + ",\"next\":" + std::to_string(next) +
                                     ",\"latest\":" + std::to_string(latest));
    }

    std::string handle_marker(int64_t id, const JsonObject &req) {
        std::string err;
        if (!only_fields(req, {"id", "cmd", "name", "detail"}, err)) return json_error(id, "unknown_field", err);
        std::string name, detail;
        bool has_name = false, has_detail = false;
        if (!opt_string(req, "name", name, has_name, err)) return json_error(id, "invalid_field", err);
        if (!opt_string(req, "detail", detail, has_detail, err)) return json_error(id, "invalid_field", err);
        if (!has_name || name.empty()) return json_error(id, "missing_field", "name is required");
        if (name.size() > 128) return json_error(id, "invalid_value", "name is too long");
        if (detail.size() > 1024) return json_error(id, "invalid_value", "detail is too long");
        std::string message = name;
        if (!detail.empty()) message += ": " + detail;
        uint64_t seq = 0;
        {
            auto terms = terms_copy();
            std::lock_guard<std::mutex> lock(ring_mutex_);
            seq = ring_.add(format_time(wall_ms()), "info", "marker", message, terms);
        }
        return json_ok_fields(id, "\"seq\":" + std::to_string(seq));
    }

    std::string handle_lock(int64_t id, const JsonObject &req) {
        std::string err;
        if (!only_fields(req, {"id", "cmd", "owner", "ttl_ms"}, err)) return json_error(id, "unknown_field", err);
        std::string owner = "worker";
        int64_t ttl = application::kLeaseDefaultTtlMs;
        bool ho = false, ht = false;
        if (!opt_string(req, "owner", owner, ho, err)) return json_error(id, "invalid_field", err);
        if (!opt_int(req, "ttl_ms", ttl, ht, err)) return json_error(id, "invalid_field", err);
        if (owner.empty() || owner.size() > 64) return json_error(id, "invalid_value", "owner must be 1..64 bytes");
        ttl = application::clamp_lease_ttl_ms(ttl);
        int64_t now = mono_ms();
        std::string token;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            token = make_token(++token_counter_);
            if (!lease_.acquire(application::redact_secrets(owner), token, now, ttl)) {
                return json_error(id, "lease_busy", "another worker holds the TV automation lease");
            }
        }
        return json_ok_fields(id, "\"lease\":" + json_quote(token) + ",\"owner\":" +
                                     json_quote(application::redact_secrets(owner)) +
                                     ",\"ttl_ms\":" + std::to_string(ttl));
    }

    std::string handle_unlock(int64_t id, const JsonObject &req) {
        std::string err;
        if (!only_fields(req, {"id", "cmd", "lease"}, err)) return json_error(id, "unknown_field", err);
        std::string token;
        bool has = false;
        if (!opt_string(req, "lease", token, has, err)) return json_error(id, "invalid_field", err);
        if (!has || token.empty()) return json_error(id, "missing_field", "lease is required");
        int64_t now = mono_ms();
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!lease_.active(now)) return json_ok_fields(id, "\"released\":true");
        if (!lease_.validate(token, now)) return json_error(id, "lease_mismatch", "lease does not match the active holder");
        lease_.release(token);
        return json_ok_fields(id, "\"released\":true");
    }

    std::string handle_panic(int64_t id) {
        if (hooks_.clear_input) hooks_.clear_input();
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            lease_.clear();
            panic_latch_ = true;
        }
        auto task = enqueue_main(MainTask::Kind::Panic, id);
        bool applied = task->wait_for(500, running_);
        record_event_impl({"marker", "panic", "automation stopped; lease released"});
        return json_ok_fields(id, "\"panic\":true,\"lease_released\":true,\"applied\":" +
                                     (applied ? std::string("true") : std::string("false")));
    }
};
#endif

LocalDiagnostics::LocalDiagnostics(LocalDiagnosticsOptions options, DiagnosticHooks hooks)
    : impl_(std::make_unique<Impl>(std::move(options), std::move(hooks))) {}

LocalDiagnostics::~LocalDiagnostics() = default;

bool LocalDiagnostics::start(std::string *error) { return impl_->start(error); }

void LocalDiagnostics::stop() { impl_->stop(); }

bool LocalDiagnostics::running() const { return impl_->running_.load(); }

void LocalDiagnostics::poll() { impl_->poll_main(); }

void LocalDiagnostics::set_wake_callback(std::function<void()> cb) { impl_->set_wake(std::move(cb)); }

void LocalDiagnostics::record_log(ports::LogLevel level, const char *tag, const std::string &message) {
    impl_->record_log_impl(level, tag, message);
}

void LocalDiagnostics::record_event(const ports::DiagnosticEvent &event) { impl_->record_event_impl(event); }

void LocalDiagnostics::add_private_terms(const std::vector<std::string> &terms) { impl_->add_terms_impl(terms); }

std::string LocalDiagnostics::socket_path() const { return impl_->options_.socket_path; }

}  // namespace xs::diagnostics
