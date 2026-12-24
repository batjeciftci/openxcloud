// Bounded retry delays and pure state/table for transient evdev node open/probe/init failures.
// Attempt is 1-based and exhausted retries wait for an inotify event, identity change or the
// discovery backstop tick.
#pragma once

#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <string>

#include "adapters/input/evdev/evdev_scan_cache.hpp"

namespace xs::evdev {

class ProbeRetryPolicy {
public:
    static constexpr int kMaxAttempts = 6;
    static constexpr int kBaseDelayMs = 100;
    static constexpr int kMaxDelayMs = 1000;
    // Slow discovery backstop interval while slots are available; catches pre-created eventN
    // nodes whose attach/detach does not change stat identity or emit inotify events.
    static constexpr int64_t kBackstopIntervalMs = 20000;

    static constexpr int delay_ms(int attempt) {
        if (attempt < 1 || attempt >= kMaxAttempts) return -1;
        const int delay = kBaseDelayMs << (attempt - 1);
        return delay > kMaxDelayMs ? kMaxDelayMs : delay;
    }
};

// Pure per-node retry state driven by monotonic milliseconds from the caller.
class ProbeRetryState {
public:
    void reset() {
        attempts_ = 0;
        due_ms_ = 0;
    }

    void note_failure(int64_t now_ms) {
        attempts_++;
        const int delay = ProbeRetryPolicy::delay_ms(attempts_);
        due_ms_ = delay >= 0 ? now_ms + delay : 0;
    }

    bool exhausted() const { return attempts_ >= ProbeRetryPolicy::kMaxAttempts; }
    bool pending() const { return attempts_ > 0 && !exhausted(); }

    bool due(int64_t now_ms) const { return pending() && now_ms >= due_ms_; }

    int64_t due_ms() const { return due_ms_; }

    // Periodic/overflow fallback has no inotify event; give an exhausted node a fresh round.
    bool reset_if_exhausted() {
        if (!exhausted()) return false;
        reset();
        return true;
    }

private:
    int attempts_ = 0;
    int64_t due_ms_ = 0;
};

// Pure per-path retry table: prunes disappeared paths before computing the earliest deadline
// so a stale expired retry can never make discovery spin with a zero poll timeout.
class ProbeRetryTable {
public:
    static constexpr int64_t kNoDeadline = std::numeric_limits<int64_t>::max();

    // Identity mismatch drops the old retry (new node gets fresh attempts). Otherwise returns
    // true when the path is exhausted or waiting for a future retry deadline.
    bool should_skip(const std::string &path, const DeviceNodeIdentity &identity, int64_t now_ms) {
        auto it = entries_.find(path);
        if (it == entries_.end()) return false;
        if (!same_node(it->second.identity, identity)) {
            entries_.erase(it);
            return false;
        }
        if (it->second.state.exhausted()) return true;
        return it->second.state.pending() && !it->second.state.due(now_ms);
    }

    void note_failure(const std::string &path, const DeviceNodeIdentity &identity, int64_t now_ms) {
        Entry &entry = entries_[path];
        if (!same_node(entry.identity, identity)) {
            entry = Entry{};
            entry.identity = identity;
        }
        entry.state.note_failure(now_ms);
    }

    void reset(const std::string &path) { entries_.erase(path); }

    void reset_exhausted() {
        for (auto &entry : entries_) entry.second.state.reset_if_exhausted();
    }

    void reset_all() { entries_.clear(); }

    bool prune_missing(const std::set<std::string> &present_paths) {
        bool erased = false;
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (present_paths.find(it->first) == present_paths.end()) {
                it = entries_.erase(it);
                erased = true;
            } else {
                ++it;
            }
        }
        return erased;
    }

    template <typename IdentityLookup>
    bool reconcile(const std::set<std::string> &present_paths, IdentityLookup identity_of) {
        bool changed = false;
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (present_paths.find(it->first) == present_paths.end()) {
                it = entries_.erase(it);
                changed = true;
                continue;
            }
            const DeviceNodeIdentity identity = identity_of(it->first);
            if (!same_node(it->second.identity, identity)) {
                it = entries_.erase(it);
                changed = true;
            } else {
                ++it;
            }
        }
        return changed;
    }

    int64_t earliest_pending_due_ms() const {
        int64_t earliest = kNoDeadline;
        for (const auto &entry : entries_) {
            if (!entry.second.state.pending()) continue;
            if (earliest == kNoDeadline || entry.second.state.due_ms() < earliest)
                earliest = entry.second.state.due_ms();
        }
        return earliest;
    }

    int64_t prune_and_earliest_pending_due_ms(const std::set<std::string> &present_paths) {
        prune_missing(present_paths);
        return earliest_pending_due_ms();
    }

    size_t size() const { return entries_.size(); }

private:
    struct Entry {
        DeviceNodeIdentity identity;
        ProbeRetryState state;
    };

    static bool same_node(const DeviceNodeIdentity &a, const DeviceNodeIdentity &b) {
        return a.valid == b.valid && (!b.valid || same_device_node(a, b));
    }

    std::map<std::string, Entry> entries_;
};

// Monotonic deadline state for the slow discovery backstop. Armed only while discovery still
// has free slots or when inotify is unavailable, and advanced after each tick.
class DiscoveryBackstop {
public:
    static constexpr int64_t kNoDeadline = ProbeRetryTable::kNoDeadline;

    int64_t schedule(bool needed, int64_t now_ms,
                     int64_t interval_ms = ProbeRetryPolicy::kBackstopIntervalMs) {
        if (!needed) {
            armed_ = false;
            return kNoDeadline;
        }
        if (!armed_) {
            armed_ = true;
            due_ms_ = now_ms + interval_ms;
        }
        return due_ms_;
    }

    bool due(int64_t now_ms) const { return armed_ && now_ms >= due_ms_; }

    int64_t advance(int64_t now_ms, int64_t interval_ms = ProbeRetryPolicy::kBackstopIntervalMs) {
        due_ms_ = now_ms + interval_ms;
        return due_ms_;
    }

    bool armed() const { return armed_; }
    void reset() {
        armed_ = false;
        due_ms_ = 0;
    }

private:
    bool armed_ = false;
    int64_t due_ms_ = 0;
};

}  // namespace xs::evdev
