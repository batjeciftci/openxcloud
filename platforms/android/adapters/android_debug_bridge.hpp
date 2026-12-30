// Debug-only Android loopback TCP diagnostics bridge (127.0.0.1:19847 -> LocalDiagnostics Unix socket).
// Strictly gated on BuildConfig.DEBUG && intent extra xc_debug=true; never started in Release APKs.
// Auto-detects raw LocalDiagnostics NDJSON lines and HTTP/1.1 requests (GET /state, /ping, /logs,
// /screenshot, POST /act, /rpc) on the same loopback listener for `adb forward tcp:19847 tcp:19847`.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace xs::android {

inline constexpr uint16_t kDebugDiagnosticsPort = 19847;

class AndroidDebugBridge {
public:
    AndroidDebugBridge(std::string unix_socket_path, uint16_t port = kDebugDiagnosticsPort);
    ~AndroidDebugBridge();

    AndroidDebugBridge(const AndroidDebugBridge &) = delete;
    AndroidDebugBridge &operator=(const AndroidDebugBridge &) = delete;

    bool start(std::string *error = nullptr);
    void stop();
    bool running() const { return running_.load(std::memory_order_acquire); }
    uint16_t port() const { return port_; }

private:
    void serve_loop();
    void handle_client(int client_fd);
    std::string relay_ndjson(const std::string &request_line);

    std::string unix_socket_path_;
    uint16_t port_ = kDebugDiagnosticsPort;
    std::atomic<int> listen_fd_{-1};
    std::atomic<bool> running_{false};
    std::thread server_thread_;
};

}  // namespace xs::android
