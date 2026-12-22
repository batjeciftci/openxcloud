// Thread-safe keyframe request state shared by Stream request, resume and background paths.
// Owns the wanted flag, sent sequence and arm-time sequence under one lock so resume
// consume/arm and background snapshot are atomic with respect to Sent/clear updates.
#pragma once

#include <cstdint>
#include <mutex>

#include "core/application/media_worker_policy.hpp"

namespace xs {

class StreamKeyframeState {
public:
    bool armed() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return wanted_;
    }

    void clear() {
        std::lock_guard<std::mutex> lock(mutex_);
        wanted_ = false;
        arm_resync_generation_ = 0;
    }

    // A resync generation tag is kept when it is already pending so a later sink retry does not
    // relabel the queued request as non-resync.
    void arm_retry(uint64_t resync_generation = 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (wanted_ && resync_generation == 0) return;
        wanted_ = true;
        arm_sent_seq_ = sent_seq_;
        arm_resync_generation_ = resync_generation;
    }

    // Resume transition: consume any sink resume keyframe need and arm one coalesced request
    // while holding the same state lock so a concurrent Sent cannot be followed by this arm.
    template <typename ConsumeSink>
    bool arm_resume(bool resumed_transition, bool paused, bool stopping, ConsumeSink &&consume_sink) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto plan =
            application::plan_resume_keyframe_request(resumed_transition, paused, stopping);
        if (!plan.consume_sink_need && !plan.arm_request) return false;
        if (plan.consume_sink_need) consume_sink();
        if (plan.arm_request) {
            wanted_ = true;
            arm_sent_seq_ = sent_seq_;
            arm_resync_generation_ = 0;
        }
        return plan.arm_request;
    }

    application::KeyframeRetryAction finish_request(bool require_item_epoch,
                                                    application::MediaJobDisposition disposition,
                                                    application::KeyframeSendOutcome outcome,
                                                    bool active_allowed,
                                                    uint64_t admit_pause_generation,
                                                    uint64_t commit_pause_generation,
                                                    uint64_t resync_generation = 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto action = application::keyframe_retry_action(
            require_item_epoch, disposition, outcome, active_allowed, admit_pause_generation,
            commit_pause_generation);
        if (action == application::KeyframeRetryAction::Arm) {
            const bool preserve_resync_tag =
                wanted_ && arm_resync_generation_ != 0 && resync_generation == 0;
            wanted_ = true;
            arm_sent_seq_ = sent_seq_;
            if (!preserve_resync_tag) arm_resync_generation_ = resync_generation;
        } else if (action == application::KeyframeRetryAction::Clear) {
            wanted_ = false;
            arm_resync_generation_ = 0;
        }
        return action;
    }

    void note_sent() {
        std::lock_guard<std::mutex> lock(mutex_);
        ++sent_seq_;
    }

    // Background loop consumes an armed request and gets the sequence captured when it was
    // armed, not the current sequence, so a concurrent Sent supersedes this pending retry.
    bool take_background(uint64_t &arm_sent_seq, uint64_t *resync_generation = nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!wanted_) return false;
        wanted_ = false;
        arm_sent_seq = arm_sent_seq_;
        if (resync_generation) *resync_generation = arm_resync_generation_;
        arm_resync_generation_ = 0;
        return true;
    }

    bool superseded(uint64_t pending_sent_seq) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return application::keyframe_retry_superseded(pending_sent_seq, sent_seq_);
    }

    // A keyframe clearing its resync generation supersedes a pending retry for that generation.
    void clear_resync_retry(uint64_t resync_generation) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!wanted_ || arm_resync_generation_ == 0 ||
            arm_resync_generation_ > resync_generation)
            return;
        wanted_ = false;
        arm_resync_generation_ = 0;
    }

    // Deterministic seam proving arm_resume/finish hold the state lock across callbacks.
    bool try_note_sent_for_test() {
        std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
        if (!lock.owns_lock()) return false;
        ++sent_seq_;
        return true;
    }

private:
    mutable std::mutex mutex_;
    bool wanted_ = false;
    uint64_t sent_seq_ = 0;
    uint64_t arm_sent_seq_ = 0;
    uint64_t arm_resync_generation_ = 0;
};

}  // namespace xs
