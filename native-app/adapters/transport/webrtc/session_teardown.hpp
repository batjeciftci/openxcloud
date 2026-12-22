// Tracked session DELETE dispatcher owned by StreamSessionAdapter.
// Stream::stop() records the DELETE request instead of detaching a thread; the adapter runs it
// on one non-blocking worker, quiesces before the next session (no overlap with next gameplay)
// and cancels/joins it at shutdown.
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace xs {

struct SessionDeleteRequest {
    std::string url;
    std::map<std::string, std::string> headers;
    bool home = true;
};

class SessionTeardown {
public:
    using DeleteFn = std::function<void(const SessionDeleteRequest &, const std::function<bool()> &cancelled)>;

    explicit SessionTeardown(DeleteFn delete_fn);
    ~SessionTeardown();
    SessionTeardown(const SessionTeardown &) = delete;
    SessionTeardown &operator=(const SessionTeardown &) = delete;

    // Non-blocking: queues a DELETE and returns immediately.
    void enqueue(SessionDeleteRequest request);
    // Blocks only on the calling worker until all queued/in-flight DELETEs finish. Called before
    // the next session starts so teardown cannot overlap next gameplay; never call on the UI thread.
    void quiesce();
    // Cancels any in-flight DELETE and joins the tracked worker (bounded by HTTP timeout).
    void shutdown();

private:
    void worker();

    DeleteFn delete_fn_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable idle_cv_;
    std::deque<SessionDeleteRequest> queue_;
    bool active_ = false;
    bool stop_ = false;
    std::atomic<bool> cancel_{false};
    std::thread thread_;
};

}  // namespace xs
