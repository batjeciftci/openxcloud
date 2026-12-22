// Deterministic host lifecycle check for EvdevGamepad start/stop/restart, destructor joins and
// the no-wake-fd bounded-poll fallback. Does not require /dev/input devices.
#include <sys/resource.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "adapters/input/evdev/input_evdev.hpp"
#include "core/ports/log_port.hpp"

using namespace xs;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                         \
    do {                                                                    \
        g_checks++;                                                         \
        if (!(cond)) {                                                      \
            g_fail++;                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

static void noop_callback(int, const GamepadState &, bool, const std::string &) {}

static long long bounded_stop(EvdevGamepad &pad) {
    const auto start = std::chrono::steady_clock::now();
    pad.stop();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
}

struct RecordingLog : ports::LogPort {
    std::atomic<bool> fallback_logged{false};
    std::atomic<bool> thread_failed{false};

    void log(ports::LogLevel, const char *, const std::string &message) override {
        if (message.find("bounded polling fallback") != std::string::npos) fallback_logged.store(true);
        if (message.find("thread start failed") != std::string::npos) thread_failed.store(true);
    }
};

static void test_start_stop_restart_and_destructor() {
    {
        EvdevGamepad pad;
        pad.stop();  // idempotent before start
        pad.start(noop_callback);
        pad.start(noop_callback);  // ignored while already running
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(bounded_stop(pad) < 1500);
        CHECK(bounded_stop(pad) < 1500);  // idempotent after stop
        pad.start(noop_callback);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(bounded_stop(pad) < 1500);
    }
    {
        EvdevGamepad pad;
        pad.start(noop_callback);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }  // destructor stops and joins threads/channels
}

static void test_wake_fallback_lifecycle() {
    struct rlimit original {};
    if (getrlimit(RLIMIT_NOFILE, &original) != 0) {
        CHECK(false);
        return;
    }
    RecordingLog log;
    ports::set_log_port(&log);
    struct rlimit lowered = original;
    lowered.rlim_cur = 0;  // force eventfd and self-pipe creation to fail
    CHECK(setrlimit(RLIMIT_NOFILE, &lowered) == 0);
    {
        EvdevGamepad pad;
        pad.start(noop_callback);
        pad.start(noop_callback);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(bounded_stop(pad) < 1500);
        pad.start(noop_callback);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(bounded_stop(pad) < 1500);
    }
    CHECK(log.fallback_logged.load());
    CHECK(!log.thread_failed.load());
    CHECK(setrlimit(RLIMIT_NOFILE, &original) == 0);
    ports::set_log_port(nullptr);
}

int main() {
    test_start_stop_restart_and_destructor();
    test_wake_fallback_lifecycle();
    printf("evdev lifecycle: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
