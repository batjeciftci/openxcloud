// Host tests for tracked session DELETE teardown ordering and cancellation.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "adapters/transport/webrtc/session_teardown.hpp"

using namespace xs;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

static void test_enqueue_quiesce_and_serial_order() {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::string> urls;
    bool first_entered = false;
    bool release_first = false;
    bool finished = false;

    SessionTeardown teardown([&](const SessionDeleteRequest &request, const std::function<bool()> &) {
        if (request.url == "https://host/1") {
            std::unique_lock<std::mutex> lock(mutex);
            first_entered = true;
            cv.notify_all();
            cv.wait(lock, [&] { return release_first; });
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            urls.push_back(request.url);
            if (request.url == "https://host/2") finished = true;
        }
        cv.notify_all();
    });

    teardown.enqueue({"https://host/1", {}, true});
    {
        std::unique_lock<std::mutex> lock(mutex);
        CHECK(cv.wait_for(lock, std::chrono::seconds(2), [&] { return first_entered; }));
    }
    // enqueue returns while the worker is busy; the second DELETE waits behind the first.
    teardown.enqueue({"https://host/2", {}, true});
    std::thread waiter([&] { teardown.quiesce(); });
    {
        std::lock_guard<std::mutex> lock(mutex);
        CHECK(urls.empty());
        release_first = true;
    }
    cv.notify_all();
    waiter.join();
    {
        std::lock_guard<std::mutex> lock(mutex);
        CHECK(finished);
        CHECK(urls.size() == 2u);
        if (urls.size() == 2u) {
            CHECK(urls[0] == "https://host/1");
            CHECK(urls[1] == "https://host/2");
        }
    }
    teardown.shutdown();
}

static void test_shutdown_cancels_and_joins() {
    std::mutex mutex;
    std::condition_variable cv;
    std::atomic<bool> entered{false};
    std::atomic<bool> cancelled_seen{false};

    SessionTeardown teardown([&](const SessionDeleteRequest &, const std::function<bool()> &cancelled) {
        entered.store(true);
        cv.notify_all();
        while (!cancelled()) std::this_thread::yield();
        cancelled_seen.store(true);
    });
    teardown.enqueue({"https://host/cancel", {}, false});
    {
        std::unique_lock<std::mutex> lock(mutex);
        CHECK(cv.wait_for(lock, std::chrono::seconds(2), [&] { return entered.load(); }));
    }
    teardown.shutdown();
    CHECK(cancelled_seen.load());
}

int main() {
    test_enqueue_quiesce_and_serial_order();
    test_shutdown_cancels_and_joins();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
