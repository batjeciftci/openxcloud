// Pure media feed policy: paused/background keyframe suppression and bounded audio-open fallback
// for combined audio+video NDL v2 pipelines. Used by the webOS media sink and host tests.
#pragma once

namespace xs::application {

// Backgrounded streams (paused PiP fallback, hidden menu) must not ask the service for keyframes:
// doing so would flood keyframe requests while the hardware decoder is intentionally paused.
inline bool keyframe_request_allowed(bool background) { return !background; }
inline bool background_frame_sets_keyframe_request(bool background) { return !background; }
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
