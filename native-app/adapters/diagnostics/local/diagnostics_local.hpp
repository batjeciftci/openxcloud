// Local-only diagnostics bridge adapter: opt-in Unix domain socket in the app-private dir.
// No network/LAN bind, no telemetry, bounded memory and a single driver lease + rate limiter.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/application/ui_automation.hpp"
#include "core/ports/diagnostics_port.hpp"

namespace xs::diagnostics {

constexpr size_t kDefaultMaxFrameBytes = 8192;

struct DiagnosticImage {
    std::string mode;  // "ui" or "full"
    std::string mime;  // "image/bmp" or "image/png"
    int width = 0;
    int height = 0;
    std::vector<uint8_t> bytes;
    std::string note;
};

struct DiagnosticHooks {
    // Main-thread hooks (invoked from LocalDiagnostics::poll()).
    std::function<ports::DiagnosticState()> get_state;
    // Requests one UI readback; the host calls done(image, "") or done({}, error) on the main
    // thread (normally right before SDL_RenderPresent while the frame is rendered).
    std::function<void(std::function<void(DiagnosticImage, std::string)>)> request_ui_screenshot;
    std::function<DiagnosticImage(std::string &error)> capture_full_screenshot;
    std::function<void()> panic;
    // Thread-safe hook used by bridge `act` (wired to the virtual InputSourcePort adapter).
    std::function<bool(const application::UiAct &)> inject;
    // Thread-safe hook used by panic/stop (drops queued virtual input).
    std::function<void()> clear_input;
};

struct LocalDiagnosticsOptions {
    std::string socket_path;  // app-private Unix domain socket; never binds TCP/LAN
    size_t ring_capacity = 512;
    size_t max_message_bytes = 2048;
    size_t max_frame_bytes = kDefaultMaxFrameBytes;
    size_t max_clients = 8;
    int64_t action_min_interval_ms = application::kActionMinIntervalMs;
    int main_task_timeout_ms = 2000;
    int full_screenshot_timeout_ms = 8000;
};

class LocalDiagnostics : public ports::DiagnosticsPort {
public:
    LocalDiagnostics(LocalDiagnosticsOptions options, DiagnosticHooks hooks);
    ~LocalDiagnostics() override;

    LocalDiagnostics(const LocalDiagnostics &) = delete;
    LocalDiagnostics &operator=(const LocalDiagnostics &) = delete;

    // Starts the local Unix socket server thread. Safe to call when disabled by not constructing.
    bool start(std::string *error = nullptr);
    void stop();
    bool running() const;

    // Main-thread pump (call once per app tick when the bridge is enabled).
    void poll();

    // Wakes the main loop when a bridge request is queued (thread-safe, set before start).
    void set_wake_callback(std::function<void()> cb);

    // DiagnosticsPort (thread-safe).
    void record_log(ports::LogLevel level, const char *tag, const std::string &message) override;
    void record_event(const ports::DiagnosticEvent &event) override;

    // Registers known private literals (current gamertag/display name/device code) to redact
    // defensively from logs, events and snapshots (thread-safe, bounded).
    void add_private_terms(const std::vector<std::string> &terms);

    std::string socket_path() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace xs::diagnostics
