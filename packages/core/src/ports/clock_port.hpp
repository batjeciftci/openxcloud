// Clock port: injectable monotonic time and sleep for deterministic application logic.
#pragma once

#include <cstdint>

namespace xs::ports {

class ClockPort {
public:
    virtual ~ClockPort() = default;
    virtual int64_t monotonic_ms() = 0;
    virtual double unix_seconds() = 0;
    virtual void sleep_ms(int ms) = 0;
};

}  // namespace xs::ports
