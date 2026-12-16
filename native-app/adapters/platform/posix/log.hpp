// Posix log adapter: stderr writer + in-memory ring for the on-screen log overlay.
// Composition roots install it with install_posix_log(); adapters log through core/ports/log_port.hpp.
#pragma once

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "core/ports/log_port.hpp"

namespace xs {

inline std::mutex &log_mutex() {
    static std::mutex m;
    return m;
}

inline std::deque<std::string> &log_ring() {
    static std::deque<std::string> r;
    return r;
}

class PosixLog : public ports::LogPort {
public:
    void log(ports::LogLevel level, const char *tag, const std::string &message) override {
        char lvl = level == ports::LogLevel::Debug ? 'D'
                   : level == ports::LogLevel::Info ? 'I'
                   : level == ports::LogLevel::Warn ? 'W'
                                                    : 'E';
        timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        tm t;
        localtime_r(&ts.tv_sec, &t);
        char line[128];
        snprintf(line, sizeof line, "%02d:%02d:%02d.%03ld %c %-8s ", t.tm_hour, t.tm_min, t.tm_sec,
                 ts.tv_nsec / 1000000, lvl, tag ? tag : "");
        std::string full = std::string(line) + message;
        std::lock_guard<std::mutex> lock(log_mutex());
        fputs(full.c_str(), stderr);
        fputc('\n', stderr);
        auto &ring = log_ring();
        ring.emplace_back(std::move(full));
        while (ring.size() > 160) ring.pop_front();
    }
};

inline PosixLog &posix_log() {
    static PosixLog sink;
    return sink;
}

inline void install_posix_log() { ports::set_log_port(&posix_log()); }

// Last n log lines (for on-screen diagnostics while connecting a session).
inline std::vector<std::string> log_tail(size_t n) {
    std::lock_guard<std::mutex> lock(log_mutex());
    const auto &r = log_ring();
    size_t count = std::min(n, r.size());
    return std::vector<std::string>(r.end() - static_cast<long>(count), r.end());
}

}  // namespace xs
