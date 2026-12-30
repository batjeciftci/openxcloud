// Pure floating toast queue: at most two entries, dedupe by key, expiry paused while hidden.
// No focus, input, UI or OS time dependencies; the app injects monotonic milliseconds.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace xs::application {

constexpr int kMaxToasts = 2;
constexpr int64_t kToastInfoTtlMs = 5000;

struct ToastEntry {
    std::string key;
    std::string text;
    int64_t remaining_ms = kToastInfoTtlMs;
};

struct ToastView {
    std::string key;
    std::string text;
};

class ToastState {
public:
    // Adds or refreshes the entry for `key`; duplicate keys never create a second entry.
    // Returns true when a new entry was inserted. Oldest entries are evicted above two.
    bool push(const std::string &key, const std::string &text, int64_t now_ms,
              int64_t ttl_ms = kToastInfoTtlMs) {
        if (key.empty() || ttl_ms <= 0) return false;
        if (!has_now_) {
            has_now_ = true;
            last_now_ms_ = now_ms;
            paused_ = false;
        } else {
            advance(now_ms, !paused_);
        }
        for (auto &entry : entries_) {
            if (entry.key == key) {
                entry.text = text;
                entry.remaining_ms = ttl_ms;
                return false;
            }
        }
        while (static_cast<int>(entries_.size()) >= kMaxToasts) entries_.erase(entries_.begin());
        entries_.push_back(ToastEntry{key, text, ttl_ms});
        return true;
    }

    // Advances expiry while visible; while hidden, remaining times are frozen so toasts
    // resume with their remaining lifetime once the modal/overlay/screen is gone.
    void advance(int64_t now_ms, bool visible) {
        if (!has_now_) {
            has_now_ = true;
            last_now_ms_ = now_ms;
            paused_ = !visible;
            return;
        }
        int64_t elapsed = now_ms - last_now_ms_;
        if (elapsed < 0) elapsed = 0;
        last_now_ms_ = now_ms;
        if (!visible) {
            paused_ = true;
            return;
        }
        if (paused_) {
            paused_ = false;
            return;  // hidden interval is not charged
        }
        if (elapsed <= 0) return;
        for (auto &entry : entries_) entry.remaining_ms -= elapsed;
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                      [](const ToastEntry &entry) { return entry.remaining_ms <= 0; }),
                       entries_.end());
    }

    bool dismiss(const std::string &key) {
        const size_t before = entries_.size();
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                      [&](const ToastEntry &entry) { return entry.key == key; }),
                       entries_.end());
        return entries_.size() != before;
    }

    void clear() { entries_.clear(); }
    bool empty() const { return entries_.empty(); }
    int size() const { return static_cast<int>(entries_.size()); }
    const std::vector<ToastEntry> &entries() const { return entries_; }
    std::vector<ToastView> views() const {
        std::vector<ToastView> out;
        out.reserve(entries_.size());
        for (const auto &entry : entries_) out.push_back({entry.key, entry.text});
        return out;
    }

private:
    std::vector<ToastEntry> entries_;
    bool has_now_ = false;
    bool paused_ = false;
    int64_t last_now_ms_ = 0;
};

}  // namespace xs::application
