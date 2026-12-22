#include "adapters/transport/webrtc/session_teardown.hpp"

namespace xs {

struct SessionTeardown::State {
    explicit State(DeleteFn fn) : delete_fn(std::move(fn)) {}

    DeleteFn delete_fn;
    std::mutex mutex;
    std::condition_variable cv;
    std::condition_variable idle_cv;
    std::deque<SessionDeleteRequest> queue;
    bool active = false;
    bool accepting = true;
    bool exit_when_empty = false;
    bool done = false;
};

SessionTeardown::SessionTeardown(DeleteFn delete_fn)
    : state_(std::make_shared<State>(std::move(delete_fn))) {
    std::shared_ptr<State> state = state_;
    thread_ = std::thread([state] { worker(state); });
}

SessionTeardown::~SessionTeardown() { shutdown(); }

void SessionTeardown::enqueue(SessionDeleteRequest request) {
    if (!state_) return;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (!state_->accepting) return;
        state_->queue.push_back(std::move(request));
    }
    state_->cv.notify_one();
}

void SessionTeardown::quiesce() {
    if (!state_) return;
    std::unique_lock<std::mutex> lock(state_->mutex);
    state_->idle_cv.wait(lock, [this] {
        return (state_->queue.empty() && !state_->active) || state_->done;
    });
}

void SessionTeardown::shutdown() {
    std::shared_ptr<State> state = std::move(state_);
    if (!state) return;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->accepting = false;
        state->exit_when_empty = true;
    }
    state->cv.notify_all();
    // Never join on the caller thread: the worker owns shared state and drains queued/in-flight
    // DELETEs before exiting, so the adapter object can be destroyed safely without UI blocking.
    if (thread_.joinable()) thread_.detach();
}

void SessionTeardown::worker(std::shared_ptr<State> state) {
    for (;;) {
        SessionDeleteRequest job;
        {
            std::unique_lock<std::mutex> lock(state->mutex);
            state->cv.wait(lock, [&] { return !state->queue.empty() || state->exit_when_empty; });
            if (state->queue.empty()) {
                state->done = true;
                state->idle_cv.notify_all();
                return;
            }
            job = std::move(state->queue.front());
            state->queue.pop_front();
            state->active = true;
        }
        if (state->delete_fn) {
            try {
                state->delete_fn(job);
            } catch (...) {
            }
        }
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->active = false;
            if (state->queue.empty() && state->exit_when_empty) {
                state->done = true;
                state->idle_cv.notify_all();
                return;
            }
            if (state->queue.empty()) state->idle_cv.notify_all();
        }
    }
}

}  // namespace xs
