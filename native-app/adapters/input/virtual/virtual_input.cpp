#include "adapters/input/virtual/virtual_input.hpp"

#include <algorithm>

namespace xs {

VirtualInputSource::VirtualInputSource(size_t max_queued)
    : max_queued_(std::max<size_t>(1, max_queued)) {}

void VirtualInputSource::start(Callback callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    callback_ = std::move(callback);
}

void VirtualInputSource::stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    callback_ = nullptr;
    queue_.clear();
    pending_.store(0, std::memory_order_release);
}

std::vector<ports::InputEvent> VirtualInputSource::poll() {
    std::vector<ports::InputEvent> out;
    Callback callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callback = callback_;
        out.reserve(queue_.size());
        while (!queue_.empty()) {
            out.push_back(std::move(queue_.front()));
            queue_.pop_front();
        }
        pending_.store(0, std::memory_order_release);
    }
    if (callback) {
        for (const auto &event : out) callback(event);
        return {};
    }
    return out;
}

bool VirtualInputSource::push(const ports::InputEvent &event) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.size() >= max_queued_) return false;
    queue_.push_back(event);
    pending_.store(queue_.size(), std::memory_order_release);
    return true;
}

bool VirtualInputSource::enqueue_remote(UiAction action) {
    if (action == UiAction::None) return false;
    ports::InputEvent ev;
    ev.kind = ports::InputEvent::Kind::RemoteAction;
    ev.action = action;
    ev.name = "virtual";
    return push(ev);
}

bool VirtualInputSource::enqueue_pointer_move(int x, int y) {
    ports::InputEvent ev;
    ev.kind = ports::InputEvent::Kind::PointerMove;
    ev.x = x;
    ev.y = y;
    ev.name = "virtual-pointer";
    return push(ev);
}

bool VirtualInputSource::enqueue_pointer_click(int x, int y) {
    ports::InputEvent ev;
    ev.kind = ports::InputEvent::Kind::PointerClick;
    ev.x = x;
    ev.y = y;
    ev.name = "virtual-pointer";
    return push(ev);
}

bool VirtualInputSource::enqueue_semantic_click(int hit_id) {
    if (hit_id <= 0) return false;
    ports::InputEvent ev;
    ev.kind = ports::InputEvent::Kind::SemanticClick;
    ev.hit_id = hit_id;
    ev.name = "virtual-semantic";
    return push(ev);
}

void VirtualInputSource::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    queue_.clear();
    pending_.store(0, std::memory_order_release);
}

size_t VirtualInputSource::pending() const {
    return pending_.load(std::memory_order_acquire);
}

}  // namespace xs
