// Deterministic host tests for the bounded stream media queue: FIFO order, video/audio caps,
// overflow drop rules, keyframe resync flag and pause clearing/epoch rejection.
#include <cstdio>
#include <cstdint>
#include <vector>

#include "core/application/media_queue.hpp"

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
    CHECK(q.push(MediaKind::Audio, payload(1), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(10), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Audio, payload(2), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(11), 0) == MediaEnqueueResult::Enqueued);
    CHECK(!q.video_resync());
    // Third video clears queued video only and leaves audio order intact.
    CHECK(q.push(MediaKind::Video, payload(12), 0) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(q.video_resync());
    CHECK(q.size() == 3 && q.video_items() == 1 && q.audio_items() == 2);
    Queue::Item item;
    CHECK(q.pop(item) && item.kind == MediaKind::Audio && id_of(item) == 1);
    CHECK(q.pop(item) && item.kind == MediaKind::Audio && id_of(item) == 2);
    CHECK(q.pop(item) && item.kind == MediaKind::Video && id_of(item) == 12);
    CHECK(!q.pop(item));
    q.clear_video_resync();
    CHECK(!q.video_resync());

    // Byte cap overflow keeps the newest video frame after clearing old video.
    Queue byte_q(limits);
    CHECK(byte_q.push(MediaKind::Video, payload(20, 600), 0) == MediaEnqueueResult::Enqueued);
    CHECK(byte_q.push(MediaKind::Video, payload(21, 600), 0) == MediaEnqueueResult::VideoOverflowCleared);
    CHECK(byte_q.video_resync());
    CHECK(byte_q.pop(item) && id_of(item) == 21 && item.payload.size() == 600);
    CHECK(!byte_q.pop(item));

    // An oversized frame is dropped without entering the queue but still forces resync.
    Queue big_q(limits);
    CHECK(big_q.push(MediaKind::Video, payload(30, 500), 0) == MediaEnqueueResult::Enqueued);
    CHECK(big_q.push(MediaKind::Video, payload(31, 1001), 0) == MediaEnqueueResult::VideoDroppedOversize);
    CHECK(big_q.empty() && big_q.video_resync());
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
    CHECK(!q.video_resync());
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

void test_video_resync_decision() {
    CHECK(video_resync_decision(false, false) == VideoResyncDecision::Feed);
    CHECK(video_resync_decision(false, true) == VideoResyncDecision::Feed);
    CHECK(video_resync_decision(true, false) == VideoResyncDecision::DropDeltaAndRequestKeyframe);
    CHECK(video_resync_decision(true, true) == VideoResyncDecision::ClearResyncAndFeed);
}

void test_pause_clears_and_rejects_stale_epoch() {
    MediaQueueLimits limits;
    limits.video_max_items = 2;
    Queue q(limits);
    CHECK(q.push(MediaKind::Video, payload(1), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(2), 0) == MediaEnqueueResult::Enqueued);
    CHECK(q.push(MediaKind::Video, payload(3), 0) == MediaEnqueueResult::VideoOverflowCleared);
    Queue::Item in_flight;
    CHECK(q.pop(in_flight));
    const uint64_t old_epoch = in_flight.epoch;
    CHECK(old_epoch == q.epoch());
    CHECK(q.video_resync());

    q.set_paused(true);
    CHECK(q.paused());
    CHECK(q.empty());
    CHECK(!q.video_resync());
    CHECK(q.epoch() != old_epoch);
    CHECK(in_flight.epoch != q.epoch());
    CHECK(q.push(MediaKind::Audio, payload(4), 0) == MediaEnqueueResult::RejectedPaused);
    CHECK(q.push(MediaKind::Video, payload(5), 0) == MediaEnqueueResult::RejectedPaused);

    q.set_paused(false);
    CHECK(!q.paused());
    CHECK(q.empty());
    CHECK(q.push(MediaKind::Video, payload(6), 0) == MediaEnqueueResult::Enqueued);
    Queue::Item fresh;
    CHECK(q.pop(fresh));
    CHECK(fresh.payload[0] == 6);
    CHECK(fresh.epoch == q.epoch());
    CHECK(fresh.epoch != old_epoch);
    CHECK(q.empty());
}

}  // namespace

int main() {
    test_fifo_and_moves();
    test_video_count_and_byte_overflow();
    test_audio_overflow_drops_oldest();
    test_video_resync_decision();
    test_pause_clears_and_rejects_stale_epoch();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
