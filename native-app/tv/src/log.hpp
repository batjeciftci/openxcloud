// Tiny thread-safe logger to stderr (redirected to a file when running as a webOS app).
#pragma once

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

namespace xs {

inline std::mutex &log_mutex() {
    static std::mutex m;
    return m;
}

inline bool &log_debug_enabled() {
    static bool enabled = false;
    return enabled;
}

inline std::deque<std::string> &log_ring() {
    static std::deque<std::string> r;
    return r;
}

// Last n log lines (for on-screen diagnostics while connecting a session).
inline std::vector<std::string> log_tail(size_t n) {
    std::lock_guard<std::mutex> lock(log_mutex());
    const auto &r = log_ring();
    size_t count = std::min(n, r.size());
    return std::vector<std::string>(r.end() - static_cast<long>(count), r.end());
}

template <typename... Args>
void log_line(char level, const char *tag, const char *fmt, Args... args) {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    tm t;
    localtime_r(&ts.tv_sec, &t);
    char msg[1024];
    if constexpr (sizeof...(args) == 0) snprintf(msg, sizeof msg, "%s", fmt);
    else snprintf(msg, sizeof msg, fmt, args...);
    char line[1152];
    snprintf(line, sizeof line, "%02d:%02d:%02d.%03ld %c %-8s %s", t.tm_hour, t.tm_min, t.tm_sec,
             ts.tv_nsec / 1000000, level, tag, msg);
    std::lock_guard<std::mutex> lock(log_mutex());
    fputs(line, stderr);
    fputc('\n', stderr);
    auto &ring = log_ring();
    ring.emplace_back(line);
    while (ring.size() > 160) ring.pop_front();
}

}  // namespace xs

#define LOGI(tag, ...) ::xs::log_line('I', tag, __VA_ARGS__)
#define LOGW(tag, ...) ::xs::log_line('W', tag, __VA_ARGS__)
#define LOGE(tag, ...) ::xs::log_line('E', tag, __VA_ARGS__)
#define LOGD(tag, ...) do { if (::xs::log_debug_enabled()) ::xs::log_line('D', tag, __VA_ARGS__); } while (0)
