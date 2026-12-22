#include "adapters/transport/webrtc/session_teardown.hpp"

#include <atomic>

namespace xs {

SessionTeardown::SessionTeardown(DeleteFn delete_fn) : delete_fn_(std::move(delete_fn)) {
    thread_ = std::thread([this] { worker(); });
}

SessionTeardown::~SessionTeardown() { shutdown(); }

void SessionTeardown::enqueue(SessionDeleteRequest request) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_) return;
        queue_.push_back(std::move(request));
    }
    cv_.notify_one();
}

void SessionTeardown::quiesce() {
    std::unique_lock<std::mutex> lock(mutex_);
    idle_cv_.wait(lock, [this] { return (queue_.empty() && !active_) || stop_; });
}

void SessionTeardown::shutdown() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
        queue_.clear();
        cancel_.store(true, std::memory_order_release);
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void SessionTeardown::worker() {
    for (;;) {
        SessionDeleteRequest job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
            if (stop_) break;
            job = std::move(queue_.front());
            queue_.pop_front();
            active_ = true;
        }
        if (delete_fn_) {
            try {
                delete_fn_(job, [this] { return cancel_.load(std::memory_order_acquire); });
            } catch (...) {
            }
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            active_ = false;
            if (!stop_ && queue_.empty()) idle_cv_.notify_all();
        }
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        active_ = false;
        idle_cv_.notify_all();
    }
}

}  // namespace xs
