// Deterministic host lifecycle check for EvdevGamepad start/stop/restart and destructor joins.
// Does not require /dev/input devices: discovery handles a missing or empty input directory.
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

#include "adapters/input/evdev/input_evdev.hpp"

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

static void test_start_stop_restart_and_destructor() {
    auto noop = [](int, const GamepadState &, bool, const std::string &) {};
    const auto bounded_stop = [](EvdevGamepad &pad) {
        const auto start = std::chrono::steady_clock::now();
        pad.stop();
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
            .count();
    };

    {
        EvdevGamepad pad;
        pad.stop();  // idempotent before start
        pad.start(noop);
        pad.start(noop);  // ignored while already running
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(bounded_stop(pad) < 1500);
        CHECK(bounded_stop(pad) < 1500);  // idempotent after stop
        pad.start(noop);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        CHECK(bounded_stop(pad) < 1500);
    }
    {
        EvdevGamepad pad;
        pad.start(noop);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }  // destructor stops and joins threads/channels
}

int main() {
    test_start_stop_restart_and_destructor();
    printf("evdev lifecycle: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
