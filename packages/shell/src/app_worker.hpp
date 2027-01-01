// Single App background worker slot. On Tizen/Emscripten the UI thread must never block in
// join() while a pthread Worker spawned by the job may still await its browser "loaded"
// message, so nonblocking mode defers the join and a single replacement continuation until
// App::tick reaps the finished worker with the browser event loop free.
#pragma once

#include <atomic>
#include <functional>
#include <thread>
#include <utility>

namespace xs::tv::app_detail {

class AppWorker {
public:
    AppWorker() = default;
    ~AppWorker() {
        if (!thread_.joinable()) return;
        if (!nonblocking_ || finished_.load(std::memory_order_acquire)) thread_.join();
        else thread_.detach();
    }
    AppWorker(const AppWorker &) = delete;
    AppWorker &operator=(const AppWorker &) = delete;

    void set_nonblocking(bool enabled) { nonblocking_ = enabled; }
    bool nonblocking() const { return nonblocking_; }
    bool joinable() const { return thread_.joinable(); }
    bool finished() const { return finished_.load(std::memory_order_acquire); }
    bool busy() const { return thread_.joinable() && !finished(); }
    bool has_pending() const { return static_cast<bool>(pending_after_worker_); }

    void start(std::function<void()> job, std::function<void()> on_finished) {
        pending_after_worker_ = nullptr;
        pending_waits_for_social_ = false;
        finished_.store(false, std::memory_order_release);
        thread_ = std::thread([this, job = std::move(job), on_finished = std::move(on_finished)] {
            job();
            finished_.store(true, std::memory_order_release);
            if (on_finished) on_finished();
        });
    }

    // Returns true when the UI thread must return to the event loop; a newer continuation
    // replaces any older pending one so rapid presses collapse cleanly. Leaves continuation
    // untouched when it returns false.
    bool defer(std::function<void()> &continuation) {
        return defer_for_background(nonblocking_, false, continuation);
    }

    // Same as defer(), additionally treating another App background task (the startup
    // background worker) as busy so the transition waits for both to be reaped.
    bool defer_for_background(bool nonblocking, bool other_busy, std::function<void()> &continuation) {
        if (!nonblocking || (!busy() && !other_busy)) return false;
        pending_after_worker_ = std::move(continuation);
        pending_waits_for_social_ = false;
        return true;
    }

    // Defers `continuation` in nonblocking mode while the worker, startup background thread, or
    // (when `wait_social` is true) an active social worker job is still running.
    bool defer_for_transition(bool nonblocking, bool startup_busy, bool wait_social, bool social_busy,
                              std::function<void()> &continuation) {
        const bool need_social_wait = wait_social && social_busy;
        if (!nonblocking || (!busy() && !startup_busy && !need_social_wait)) {
            pending_after_worker_ = nullptr;
            pending_waits_for_social_ = false;
            return false;
        }
        pending_after_worker_ = std::move(continuation);
        pending_waits_for_social_ = wait_social;
        return true;
    }

    bool pending_waits_for_social() const { return pending_waits_for_social_; }

    // Joins a finished worker without touching the pending continuation.
    void join_finished() {
        if (thread_.joinable() && finished_.load(std::memory_order_acquire)) thread_.join();
    }

    // Joins a finished worker and runs the latest pending continuation once.
    bool reap() {
        if (!thread_.joinable() || !finished_.load(std::memory_order_acquire)) return false;
        thread_.join();
        auto next = take_pending();
        if (next) next();
        return true;
    }

    // Reaps a finished worker and dispatches any pending UI transition once the worker, startup
    // background thread, and (when requested) the social worker are all idle.
    bool reap_transition_if_idle(bool startup_reaped, bool social_running) {
        join_finished();
        if (!pending_after_worker_) {
            pending_waits_for_social_ = false;
            return false;
        }
        if (joinable() || !startup_reaped) return false;
        if (pending_waits_for_social_ && social_running) return false;
        auto next = take_pending();
        if (next) next();
        return true;
    }

    // Never blocks the nonblocking UI thread on a still-running worker; callers that replace
    // a running job must defer() or wait for reap() first.
    void finish() {
        pending_after_worker_ = nullptr;
        pending_waits_for_social_ = false;
        if (!thread_.joinable()) return;
        if (!nonblocking_ || finished_.load(std::memory_order_acquire)) thread_.join();
    }

    // Joins a finished worker or, on the nonblocking UI thread, detaches a still-running one.
    // Returns true when a live thread was detached.
    bool finish_or_detach() {
        pending_after_worker_ = nullptr;
        pending_waits_for_social_ = false;
        if (!thread_.joinable()) return false;
        if (!nonblocking_ || finished_.load(std::memory_order_acquire)) {
            thread_.join();
            return false;
        }
        thread_.detach();
        return true;
    }

    void clear_pending() {
        pending_after_worker_ = nullptr;
        pending_waits_for_social_ = false;
    }

    std::function<void()> take_pending() {
        auto next = std::move(pending_after_worker_);
        pending_after_worker_ = nullptr;
        pending_waits_for_social_ = false;
        return next;
    }

private:
    std::thread thread_;
    std::atomic<bool> finished_{true};
    bool nonblocking_ = false;
    bool pending_waits_for_social_ = false;
    std::function<void()> pending_after_worker_;
};

// RAII guard marking a background thread finished even if it exits early or throws.
struct ThreadDoneGuard {
    std::atomic<bool> &flag;
    ~ThreadDoneGuard() { flag.store(true, std::memory_order_release); }
};

// Joins a thread when blocking is allowed or the worker already marked itself done;
// otherwise detaches it and returns true so shutdown skips freeing state it may still touch.
inline bool join_or_detach_thread(std::thread &thread, bool nonblocking, bool done) {
    if (!thread.joinable()) return false;
    if (!nonblocking || done) {
        thread.join();
        return false;
    }
    thread.detach();
    return true;
}

// Runs a deferred UI transition only once the worker and the startup background thread are
// both reaped, keeping the browser event loop free for pending Worker "loaded" messages.
inline void run_deferred_ui_transition_if_idle(AppWorker &worker, bool startup_reaped) {
    if (worker.joinable() || !startup_reaped) return;
    auto next = worker.take_pending();
    if (next) next();
}

}  // namespace xs::tv::app_detail
