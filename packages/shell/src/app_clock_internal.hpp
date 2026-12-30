// Internal steady-clock helpers shared across the split TV shell translation units.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

namespace xs::tv::app_detail {

inline constexpr int64_t kShellHousekeepingMs = 100;
inline constexpr auto kStreamStartHint = std::chrono::seconds(6);

inline int64_t steady_now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline int64_t steady_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

inline int64_t remaining_ms(std::chrono::steady_clock::time_point due,
                            std::chrono::steady_clock::time_point now) {
    if (now >= due) return 0;
    const int64_t us = std::chrono::duration_cast<std::chrono::microseconds>(due - now).count();
    return std::max<int64_t>(1, (us + 999) / 1000);
}

}  // namespace xs::tv::app_detail
