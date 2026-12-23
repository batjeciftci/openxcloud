// Posix log adapter: async bounded stderr writer + in-memory ring for the on-screen log overlay.
// Composition roots install it with install_posix_log(); adapters log through core/ports/log_port.hpp.
#pragma once

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "adapters/platform/posix/log_queue.hpp"
#include "core/ports/log_port.hpp"

namespace xs {

class PosixLog : public ports::LogPort {
public:
    PosixLog()
        : queue_(log_detail::LogQueueLimits{}, [this](const log_detail::LogRecord &record) { write_record(record); }) {
        queue_.start();
    }

    void log(ports::LogLevel level, const char *tag, const std::string &message) override {
        queue_.log(level, tag, message);
    }

    // Snapshot of the last n lines; never waits for stderr I/O.
    std::vector<std::string> tail(size_t n) const {
        std::lock_guard<std::mutex> lock(ring_mutex_);
        const size_t count = std::min(n, ring_.size());
        return std::vector<std::string>(ring_.end() - static_cast<long>(count), ring_.end());
    }

private:
    void write_record(const log_detail::LogRecord &record) {
        const char lvl = record.level == ports::LogLevel::Debug ? 'D'
                         : record.level == ports::LogLevel::Info ? 'I'
                         : record.level == ports::LogLevel::Warn ? 'W'
                                                                 : 'E';
        timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        tm t;
        localtime_r(&ts.tv_sec, &t);
        char prefix[128];
        const int n = snprintf(prefix, sizeof prefix, "%02d:%02d:%02d.%03ld %c %-8s ", t.tm_hour, t.tm_min,
                               t.tm_sec, ts.tv_nsec / 1000000, lvl, record.tag.c_str());
        std::string line;
        line.reserve(record.message.size() + sizeof prefix);
        if (n > 0) line.append(prefix, std::min(static_cast<size_t>(n), sizeof(prefix) - 1));
        line.append(record.message);
        {
            std::lock_guard<std::mutex> lock(ring_mutex_);
            ring_.push_back(line);
            while (ring_.size() > 160) ring_.pop_front();
        }
        fwrite(line.data(), 1, line.size(), stderr);
        fputc('\n', stderr);
    }

    mutable std::mutex ring_mutex_;
    std::deque<std::string> ring_;
    log_detail::AsyncLogQueue queue_;
};

inline PosixLog &posix_log() {
    static PosixLog sink;
    return sink;
}

inline void install_posix_log() { ports::set_log_port(&posix_log()); }

// Last n log lines (for on-screen diagnostics while connecting a session).
inline std::vector<std::string> log_tail(size_t n) { return posix_log().tail(n); }

}  // namespace xs
