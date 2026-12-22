// Bounded media queue policy for video access units and Opus audio packets. Pure C++17 so host
// tests cover FIFO ordering, per-kind bounds, overflow drop rules, resync generations and pause
// clearing. Video overflow clears queued video and marks a keyframe resync generation; audio
// overflow drops oldest packets.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>

namespace xs::application {

enum class MediaKind : uint8_t { Audio, Video };

enum class MediaEnqueueResult : uint8_t {
    Enqueued,
    RejectedPaused,
    // Queued video was cleared and the incoming frame was enqueued; worker must inspect it and
    // drop delta frames until a keyframe clears this resync generation.
    VideoOverflowCleared,
    VideoDroppedOversize,
    // Oldest queued audio packets were removed to make room for the incoming packet.
    AudioDroppedOldest,
    AudioDroppedOversize,
};

inline bool media_result_starts_video_resync(MediaEnqueueResult result) {
    return result == MediaEnqueueResult::VideoOverflowCleared ||
           result == MediaEnqueueResult::VideoDroppedOversize;
}

inline bool media_result_is_audio_drop(MediaEnqueueResult result) {
    return result == MediaEnqueueResult::AudioDroppedOldest ||
           result == MediaEnqueueResult::AudioDroppedOversize;
}

struct MediaQueueLimits {
    size_t video_max_items = 16;
    size_t video_max_bytes = 4u * 1024u * 1024u;
    size_t audio_max_items = 64;
    size_t audio_max_bytes = 256u * 1024u;
};

struct VideoResyncState {
    bool active = false;
    uint64_t generation = 0;
};

template <typename Payload>
class BoundedMediaQueue {
public:
    struct Item {
        MediaKind kind = MediaKind::Audio;
        uint32_t rtp_ts = 0;
        uint64_t epoch = 0;
        // Resync state when this item was enqueued; lets the worker distinguish pre-overflow
        // in-flight frames from frames queued during an active resync generation.
        uint64_t resync_generation = 0;
        bool resync_active = false;
        Payload payload;
    };

    explicit BoundedMediaQueue(MediaQueueLimits limits = {}) : limits_(limits) {}

    MediaEnqueueResult push(MediaKind kind, Payload payload, uint32_t rtp_ts) {
        if (paused_) return MediaEnqueueResult::RejectedPaused;
        const size_t bytes = payload.size();
        if (kind == MediaKind::Video) {
            if (limits_.video_max_items == 0 || bytes > limits_.video_max_bytes) {
                start_new_resync_generation();
                return MediaEnqueueResult::VideoDroppedOversize;
            }
            if (video_items_ >= limits_.video_max_items ||
                video_bytes_ + bytes > limits_.video_max_bytes) {
                start_new_resync_generation();
                append(MediaKind::Video, std::move(payload), rtp_ts, bytes);
                return MediaEnqueueResult::VideoOverflowCleared;
            }
            append(MediaKind::Video, std::move(payload), rtp_ts, bytes);
            return MediaEnqueueResult::Enqueued;
        }

        if (bytes > limits_.audio_max_bytes) return MediaEnqueueResult::AudioDroppedOversize;
        bool dropped_oldest = false;
        while (audio_items_ > 0 &&
               (audio_items_ >= limits_.audio_max_items || audio_bytes_ + bytes > limits_.audio_max_bytes)) {
            erase_oldest_audio();
            dropped_oldest = true;
        }
        if (audio_items_ == 0 && (limits_.audio_max_items == 0 || bytes > limits_.audio_max_bytes))
            return MediaEnqueueResult::AudioDroppedOversize;
        append(MediaKind::Audio, std::move(payload), rtp_ts, bytes);
        return dropped_oldest ? MediaEnqueueResult::AudioDroppedOldest : MediaEnqueueResult::Enqueued;
    }

    bool pop(Item &out) {
        if (queue_.empty()) return false;
        const MediaKind kind = queue_.front().kind;
        const size_t bytes = queue_.front().payload.size();
        out = std::move(queue_.front());
        queue_.pop_front();
        if (kind == MediaKind::Video) {
            video_items_--;
            video_bytes_ -= bytes;
        } else {
            audio_items_--;
            audio_bytes_ -= bytes;
        }
        return true;
    }

    // Pausing drops queued items and advances the epoch so an item already popped by the worker
    // can be rejected after resume. Resuming does not replay stale frames.
    void set_paused(bool paused) {
        if (paused_ == paused) return;
        paused_ = paused;
        if (!paused) return;
        ++epoch_;
        queue_.clear();
        video_items_ = video_bytes_ = audio_items_ = audio_bytes_ = 0;
        video_resync_active_ = false;
    }

    // Only the keyframe carrying the current resync generation may clear resync; an older
    // in-flight keyframe feed stays valid but cannot clear a newer overflow's resync.
    bool clear_video_resync(uint64_t generation) {
        if (!video_resync_active_ || video_resync_generation_ != generation) return false;
        video_resync_active_ = false;
        return true;
    }

    bool paused() const { return paused_; }
    uint64_t epoch() const { return epoch_; }
    VideoResyncState video_resync() const { return {video_resync_active_, video_resync_generation_}; }
    bool empty() const { return queue_.empty(); }
    size_t size() const { return queue_.size(); }
    size_t video_items() const { return video_items_; }
    size_t audio_items() const { return audio_items_; }

private:
    void start_new_resync_generation() {
        drop_video();
        video_resync_active_ = true;
        ++video_resync_generation_;
    }

    void append(MediaKind kind, Payload payload, uint32_t rtp_ts, size_t bytes) {
        queue_.push_back(Item{kind, rtp_ts, epoch_, video_resync_generation_, video_resync_active_,
                              std::move(payload)});
        if (kind == MediaKind::Video) {
            video_items_++;
            video_bytes_ += bytes;
        } else {
            audio_items_++;
            audio_bytes_ += bytes;
        }
    }

    void drop_video() {
        for (auto it = queue_.begin(); it != queue_.end();) {
            if (it->kind == MediaKind::Video) it = queue_.erase(it);
            else ++it;
        }
        video_items_ = 0;
        video_bytes_ = 0;
    }

    void erase_oldest_audio() {
        for (auto it = queue_.begin(); it != queue_.end(); ++it) {
            if (it->kind != MediaKind::Audio) continue;
            audio_bytes_ -= it->payload.size();
            audio_items_--;
            queue_.erase(it);
            return;
        }
    }

    MediaQueueLimits limits_;
    std::deque<Item> queue_;
    bool paused_ = false;
    bool video_resync_active_ = false;
    uint64_t video_resync_generation_ = 0;
    uint64_t epoch_ = 0;
    size_t video_items_ = 0, video_bytes_ = 0;
    size_t audio_items_ = 0, audio_bytes_ = 0;
};

}  // namespace xs::application
