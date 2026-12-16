// Posix clock adapter: monotonic/wall time and sleep for the app loop.
#pragma once

#include <chrono>
#include <cstdint>
#include <thread>

#include "core/ports/clock_port.hpp"

namespace xs {

class PosixClock : public ports::ClockPort {
public:
    int64_t monotonic_ms() override {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }
    double unix_seconds() override {
        return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    }
    void sleep_ms(int ms) override {
        if (ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
};

}  // namespace xs
