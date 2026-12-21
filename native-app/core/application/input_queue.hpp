// Coalescing input snapshot queue policy. Pure C++17: keeps every button, trigger/mask
// transition under bounded backlog, coalesces analog-only history first, and only drops the
// oldest true edge at the hard bound.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>

#include "core/domain/input.hpp"

namespace xs::application {

struct QueuedInputSample {
    GamepadState pads[4] = {};
    uint8_t mask = 1;
    int64_t captured_us = 0;
};

inline bool same_queued_input_edges(const QueuedInputSample &a, const QueuedInputSample &b) {
    if (a.mask != b.mask) return false;
    for (int i = 0; i < 4; i++) {
        if (!(a.mask & (1u << i))) continue;
        if (a.pads[i].buttons != b.pads[i].buttons) return false;
        if ((a.pads[i].lt != 0) != (b.pads[i].lt != 0)) return false;
        if ((a.pads[i].rt != 0) != (b.pads[i].rt != 0)) return false;
    }
    return true;
}

// Merges the later of two adjacent same-edge samples into the earlier slot, preserving the
// earliest capture timestamp and the latest analog state, then removes the duplicate.
inline bool merge_adjacent_duplicate_edges(std::deque<QueuedInputSample> &q) {
    for (size_t i = 1; i < q.size(); i++) {
        if (!same_queued_input_edges(q[i - 1], q[i])) continue;
        const QueuedInputSample later = q[i];
        QueuedInputSample &earlier = q[i - 1];
        for (int p = 0; p < 4; p++) earlier.pads[p] = later.pads[p];
        earlier.mask = later.mask;
        if (earlier.captured_us == 0) earlier.captured_us = later.captured_us;
        q.erase(q.begin() + static_cast<std::ptrdiff_t>(i));
        return true;
    }
    return false;
}

enum class InputEnqueueResult : uint8_t {
    Enqueued,   // appended (including edge overflow within the hard bound)
    ReplacedTail,  // coalesced into the queue tail
    DroppedOldestEdge,  // hard bound reached with every entry a distinct edge
};

inline InputEnqueueResult enqueue_queued_input_sample(std::deque<QueuedInputSample> &q,
                                                       const QueuedInputSample &sample,
                                                       size_t soft_cap = 64, size_t hard_cap = 128) {
    if (!q.empty() && same_queued_input_edges(q.back(), sample)) {
        const int64_t captured = q.back().captured_us ? q.back().captured_us : sample.captured_us;
        q.back() = sample;
        q.back().captured_us = captured;
        return InputEnqueueResult::ReplacedTail;
    }
    if (hard_cap < soft_cap) hard_cap = soft_cap;
    if (q.size() >= soft_cap) {
        if (merge_adjacent_duplicate_edges(q)) {
            q.push_back(sample);
            return InputEnqueueResult::Enqueued;
        }
        if (q.size() >= hard_cap) {
            q.pop_front();
            q.push_back(sample);
            return InputEnqueueResult::DroppedOldestEdge;
        }
    }
    q.push_back(sample);
    return InputEnqueueResult::Enqueued;
}

}  // namespace xs::application
