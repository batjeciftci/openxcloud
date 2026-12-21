// Lock-free hot-path accumulator for media-path call durations (video/audio feeder threads,
// transport callbacks and the UI/background thread snapshot). No allocation and no mutex on the
// per-frame path; timing work is skipped entirely unless debug logging is enabled.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <type_traits>
#include <utility>

#include "core/domain/stats.hpp"
#include "core/ports/log_port.hpp"

namespace xs {

inline constexpr int64_t kFeedSlowThresholdUs = 5000;  // 5 ms call counts as slow

class FeedTimingCounter {
public:
    void record_us(int64_t duration_us) {
        if (duration_us < 0) duration_us = 0;
        calls_.fetch_add(1, std::memory_order_relaxed);
        last_us_.store(duration_us, std::memory_order_relaxed);
        if (duration_us >= kFeedSlowThresholdUs) slow_.fetch_add(1, std::memory_order_relaxed);
        int64_t prev = max_us_.load(std::memory_order_relaxed);
        while (duration_us > prev &&
               !max_us_.compare_exchange_weak(prev, duration_us, std::memory_order_relaxed)) {
        }
    }

    void reset() {
        calls_.store(0, std::memory_order_relaxed);
        slow_.store(0, std::memory_order_relaxed);
        last_us_.store(-1, std::memory_order_relaxed);
        max_us_.store(0, std::memory_order_relaxed);
    }

    FeedTimingStats snapshot() const {
        FeedTimingStats out;
        out.calls = calls_.load(std::memory_order_relaxed);
        out.slow_calls = slow_.load(std::memory_order_relaxed);
        out.last_us = last_us_.load(std::memory_order_relaxed);
        out.max_us = max_us_.load(std::memory_order_relaxed);
        return out;
    }

private:
    std::atomic<uint64_t> calls_{0};
    std::atomic<uint64_t> slow_{0};
    std::atomic<int64_t> last_us_{-1};
    std::atomic<int64_t> max_us_{0};
};

template <typename Fn>
decltype(auto) timed_debug_call(FeedTimingCounter &counter, Fn &&call) {
    if (!ports::log_debug_enabled()) return std::forward<Fn>(call)();
    const auto start = std::chrono::steady_clock::now();
    if constexpr (std::is_void_v<decltype(std::forward<Fn>(call)())>) {
        std::forward<Fn>(call)();
        counter.record_us(std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::steady_clock::now() - start)
                              .count());
    } else {
        auto result = std::forward<Fn>(call)();
        counter.record_us(std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::steady_clock::now() - start)
                              .count());
        return result;
    }
}

}  // namespace xs
