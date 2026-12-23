// Deterministic host tests for the bounded async log queue drop/ordering policy and log port swap.
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "adapters/platform/posix/log_queue.hpp"

using namespace xs;
using xs::ports::LogLevel;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                         \
    do {                                                                    \
        g_checks++;                                                         \
        if (!(cond)) {                                                      \
            g_fail++;                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                   \
    } while (0)

#define CHECK_EQ(a, b)                                                                           \
    do {                                                                                         \
        g_checks++;                                                                              \
        auto _a = (a);                                                                           \
        auto _b = (b);                                                                           \
        if (!(_a == _b)) {                                                                       \
            g_fail++;                                                                            \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);               \
        }                                                                                        \
    } while (0)

static log_detail::LogQueueLimits limits(size_t records, size_t bytes, size_t message, size_t tag) {
    log_detail::LogQueueLimits l;
    l.max_records = records;
    l.max_bytes = bytes;
    l.max_message_bytes = message;
    l.max_tag_bytes = tag;
    return l;
}

static void test_fifo_and_bounds() {
    log_detail::BoundedLogQueue q(limits(3, 100, 16, 8));
    CHECK(q.push(LogLevel::Info, "main", "one"));
    CHECK(q.push(LogLevel::Warn, "input", "two"));
    CHECK(q.push(LogLevel::Error, "video", "three"));
    CHECK_EQ(q.size(), size_t(3));
    CHECK_EQ(q.bytes(), size_t(25));
    log_detail::LogRecord r;
    CHECK(q.pop(r));
    CHECK_EQ(r.message, std::string("one"));
    CHECK_EQ(q.bytes(), size_t(18));
    CHECK(q.pop(r));
    CHECK_EQ(r.message, std::string("two"));
    CHECK(q.pop(r));
    CHECK_EQ(r.message, std::string("three"));
    CHECK(q.empty());
    CHECK_EQ(q.bytes(), size_t(0));
}

static void test_order_and_priority_drops() {
    log_detail::BoundedLogQueue q(limits(3, 1000, 32, 8));
    CHECK(q.push(LogLevel::Debug, "in", "d1"));
    CHECK(q.push(LogLevel::Info, "in", "i2"));
    CHECK(q.push(LogLevel::Warn, "in", "w3"));
    CHECK(q.push(LogLevel::Info, "in", "i4"));
    CHECK_EQ(q.size(), size_t(3));
    CHECK_EQ(q.dropped(), uint64_t(1));

    log_detail::LogRecord r;
    CHECK(q.pop(r));
    CHECK_EQ(r.message, std::string("i2"));
    CHECK(q.pop(r));
    CHECK_EQ(r.message, std::string("w3"));
    CHECK(q.pop(r));
    CHECK_EQ(r.message, std::string("i4"));

    log_detail::BoundedLogQueue lower(limits(2, 1000, 32, 8));
    CHECK(lower.push(LogLevel::Warn, "in", "w1"));
    CHECK(lower.push(LogLevel::Error, "in", "e1"));
    CHECK(!lower.push(LogLevel::Info, "in", "i-rejected"));
    CHECK_EQ(lower.size(), size_t(2));
    CHECK_EQ(lower.dropped(), uint64_t(1));
    CHECK(lower.push(LogLevel::Error, "in", "e2"));
    CHECK_EQ(lower.size(), size_t(2));
    CHECK_EQ(lower.dropped(), uint64_t(2));
    CHECK(lower.pop(r));
    CHECK_EQ(r.message, std::string("e1"));
    CHECK(lower.pop(r));
    CHECK_EQ(r.message, std::string("e2"));
}

static void test_recent_errors_survive() {
    log_detail::BoundedLogQueue q(limits(2, 1000, 32, 8));
    CHECK(q.push(LogLevel::Error, "in", "e1"));
    CHECK(q.push(LogLevel::Error, "in", "e2"));
    CHECK(q.push(LogLevel::Error, "in", "e3"));
    log_detail::LogRecord r;
    CHECK(q.pop(r));
    CHECK_EQ(r.message, std::string("e2"));
    CHECK(q.pop(r));
    CHECK_EQ(r.message, std::string("e3"));
    CHECK_EQ(q.dropped(), uint64_t(1));
}

static void test_rejected_push_is_atomic() {
    // Exact review repro: evicting the only eligible (Info) record still cannot fit the incoming
    // Warn record, so the queue must remain unchanged with only the incoming record dropped.
    log_detail::BoundedLogQueue q(limits(10, 12, 8, 2));
    CHECK(q.push(LogLevel::Info, "ii", "1234"));
    CHECK(q.push(LogLevel::Error, "ee", "1234"));
    CHECK(!q.push(LogLevel::Warn, "ww", "12345"));
    CHECK_EQ(q.size(), size_t(2));
    CHECK_EQ(q.bytes(), size_t(12));
    CHECK_EQ(q.dropped(), uint64_t(1));
    log_detail::LogRecord r;
    CHECK(q.pop(r));
    CHECK_EQ(r.level, LogLevel::Info);
    CHECK_EQ(r.tag, std::string("ii"));
    CHECK_EQ(r.message, std::string("1234"));
    CHECK(q.pop(r));
    CHECK_EQ(r.level, LogLevel::Error);
    CHECK_EQ(r.tag, std::string("ee"));
    CHECK_EQ(r.message, std::string("1234"));

    log_detail::BoundedLogQueue reject_debug(limits(10, 12, 8, 2));
    CHECK(reject_debug.push(LogLevel::Debug, "dd", "1234"));
    CHECK(reject_debug.push(LogLevel::Error, "ee", "1234"));
    CHECK(!reject_debug.push(LogLevel::Warn, "ww", "12345"));
    CHECK_EQ(reject_debug.size(), size_t(2));
    CHECK_EQ(reject_debug.bytes(), size_t(12));
    CHECK_EQ(reject_debug.dropped(), uint64_t(1));
    CHECK(reject_debug.pop(r));
    CHECK_EQ(r.level, LogLevel::Debug);
    CHECK(reject_debug.pop(r));
    CHECK_EQ(r.level, LogLevel::Error);
}

static void test_mixed_priority_eviction() {
    log_detail::BoundedLogQueue q(limits(10, 18, 8, 2));
    CHECK(q.push(LogLevel::Debug, "dd", "1234"));
    CHECK(q.push(LogLevel::Info, "ii", "1234"));
    CHECK(q.push(LogLevel::Error, "ee", "1234"));
    CHECK_EQ(q.bytes(), size_t(18));
    CHECK(q.push(LogLevel::Warn, "ww", "1234"));
    CHECK_EQ(q.size(), size_t(3));
    CHECK_EQ(q.bytes(), size_t(18));
    CHECK_EQ(q.dropped(), uint64_t(1));

    log_detail::LogRecord r;
    CHECK(q.pop(r));
    CHECK_EQ(r.level, LogLevel::Info);
    CHECK(q.pop(r));
    CHECK_EQ(r.level, LogLevel::Error);
    CHECK(q.pop(r));
    CHECK_EQ(r.level, LogLevel::Warn);

    // Incoming Error must shed lower-priority records first and keep the existing Error.
    CHECK(q.push(LogLevel::Info, "i1", "1234"));
    CHECK(q.push(LogLevel::Warn, "w1", "1234"));
    CHECK(q.push(LogLevel::Error, "e1", "1234"));
    CHECK_EQ(q.bytes(), size_t(18));
    CHECK(q.push(LogLevel::Error, "e2", "12345"));  // 7 bytes; evicts Info then Warn
    CHECK_EQ(q.size(), size_t(2));
    CHECK_EQ(q.bytes(), size_t(13));
    CHECK_EQ(q.dropped(), uint64_t(3));
    CHECK(q.pop(r));
    CHECK_EQ(r.tag, std::string("e1"));
    CHECK(q.pop(r));
    CHECK_EQ(r.tag, std::string("e2"));
    CHECK(q.empty());
}

static void test_truncation_and_byte_bounds() {
    log_detail::BoundedLogQueue q(limits(10, 100, 5, 3));
    CHECK(q.push(LogLevel::Info, "longtag", "123456789"));
    log_detail::LogRecord r;
    CHECK(q.pop(r));
    CHECK_EQ(r.tag, std::string("lon"));
    CHECK_EQ(r.message, std::string("12345"));

    log_detail::BoundedLogQueue small(limits(10, 10, 8, 2));
    CHECK(small.push(LogLevel::Info, "aa", "12345"));  // 7 bytes
    CHECK(small.push(LogLevel::Info, "bb", "1234"));   // 6 bytes -> evicts oldest
    CHECK_EQ(small.size(), size_t(1));
    CHECK_EQ(small.bytes(), size_t(6));
    CHECK_EQ(small.dropped(), uint64_t(1));
    CHECK(small.pop(r));
    CHECK_EQ(r.tag, std::string("bb"));
    CHECK_EQ(r.message, std::string("1234"));

    log_detail::BoundedLogQueue tiny(limits(4, 5, 8, 32));
    CHECK(tiny.push(LogLevel::Info, "abcdef", "xyz"));
    CHECK_EQ(tiny.bytes(), size_t(5));
    CHECK(tiny.push(LogLevel::Info, "a", "b"));
    CHECK_EQ(tiny.bytes(), size_t(2));
    CHECK_EQ(tiny.dropped(), uint64_t(1));
    CHECK(tiny.pop(r));
    CHECK_EQ(r.tag, std::string("a"));
    CHECK_EQ(r.message, std::string("b"));
}

static void test_zero_capacity_and_drop_counter() {
    log_detail::BoundedLogQueue q(limits(0, 100, 16, 8));
    CHECK(!q.push(LogLevel::Error, "in", "e1"));
    CHECK_EQ(q.dropped(), uint64_t(1));
}

static void test_async_queue_flush_order_and_stop() {
    std::vector<std::string> lines;
    log_detail::AsyncLogQueue q(log_detail::LogQueueLimits{},
                                [&](const log_detail::LogRecord &record) {
                                    lines.push_back(record.tag + ":" + record.message);
                                });
    q.start();
    q.log(LogLevel::Info, "a", "one");
    q.log(LogLevel::Warn, "b", "two");
    q.log(LogLevel::Error, "c", "three");
    q.stop();
    CHECK_EQ(lines.size(), size_t(3));
    if (lines.size() == 3) {
        CHECK_EQ(lines[0], std::string("a:one"));
        CHECK_EQ(lines[1], std::string("b:two"));
        CHECK_EQ(lines[2], std::string("c:three"));
    }
    q.log(LogLevel::Info, "d", "after-stop");
    CHECK_EQ(lines.size(), size_t(3));
}

namespace {

class CountingLogPort : public ports::LogPort {
public:
    void log(ports::LogLevel, const char *, const std::string &) override {
        count.fetch_add(1, std::memory_order_relaxed);
    }
    std::atomic<uint64_t> count{0};
};

}  // namespace

static void test_atomic_log_port_swap() {
    CountingLogPort a, b;
    ports::set_log_port(&a);
    CHECK(ports::log_port() == &a);
    ports::set_log_port(&b);
    CHECK(ports::log_port() == &b);
    ports::set_log_port(&a);

    constexpr int kLines = 5000;
    std::thread writer([&] {
        for (int i = 0; i < kLines; i++) LOGI("swap", "line %d", i);
    });
    for (int i = 0; i < kLines; i++) ports::set_log_port((i & 1) ? &a : &b);
    writer.join();
    ports::set_log_port(nullptr);
    LOGI("swap", "unset port drops");
    CHECK_EQ(a.count.load() + b.count.load(), static_cast<uint64_t>(kLines));
}

int main() {
    test_fifo_and_bounds();
    test_order_and_priority_drops();
    test_rejected_push_is_atomic();
    test_mixed_priority_eviction();
    test_recent_errors_survive();
    test_truncation_and_byte_bounds();
    test_zero_capacity_and_drop_counter();
    test_async_queue_flush_order_and_stop();
    test_atomic_log_port_swap();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
