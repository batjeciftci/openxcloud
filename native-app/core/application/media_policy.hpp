// Pure media feed policy: paused/background keyframe suppression, bounded audio-open fallback
// for combined audio+video NDL v2 pipelines, and persistent video-lag catch-up. Used by the webOS
// media sink and host tests.
#pragma once

#include <cstdint>

namespace xs::application {

inline constexpr int64_t kVideoLatencyCatchupThresholdUs = 250000;
inline constexpr int kVideoLatencyCatchupSamples = 2;

// Flush the video decoder once its reported queue lag stays high across consecutive samples.
inline bool video_latency_is_high(int64_t latency_us,
                                  int64_t threshold_us = kVideoLatencyCatchupThresholdUs) {
    return latency_us >= threshold_us;
}

inline bool video_latency_catchup_due(int64_t latency_us, int consecutive_samples,
                                      int64_t threshold_us = kVideoLatencyCatchupThresholdUs,
                                      int required_samples = kVideoLatencyCatchupSamples) {
    return video_latency_is_high(latency_us, threshold_us) && consecutive_samples >= required_samples;
}

// Backgrounded streams (paused PiP fallback, hidden menu) must not ask the service for keyframes:
// doing so would flood keyframe requests while the hardware decoder is intentionally paused.
inline bool keyframe_request_allowed(bool background) { return !background; }
inline bool background_frame_sets_keyframe_request(bool background) { return !background; }
// 1440p support probe: zero max dimensions mean the platform did not report a cap (attempt
// and let decoder-open failure handle the fallback); known smaller caps fall back before start.
inline bool video_capability_supports_resolution(unsigned max_width, unsigned max_height, int requested_width,
                                                 int requested_height) {
    if (requested_width <= 0 || requested_height <= 0) return false;
    if (max_width == 0 || max_height == 0) return true;
    return max_width >= static_cast<unsigned>(requested_width) &&
           max_height >= static_cast<unsigned>(requested_height);
}
// Paused/background transport work (RTP recovery, PLI, audio decode/feed) is suppressed while the
// keepalive/session loop stays alive.
inline bool media_pipeline_allowed(bool background) { return !background; }

enum class AudioWaitAction {
    Wait,            // audio may still open from incoming packets; keep waiting
    OpenAudioNow,    // open audio proactively so the combined pipeline can load video
    LoadVideoOnly,   // audio failed to open: disable the wait and reload video alone
    FailVideo,       // combined/video pipeline still not ready after the deadline
};

// `elapsed_ms`: time since the first NOT_READY video feed or audio open attempt.
// `fallback_done`: OpenAudioNow/LoadVideoOnly has already been attempted.
inline AudioWaitAction audio_wait_step(int elapsed_ms, bool audio_opened, bool audio_failed, bool fallback_done,
                                       int fallback_ms = 1500, int fail_ms = 6000) {
    if (audio_opened) return elapsed_ms >= fail_ms ? AudioWaitAction::FailVideo : AudioWaitAction::Wait;
    if (elapsed_ms >= fallback_ms && !fallback_done) {
        return audio_failed ? AudioWaitAction::LoadVideoOnly : AudioWaitAction::OpenAudioNow;
    }
    if (elapsed_ms >= fail_ms && fallback_done) return AudioWaitAction::FailVideo;
    return AudioWaitAction::Wait;
}

}  // namespace xs::application
