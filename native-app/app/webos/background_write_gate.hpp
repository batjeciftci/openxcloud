// Admission tracker for shell cache writes: suspend/join cancels new admissions and waits for
// already admitted writers so no disk mutation can run after suspend/join returns.
#pragma once

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <utility>

namespace xs::webos::app_detail {

class BackgroundWriteTracker {
public:
    template <typename AllowedFn>
    bool try_admit(AllowedFn &&allowed) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!allowed()) return false;
        ++in_flight_;
        return true;
    }

    void finish() {
        bool drained = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (in_flight_ == 0) return;
            --in_flight_;
            drained = in_flight_ == 0;
        }
        if (drained) drained_.notify_all();
    }

    void drain() {
        std::unique_lock<std::mutex> lock(mutex_);
        ++waiting_drainers_;
        drained_.wait(lock, [this] { return in_flight_ == 0; });
        --waiting_drainers_;
    }

    size_t in_flight() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return in_flight_;
    }

    size_t waiting_drainers() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return waiting_drainers_;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable drained_;
    size_t in_flight_ = 0;
    size_t waiting_drainers_ = 0;
};

class BackgroundWriteLease {
public:
    BackgroundWriteLease() = default;
    explicit BackgroundWriteLease(BackgroundWriteTracker *tracker) : tracker_(tracker) {}
    ~BackgroundWriteLease() { reset(); }

    BackgroundWriteLease(const BackgroundWriteLease &) = delete;
    BackgroundWriteLease &operator=(const BackgroundWriteLease &) = delete;

    BackgroundWriteLease(BackgroundWriteLease &&other) noexcept : tracker_(other.tracker_) {
        other.tracker_ = nullptr;
    }

    BackgroundWriteLease &operator=(BackgroundWriteLease &&other) noexcept {
        if (this != &other) {
            reset();
            tracker_ = other.tracker_;
            other.tracker_ = nullptr;
        }
        return *this;
    }

    explicit operator bool() const { return tracker_ != nullptr; }

    void reset() {
        if (!tracker_) return;
        tracker_->finish();
        tracker_ = nullptr;
    }

private:
    BackgroundWriteTracker *tracker_ = nullptr;
};

template <typename AllowedFn>
BackgroundWriteLease try_admit_background_write(BackgroundWriteTracker &tracker, AllowedFn &&allowed) {
    if (!tracker.try_admit(std::forward<AllowedFn>(allowed))) return {};
    return BackgroundWriteLease(&tracker);
}

}  // namespace xs::webos::app_detail
