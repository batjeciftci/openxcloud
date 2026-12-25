// Pure EMSS low-latency media sink policy: pause-epoch rejection, IDR keyframe gating after
// source open/resume/error, monotonic 90 kHz video and 48 kHz PCM timing, and bounded counters.
#pragma once

#include <algorithm>
#include <cstdint>

namespace xs::tizen {

struct EmssPacketTiming {
    double pts = 0.0;
    double dts = 0.0;
    double duration = 0.0;
};

enum class EmssVideoDecision : uint8_t {
    Accept,
    DropEpoch,
    DropBackground,
    DropNotOpen,
    DropGate,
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
};

struct EmssAudioOffer {
    EmssAudioDecision decision = EmssAudioDecision::DropInvalid;
    EmssPacketTiming timing{};
};

class EmssMediaSinkPolicy {
public:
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
        opened_ = false;
        await_keyframe_ = true;
        need_keyframe_ = false;
        video_next_pts_ = 0.0;
        video_fallback_duration_ = 1.0 / 60.0;
        video_last_duration_ = video_fallback_duration_;
        have_video_rtp_ = false;
        video_last_rtp_ = 0;
        audio_next_pts_ = 0.0;
        video_fed_ = 0;
        video_dropped_epoch_ = 0;
        video_dropped_background_ = 0;
        video_dropped_not_open_ = 0;
        video_dropped_gate_ = 0;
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

    // Background pauses feeds; resume waits for an IDR and arms one keyframe request.
    void set_background(bool background) {
        if (background == background_) return;
        background_ = background;
        await_keyframe_ = true;
        if (!background) arm_keyframe_request();
    }

    void set_video_info(int width, int height, int fps) {
        (void)width;
        (void)height;
        const double duration = fps > 0 ? 1.0 / static_cast<double>(fps) : 1.0 / 60.0;
        video_fallback_duration_ = std::clamp(duration, kMinVideoDuration, kMaxVideoDuration);
        if (!have_video_rtp_) video_last_duration_ = video_fallback_duration_;
    }

    // EMSS source open/close transitions: packets are accepted only after the source is open and
    // video starts with an IDR.
    void note_source_open() {
        source_open_ = true;
        opened_ = false;
        await_keyframe_ = true;
        arm_keyframe_request();
    }

    void note_source_closed() {
        source_open_ = false;
        opened_ = false;
        await_keyframe_ = true;
        need_keyframe_ = false;
    }

    // Decoder/source error: return to the IDR gate and request a fresh keyframe.
    void note_video_error() {
        opened_ = false;
        await_keyframe_ = true;
        add_bounded(video_errors_, 1);
        arm_keyframe_request();
    }

    EmssVideoOffer offer_video(uint64_t feed_epoch, bool keyframe, uint32_t rtp_ts) {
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
        if (!source_open_) {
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
            opened_ = true;
            await_keyframe_ = false;
            need_keyframe_ = false;
        }

        double duration = video_fallback_duration_;
        if (!have_video_rtp_) {
            have_video_rtp_ = true;
            video_last_rtp_ = rtp_ts;
            duration = video_fallback_duration_;
        } else {
            const int32_t delta = static_cast<int32_t>(rtp_ts - video_last_rtp_);
            if (delta > 0) {
                video_last_rtp_ = rtp_ts;
                duration = std::clamp(static_cast<double>(delta) / kVideoClockHz, kMinVideoDuration,
                                      kMaxVideoDuration);
            } else {
                duration = video_last_duration_;
            }
        }
        video_last_duration_ = duration;
        out.timing.pts = video_next_pts_;
        out.timing.dts = video_next_pts_;
        out.timing.duration = duration;
        video_next_pts_ += duration;
        add_bounded(video_fed_, 1);
        out.decision = EmssVideoDecision::Accept;
        return out;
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
        if (!source_open_) {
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
        audio_next_pts_ += duration;
        add_bounded(audio_fed_samples_, samples);
        out.decision = EmssAudioDecision::Accept;
        return out;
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

    bool feed_epoch_current(uint64_t feed_epoch) const { return feed_epoch == feed_epoch_; }
    bool background() const { return background_; }
    bool source_open() const { return source_open_; }
    bool opened() const { return opened_; }
    bool awaiting_keyframe() const { return await_keyframe_; }
    bool keyframe_request_pending() const { return need_keyframe_; }
    uint64_t feed_epoch() const { return feed_epoch_; }

    uint64_t video_fed() const { return video_fed_; }
    uint64_t video_errors() const { return video_errors_; }
    uint64_t video_resync_requests() const { return video_resync_requests_; }
    uint64_t video_dropped_epoch() const { return video_dropped_epoch_; }
    uint64_t video_dropped_background() const { return video_dropped_background_; }
    uint64_t video_dropped_not_open() const { return video_dropped_not_open_; }
    uint64_t video_dropped_gate() const { return video_dropped_gate_; }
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
    bool opened_ = false;
    bool await_keyframe_ = true;
    bool need_keyframe_ = false;

    double video_next_pts_ = 0.0;
    double video_fallback_duration_ = 1.0 / 60.0;
    double video_last_duration_ = 1.0 / 60.0;
    bool have_video_rtp_ = false;
    uint32_t video_last_rtp_ = 0;

    double audio_next_pts_ = 0.0;

    uint64_t video_fed_ = 0;
    uint64_t video_dropped_epoch_ = 0;
    uint64_t video_dropped_background_ = 0;
    uint64_t video_dropped_not_open_ = 0;
    uint64_t video_dropped_gate_ = 0;
    uint64_t video_errors_ = 0;
    uint64_t video_resync_requests_ = 0;
    uint64_t audio_fed_samples_ = 0;
    uint64_t audio_dropped_epoch_samples_ = 0;
    uint64_t audio_dropped_background_samples_ = 0;
    uint64_t audio_dropped_not_open_samples_ = 0;
    uint64_t audio_invalid_ = 0;
};

}  // namespace xs::tizen
