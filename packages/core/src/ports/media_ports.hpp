// Media sink ports: hardware video/audio adapters receive decoded-ready data.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

#include "domain/stats.hpp"

namespace xs {

// Callback boundary used by the transport to feed media sinks.
class MediaSink {
public:
    virtual ~MediaSink() = default;
    // Monotonic background epoch for the current stream; feeds carry the epoch of their
    // queued item so a sink can drop pre-pause feeds after a pause/resume race.
    virtual void set_feed_epoch(uint64_t) {}
    // One H.264 access unit in Annex B format (start codes included). Returns false when the
    // sink rejected the feed as stale-background/epoch or backgrounded; counters must only
    // include accepted feeds.
    virtual bool video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t rtp_ts,
                             uint64_t feed_epoch) = 0;
    // One Opus packet (48 kHz). Same accepted-feed contract as video_frame.
    virtual bool audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts,
                              uint64_t feed_epoch) = 0;
    // True once the sink is actually consuming decoded video (input bootstrap gate).
    virtual bool video_flowing() const { return true; }
    // Decoder-side keyframe need; transport-owned media thread services it without shell help.
    virtual bool take_keyframe_request() { return false; }
    // Timing diagnostics populated by media sinks and the transport (empty by default).
    virtual FeedTimingStats video_feed_timing() const { return {}; }
    virtual FeedTimingStats audio_feed_timing() const { return {}; }
    virtual FeedTimingStats audio_buffer_query_timing() const { return {}; }
};

namespace ports {

// Opus -> PCM decoder boundary; the platform sink stays independent of the transport decoder.
class AudioDecoderPort {
public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kChannels = 2;

    using Output = std::function<void(const int16_t *pcm, int samples_per_channel)>;
    virtual ~AudioDecoderPort() = default;
    virtual void decode(const std::byte *data, size_t size, uint32_t rtp_ts, const Output &out) = 0;
    virtual void reset() = 0;
    virtual uint64_t decoded() const = 0;
    virtual uint64_t concealed() const = 0;
    virtual uint64_t errors() const = 0;
};

// Media sink controls used by the app loop (PiP area, background pause, keyframe/decoder status).
class MediaSinkPort : public MediaSink {
public:
    ~MediaSinkPort() override = default;
    virtual void set_video_info(int width, int height, int fps) = 0;
    // Optional platform capability probe; sinks that cannot report caps keep the old profile.
    virtual bool supports_video_resolution(int width, int height) const {
        (void)width;
        (void)height;
        return true;
    }
    virtual void set_audio_target_ms(int ms) = 0;
    virtual void set_background(bool bg) = 0;
    virtual void set_display_area(int x, int y, int w, int h) = 0;
    virtual void set_aspect_ratio(int /*mode*/) {}
    virtual void set_video_upscaling(int /*mode*/, int /*sharpness_pct*/) {}
    virtual bool take_pip_failure() = 0;
    virtual bool take_keyframe_request() override = 0;
    virtual bool failed() const = 0;
    virtual uint64_t fed() const = 0;
    virtual uint64_t errors() const = 0;
    virtual uint64_t audio_feed_errors() const = 0;
    virtual uint64_t audio_dropped() const = 0;
    virtual uint64_t audio_decoded() const = 0;
    virtual uint64_t audio_concealed() const = 0;
    virtual uint64_t audio_decode_errors() const = 0;
    virtual double audio_feed_rate() const = 0;
    virtual std::pair<unsigned, unsigned> take_buffer_range() = 0;
    // Platform video backend label (e.g. "ndl-webos5"); empty when unknown.
    virtual std::string video_backend() const = 0;
    virtual void close() = 0;
    // Event-only wake for decoder/pipeline failures and PiP resize failure. Called off the
    // main thread; sinks invoke it once per state transition.
    virtual void set_wake_callback(std::function<void()> cb) { (void)cb; }
};

}  // namespace ports
}  // namespace xs
