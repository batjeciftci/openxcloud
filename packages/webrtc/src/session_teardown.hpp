// Tracked session DELETE dispatcher owned by StreamSessionAdapter.
// Stream::stop() records the DELETE request instead of detaching a thread; the adapter queues it
// on one owned worker, quiesces before the next session (no overlap with next gameplay) and
// cancels/joins it before lifecycle teardown so the worker cannot outlive the adapter or logger.
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace xs {

struct SessionDeleteRequest {
    std::string url;
    std::map<std::string, std::string> headers;
    bool home = true;
    bool prefer_system_tls = false;
    std::map<std::string, std::string> fallback_headers;
};

class SessionTeardown {
public:
    using CancelCheck = std::function<bool()>;
    // Must poll cancelled() and return promptly once shutdown requests cancellation.
    using DeleteFn = std::function<void(const SessionDeleteRequest &, const CancelCheck &cancelled)>;

    explicit SessionTeardown(DeleteFn delete_fn);
    ~SessionTeardown();
    SessionTeardown(const SessionTeardown &) = delete;
    SessionTeardown &operator=(const SessionTeardown &) = delete;

    // Non-blocking: queues a DELETE and returns immediately.
    void enqueue(SessionDeleteRequest request);
    // Blocks only on the calling worker until all queued/in-flight DELETEs finish. Called before
    // the next session starts so teardown cannot overlap next gameplay; never call on the UI thread.
    void quiesce();
    // Stops accepting requests, cancels in-flight/queued HTTP via the cancel predicate, and joins
    // the owned worker before returning. Queued requests still invoke DeleteFn with cancelled()==true
    // so work is not silently dropped; callers log the cancellation and return promptly.
    void shutdown();

private:
    struct State;
    static void worker(State &state);

    std::shared_ptr<State> state_;
    std::thread thread_;
};

}  // namespace xs
