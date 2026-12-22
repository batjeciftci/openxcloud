// Bounded log queue policy + async single-writer pump for adapter/platform logging sinks.
// Producers only enqueue (bounded copy, never I/O); one background thread drains records.
#pragma once

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "core/ports/log_port.hpp"

namespace xs::log_detail {

struct LogRecord {
    ports::LogLevel level = ports::LogLevel::Info;
    std::string tag;
    std::string message;
};

struct LogQueueLimits {
    size_t max_records = 512;
    size_t max_bytes = 128 * 1024;
    size_t max_message_bytes = 2048;
    size_t max_tag_bytes = 32;
};

// Pure bounded FIFO policy (caller owns synchronization). On overflow, drops the oldest
// debug/info/warn record or rejects an incoming lower-priority record before evicting a
// more severe one; recent errors/warnings survive while debug/info bursts are shed.
class BoundedLogQueue {
public:
    explicit BoundedLogQueue(LogQueueLimits limits = {}) : limits_(limits) {}

    bool push(ports::LogLevel level, const char *tag, const std::string &message) {
        const std::string_view tag_view = tag ? std::string_view(tag) : std::string_view();
        size_t tag_len = std::min(tag_view.size(), limits_.max_tag_bytes);
        tag_len = std::min(tag_len, limits_.max_bytes);
        size_t msg_len = std::min(message.size(), limits_.max_message_bytes);
        msg_len = std::min(msg_len, limits_.max_bytes - tag_len);
        const size_t rec_bytes = tag_len + msg_len;
        const size_t incoming_priority = priority(level);

        auto fits = [&] {
            return limits_.max_records > 0 && records_.size() < limits_.max_records &&
                   bytes_ + rec_bytes <= limits_.max_bytes;
        };
        if (!fits()) {
            if (limits_.max_records == 0 || rec_bytes > limits_.max_bytes) {
                dropped_++;
                return false;
            }
            // Verify evicting every eligible record is enough before mutating the queue, so a
            // rejected push never removes existing entries.
            size_t evictable_count = 0;
            size_t evictable_bytes = 0;
            for (const auto &rec : records_) {
                if (priority(rec.level) <= incoming_priority) {
                    evictable_count++;
                    evictable_bytes += record_bytes(rec);
                }
            }
            const size_t min_count = records_.size() - evictable_count;
            const size_t min_bytes = bytes_ - evictable_bytes;
            if (min_count >= limits_.max_records || min_bytes + rec_bytes > limits_.max_bytes) {
                dropped_++;
                return false;
            }
            while (!fits()) {
                auto victim = evictable(incoming_priority);
                bytes_ -= record_bytes(*victim);
                records_.erase(victim);
                dropped_++;
            }
        }

        LogRecord rec;
        rec.level = level;
        if (tag_len > 0) rec.tag.assign(tag_view.data(), tag_len);
        if (msg_len > 0) rec.message.assign(message.data(), msg_len);
        records_.push_back(std::move(rec));
        bytes_ += rec_bytes;
        return true;
    }

    bool pop(LogRecord &out) {
        if (records_.empty()) return false;
        out = std::move(records_.front());
        bytes_ -= record_bytes(out);
        records_.pop_front();
        return true;
    }

    bool empty() const { return records_.empty(); }
    size_t size() const { return records_.size(); }
    size_t bytes() const { return bytes_; }
    uint64_t dropped() const { return dropped_; }

private:
    static size_t priority(ports::LogLevel level) {
        switch (level) {
            case ports::LogLevel::Debug: return 0;
            case ports::LogLevel::Info: return 1;
            case ports::LogLevel::Warn: return 2;
            case ports::LogLevel::Error: return 3;
        }
        return 3;
    }

    static size_t record_bytes(const LogRecord &rec) { return rec.tag.size() + rec.message.size(); }

    std::deque<LogRecord>::iterator evictable(size_t incoming_priority) {
        auto best = records_.end();
        size_t best_priority = incoming_priority + 1;
        for (auto it = records_.begin(); it != records_.end(); ++it) {
            const size_t p = priority(it->level);
            if (p <= incoming_priority && p < best_priority) {
                best = it;
                best_priority = p;
                if (p == 0) break;
            }
        }
        return best;
    }

    LogQueueLimits limits_;
    std::deque<LogRecord> records_;
    size_t bytes_ = 0;
    uint64_t dropped_ = 0;
};

// Single background writer around BoundedLogQueue. start() spawns the thread; stop() flushes
// queued records and joins; log() only takes the short queue lock and never waits for I/O.
class AsyncLogQueue {
public:
    using Consumer = std::function<void(const LogRecord &)>;

    AsyncLogQueue(LogQueueLimits limits, Consumer consumer)
        : queue_(limits), consumer_(std::move(consumer)) {}
    ~AsyncLogQueue() { stop(); }

    AsyncLogQueue(const AsyncLogQueue &) = delete;
    AsyncLogQueue &operator=(const AsyncLogQueue &) = delete;

    void start() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (started_ || stopping_) return;
        thread_ = std::thread([this] { run(); });
        started_ = true;
    }

    void log(ports::LogLevel level, const char *tag, const std::string &message) {
        bool pushed = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) return;
            pushed = queue_.push(level, tag, message);
        }
        if (pushed) cv_.notify_one();
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!started_) {
                stopping_ = true;
                return;
            }
            stopping_ = true;
        }
        cv_.notify_all();
        if (thread_.joinable()) thread_.join();
    }

private:
    void run() {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
            if (queue_.empty()) {
                if (stopping_) break;
                continue;
            }
            LogRecord record;
            if (!queue_.pop(record)) continue;
            lock.unlock();
            if (consumer_) consumer_(record);
            lock.lock();
        }
    }

    BoundedLogQueue queue_;
    Consumer consumer_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::thread thread_;
    bool started_ = false;
    bool stopping_ = false;
};

}  // namespace xs::log_detail
