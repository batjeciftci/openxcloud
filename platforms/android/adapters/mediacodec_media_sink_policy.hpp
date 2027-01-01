// Pure MediaCodec media sink policy: H.264 Annex-B SPS/PPS CSD extraction, keyframe/epoch
// gating, PiP display-area clamping and bounded decoder error recovery.
// Pure C++17: host-testable without Android NDK or JNI headers.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace xs::android {

struct H264Csd {
    std::vector<uint8_t> sps;
    std::vector<uint8_t> pps;

    bool valid() const { return !sps.empty() && !pps.empty(); }
    bool operator==(const H264Csd &other) const { return sps == other.sps && pps == other.pps; }
    bool operator!=(const H264Csd &other) const { return !(*this == other); }
};

// Extracts SPS (NAL 7) and PPS (NAL 8) from an Annex-B H.264 access unit, normalized with
// 4-byte 00 00 00 01 start codes for AMediaFormat csd-0 / csd-1.
H264Csd extract_h264_csd(const uint8_t *data, size_t size);
bool annex_b_has_idr(const uint8_t *data, size_t size);

enum class VideoAspectMode : int {
    Fit = 0,
    Stretch = 1,
};

struct VideoDisplayRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool fullscreen = true;
};

// Maps a logical (canvas_w x canvas_h) display area into physical Android container coordinates.
// Fullscreen honors Fit (centered 16:9 with pure black bars) vs Stretch (full container); PiP
// always maps from the active logical canvas into the container regardless of aspect_mode.
VideoDisplayRect clamp_display_rect(int logical_x, int logical_y, int logical_w, int logical_h,
                                    int surface_w, int surface_h,
                                    VideoAspectMode aspect_mode = VideoAspectMode::Fit,
                                    int canvas_w = 1920, int canvas_h = 1080);

inline constexpr int kMediaCodecLowLatencyMinApi = 30;
inline constexpr const char *kMediaCodecKeyLowLatency = "low-latency";

enum class LowLatencyDecodeStatus : uint8_t {
    Active,
    FallbackAfterError,
    SkippedUnsupported,
    SkippedApiTooLow,
};

const char *low_latency_status_name(LowLatencyDecodeStatus status);

// Pure policy helper: requests NDK "low-latency"=1 on API 30+ unless already marked unsupported
// for the current decoder session.
bool mediacodec_should_request_low_latency(int api_level, bool low_latency_unsupported = false);

// Classifies the active low-latency decode state after a decoder configure attempt succeeds.
LowLatencyDecodeStatus classify_low_latency_outcome(int api_level, bool used_low_latency,
                                                    bool low_latency_failed_in_call,
                                                    bool low_latency_unsupported);

struct MediaCodecConfigureAttempt {
    const char *label = "";
    bool set_max_input_size = true;
    bool set_low_latency = false;
};

// Ordered AMediaCodec_configure() fallback tiers for the given Android API level:
//  - API 30+ (low-latency allowed): full + low-latency -> full (no low-latency) -> minimal
//  - API 21-29 or low-latency marked unsupported: full -> minimal
std::vector<MediaCodecConfigureAttempt> mediacodec_configure_attempts(
    int api_level, bool low_latency_unsupported = false);

enum class DequeueInputResult : uint8_t {
    BufferReady,
    TryAgainLater,
    Error,
};

// Classifies AMediaCodec_dequeueInputBuffer() returns (only TRY_AGAIN_LATER is transient).
DequeueInputResult classify_dequeue_input_result(int64_t index, int64_t try_again_later_code = -1);

enum class SurfaceSwapAction : uint8_t {
    HotSwapped,
    Reconfigure,
};

// libmediandk.so only exports AMediaCodec_setOutputSurface starting at API 24.
// Hot-swap succeeds only when api_level >= 24, dlsym resolved the symbol, and the call returned AMEDIA_OK.
SurfaceSwapAction surface_swap_action(int api_level, bool has_fn, bool hot_swap_ok);

enum class AudioQueueDecision : uint8_t {
    Queue,
    DropIncoming,
    ClearAndQueue,
};

struct AudioQueueThresholds {
    uint32_t target_bytes = 0;
    uint32_t prefill_bytes = 0;
    uint32_t drift_shed_watermark_bytes = 0;
    uint32_t drop_watermark_bytes = 0;
    uint32_t clear_backlog_bytes = 0;
};

struct AudioQueueRecoveryAction {
    bool clear_queue = false;
    bool pause_device = false;
    bool next_paused = false;
    bool arm_fade_in = false;
    bool queue_packet = true;
};

int clamp_audio_target_ms(int target_ms);
// device_buffer_bytes is SDL_AudioSpec.size of the opened device (0 = unknown). A device buffer
// larger than the user target raises prefill (and drift/drop/clear above it) so the SDL callback
// never pulls more PCM than is queued and zero-pads silence.
AudioQueueThresholds audio_queue_thresholds(int target_ms, int sample_rate = 48000, int channels = 2,
                                            uint32_t device_buffer_bytes = 0);
AudioQueueDecision classify_audio_queue(uint32_t queued_bytes, int target_ms, int sample_rate = 48000,
                                        int channels = 2, uint32_t device_buffer_bytes = 0);
// Minimum sustained wall-clock duration before consecutive DropIncoming packets may escalate
// to ClearAndQueue: max(100 ms, 2 * device_buffer_ms) so one AudioTrack drain period cannot
// trigger a false clear.
int audio_drop_escalation_min_ms(uint32_t device_buffer_bytes, int sample_rate = 48000,
                                 int channels = 2);
// Maps an audio queue decision + current pause state into device actions. Never pauses an
// already-running device on ClearAndQueue so SDL_RunAudio does not inject a silence block.
AudioQueueRecoveryAction audio_queue_recovery_action(AudioQueueDecision decision,
                                                     bool audio_currently_paused);
// Bounded gentle drift-shedding (~1.5%-3.1%) when queued bytes sit in
// (drift_shed_watermark_bytes, drop_watermark_bytes]. Returns 0 outside that band.
int audio_drift_shed_frames(uint32_t queued_bytes, int frames_per_channel, int target_ms,
                            int sample_rate = 48000, int channels = 2,
                            uint32_t device_buffer_bytes = 0);
// Linear-interpolated PCM decimation preserving exact first and last frames for click-free
// gentle backlog shedding. Returns the number of output frames written.
int decimate_pcm_linear(const int16_t *in, int in_frames, int channels, int out_frames,
                        int16_t *out);

// Queued PCM needed before the paused audio device starts: min(target, 100 ms), raised to one
// 20 ms Opus frame above the device buffer when known, so the device never opens or resumes on a
// queue shorter than one hardware period and underruns immediately.
uint32_t audio_prefill_bytes(int target_ms, int sample_rate = 48000, int channels = 2,
                             uint32_t device_buffer_bytes = 0);
bool audio_prefill_reached(uint32_t queued_bytes, int target_ms, int sample_rate = 48000,
                           int channels = 2, uint32_t device_buffer_bytes = 0);

// Linear 0 -> 1 ramp over the first fade_frames frames of an interleaved PCM block (3 ms by
// default); later frames are untouched. Removes the hard step after a dropped or cleared gap.
void apply_pcm_fade_in(int16_t *pcm, int frames_per_channel, int channels, int fade_frames = 144);

enum class MediaCodecVideoDecision : uint8_t {
    Accept,
    NeedConfigure,
    DropEpoch,
    DropBackground,
    DropNoSurface,
    DropGate,
};

struct MediaCodecVideoOffer {
    MediaCodecVideoDecision decision = MediaCodecVideoDecision::DropGate;
    int64_t pts_us = 0;
    bool csd_changed = false;
};

class MediaCodecSinkPolicy {
public:
    static constexpr int kVideoClockHz = 90000;
    static constexpr int64_t kMinFrameDeltaUs = 4166;    // 240 fps ceiling
    static constexpr int64_t kMaxFrameDeltaUs = 500000;  // 2 fps floor
    static constexpr int kMaxConsecutiveErrors = 8;
    static constexpr int kMaxConsecutiveAudioDrops = 3;
    static constexpr int kMinAudioDropEscalationMs = 100;
    static constexpr uint64_t kCounterCap = 1000000000ull;
    static constexpr int kMinAudioTargetMs = 20;
    static constexpr int kMaxAudioTargetMs = 200;
    static constexpr int kAudioDriftShedMarginMs = 40;
    static constexpr int kAudioDropMarginMs = 80;  // headroom so Wi-Fi bursts never hard-drop 20 ms PCM
    static constexpr int kAudioClearGapMs = 120;   // clear threshold sits this far above the drop watermark
    static constexpr int kMinAudioClearBacklogMs = 260;
    static constexpr int kAudioPrefillMaxMs = 100;
    static constexpr int kAudioDeviceMaxMs = 300;  // ignore device buffers past this (broken HAL)
    static constexpr int kAudioOpusFrameMs = 20;
    static constexpr int kAudioClearBacklogMultiplier = 3;

    MediaCodecSinkPolicy();

    void reset();
    void set_feed_epoch(uint64_t epoch);
    void set_background(bool background);
    void set_video_info(int width, int height, int fps);
    void set_surface_ready(bool ready);
    void note_surface_replaced();
    // Surface hot-swapped in place via API 24+ AMediaCodec_setOutputSurface: keeps decoder active
    // without dropping deltas while gently arming a PLI keyframe request for clean display sync.
    void note_surface_hot_swapped();

    void note_decoder_configured(const H264Csd &csd);
    void note_decoder_unconfigured();
    // Low-latency decode session policy: remembers when a quirky API 30+ vendor decoder rejects
    // "low-latency"=1 and a non-low-latency fallback succeeds, without latching on transient
    // all-tier failures (e.g. surface abandonment during orientation lock or backgrounding).
    bool should_request_low_latency(int api_level) const;
    std::vector<MediaCodecConfigureAttempt> configure_attempts(int api_level) const;
    LowLatencyDecodeStatus note_low_latency_configure_outcome(int api_level, bool configure_succeeded,
                                                              bool used_low_latency,
                                                              bool low_latency_failed_in_call);
    bool low_latency_unsupported() const { return low_latency_unsupported_; }
    LowLatencyDecodeStatus low_latency_status() const { return low_latency_status_; }
    // Commit keyframe gate clearance and fed count only after queueInputBuffer succeeds.
    // Clears need_keyframe_ only when a keyframe actually commits so delta frames never wipe
    // a pending post-hot-swap PLI request before WebRTC polls take_keyframe_request().
    void note_video_fed(bool keyframe = true);
    // Record a dropped input frame (TRY_AGAIN_LATER or undersized buffer) and re-arm keyframe recovery.
    void note_video_input_dropped();
    void note_video_success();
    // Returns true when transient recovery should reset/recreate the decoder; marks fatal
    // once consecutive errors reach kMaxConsecutiveErrors.
    bool note_decoder_error();

    MediaCodecVideoOffer offer_video(uint64_t feed_epoch, bool keyframe, uint32_t rtp_ts,
                                     const H264Csd &frame_csd);

    bool take_keyframe_request();
    bool take_audio_reset_pending();
    // Stateful audio queue decision: escalates DropIncoming to ClearAndQueue only when BOTH
    // consecutive drops >= kMaxConsecutiveAudioDrops AND wall-clock elapsed >= max(100ms, 2*dev_ms).
    AudioQueueDecision classify_audio_queue_step(uint32_t queued_bytes, int target_ms, int64_t now_ms,
                                                 int sample_rate = 48000, int channels = 2,
                                                 uint32_t device_buffer_bytes = 0);
    void reset_audio_drop_streak();
    int consecutive_audio_drops() const { return consecutive_audio_drops_; }

    bool feed_epoch_current(uint64_t epoch) const { return epoch == feed_epoch_; }
    bool background() const { return background_; }
    bool surface_ready() const { return surface_ready_; }
    bool decoder_configured() const { return decoder_configured_; }
    bool awaiting_keyframe() const { return await_keyframe_; }
    bool keyframe_request_pending() const { return need_keyframe_; }
    bool audio_reset_pending() const { return audio_reset_pending_; }
    bool fatal() const { return fatal_; }
    int consecutive_errors() const { return consecutive_errors_; }
    const H264Csd &active_csd() const { return active_csd_; }

    uint64_t video_fed() const { return video_fed_; }
    uint64_t video_errors() const { return video_errors_; }
    uint64_t video_dropped_epoch() const { return video_dropped_epoch_; }
    uint64_t video_dropped_background() const { return video_dropped_background_; }
    uint64_t video_dropped_no_surface() const { return video_dropped_no_surface_; }
    uint64_t video_dropped_gate() const { return video_dropped_gate_; }
    uint64_t video_dropped_input() const { return video_dropped_input_; }
    uint64_t video_resync_requests() const { return video_resync_requests_; }

    static void add_bounded(uint64_t &value, uint64_t delta, uint64_t cap = kCounterCap);

private:
    void arm_keyframe_request();
    int64_t advance_pts_us(uint32_t rtp_ts);

    uint64_t feed_epoch_ = 0;
    bool background_ = false;
    bool surface_ready_ = false;
    bool decoder_configured_ = false;
    bool await_keyframe_ = true;
    bool need_keyframe_ = false;
    bool audio_reset_pending_ = false;
    bool fatal_ = false;
    bool low_latency_unsupported_ = false;
    LowLatencyDecodeStatus low_latency_status_ = LowLatencyDecodeStatus::SkippedApiTooLow;
    int consecutive_errors_ = 0;
    int consecutive_audio_drops_ = 0;
    bool audio_drop_streak_has_start_ = false;
    int64_t audio_drop_streak_start_ms_ = 0;
    H264Csd active_csd_;

    int64_t video_next_pts_us_ = 0;
    int64_t video_fallback_delta_us_ = 16667;
    int64_t video_last_delta_us_ = 16667;
    bool have_video_rtp_ = false;
    uint32_t video_last_rtp_ = 0;

    uint64_t video_fed_ = 0;
    uint64_t video_errors_ = 0;
    uint64_t video_dropped_epoch_ = 0;
    uint64_t video_dropped_background_ = 0;
    uint64_t video_dropped_no_surface_ = 0;
    uint64_t video_dropped_gate_ = 0;
    uint64_t video_dropped_input_ = 0;
    uint64_t video_resync_requests_ = 0;
};

}  // namespace xs::android
