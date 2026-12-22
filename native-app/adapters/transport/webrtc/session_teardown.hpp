// Tracked session DELETE dispatcher owned by StreamSessionAdapter.
// Stream::stop() records the DELETE request instead of detaching a thread; the adapter queues it
// on one tracked worker, quiesces before the next session (no overlap with next gameplay) and
// drains it at shutdown without blocking the UI or referencing the owning adapter.
#pragma once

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
};

class SessionTeardown {
public:
    using DeleteFn = std::function<void(const SessionDeleteRequest &)>;

    explicit SessionTeardown(DeleteFn delete_fn);
    ~SessionTeardown();
    SessionTeardown(const SessionTeardown &) = delete;
    SessionTeardown &operator=(const SessionTeardown &) = delete;

    // Non-blocking: queues a DELETE and returns immediately.
    void enqueue(SessionDeleteRequest request);
    // Blocks only on the calling worker until all queued/in-flight DELETEs finish. Called before
    // the next session starts so teardown cannot overlap next gameplay; never call on the UI thread.
    void quiesce();
    // Stops accepting new requests and returns without joining. Already queued and in-flight
    // DELETEs drain on the self-owned worker (bounded by their HTTP timeouts); shutdown never
    // drops queued work, blocks the UI teardown thread or leaves the worker referencing this object.
    void shutdown();

private:
    struct State;
    static void worker(std::shared_ptr<State> state);

    std::shared_ptr<State> state_;
    std::thread thread_;
};

}  // namespace xs
