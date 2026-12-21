// Minimal-lock handoff between the controller callback and the stream input loop. The producer
// holds only the queue mutex while coalescing into the bounded core policy; the consumer swaps
// the whole queue out in O(1) and processes samples outside every lock, so slow transport work
// never blocks controller callbacks and callbacks never block on shell/UI state.
#pragma once

#include <cstddef>
#include <deque>
#include <mutex>

#include "core/application/input_queue.hpp"

namespace xs {

class InputHandoff {
public:
    using Sample = application::QueuedInputSample;

    application::InputEnqueueResult push(const Sample &sample) {
        std::lock_guard<std::mutex> lock(mutex_);
        return application::enqueue_queued_input_sample(queue_, sample);
    }

    void drain(std::deque<Sample> &out) {
        std::lock_guard<std::mutex> lock(mutex_);
        out.clear();
        out.swap(queue_);
    }

    size_t size() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
    }

private:
    mutable std::mutex mutex_;
    std::deque<Sample> queue_;
};

}  // namespace xs
