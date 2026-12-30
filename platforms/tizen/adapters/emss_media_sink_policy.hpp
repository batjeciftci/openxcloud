// Pure EMSS low-latency media sink policy: pause-epoch rejection, per-track open gating, IDR
// keyframe gating after source/track open, resume or error, monotonic 90 kHz video and 48 kHz PCM
// timing, and bounded counters.
#pragma once

#include <algorithm>
#include <cstdint>

namespace xs::tizen {

struct EmssPacketTiming {
    double pts = 0.0;
    double dts = 0.0;
    double duration = 0.0;
};

// Non-zero fields request dynamic resolution/framerate reconfiguration in EMSS; 0 means unchanged.
struct EmssPacketDimensions {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t framerate_num = 0;
    uint32_t framerate_den = 0;
};

enum class EmssVideoDecision : uint8_t {
    Accept,
    DropEpoch,
    DropBackground,
    DropNotOpen,
    DropGate,
    ReopenTrack,
    DropUnsupportedResolution,
};

enum class EmssAudioDecision : uint8_t {
    Accept,
    DropEpoch,
    DropBackground,
    DropNotOpen,
    DropInvalid,
};

struct EmssVideoOffer {
    EmssVideoDecision decision = EmssVideoDecision::DropGate;
    EmssPacketTiming timing{};
    EmssPacketDimensions dimensions{};
};

struct EmssAudioOffer {
    EmssAudioDecision decision = EmssAudioDecision::DropInvalid;
    EmssPacketTiming timing{};
};

// Legacy firmware may lack appendPacketAsync (the SDK binding throws, surfaced as kFailed or
// kNotSupported). Latch to synchronous AppendPacket only before any async append has succeeded.
constexpr bool emss_should_latch_sync_append(bool async_succeeded_before, bool unsupported_or_failed) {
    return !async_succeeded_before && unsupported_or_failed;
}

// Platform hardware EMSS video ceiling (0 = uncapped). Legacy Tizen 5.5 (Chromium 69 / EMSS 1.0)
// rejects H.264 High L5.1 (avc1.640033) with OperationResult::kConfigInvalidCodec (23) and caps
// hardware H.264 decode at 1920x1080 Level 4.2.
struct EmssVideoLimits {
    uint32_t max_width = 0;
    uint32_t max_height = 0;
    uint8_t max_level_idc = 0;
};

constexpr EmssVideoLimits emss_tizen_video_limits(bool supports_1440p) {
    return supports_1440p ? EmssVideoLimits{0u, 0u, 0u} : EmssVideoLimits{1920u, 1080u, 42u};
}

constexpr bool emss_resolution_within_limits(uint32_t width, uint32_t height, uint8_t level_idc,
                                             const EmssVideoLimits &limits) {
    if (limits.max_width > 0 && width > limits.max_width) return false;
    if (limits.max_height > 0 && height > limits.max_height) return false;
    if (limits.max_level_idc > 0 && level_idc > limits.max_level_idc) return false;
    return true;
}

// Infers a standard H.264 level_idc when an initial IDR arrives without an inline/cached SPS so
// deferred open never logs or configures a misleading level=0.
constexpr uint8_t emss_inferred_level_idc(uint32_t width, uint32_t height, uint8_t parsed_level_idc,
                                          const EmssVideoLimits &limits = {}) {
    if (parsed_level_idc > 0) return parsed_level_idc;
    uint8_t inferred = (width > 1920u || height > 1080u)
                           ? 51u
                           : ((width > 1280u || height > 720u) ? 42u : 31u);
    if (limits.max_level_idc > 0 && inferred > limits.max_level_idc) inferred = limits.max_level_idc;
    return inferred;
}

// H.264 High L5.1 when the stream exceeds 1080p or Level 4.2 (e.g., 2560x1440@60 = 14,400 MBs)
// and the platform hardware limits allow Level 5.1; High L4.2 otherwise so legacy Tizen 5.5
// never requests an unsupported avc1.640033 track.
constexpr const char *emss_video_mime_for_stream(uint32_t width, uint32_t height, uint8_t level_idc,
                                                 const EmssVideoLimits &limits = {}) {
    if (limits.max_level_idc > 0 && limits.max_level_idc <= 42u) {
        return "video/mp4; codecs=\"avc1.64002A\"";
    }
    return (width > 1920u || height > 1080u || level_idc > 42u)
               ? "video/mp4; codecs=\"avc1.640033\""
               : "video/mp4; codecs=\"avc1.64002A\"";
}

// Aspect mode from Settings::aspect_ratio: 0 = Fit ("contain"), 1 = Stretch ("fill").
constexpr int emss_normalize_aspect_mode(int mode) { return mode == 1 ? 1 : 0; }

constexpr const char *emss_aspect_object_fit(int mode) {
    return emss_normalize_aspect_mode(mode) == 1 ? "fill" : "contain";
}

// Tracks forced open by poll_track_open_fallback (one-shot per track per source generation).
struct EmssTrackFallback {
    bool video = false;
    bool audio = false;
};

// Only an accepted video offer was appended; every drop must report false so frame stats and the
// keyframe drain in Stream stay truthful.
constexpr bool emss_video_accepted(EmssVideoDecision decision) { return decision == EmssVideoDecision::Accept; }

constexpr bool emss_audio_accepted(EmssAudioDecision decision) { return decision == EmssAudioDecision::Accept; }

// Close() is refused while a play/pause transition or Open() is still in flight. The sink retries on
// later pumps for kWindowMs, then tears the source down anyway so a stuck pipeline cannot block the
// next session. One instance per sink; the window starts at the first refusal of a teardown.
class EmssCloseRetry {
public:
    static constexpr int64_t kWindowMs = 1000;

    bool should_retry(int64_t now_ms) {
        if (!started_) {
            started_ = true;
            first_refusal_ms_ = now_ms;
        }
        return now_ms - first_refusal_ms_ < kWindowMs;
    }

    void reset() { started_ = false; }

private:
    bool started_ = false;
    int64_t first_refusal_ms_ = 0;
};

// HTMLMediaElement::SetSrc(source) attaches a recycled ElementaryMediaStreamSource asynchronously
// (kDetached -> kClosed). AddTrack() called immediately after recycle_source() returns error 16
// (kSourceNotAttached). Retry on subsequent main-thread pumps within kWindowMs before failing.
class EmssAttachRetry {
public:
    static constexpr int64_t kWindowMs = 3000;

    bool should_retry(int64_t now_ms) {
        if (!started_) {
            started_ = true;
            first_detached_ms_ = now_ms;
        }
        return now_ms - first_detached_ms_ < kWindowMs;
    }

    void reset() { started_ = false; }

private:
    bool started_ = false;
    int64_t first_detached_ms_ = 0;
};

// On Emscripten 1.39.4.7 pthreads, calling Stream::stop() -> pthread_join() on the browser main
// thread while a newly spawned Web Worker (background_/input_thread_/keepalive_thread_) has not
// yet finished its browser "loaded" message deadlocks the WebView permanently because
// _emscripten_do_pthread_join spins without returning to the JS event loop. Defer surfacing
// failed() to App::service_stream_events() until all running Workers report loaded === true
// (bounded by kMaxDeferMs).
class EmssFailureSurfacePolicy {
public:
    static constexpr int64_t kMaxDeferMs = 5000;

    bool note_failure(int64_t now_ms) {
        if (internal_failed_) return false;
        internal_failed_ = true;
        failed_at_ms_ = now_ms;
        wake_emitted_ = false;
        return true;
    }

    bool can_surface(bool all_workers_loaded, int64_t now_ms) const {
        if (!internal_failed_) return false;
        return all_workers_loaded || (now_ms - failed_at_ms_ >= kMaxDeferMs);
    }

    bool should_wake(bool all_workers_loaded, int64_t now_ms) {
        if (!internal_failed_) return false;
        if (!all_workers_loaded && (now_ms - failed_at_ms_ < kMaxDeferMs)) {
            // A freshly spawned worker appeared after an earlier failure; allow a new wakeup once
            // it finishes loading so App::service_stream_events() re-runs teardown cleanly.
            wake_emitted_ = false;
            return false;
        }
        if (wake_emitted_) return false;
        wake_emitted_ = true;
        return true;
    }

    bool internal_failed() const { return internal_failed_; }

    void reset() {
        internal_failed_ = false;
        failed_at_ms_ = 0;
        wake_emitted_ = false;
    }

private:
    bool internal_failed_ = false;
    int64_t failed_at_ms_ = 0;
    bool wake_emitted_ = false;
};

class EmssMediaSinkPolicy {
public:
    // Uncompressed PCM packets are independent random-access points for the EMSS audio track.
    static constexpr bool kPcmPacketIsKeyFrame = true;
    // Legacy EMSS that never reports an open track (no OnTrackOpen, IsOpen() false) would drop
    // packets forever; after this long with the source open the track is treated as open.
    static constexpr int64_t kTrackOpenFallbackMs = 1500;
    static constexpr int kMaxTrackReopens = 3;
    static constexpr int64_t kTrackReopenCooldownMs = 3000;
    static constexpr int64_t kUnsupportedResGraceMs = 8000;
    static constexpr int kUnsupportedResMinIdrs = 3;
    static constexpr int kVideoClockHz = 90000;
    static constexpr int kAudioSampleRate = 48000;
    static constexpr uint64_t kCounterCap = 1000000000ull;
    static constexpr double kMinVideoDuration = 1.0 / 240.0;
    static constexpr double kMaxVideoDuration = 0.5;

    EmssMediaSinkPolicy() { reset(); }

    // Full sink close/reopen: drops the timeline, pending epoch and all counters.
    void reset() {
        feed_epoch_ = 0;
        background_ = false;
        source_open_ = false;
        source_open_ms_ = 0;
        video_track_open_ = false;
        audio_track_open_ = false;
        video_track_closed_explicitly_ = false;
        audio_track_closed_explicitly_ = false;
        opened_ = false;
        await_keyframe_ = true;
        need_keyframe_ = false;
        audio_reset_pending_ = false;
        video_next_pts_ = 0.0;
        video_fallback_duration_ = 1.0 / 60.0;
        video_last_duration_ = video_fallback_duration_;
        have_video_rtp_ = false;
        video_last_rtp_ = 0;
        track_max_width_ = 0;
        track_max_height_ = 0;
        configured_video_width_ = 0;
        configured_video_height_ = 0;
        configured_video_fps_ = 0;
        reopen_pending_ = false;
        reopen_count_ = 0;
        last_reopen_ms_ = 0;
        unsupported_res_idrs_ = 0;
        unsupported_res_first_ms_ = 0;
        audio_next_pts_ = 0.0;
        video_fed_ = 0;
        video_dropped_epoch_ = 0;
        video_dropped_background_ = 0;
        video_dropped_not_open_ = 0;
        video_dropped_gate_ = 0;
        video_dropped_unsupported_res_ = 0;
        video_errors_ = 0;
        video_resync_requests_ = 0;
        audio_fed_samples_ = 0;
        audio_dropped_epoch_samples_ = 0;
        audio_dropped_background_samples_ = 0;
        audio_dropped_not_open_samples_ = 0;
        audio_invalid_ = 0;
    }

    // A new pause epoch rejects every pre-pause feed and forces an IDR before deltas flow again.
    void set_feed_epoch(uint64_t epoch) {
        if (epoch == feed_epoch_) return;
        feed_epoch_ = epoch;
        opened_ = false;
        await_keyframe_ = true;
    }

    void set_video_limits(EmssVideoLimits limits) { video_limits_ = limits; }
    EmssVideoLimits video_limits() const { return video_limits_; }

    // Background pauses feeds; resume waits for an IDR, arms one keyframe request, and resets the
    // Opus decoder on the audio worker thread before decoding resumes.
    void set_background(bool background) {
        if (background == background_) return;
        background_ = background;
        await_keyframe_ = true;
        if (background) {
            clear_unsupported_resolution_streak();
        } else {
            arm_keyframe_request();
            audio_reset_pending_ = true;
        }
    }

    void set_video_info(int width, int height, int fps) {
        (void)width;
        (void)height;
        const double duration = fps > 0 ? 1.0 / static_cast<double>(fps) : 1.0 / 60.0;
        video_fallback_duration_ = std::clamp(duration, kMinVideoDuration, kMaxVideoDuration);
        if (!have_video_rtp_) video_last_duration_ = video_fallback_duration_;
    }

    // Records the dimensions passed to EMSS AddTrack(video_config): track_max_* bounds dynamic
    // reconfiguration (downward/within-bounds changes stamp packet dimensions; upward jumps beyond
    // track_max_* require reopening the track), while configured_video_* suppresses unchanged stamps.
    void note_video_track_configured(int width, int height, int fps) {
        const uint32_t w = width > 0 ? static_cast<uint32_t>(width) : 0u;
        const uint32_t h = height > 0 ? static_cast<uint32_t>(height) : 0u;
        track_max_width_ = w;
        track_max_height_ = h;
        configured_video_width_ = w;
        configured_video_height_ = h;
        configured_video_fps_ = fps > 0 ? static_cast<uint32_t>(fps) : 0u;
        reopen_pending_ = false;
    }

    // EMSS source open/close transitions: packets are accepted only after the source is open and
    // video starts with an IDR.
    // now_ms is a monotonic clock used only by the track-open fallback.
    // Returns false when the source was already open (the SourceListener and the Open() completion
    // both report the same transition) so the duplicate cannot re-gate video or restart playback.
    bool note_source_open(int64_t now_ms = 0) {
        if (source_open_) return false;
        source_open_ = true;
        source_open_ms_ = now_ms;
        video_track_closed_explicitly_ = false;
        audio_track_closed_explicitly_ = false;
        opened_ = false;
        await_keyframe_ = true;
        arm_keyframe_request();
        return true;
    }

    void note_source_closed() {
        source_open_ = false;
        video_track_open_ = false;
        audio_track_open_ = false;
        opened_ = false;
        await_keyframe_ = true;
        need_keyframe_ = false;
        reopen_pending_ = false;
    }

    // Mid-stream source recycle (upward resolution reopen): resets the EMSS source/track open
    // state and PTS timeline to 0.0 for the new source while preserving session feed epoch,
    // background/audio-reset flags, reopen bounds and cumulative stats.
    void note_source_recycled() {
        source_open_ = false;
        video_track_open_ = false;
        audio_track_open_ = false;
        video_track_closed_explicitly_ = false;
        audio_track_closed_explicitly_ = false;
        opened_ = false;
        await_keyframe_ = true;
        need_keyframe_ = false;
        reopen_pending_ = false;
        video_next_pts_ = 0.0;
        video_last_duration_ = video_fallback_duration_;
        have_video_rtp_ = false;
        video_last_rtp_ = 0;
        audio_next_pts_ = 0.0;
    }

    // Pre-open non-IDR arrival while waiting for the first IDR to arm deferred AddTrack/Open:
    // request a keyframe so a lost initial IDR does not stall stream startup.
    void note_awaiting_initial_idr() {
        if (!source_open_ && !background_) arm_keyframe_request();
    }

    // Debounced, bounded upward-resolution track reopen guard. Monotonically widens target
    // dimensions against track_max_* so alternating aspect shapes never oscillate reopens.
    // Never schedules a reopen above the platform hardware video_limits_.
    bool try_schedule_reopen(uint32_t width, uint32_t height, uint8_t level_idc, int64_t now_ms,
                             uint32_t &out_width, uint32_t &out_height, uint8_t &out_level_idc) {
        if (width == 0 || height == 0 || background_ || reopen_pending_) return false;
        if (!emss_resolution_within_limits(width, height, level_idc, video_limits_)) return false;
        if (reopen_count_ >= kMaxTrackReopens) return false;
        if (reopen_count_ > 0 && now_ms - last_reopen_ms_ < kTrackReopenCooldownMs) return false;
        out_width = std::max(width, track_max_width_);
        out_height = std::max(height, track_max_height_);
        out_level_idc = level_idc;
        reopen_pending_ = true;
        ++reopen_count_;
        last_reopen_ms_ = now_ms;
        return true;
    }

    // Tracks consecutive IDRs that exceed the platform hardware video_limits_ (e.g., 2560x1440 on
    // Tizen 5.5). Gives the sender a bounded grace window to step down after SDP/dimensionschanged
    // /REMB/PLI before escalating to a clean failure.
    bool note_unsupported_resolution_idr(int64_t now_ms) {
        if (unsupported_res_idrs_ == 0) unsupported_res_first_ms_ = now_ms;
        if (unsupported_res_idrs_ < kUnsupportedResMinIdrs) ++unsupported_res_idrs_;
        return unsupported_res_idrs_ >= kUnsupportedResMinIdrs &&
               (now_ms - unsupported_res_first_ms_ >= kUnsupportedResGraceMs);
    }

    void clear_unsupported_resolution_streak() {
        unsupported_res_idrs_ = 0;
        unsupported_res_first_ms_ = 0;
    }

    void cancel_pending_reopen() { reopen_pending_ = false; }

    // Per-track open state (OnTrackOpen/OnTrackClosed or IsOpen fallback). Legacy EMSS accepts no
    // packets until the track itself is open, and a re-opened video track needs a fresh IDR.
    void note_video_track_open() {
        if (video_track_open_) return;
        video_track_open_ = true;
        opened_ = false;
        await_keyframe_ = true;
        arm_keyframe_request();
    }

    void note_video_track_closed() {
        video_track_open_ = false;
        video_track_closed_explicitly_ = true;
        opened_ = false;
        await_keyframe_ = true;
        need_keyframe_ = false;
    }

    void note_audio_track_open() { audio_track_open_ = true; }
    void note_audio_track_closed() {
        audio_track_open_ = false;
        audio_track_closed_explicitly_ = true;
    }

    // A track that never reported open (and was never explicitly closed) is opened once the source
    // has been open for kTrackOpenFallbackMs; video then waits for an IDR like a normal open.
    EmssTrackFallback poll_track_open_fallback(int64_t now_ms) {
        EmssTrackFallback out;
        if (!source_open_ || now_ms - source_open_ms_ < kTrackOpenFallbackMs) return out;
        if (!video_track_open_ && !video_track_closed_explicitly_) {
            note_video_track_open();
            out.video = true;
        }
        if (!audio_track_open_ && !audio_track_closed_explicitly_) {
            note_audio_track_open();
            out.audio = true;
        }
        return out;
    }

    // Decoder/source error: return to the IDR gate and request a fresh keyframe.
    void note_video_error() {
        opened_ = false;
        await_keyframe_ = true;
        add_bounded(video_errors_, 1);
        arm_keyframe_request();
    }

    EmssVideoOffer offer_video(uint64_t feed_epoch, bool keyframe, uint32_t rtp_ts,
                               uint32_t width = 0, uint32_t height = 0, uint32_t fps = 0,
                               uint8_t level_idc = 0) {
        EmssVideoOffer out;
        if (!feed_epoch_current(feed_epoch)) {
            add_bounded(video_dropped_epoch_, 1);
            out.decision = EmssVideoDecision::DropEpoch;
            return out;
        }
        if (background_) {
            await_keyframe_ = true;
            add_bounded(video_dropped_background_, 1);
            out.decision = EmssVideoDecision::DropBackground;
            return out;
        }
        if (!video_ready()) {
            add_bounded(video_dropped_not_open_, 1);
            out.decision = EmssVideoDecision::DropNotOpen;
            return out;
        }
        if (!opened_ || await_keyframe_) {
            if (!keyframe) {
                await_keyframe_ = true;
                arm_keyframe_request();
                add_bounded(video_dropped_gate_, 1);
                out.decision = EmssVideoDecision::DropGate;
                return out;
            }
        }
        // Reject frames exceeding the platform hardware EMSS ceiling (e.g., 2560x1440 / L5.1 on
        // Tizen 5.5) without feeding them into a smaller track or attempting an impossible reopen.
        if ((width > 0 || height > 0 || level_idc > 0) &&
            !emss_resolution_within_limits(width, height, level_idc, video_limits_)) {
            await_keyframe_ = true;
            arm_keyframe_request();
            add_bounded(video_dropped_unsupported_res_, 1);
            out.decision = EmssVideoDecision::DropUnsupportedResolution;
            return out;
        }
        // Upward resolution jumps above the initial AddTrack allocation cannot be safely stamped
        // dynamically on legacy Tizen 5.5 EMSS; re-arm the IDR gate (so throttled/capped follow-up
        // deltas hit DropGate instead of leaking into the smaller track) and trigger a reopen.
        if (width > 0 && height > 0 && track_max_width_ > 0 && track_max_height_ > 0 &&
            (width > track_max_width_ || height > track_max_height_)) {
            await_keyframe_ = true;
            out.decision = EmssVideoDecision::ReopenTrack;
            return out;
        }

        double duration = video_fallback_duration_;
        if (!have_video_rtp_) {
            duration = video_fallback_duration_;
        } else {
            const int32_t delta = static_cast<int32_t>(rtp_ts - video_last_rtp_);
            if (delta > 0) {
                duration = std::clamp(static_cast<double>(delta) / kVideoClockHz, kMinVideoDuration,
                                      kMaxVideoDuration);
            } else {
                duration = video_last_duration_;
            }
        }
        out.timing.pts = video_next_pts_;
        out.timing.dts = video_next_pts_;
        out.timing.duration = duration;
        if (width > 0 && height > 0 &&
            (width != configured_video_width_ || height != configured_video_height_)) {
            out.dimensions.width = width;
            out.dimensions.height = height;
        }
        if (fps > 0 && fps != configured_video_fps_) {
            out.dimensions.framerate_num = fps;
            out.dimensions.framerate_den = 1;
        }
        out.decision = EmssVideoDecision::Accept;
        return out;
    }

    // Commit a previously accepted video offer after append succeeds so video_fed_, the IDR gate,
    // the video PTS timeline and configured dimensions stay truthful if an append fails or races close.
    void note_video_fed(uint32_t rtp_ts, const EmssPacketTiming &timing,
                        const EmssPacketDimensions &dimensions = {}) {
        opened_ = true;
        await_keyframe_ = false;
        need_keyframe_ = false;
        clear_unsupported_resolution_streak();
        if (dimensions.width > 0 && dimensions.height > 0) {
            configured_video_width_ = dimensions.width;
            configured_video_height_ = dimensions.height;
        }
        if (dimensions.framerate_num > 0 && dimensions.framerate_den > 0) {
            configured_video_fps_ = std::max(1u, dimensions.framerate_num / dimensions.framerate_den);
        }
        if (!have_video_rtp_) {
            have_video_rtp_ = true;
            video_last_rtp_ = rtp_ts;
        } else if (static_cast<int32_t>(rtp_ts - video_last_rtp_) > 0) {
            video_last_rtp_ = rtp_ts;
        }
        video_last_duration_ = timing.duration;
        video_next_pts_ = timing.pts + timing.duration;
        add_bounded(video_fed_, 1);
    }

    EmssAudioOffer offer_audio(uint64_t feed_epoch, int samples_per_channel) {
        EmssAudioOffer out;
        const uint64_t samples = samples_per_channel > 0 ? static_cast<uint64_t>(samples_per_channel) : 0;
        if (!feed_epoch_current(feed_epoch)) {
            add_bounded(audio_dropped_epoch_samples_, samples);
            out.decision = EmssAudioDecision::DropEpoch;
            return out;
        }
        if (background_) {
            add_bounded(audio_dropped_background_samples_, samples);
            out.decision = EmssAudioDecision::DropBackground;
            return out;
        }
        if (!audio_ready()) {
            add_bounded(audio_dropped_not_open_samples_, samples);
            out.decision = EmssAudioDecision::DropNotOpen;
            return out;
        }
        if (samples_per_channel <= 0) {
            add_bounded(audio_invalid_, 1);
            out.decision = EmssAudioDecision::DropInvalid;
            return out;
        }
        const double duration = static_cast<double>(samples_per_channel) / kAudioSampleRate;
        out.timing.pts = audio_next_pts_;
        out.timing.dts = audio_next_pts_;
        out.timing.duration = duration;
        out.decision = EmssAudioDecision::Accept;
        return out;
    }

    // Commit a previously accepted audio offer after append succeeds so audio_fed_samples_ and
    // the audio PTS timeline stay truthful if an append fails or races close.
    void note_audio_fed(uint32_t sample_count) {
        if (sample_count == 0) return;
        const double duration = static_cast<double>(sample_count) / kAudioSampleRate;
        audio_next_pts_ += duration;
        add_bounded(audio_fed_samples_, static_cast<uint64_t>(sample_count));
    }

    bool take_keyframe_request() {
        if (background_) {
            need_keyframe_ = false;
            return false;
        }
        if (!need_keyframe_) return false;
        need_keyframe_ = false;
        return true;
    }

    bool take_audio_reset_pending() {
        if (!audio_reset_pending_) return false;
        audio_reset_pending_ = false;
        return true;
    }

    bool feed_epoch_current(uint64_t feed_epoch) const { return feed_epoch == feed_epoch_; }
    uint32_t track_max_width() const { return track_max_width_; }
    uint32_t track_max_height() const { return track_max_height_; }
    uint32_t configured_video_width() const { return configured_video_width_; }
    uint32_t configured_video_height() const { return configured_video_height_; }
    uint32_t configured_video_fps() const { return configured_video_fps_; }
    bool reopen_pending() const { return reopen_pending_; }
    int reopen_count() const { return reopen_count_; }
    bool background() const { return background_; }
    bool source_open() const { return source_open_; }
    bool video_track_open() const { return video_track_open_; }
    bool audio_track_open() const { return audio_track_open_; }
    bool video_ready() const { return source_open_ && video_track_open_ && !reopen_pending_; }
    bool audio_ready() const { return source_open_ && audio_track_open_ && !reopen_pending_; }
    bool opened() const { return opened_; }
    bool awaiting_keyframe() const { return await_keyframe_; }
    bool keyframe_request_pending() const { return need_keyframe_; }
    bool audio_reset_pending() const { return audio_reset_pending_; }
    uint64_t feed_epoch() const { return feed_epoch_; }

    uint64_t video_fed() const { return video_fed_; }
    uint64_t video_errors() const { return video_errors_; }
    uint64_t video_resync_requests() const { return video_resync_requests_; }
    uint64_t video_dropped_epoch() const { return video_dropped_epoch_; }
    uint64_t video_dropped_background() const { return video_dropped_background_; }
    uint64_t video_dropped_not_open() const { return video_dropped_not_open_; }
    uint64_t video_dropped_gate() const { return video_dropped_gate_; }
    uint64_t video_dropped_unsupported_res() const { return video_dropped_unsupported_res_; }
    uint64_t audio_fed_samples() const { return audio_fed_samples_; }
    uint64_t audio_dropped_epoch_samples() const { return audio_dropped_epoch_samples_; }
    uint64_t audio_dropped_background_samples() const { return audio_dropped_background_samples_; }
    uint64_t audio_dropped_not_open_samples() const { return audio_dropped_not_open_samples_; }
    uint64_t audio_invalid() const { return audio_invalid_; }
    uint64_t audio_dropped_samples() const {
        uint64_t total = audio_dropped_epoch_samples_;
        add_bounded(total, audio_dropped_background_samples_);
        add_bounded(total, audio_dropped_not_open_samples_);
        return total;
    }

    static void add_bounded(uint64_t &value, uint64_t delta, uint64_t cap = kCounterCap) {
        if (value >= cap) {
            value = cap;
            return;
        }
        const uint64_t room = cap - value;
        value = delta >= room ? cap : value + delta;
    }

private:
    void arm_keyframe_request() {
        if (!need_keyframe_) {
            need_keyframe_ = true;
            add_bounded(video_resync_requests_, 1);
        }
    }

    uint64_t feed_epoch_ = 0;
    bool background_ = false;
    bool source_open_ = false;
    int64_t source_open_ms_ = 0;
    bool video_track_open_ = false;
    bool audio_track_open_ = false;
    bool video_track_closed_explicitly_ = false;
    bool audio_track_closed_explicitly_ = false;
    bool opened_ = false;
    bool await_keyframe_ = true;
    bool need_keyframe_ = false;
    bool audio_reset_pending_ = false;

    double video_next_pts_ = 0.0;
    double video_fallback_duration_ = 1.0 / 60.0;
    double video_last_duration_ = 1.0 / 60.0;
    bool have_video_rtp_ = false;
    uint32_t video_last_rtp_ = 0;
    uint32_t track_max_width_ = 0;
    uint32_t track_max_height_ = 0;
    uint32_t configured_video_width_ = 0;
    uint32_t configured_video_height_ = 0;
    uint32_t configured_video_fps_ = 0;
    bool reopen_pending_ = false;
    int reopen_count_ = 0;
    int64_t last_reopen_ms_ = 0;
    EmssVideoLimits video_limits_{};
    int unsupported_res_idrs_ = 0;
    int64_t unsupported_res_first_ms_ = 0;

    double audio_next_pts_ = 0.0;

    uint64_t video_fed_ = 0;
    uint64_t video_dropped_epoch_ = 0;
    uint64_t video_dropped_background_ = 0;
    uint64_t video_dropped_not_open_ = 0;
    uint64_t video_dropped_gate_ = 0;
    uint64_t video_dropped_unsupported_res_ = 0;
    uint64_t video_errors_ = 0;
    uint64_t video_resync_requests_ = 0;
    uint64_t audio_fed_samples_ = 0;
    uint64_t audio_dropped_epoch_samples_ = 0;
    uint64_t audio_dropped_background_samples_ = 0;
    uint64_t audio_dropped_not_open_samples_ = 0;
    uint64_t audio_invalid_ = 0;
};

}  // namespace xs::tizen
