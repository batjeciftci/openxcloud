// Monotonic clock helpers shared by the split WebRTC transport translation units.
#pragma once

#include <chrono>
#include <cstdint>

namespace xs::stream_detail {

inline int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline int64_t steady_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace xs::stream_detail
