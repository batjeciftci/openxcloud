// Deterministic host tests for the bounded stream media queue and worker lifecycle policy:
// FIFO order, video/audio caps, overflow generation/drop rules, resync keyframe decisions,
// pause/resume epoch rejection, keyframe drop requests and stop/wake ordering.
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "adapters/transport/webrtc/stream_keyframe_state.hpp"
#include "core/application/media_queue.hpp"
#include "core/application/media_worker_policy.hpp"

using namespace xs::application;

namespace {

int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

using Queue = BoundedMediaQueue<std::vector<uint8_t>>;

std::vector<uint8_t> payload(uint8_t id, size_t size = 1) {
    return std::vector<uint8_t>(size, id);
}

uint8_t id_of(const Queue::Item &item) {
    return item.payload.empty() ? 0 : item.payload[0];
}

void test_fifo_and_moves() {
    Queue default_limits;
    for (uint8_t i = 0; i < 4; ++i)
        CHECK(default_limits.push(MediaKind::Video, payload(i), i) == MediaEnqueueResult::Enqueued);
    CHECK(default_limits.push(MediaKind::Video, payload(4), 4) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(default_limits.video_items() == 1);

    Queue q;
    CHECK(q.push(MediaKind::Audio, payload(1), 10) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(2), 20) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Audio, payload(3), 30) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(4), 40) == MediaEnqueueResult::Enqueued);
    CHECK(q.size() == 4 && q.audio_items() == 2 && q.video_items() == 2);
    Queue::Item item;
    const uint8_t want[] = {1, 2, 3, 4};
    const uint32_t ts[] = {10, 20, 30, 40};
    const MediaKind kinds[] = {MediaKind::Audio, MediaKind::Video, MediaKind::Audio, MediaKind::Video};
    for (int i = 0; i < 4; ++i) {
        CHECK(q.pop(item));
        CHECK(item.payload.size() == 1 && id_of(item) == want[i]);
        CHECK(item.kind == kinds[i]);
        CHECK(item.rtp_ts == ts[i]);
    }
    CHECK(!q.pop(item));
    CHECK(q.empty() && q.video_items() == 0 && q.audio_items() == 0);
}

void test_video_count_and_byte_overflow() {
    MediaQueueLimits limits;
    limits.video_max_items = 2;
    limits.video_max_bytes = 1000;
    limits.audio_max_items = 8;
    limits.audio_max_bytes = 1000;
    Queue q(limits);
    CHECK(q.video_resync().generation == 0);
    CHECK(q.push(MediaKind::Audio, payload(1), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(10), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Audio, payload(2), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(11), 0) == MediaEnqueueResult::Enqueued);
    CHECK(!q.video_resync().active);
    // Third video clears queued video only and leaves audio order intact.
    CHECK(q.push(MediaKind::Video, payload(12), 0) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(q.video_resync().active && q.video_resync().generation == 1);
    CHECK(q.size() == 3 && q.video_items() == 1 && q.audio_items() == 2);
    Queue::Item item;
    CHECK(q.pop(item) && item.kind == MediaKind::Audio && id_of(item) == 1);
    CHECK(q.pop(item) && item.kind == MediaKind::Audio && id_of(item) == 2);
    CHECK(q.pop(item) && item.kind == MediaKind::Video && id_of(item) == 12);
    CHECK(item.resync_active && item.resync_generation == 1);
    CHECK(!q.pop(item));
    CHECK(!q.clear_video_resync(0));
    CHECK(q.video_resync().active);
    CHECK(q.clear_video_resync(1));
    CHECK(!q.video_resync().active);

    // Byte cap overflow clears old video and appends the newest frame in the new generation.
    Queue byte_q(limits);
    CHECK(byte_q.push(MediaKind::Video, payload(20, 600), 0) == MediaEnqueueResult::Enqueued);
    CHECK(byte_q.push(MediaKind::Video, payload(21, 600), 0) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(byte_q.video_resync().active && byte_q.video_resync().generation == 1);
    CHECK(byte_q.pop(item) && id_of(item) == 21 && item.payload.size() == 600);
    CHECK(item.resync_active && item.resync_generation == 1);
    CHECK(!byte_q.pop(item));

    // An oversized frame is dropped without entering the queue but advances resync generation.
    Queue big_q(limits);
    CHECK(big_q.push(MediaKind::Video, payload(30, 500), 0) == MediaEnqueueResult::Enqueued);
    CHECK(big_q.push(MediaKind::Video, payload(31, 1001), 0) == MediaEnqueueResult::VideoDroppedOversize);
    CHECK(big_q.empty() && big_q.video_resync().active && big_q.video_resync().generation == 1);
}

void test_audio_overflow_drops_oldest() {
    MediaQueueLimits limits;
    limits.audio_max_items = 2;
    limits.audio_max_bytes = 10;
    limits.video_max_items = 4;
    limits.video_max_bytes = 100;
    Queue q(limits);
    CHECK(q.push(MediaKind::Audio, payload(1), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(9), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Audio, payload(2), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Audio, payload(3), 0) == MediaEnqueueResult::AudioDroppedOldest);
    CHECK(q.size() == 3 && q.audio_items() == 2 && q.video_items() == 1);
    CHECK(!q.video_resync().active);
    Queue::Item item;
    CHECK(q.pop(item) && item.kind == MediaKind::Video && id_of(item) == 9);
    CHECK(q.pop(item) && item.kind == MediaKind::Audio && id_of(item) == 2);
    CHECK(q.pop(item) && item.kind == MediaKind::Audio && id_of(item) == 3);
    CHECK(!q.pop(item));

    // Audio byte cap drops oldest audio packets; oversized audio is rejected untouched.
    Queue byte_q(limits);
    CHECK(byte_q.push(MediaKind::Audio, payload(1, 6), 0) == MediaEnqueueResult::Enqueued);
    CHECK(byte_q.push(MediaKind::Audio, payload(2, 6), 0) == MediaEnqueueResult::AudioDroppedOldest);
    CHECK(byte_q.size() == 1);
    CHECK(byte_q.pop(item) && id_of(item) == 2 && item.payload.size() == 6);
    CHECK(byte_q.push(MediaKind::Audio, payload(3, 11), 0) == MediaEnqueueResult::AudioDroppedOversize);
    CHECK(byte_q.empty());
}

void test_resync_decision_and_generation_races() {
    // Decision matrix with generations.
    CHECK(video_resync_decision(false, 0, false, 0, false) == VideoResyncDecision::Feed);
    CHECK(video_resync_decision(false, 0, true, 0, true) == VideoResyncDecision::Feed);
    // Pre-overflow in-flight frame may feed but cannot clear a newer resync generation.
    CHECK(video_resync_decision(true, 1, false, 0, true) == VideoResyncDecision::Feed);
    CHECK(video_resync_decision(true, 2, true, 1, true) == VideoResyncDecision::Feed);
    CHECK(video_resync_decision(true, 2, true, 1, false) == VideoResyncDecision::DropDelta);
    // Current generation: only a keyframe clears; deltas drop and request a keyframe.
    CHECK(video_resync_decision(true, 2, true, 2, true) == VideoResyncDecision::ClearResyncAndFeed);
    CHECK(video_resync_decision(true, 2, true, 2, false) == VideoResyncDecision::DropDelta);

    // Simulate worker pop of an overflow-generation item, then a newer overflow before the
    // worker returns to the popped item: only the matching generation may clear resync.
    MediaQueueLimits limits;
    limits.video_max_items = 2;
    limits.video_max_bytes = 1000;
    Queue q(limits);
    CHECK(q.push(MediaKind::Video, payload(1), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(2), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(3), 0) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(q.video_resync().generation == 1);
    Queue::Item popped;
    CHECK(q.pop(popped));
    CHECK(id_of(popped) == 3 && popped.resync_active && popped.resync_generation == 1);
    // Newer overflow generation 2 (push two frames then overflow).
    CHECK(q.push(MediaKind::Video, payload(4), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(5), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(6), 0) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(q.video_resync().generation == 2);
    // The popped generation-1 keyframe may feed but must not clear generation 2.
    const auto state = q.video_resync();
    CHECK(video_resync_decision(state.active, state.generation, popped.resync_active,
                                popped.resync_generation, true) == VideoResyncDecision::Feed);
    CHECK(!q.clear_video_resync(popped.resync_generation));
    CHECK(q.video_resync().active && q.video_resync().generation == 2);
    // A delta from generation 1 is tainted and still drops after generation 2 overflows.
    CHECK(video_resync_decision(state.active, state.generation, popped.resync_active,
                                popped.resync_generation, false) ==
          VideoResyncDecision::DropDelta);
    // The current generation-2 keyframe clears resync.
    Queue::Item key;
    CHECK(q.pop(key));
    CHECK(key.resync_active && key.resync_generation == 2);
    CHECK(q.clear_video_resync(key.resync_generation));
    CHECK(!q.video_resync().active);

    // Deltas queued behind a keyframe while resync was active feed once the keyframe clears it.
    MediaQueueLimits limits_one;
    limits_one.video_max_items = 2;
    Queue chain(limits_one);
    CHECK(chain.push(MediaKind::Video, payload(1), 0) == MediaEnqueueResult::Enqueued);
    CHECK(chain.push(MediaKind::Video, payload(2), 0) == MediaEnqueueResult::Enqueued);
    CHECK(chain.push(MediaKind::Video, payload(3), 0) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(chain.push(MediaKind::Video, payload(4), 0) == MediaEnqueueResult::Enqueued);
    Queue::Item frame;
    CHECK(chain.pop(frame) && id_of(frame) == 3);
    Queue::Item delta;
    CHECK(chain.pop(delta) && id_of(delta) == 4);
    CHECK(delta.resync_active && delta.resync_generation == 1);
    CHECK(chain.clear_video_resync(frame.resync_generation));
    CHECK(video_resync_decision(chain.video_resync().active, chain.video_resync().generation,
                                delta.resync_active, delta.resync_generation, false) ==
          VideoResyncDecision::Feed);
}

void test_resync_keyframe_request_transitions() {
    MediaQueueLimits limits;
    limits.video_max_items = 2;
    limits.video_max_bytes = 1000;
    Queue q(limits);
    VideoResyncKeyframeRequests requests;
    auto claim = [&](uint64_t candidate) {
        const auto resync = q.video_resync();
        return requests.claim(resync.active, resync.generation, candidate);
    };
    auto outcome_applies = [&](uint64_t claimed) {
        const auto resync = q.video_resync();
        return requests.outcome_applies(resync.active, resync.generation, claimed);
    };

    CHECK(!claim(0));
    CHECK(q.push(MediaKind::Video, payload(1), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(2), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(3), 0) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(q.video_resync().active && q.video_resync().generation == 1);
    // The overflow transition claims generation 1 once; later dropped deltas do not.
    CHECK(claim(1));
    CHECK(outcome_applies(1));
    CHECK(!claim(1));
    Queue::Item item;
    CHECK(q.pop(item) && item.resync_active && item.resync_generation == 1);
    CHECK(video_resync_decision(true, 1, item.resync_active, item.resync_generation, false) ==
          VideoResyncDecision::DropDelta);
    CHECK(!claim(1));

    // A keyframe in the current generation clears resync and requests nothing.
    CHECK(q.push(MediaKind::Video, payload(4), 0) == MediaEnqueueResult::Enqueued);
    Queue::Item key;
    CHECK(q.pop(key) && key.resync_generation == 1);
    CHECK(video_resync_decision(true, 1, key.resync_active, key.resync_generation, true) ==
          VideoResyncDecision::ClearResyncAndFeed);
    CHECK(q.clear_video_resync(key.resync_generation));
    CHECK(!q.video_resync().active);
    CHECK(!claim(1));
    CHECK(!outcome_applies(1));

    // A new overflow generation requests again even though generation 1 was already requested.
    CHECK(q.push(MediaKind::Video, payload(5), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(6), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(7), 0) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(q.video_resync().generation == 2);
    CHECK(claim(2));
    CHECK(outcome_applies(2));
    CHECK(!claim(2));

    // Stale generations cannot claim, clear or arm a retry for the active generation.
    CHECK(!claim(1));
    CHECK(requests.requested_generation() == 2);
    CHECK(!q.clear_video_resync(1));
    CHECK(q.video_resync().active && q.video_resync().generation == 2);
    CHECK(video_resync_decision(q.video_resync().active, q.video_resync().generation, true, 1,
                                false) == VideoResyncDecision::DropDelta);
    CHECK(!claim(1));

    // An oversized frame starts a new generation and requests again.
    CHECK(q.push(MediaKind::Video, payload(8, 1001), 0) ==
          MediaEnqueueResult::VideoDroppedOversize);
    CHECK(q.video_resync().active && q.video_resync().generation == 3);
    CHECK(claim(3));
    CHECK(outcome_applies(3));
    CHECK(!claim(3));
    CHECK(!claim(2));
    CHECK(!outcome_applies(2));

    // RateLimited/Deferred first attempts arm the existing background retry path only while the
    // claimed generation is still the active generation.
    xs::StreamKeyframeState state;
    CHECK(state.finish_request(true, MediaJobDisposition::Process,
                               KeyframeSendOutcome::RateLimited, true, 9, 9) ==
          KeyframeRetryAction::Arm);
    CHECK(state.armed());
    CHECK(state.finish_request(true, MediaJobDisposition::Process,
                               KeyframeSendOutcome::Deferred, true, 9, 9) ==
          KeyframeRetryAction::Arm);
    CHECK(state.armed());

    // Pause clears resync and the old generation outcome no longer applies; resume overflow
    // claims a new generation again.
    q.set_paused(true);
    q.set_paused(false);
    CHECK(!q.video_resync().active);
    CHECK(!claim(3));
    CHECK(!outcome_applies(3));
    CHECK(q.push(MediaKind::Video, payload(9), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(10), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(11), 0) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(q.video_resync().generation == 4);
    CHECK(claim(4));
}

void test_resync_claim_outcome_race_ordering() {
    // Claim generation 2, then a newer overflow advances the queue to generation 3 before the
    // send outcome is applied. The claimed outcome must not arm a retry for the stale generation,
    // while generation 3 remains claimable and cannot be claimed twice.
    VideoResyncKeyframeRequests requests;
    CHECK(requests.claim(true, 2, 2));
    CHECK(!requests.claim(true, 2, 2));
    CHECK(!requests.outcome_applies(true, 3, 2));
    CHECK(!requests.outcome_applies(false, 2, 2));
    CHECK(requests.claim(true, 3, 3));
    CHECK(requests.requested_generation() == 3);
    CHECK(!requests.claim(true, 3, 2));
    CHECK(requests.outcome_applies(true, 3, 3));

    // Simulate the Stream call-site ordering: only apply a RateLimited outcome to keyframe retry
    // state when the claimed generation still matches the active queue generation.
    xs::StreamKeyframeState retry_state;
    const bool stale_applies = requests.outcome_applies(true, 4, 3);
    if (stale_applies) {
        (void)retry_state.finish_request(true, MediaJobDisposition::Process,
                                         KeyframeSendOutcome::RateLimited, true, 1, 1);
    }
    CHECK(!stale_applies && !retry_state.armed());
    CHECK(requests.claim(true, 4, 4));
    const bool current_applies = requests.outcome_applies(true, 4, 4);
    if (current_applies) {
        CHECK(retry_state.finish_request(true, MediaJobDisposition::Process,
                                         KeyframeSendOutcome::RateLimited, true, 1, 1) ==
              KeyframeRetryAction::Arm);
    }
    CHECK(current_applies && retry_state.armed());
}

void test_media_drop_accounting() {
    MediaQueueLimits limits;
    limits.video_max_items = 2;
    limits.video_max_bytes = 1000;
    limits.audio_max_items = 1;
    limits.audio_max_bytes = 100;
    Queue q(limits);
    uint64_t overflows = 0, oversize = 0, audio_drops = 0;
    auto note = [&](MediaEnqueueResult result) {
        if (media_result_starts_video_resync(result)) {
            if (result == MediaEnqueueResult::VideoOverflowCleared) overflows++;
            else oversize++;
        }
        if (media_result_is_audio_drop(result)) audio_drops++;
    };

    CHECK(media_result_starts_video_resync(MediaEnqueueResult::VideoOverflowCleared));
    CHECK(media_result_starts_video_resync(MediaEnqueueResult::VideoDroppedOversize));
    CHECK(!media_result_starts_video_resync(MediaEnqueueResult::Enqueued));
    CHECK(!media_result_starts_video_resync(MediaEnqueueResult::RejectedPaused));
    CHECK(!media_result_starts_video_resync(MediaEnqueueResult::AudioDroppedOldest));
    CHECK(!media_result_starts_video_resync(MediaEnqueueResult::AudioDroppedOversize));
    CHECK(media_result_is_audio_drop(MediaEnqueueResult::AudioDroppedOldest));
    CHECK(media_result_is_audio_drop(MediaEnqueueResult::AudioDroppedOversize));
    CHECK(!media_result_is_audio_drop(MediaEnqueueResult::Enqueued));
    CHECK(!media_result_is_audio_drop(MediaEnqueueResult::RejectedPaused));
    CHECK(!media_result_is_audio_drop(MediaEnqueueResult::VideoOverflowCleared));
    CHECK(!media_result_is_audio_drop(MediaEnqueueResult::VideoDroppedOversize));

    note(q.push(MediaKind::Audio, payload(1), 0));
    note(q.push(MediaKind::Audio, payload(2), 0));
    note(q.push(MediaKind::Audio, payload(3, 101), 0));
    CHECK(audio_drops == 2 && q.audio_items() == 1);
    Queue::Item audio_item;
    CHECK(q.pop(audio_item) && audio_item.kind == MediaKind::Audio && id_of(audio_item) == 2);

    note(q.push(MediaKind::Video, payload(10), 0));
    note(q.push(MediaKind::Video, payload(11), 0));
    note(q.push(MediaKind::Video, payload(12), 0));
    CHECK(overflows == 1 && oversize == 0);

    uint64_t fed_frames = 0, fed_keyframes = 0, dropped = 0;
    auto process = [&](bool key) {
        Queue::Item item;
        CHECK(q.pop(item));
        const auto resync = q.video_resync();
        const auto decision = video_resync_decision(resync.active, resync.generation,
                                                    item.resync_active, item.resync_generation, key);
        if (decision == VideoResyncDecision::DropDelta) {
            dropped++;
            return;
        }
        if (decision == VideoResyncDecision::ClearResyncAndFeed)
            CHECK(q.clear_video_resync(item.resync_generation));
        fed_frames++;
        if (key) fed_keyframes++;
    };
    process(false);  // overflow generation delta: dropped, not fed
    note(q.push(MediaKind::Video, payload(13), 0));
    process(false);  // second delta in generation: dropped, not fed
    note(q.push(MediaKind::Video, payload(14), 0));
    process(true);   // current-generation keyframe clears resync and feeds
    note(q.push(MediaKind::Video, payload(15), 0));
    process(false);  // normal delta after resync cleared feeds
    CHECK(dropped == 2 && fed_frames == 2 && fed_keyframes == 1);

    note(q.push(MediaKind::Video, payload(16, 1001), 0));
    CHECK(oversize == 1);
    note(q.push(MediaKind::Video, payload(17), 0));
    process(false);  // delta in the new oversize generation: dropped, not fed
    CHECK(dropped == 3 && fed_frames == 2 && fed_keyframes == 1);
    CHECK(overflows == 1 && oversize == 1 && audio_drops == 2);
}

void test_feed_epoch_and_keyframe_drain_policy() {
    CHECK(media_feed_epoch_allowed(0, 0));
    CHECK(media_feed_epoch_allowed(2, 2));
    CHECK(!media_feed_epoch_allowed(0, 1));
    CHECK(!media_feed_epoch_allowed(1, 2));
    CHECK(sink_keyframe_drain_allowed(false, false));
    CHECK(!sink_keyframe_drain_allowed(true, false));
    CHECK(!sink_keyframe_drain_allowed(false, true));
    CHECK(!sink_keyframe_drain_allowed(true, true));
    CHECK(sink_keyframe_should_arm_retry(true, false));
    CHECK(!sink_keyframe_should_arm_retry(true, true));
    CHECK(!sink_keyframe_should_arm_retry(false, false));
    CHECK(!sink_keyframe_should_arm_retry(false, true));

    // Simulate pre-pause worker items (video IDR/delta and audio) popped before a pause/resume.
    MediaQueueLimits limits;
    Queue q(limits);
    CHECK(q.push(MediaKind::Video, payload(1), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(2), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Audio, payload(3), 0) == MediaEnqueueResult::Enqueued);
    Queue::Item stale_idr, stale_delta, stale_audio;
    CHECK(q.pop(stale_idr) && q.pop(stale_delta) && q.pop(stale_audio));
    const uint64_t pre_pause_epoch = q.epoch();
    CHECK(stale_idr.epoch == pre_pause_epoch && stale_delta.epoch == pre_pause_epoch &&
          stale_audio.epoch == pre_pause_epoch);
    q.set_paused(true);
    q.set_paused(false);
    CHECK(q.epoch() != pre_pause_epoch);
    // Worker admission and the sink feed epoch both reject pre-pause video/audio after resume.
    CHECK(media_job_disposition(false, q.paused(), q.epoch(), stale_idr.epoch) ==
          MediaJobDisposition::DropStaleEpoch);
    CHECK(media_job_disposition(false, q.paused(), q.epoch(), stale_delta.epoch) ==
          MediaJobDisposition::DropStaleEpoch);
    CHECK(media_job_disposition(false, q.paused(), q.epoch(), stale_audio.epoch) ==
          MediaJobDisposition::DropStaleEpoch);
    CHECK(!media_feed_epoch_allowed(stale_idr.epoch, q.epoch()));
    CHECK(!media_feed_epoch_allowed(stale_delta.epoch, q.epoch()));
    CHECK(!media_feed_epoch_allowed(stale_audio.epoch, q.epoch()));

    // Post-resume items carry the new epoch and are accepted by both gates.
    CHECK(q.push(MediaKind::Video, payload(4), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Audio, payload(5), 0) == MediaEnqueueResult::Enqueued);
    Queue::Item fresh_idr, fresh_audio;
    CHECK(q.pop(fresh_idr) && q.pop(fresh_audio));
    CHECK(fresh_idr.epoch == q.epoch() && fresh_audio.epoch == q.epoch());
    CHECK(media_job_disposition(false, q.paused(), q.epoch(), fresh_idr.epoch) ==
          MediaJobDisposition::Process);
    CHECK(media_job_disposition(false, q.paused(), q.epoch(), fresh_audio.epoch) ==
          MediaJobDisposition::Process);
    CHECK(media_feed_epoch_allowed(fresh_idr.epoch, q.epoch()));
    CHECK(media_feed_epoch_allowed(fresh_audio.epoch, q.epoch()));
}

void test_resume_keyframe_lifecycle_policy() {
    // App calls sink_.set_background(false) before Stream::set_background(false): a paused drain
    // must leave the sink resume need for the Stream resume transition.
    CHECK(!sink_keyframe_drain_allowed(true, false));
    CHECK(sink_keyframe_drain_allowed(false, false));
    CHECK(!sink_keyframe_drain_allowed(false, true));
    CHECK(sink_keyframe_should_arm_retry(true, false));
    CHECK(!sink_keyframe_should_arm_retry(true, true));

    // Background tick serialized with resume: a pre-lock paused sample cannot clear an armed
    // request after resume; paused ticks clear only armed requests and active ticks never clear.
    CHECK(!background_paused_keyframe_clear(true, false, true));
    CHECK(background_paused_keyframe_clear(true, true, true));
    CHECK(!background_paused_keyframe_clear(true, true, false));
    CHECK(!background_paused_keyframe_clear(false, false, true));

    // Stream resume transition consumes any sink resume need and arms one coalesced request.
    const ResumeKeyframePlan resume = plan_resume_keyframe_request(true, false, false);
    CHECK(resume.consume_sink_need && resume.arm_request);
    const ResumeKeyframePlan no_transition = plan_resume_keyframe_request(false, false, false);
    CHECK(!no_transition.consume_sink_need && !no_transition.arm_request);
    const ResumeKeyframePlan still_paused = plan_resume_keyframe_request(true, true, false);
    CHECK(!still_paused.consume_sink_need && !still_paused.arm_request);
    const ResumeKeyframePlan stopping = plan_resume_keyframe_request(true, false, true);
    CHECK(!stopping.consume_sink_need && !stopping.arm_request);

    // A stale resync/oversize item after pause/resume cannot issue an immediate duplicate
    // request; only current active-epoch items may.
    CHECK(keyframe_immediate_request_allowed(MediaJobDisposition::Process));
    CHECK(!keyframe_immediate_request_allowed(MediaJobDisposition::DropStaleEpoch));
    CHECK(!keyframe_immediate_request_allowed(MediaJobDisposition::DropPaused));
    CHECK(!keyframe_immediate_request_allowed(MediaJobDisposition::Stop));

    // Production request transaction apply helper: a pause generation change between admit and
    // commit rejects every arm/clear action, so a pre-pause item preempted before arming cannot
    // arm after resume. Active current-generation Sent clears a pending retry; RateLimited and
    // Deferred preserve/arm it; stale/paused/inactive outcomes do nothing.
    CHECK(keyframe_retry_action(true, MediaJobDisposition::Process, KeyframeSendOutcome::RateLimited,
                               true, 0, 1) == KeyframeRetryAction::None);
    CHECK(keyframe_retry_action(true, MediaJobDisposition::Process, KeyframeSendOutcome::Deferred,
                               true, 0, 1) == KeyframeRetryAction::None);
    CHECK(keyframe_retry_action(true, MediaJobDisposition::Process, KeyframeSendOutcome::Sent,
                               true, 0, 1) == KeyframeRetryAction::None);
    CHECK(keyframe_retry_action(true, MediaJobDisposition::Process, KeyframeSendOutcome::Sent,
                               true, 1, 1) == KeyframeRetryAction::Clear);
    CHECK(keyframe_retry_action(true, MediaJobDisposition::Process, KeyframeSendOutcome::RateLimited,
                               true, 1, 1) == KeyframeRetryAction::Arm);
    CHECK(keyframe_retry_action(true, MediaJobDisposition::Process, KeyframeSendOutcome::Deferred,
                               true, 1, 1) == KeyframeRetryAction::Arm);
    CHECK(keyframe_retry_action(true, MediaJobDisposition::DropStaleEpoch, KeyframeSendOutcome::Sent,
                               true, 1, 1) == KeyframeRetryAction::None);
    CHECK(keyframe_retry_action(true, MediaJobDisposition::Process, KeyframeSendOutcome::RateLimited,
                               false, 1, 1) == KeyframeRetryAction::None);
    CHECK(keyframe_retry_action(false, MediaJobDisposition::Process, KeyframeSendOutcome::Sent,
                               true, 2, 2) == KeyframeRetryAction::Clear);
    CHECK(keyframe_retry_action(false, MediaJobDisposition::Process, KeyframeSendOutcome::Deferred,
                               true, 2, 2) == KeyframeRetryAction::Arm);

    // A background retry armed before a fresh immediate Sent is superseded by that send; a
    // rate-limited retry with no newer sent sequence is preserved.
    CHECK(!keyframe_retry_superseded(4, 4));
    CHECK(keyframe_retry_superseded(4, 5));

    MediaQueueLimits limits;
    Queue q(limits);
    CHECK(q.push(MediaKind::Video, payload(1), 0) == MediaEnqueueResult::Enqueued);
    Queue::Item item;
    CHECK(q.pop(item));
    q.set_paused(true);
    q.set_paused(false);
    const auto stale = media_job_disposition(false, q.paused(), q.epoch(), item.epoch);
    CHECK(stale == MediaJobDisposition::DropStaleEpoch);
    CHECK(!keyframe_immediate_request_allowed(stale));
}

void test_keyframe_state_transactions() {
    xs::StreamKeyframeState state;
    // Resume consume/arm happens under the state transaction lock: a nested Sent probe
    // cannot acquire the state, and the sink need was consumed before the arm is visible.
    bool consumed = false;
    bool nested_sent = false;
    const bool armed = state.arm_resume(true, false, false, [&] {
        consumed = true;
        nested_sent = state.try_note_sent_for_test();
    });
    CHECK(armed && consumed && !nested_sent && state.armed());
    CHECK(!state.arm_resume(false, false, false, [&] { consumed = false; }));
    CHECK(consumed && state.armed());

    // Background take captures the arm-time sent sequence. A Sent after the arm (even before
    // a later clear) supersedes the pending retry; the old consume-time snapshot would not.
    uint64_t pending_seq = 99;
    CHECK(state.take_background(pending_seq));
    CHECK(pending_seq == 0);
    CHECK(!state.armed());
    state.note_sent();
    CHECK(state.superseded(pending_seq));

    CHECK(state.arm_resume(true, false, false, [&] { consumed = true; }));  // arm at seq 1
    state.note_sent();                                                       // seq 2 before clear
    uint64_t race_seq = 99;
    CHECK(state.take_background(race_seq));
    CHECK(race_seq == 1);
    CHECK(state.superseded(race_seq));

    // Sent clears an armed resume request and clears pending retry state; RateLimited and
    // Deferred arm retry at the current sent sequence; stale generation/disposition no-op.
    state.clear();
    CHECK(state.arm_resume(true, false, false, [&] {}));  // arm at seq 2
    state.note_sent();                                    // seq 3
    CHECK(state.finish_request(true, MediaJobDisposition::Process, KeyframeSendOutcome::Sent,
                               true, 5, 5) == KeyframeRetryAction::Clear);
    CHECK(!state.armed());
    CHECK(state.finish_request(true, MediaJobDisposition::Process,
                               KeyframeSendOutcome::RateLimited, true, 5, 5) ==
          KeyframeRetryAction::Arm);
    CHECK(state.armed());
    uint64_t retry_seq = 99;
    CHECK(state.take_background(retry_seq));
    CHECK(retry_seq == 3 && !state.superseded(retry_seq));
    CHECK(state.finish_request(true, MediaJobDisposition::Process,
                               KeyframeSendOutcome::Deferred, true, 5, 5) ==
          KeyframeRetryAction::Arm);
    CHECK(state.armed());
    CHECK(state.finish_request(true, MediaJobDisposition::Process, KeyframeSendOutcome::Sent,
                               true, 5, 6) == KeyframeRetryAction::None);
    CHECK(state.armed());
    state.clear();
    CHECK(state.finish_request(true, MediaJobDisposition::DropStaleEpoch,
                               KeyframeSendOutcome::Sent, true, 6, 6) ==
          KeyframeRetryAction::None);
    CHECK(!state.armed());
}

void test_keyframe_resync_retry_tags() {
    xs::StreamKeyframeState state;
    uint64_t seq = 0;
    uint64_t generation = 99;
    // Sink-originated retry is untagged.
    state.arm_retry();
    CHECK(state.take_background(seq, &generation));
    CHECK(generation == uint64_t(0));

    // A rate-limited resync request arms a tagged retry; a later sink need must not relabel it.
    CHECK(state.finish_request(true, MediaJobDisposition::Process,
                               KeyframeSendOutcome::RateLimited, true, 1, 1, 7) ==
          KeyframeRetryAction::Arm);
    CHECK(state.armed());
    state.arm_retry();
    CHECK(state.take_background(seq, &generation));
    CHECK(generation == uint64_t(7));

    // Clearing an older generation leaves a newer armed retry intact.
    CHECK(state.finish_request(true, MediaJobDisposition::Process,
                               KeyframeSendOutcome::RateLimited, true, 1, 1, 8) ==
          KeyframeRetryAction::Arm);
    state.clear_resync_retry(7);
    CHECK(state.armed());
    CHECK(state.take_background(seq, &generation));
    CHECK(generation == uint64_t(8));

    // Clearing the matching generation drops the pending retry; sink retries stay untagged.
    CHECK(state.finish_request(true, MediaJobDisposition::Process, KeyframeSendOutcome::Deferred,
                               true, 1, 1, 9) == KeyframeRetryAction::Arm);
    state.clear_resync_retry(9);
    CHECK(!state.armed());
    state.arm_retry();
    state.clear_resync_retry(99);
    CHECK(state.armed());
    CHECK(state.take_background(seq, &generation));
    CHECK(generation == uint64_t(0));
    CHECK(!state.take_background(seq, &generation));

    // A non-resync arm (0) must preserve an already-armed resync generation tag.
    CHECK(state.finish_request(true, MediaJobDisposition::Process,
                               KeyframeSendOutcome::RateLimited, true, 1, 1, 11) ==
          KeyframeRetryAction::Arm);
    CHECK(state.finish_request(true, MediaJobDisposition::Process, KeyframeSendOutcome::Deferred,
                               true, 1, 1, 0) == KeyframeRetryAction::Arm);
    CHECK(state.take_background(seq, &generation));
    CHECK(generation == uint64_t(11));
}

void test_background_keyframe_retry_merge() {
    // Regression: resync retry already taken by the background loop, keyframe clears resync
    // (clear_resync_retry no-ops on the empty state), sink NOT_READY on that keyframe arms a
    // fresh untagged retry. The untagged request must survive stale-generation cancellation.
    xs::StreamKeyframeState state;
    BackgroundKeyframeRetry retry;
    uint64_t seq = 0;
    uint64_t taken = 0;
    CHECK(state.finish_request(true, MediaJobDisposition::Process,
                               KeyframeSendOutcome::RateLimited, true, 1, 1, 13) ==
          KeyframeRetryAction::Arm);
    CHECK(state.take_background(seq, &taken));
    CHECK(taken == uint64_t(13));
    retry.note_taken(taken);
    state.clear_resync_retry(13);  // already taken: state is not armed
    CHECK(!state.armed());
    CHECK(retry.stale_for(false, 0));
    state.arm_retry();  // sink need armed after keyframe: untagged
    CHECK(state.take_background(seq, &taken));
    CHECK(taken == uint64_t(0));
    retry.note_taken(taken);
    CHECK(retry.pending && retry.resync_generation == uint64_t(0));
    CHECK(!retry.stale_for(false, 0));
    CHECK(!retry.stale_for(true, 14));

    // A tagged resync request still supersedes earlier origin and stale combinations drop.
    retry.note_taken(12);
    CHECK(retry.resync_generation == uint64_t(12));
    CHECK(!retry.stale_for(true, 12));
    CHECK(retry.stale_for(true, 14));
    CHECK(retry.stale_for(false, 12));
    retry.clear();
    CHECK(!retry.pending && retry.resync_generation == 0);

    // Fresh untagged replaces an older tagged origin even without a state clear.
    retry.note_taken(7);
    retry.note_taken(0);
    CHECK(retry.pending && retry.resync_generation == 0);
    CHECK(!retry.stale_for(false, 0));
}

void test_pause_resume_and_stop_policy() {
    MediaQueueLimits limits;
    limits.video_max_items = 2;
    Queue q(limits);
    CHECK(q.push(MediaKind::Video, payload(1), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(2), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(3), 0) == MediaEnqueueResult::VideoOverflowCleared);
    Queue::Item in_flight;
    CHECK(q.pop(in_flight));
    const uint64_t old_epoch = in_flight.epoch;
    CHECK(q.video_resync().active);

    q.set_paused(true);
    CHECK(q.paused());
    CHECK(q.empty());
    CHECK(!q.video_resync().active);
    CHECK(q.epoch() != old_epoch);
    CHECK(q.push(MediaKind::Audio, payload(4), 0) == MediaEnqueueResult::RejectedPaused);
    CHECK(q.push(MediaKind::Video, payload(5), 0) == MediaEnqueueResult::RejectedPaused);
    CHECK(media_job_disposition(false, q.paused(), q.epoch(), in_flight.epoch) ==
          MediaJobDisposition::DropPaused);

    q.set_paused(false);
    CHECK(!q.paused());
    CHECK(q.empty());
    CHECK(media_job_disposition(false, q.paused(), q.epoch(), in_flight.epoch) ==
          MediaJobDisposition::DropStaleEpoch);
    CHECK(q.push(MediaKind::Video, payload(6), 0) == MediaEnqueueResult::Enqueued);
    Queue::Item fresh;
    CHECK(q.pop(fresh));
    CHECK(fresh.payload[0] == 6);
    CHECK(fresh.epoch == q.epoch());
    CHECK(media_job_disposition(false, q.paused(), q.epoch(), fresh.epoch) ==
          MediaJobDisposition::Process);
    // Stop wins over paused/stale admission and wakes the waiter even when paused.
    CHECK(media_job_disposition(true, true, q.epoch(), in_flight.epoch) == MediaJobDisposition::Stop);
    CHECK(media_job_disposition(true, false, q.epoch(), fresh.epoch) == MediaJobDisposition::Stop);
    CHECK(media_worker_wake_ready(true, true, false, false));
    CHECK(!media_worker_wake_ready(false, true, true, true));
    CHECK(media_worker_wake_ready(false, false, true, false));
    CHECK(media_worker_wake_ready(false, false, false, true));
    CHECK(!media_worker_wake_ready(false, false, false, false));
}

void test_split_video_audio_queues_are_isolated() {
    // Production uses separate bounded queues for video frames and raw audio RTP so a FIFO audio
    // backlog cannot starve video and per-kind overflow/drop policies cannot clear the other kind.
    MediaQueueLimits video_limits;
    video_limits.video_max_items = 2;
    video_limits.video_max_bytes = 1000;
    video_limits.audio_max_items = 1;
    video_limits.audio_max_bytes = 10;
    MediaQueueLimits audio_limits;
    audio_limits.video_max_items = 1;
    audio_limits.video_max_bytes = 10;
    audio_limits.audio_max_items = 2;
    audio_limits.audio_max_bytes = 100;
    Queue video(video_limits);
    Queue audio(audio_limits);

    // Fill the audio queue and overflow it while video is queued: audio drop-oldest leaves video
    // untouched and keeps per-kind FIFO order for both queues.
    CHECK(video.push(MediaKind::Video, payload(1), 10) == MediaEnqueueResult::Enqueued);
    CHECK(video.push(MediaKind::Video, payload(2), 20) == MediaEnqueueResult::Enqueued);
    CHECK(audio.push(MediaKind::Audio, payload(30), 0) == MediaEnqueueResult::Enqueued);
    CHECK(audio.push(MediaKind::Audio, payload(31), 0) == MediaEnqueueResult::Enqueued);
    CHECK(audio.push(MediaKind::Audio, payload(32), 0) == MediaEnqueueResult::AudioDroppedOldest);
    CHECK(video.video_items() == 2 && audio.audio_items() == 2);
    CHECK(!video.video_resync().active && !audio.video_resync().active);
    // The video queue can pop immediately regardless of the audio backlog (no cross-kind head).
    Queue::Item item;
    CHECK(video.pop(item) && item.kind == MediaKind::Video && id_of(item) == 1);
    CHECK(audio.pop(item) && item.kind == MediaKind::Audio && id_of(item) == 31);
    CHECK(audio.pop(item) && item.kind == MediaKind::Audio && id_of(item) == 32);
    CHECK(!audio.pop(item));

    // Video overflow clears queued video and starts resync without touching queued audio.
    CHECK(video.push(MediaKind::Video, payload(3), 30) == MediaEnqueueResult::Enqueued);
    CHECK(video.push(MediaKind::Video, payload(4), 40) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(video.video_resync().active && video.video_resync().generation == 1);
    CHECK(audio.push(MediaKind::Audio, payload(40), 0) == MediaEnqueueResult::Enqueued);
    CHECK(audio.audio_items() == 1 && !audio.video_resync().active);
    CHECK(video.pop(item) && item.kind == MediaKind::Video && id_of(item) == 4);
    CHECK(video.clear_video_resync(item.resync_generation));
    CHECK(!video.video_resync().active);
    CHECK(audio.pop(item) && item.kind == MediaKind::Audio && id_of(item) == 40);

    // Pause/resume clears both queues, advances both epochs in lockstep for the shared sink
    // feed epoch, and stale pre-pause items are dropped by the worker disposition policy.
    CHECK(video.push(MediaKind::Video, payload(5), 50) == MediaEnqueueResult::Enqueued);
    CHECK(audio.push(MediaKind::Audio, payload(50), 0) == MediaEnqueueResult::Enqueued);
    Queue::Item stale_video, stale_audio;
    CHECK(video.pop(stale_video) && audio.pop(stale_audio));
    const uint64_t pre_epoch = video.epoch();
    CHECK(audio.epoch() == pre_epoch);
    video.set_paused(true);
    audio.set_paused(true);
    CHECK(video.empty() && audio.empty());
    CHECK(video.epoch() == pre_epoch + 1 && audio.epoch() == video.epoch());
    CHECK(media_job_disposition(false, video.paused(), video.epoch(), stale_video.epoch) ==
          MediaJobDisposition::DropPaused);
    CHECK(media_job_disposition(false, audio.paused(), audio.epoch(), stale_audio.epoch) ==
          MediaJobDisposition::DropPaused);
    video.set_paused(false);
    audio.set_paused(false);
    CHECK(video.epoch() == audio.epoch());
    CHECK(media_job_disposition(false, video.paused(), video.epoch(), stale_video.epoch) ==
          MediaJobDisposition::DropStaleEpoch);
    CHECK(media_job_disposition(false, audio.paused(), audio.epoch(), stale_audio.epoch) ==
          MediaJobDisposition::DropStaleEpoch);
    CHECK(video.push(MediaKind::Video, payload(6), 60) == MediaEnqueueResult::Enqueued);
    CHECK(audio.push(MediaKind::Audio, payload(60), 0) == MediaEnqueueResult::Enqueued);
    CHECK(video.pop(item) && item.kind == MediaKind::Video && id_of(item) == 6);
    CHECK(audio.pop(item) && item.kind == MediaKind::Audio && id_of(item) == 60);
}

void test_split_video_audio_workers_are_isolated() {
    MediaQueueLimits video_limits;
    video_limits.video_max_items = 2;
    video_limits.video_max_bytes = 1000;
    MediaQueueLimits audio_limits;
    audio_limits.audio_max_items = 4;
    audio_limits.audio_max_bytes = 1000;
    Queue video(video_limits);
    Queue audio(audio_limits);

    std::mutex mutex;
    std::condition_variable cv;
    bool stopping = false;
    bool video_blocked = false;
    bool release_video = false;
    std::vector<uint8_t> video_done;
    std::vector<uint8_t> audio_done;
    bool video_overflowed = false;

    std::thread video_worker([&] {
        for (;;) {
            Queue::Item job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [&] { return stopping || !video.empty(); });
                if (stopping) break;
                if (!video.pop(job)) continue;
                video_blocked = true;
                cv.notify_all();
                cv.wait(lock, [&] { return release_video || stopping; });
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                video_done.push_back(id_of(job));
            }
            cv.notify_all();
        }
    });
    std::thread audio_worker([&] {
        for (;;) {
            Queue::Item job;
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [&] { return stopping || !audio.empty(); });
                if (stopping) break;
                if (!audio.pop(job)) continue;
                audio_done.push_back(id_of(job));
            }
            cv.notify_all();
        }
    });

    auto wait_until = [&](auto pred, std::chrono::milliseconds timeout = std::chrono::milliseconds(2000)) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, timeout, pred);
    };

    {
        std::lock_guard<std::mutex> lock(mutex);
        CHECK(audio.push(MediaKind::Audio, payload(10), 0) == MediaEnqueueResult::Enqueued);
        CHECK(video.push(MediaKind::Video, payload(1), 0) == MediaEnqueueResult::Enqueued);
        CHECK(audio.push(MediaKind::Audio, payload(11), 0) == MediaEnqueueResult::Enqueued);
        CHECK(video.push(MediaKind::Video, payload(2), 0) == MediaEnqueueResult::Enqueued);
    }
    cv.notify_all();
    CHECK(wait_until([&] {
        return video_blocked && audio_done.size() == 2 && audio_done[0] == 10 && audio_done[1] == 11;
    }));

    // Video worker is blocked in its feed; audio must still drain. A later video overflow
    // clears only queued video, and the newest video frame remains at the head of its own queue.
    {
        std::lock_guard<std::mutex> lock(mutex);
        CHECK(video.push(MediaKind::Video, payload(3), 0) == MediaEnqueueResult::Enqueued);
        const auto result = video.push(MediaKind::Video, payload(4), 0);
        video_overflowed = result == MediaEnqueueResult::VideoOverflowCleared;
        CHECK(video_overflowed);
        CHECK(audio.push(MediaKind::Audio, payload(12), 0) == MediaEnqueueResult::Enqueued);
    }
    cv.notify_all();
    CHECK(wait_until([&] {
        return audio_done.size() == 3 && audio_done[2] == 12;
    }));

    {
        std::lock_guard<std::mutex> lock(mutex);
        release_video = true;
    }
    cv.notify_all();
    CHECK(wait_until([&] { return video_done.size() == 2; }));
    {
        std::lock_guard<std::mutex> lock(mutex);
        stopping = true;
    }
    cv.notify_all();
    video_worker.join();
    audio_worker.join();

    CHECK(video_done.size() == 2 && video_done[0] == 1 && video_done[1] == 4);
    CHECK(audio_done.size() == 3 && audio_done[0] == 10 && audio_done[1] == 11 &&
          audio_done[2] == 12);
}

}  // namespace

int main() {
    test_fifo_and_moves();
    test_video_count_and_byte_overflow();
    test_audio_overflow_drops_oldest();
    test_resync_decision_and_generation_races();
    test_resync_keyframe_request_transitions();
    test_resync_claim_outcome_race_ordering();
    test_media_drop_accounting();
    test_feed_epoch_and_keyframe_drain_policy();
    test_resume_keyframe_lifecycle_policy();
    test_keyframe_state_transactions();
    test_keyframe_resync_retry_tags();
    test_background_keyframe_retry_merge();
    test_pause_resume_and_stop_policy();
    test_split_video_audio_queues_are_isolated();
    test_split_video_audio_workers_are_isolated();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
