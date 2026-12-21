// Debug/virtual input source: dev-only queue feeding the production input/application path.
// Never mutates app state directly; the app drains events on its main thread like real input.
#pragma once

#include <atomic>
#include <cstddef>
#include <deque>
#include <mutex>
#include <vector>

#include "core/ports/input_port.hpp"

namespace xs {

class VirtualInputSource : public ports::InputSourcePort {
public:
    static constexpr size_t kDefaultMaxQueued = 64;

    explicit VirtualInputSource(size_t max_queued = kDefaultMaxQueued);

    // InputSourcePort: events are drained with poll() on the app main thread.
    void start(Callback callback) override;
    void stop() override;
    std::vector<ports::InputEvent> poll() override;

    // Thread-safe injection used by the local diagnostics bridge. False when the bounded queue is full.
    bool enqueue_remote(UiAction action);
    bool enqueue_pointer_move(int x, int y);
    bool enqueue_pointer_click(int x, int y);
    bool enqueue_semantic_click(int hit_id);
    void clear();
    size_t pending() const;

private:
    bool push(const ports::InputEvent &event);

    mutable std::mutex mutex_;
    std::deque<ports::InputEvent> queue_;
    std::atomic<size_t> pending_{0};
    size_t max_queued_;
    Callback callback_;
};

}  // namespace xs
