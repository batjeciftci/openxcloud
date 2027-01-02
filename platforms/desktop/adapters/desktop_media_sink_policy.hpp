// Pure Linux Desktop media sink policy: H.264 Annex B inspection, epoch/IDR gating,
// bounded HW->SW fallback, Fit/Stretch destination rect math, and lock-free SPSC audio
// callback engine with 3 ms click-free linear ramps.
// Pure C++17: zero FFmpeg, SDL2, or OS headers; host-testable.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace xs::desktop {

struct DesktopH264AccessUnit {
    bool has_sps = false;
    bool has_pps = false;
    bool has_idr = false;

    bool valid_csd() const { return has_sps && has_pps; }
};

inline bool find_annex_b_start_code(const uint8_t *data, size_t size, size_t from,
                                    size_t &code_pos, size_t &payload_pos) {
    for (size_t i = from; i + 2 < size; ++i) {
        if (data[i] != 0 || data[i + 1] != 0) continue;
        if (data[i + 2] == 1) {
            code_pos = i;
            payload_pos = i + 3;
            return true;
        }
        if (i + 3 < size && data[i + 2] == 0 && data[i + 3] == 1) {
            code_pos = i;
            payload_pos = i + 4;
            return true;
        }
    }
    return false;
}

inline DesktopH264AccessUnit inspect_desktop_h264(const uint8_t *data, size_t size) {
    DesktopH264AccessUnit out;
    if (!data || size < 4) return out;
    size_t code_pos = 0;
    size_t payload = 0;
    if (!find_annex_b_start_code(data, size, 0, code_pos, payload)) return out;
    while (payload < size) {
        const uint8_t nal_type = data[payload] & 0x1fu;
        if (nal_type == 7) out.has_sps = true;
        else if (nal_type == 8) out.has_pps = true;
        else if (nal_type == 5) out.has_idr = true;
        if (out.has_sps && out.has_pps && out.has_idr) break;
        size_t next_code = 0;
        size_t next_payload = 0;
        if (!find_annex_b_start_code(data, size, payload, next_code, next_payload)) break;
        payload = next_payload;
    }
    return out;
}

enum class DesktopAspectMode : int {
    Fit = 0,
    Stretch = 1,
};

enum class DesktopColorSpace : uint8_t {
    Unspecified = 0,
    Bt601,
    Bt709,
};

enum class DesktopColorRange : uint8_t {
    Unspecified = 0,
    Limited,
    Full,
};

enum class DesktopYuvColorMode : uint8_t {
    Bt601 = 0,
    Bt709,
    Jpeg,
};

// Selects SDL2 YUV-to-RGB conversion mode from decoded frame color metadata.
// Full range maps to JPEG; explicit BT.709 / BT.601 are honored; unspecified metadata falls
// back to BT.709 for HD (>= 1280x720) streams and BT.601 for SD streams.
inline DesktopYuvColorMode select_yuv_color_mode(DesktopColorSpace space, DesktopColorRange range,
                                                 int width, int height) {
    if (range == DesktopColorRange::Full) return DesktopYuvColorMode::Jpeg;
    if (space == DesktopColorSpace::Bt709) return DesktopYuvColorMode::Bt709;
    if (space == DesktopColorSpace::Bt601) return DesktopYuvColorMode::Bt601;
    return (width >= 1280 || height >= 720) ? DesktopYuvColorMode::Bt709
                                            : DesktopYuvColorMode::Bt601;
}

struct VideoRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    bool operator==(const VideoRect &o) const {
        return x == o.x && y == o.y && w == o.w && h == o.h;
    }
    bool operator!=(const VideoRect &o) const { return !(*this == o); }
};

// Computes destination rect inside [dst_x, dst_y, dst_w, dst_h] for source dimensions (src_w, src_h).
// Fit preserves source aspect ratio centered inside container; Stretch fills container completely.
inline VideoRect compute_video_dest_rect(int dst_x, int dst_y, int dst_w, int dst_h,
                                         int src_w, int src_h, int aspect_mode) {
    if (dst_w <= 0 || dst_h <= 0) return {dst_x, dst_y, 0, 0};
    if (aspect_mode == static_cast<int>(DesktopAspectMode::Stretch)) {
        return {dst_x, dst_y, dst_w, dst_h};
    }
    const double sw = (src_w > 0 && src_h > 0) ? static_cast<double>(src_w) : 16.0;
    const double sh = (src_w > 0 && src_h > 0) ? static_cast<double>(src_h) : 9.0;
    const double scale =
        std::min(static_cast<double>(dst_w) / sw, static_cast<double>(dst_h) / sh);
    const int fit_w = std::clamp(static_cast<int>(std::lround(sw * scale)), 1, dst_w);
    const int fit_h = std::clamp(static_cast<int>(std::lround(sh * scale)), 1, dst_h);
    return {
        dst_x + (dst_w - fit_w) / 2,
        dst_y + (dst_h - fit_h) / 2,
        fit_w,
        fit_h,
    };
}

enum class DesktopDecoderOs : uint8_t {
    Linux = 0,
    Windows = 1,
    MacOS = 2,
};

inline constexpr DesktopDecoderOs current_desktop_decoder_os() {
#if defined(_WIN32)
    return DesktopDecoderOs::Windows;
#elif defined(__APPLE__)
    return DesktopDecoderOs::MacOS;
#else
    return DesktopDecoderOs::Linux;
#endif
}

enum class VideoDecodeBackend : uint8_t {
    Vaapi = 0,
    Vdpau = 1,
    Cuda = 2,
    D3d11va = 3,
    Dxva2 = 4,
    VideoToolbox = 5,
    Software = 6,
};

inline const char *video_decode_backend_name(VideoDecodeBackend backend) {
    switch (backend) {
        case VideoDecodeBackend::Vaapi: return "ffmpeg-vaapi";
        case VideoDecodeBackend::Vdpau: return "ffmpeg-vdpau";
        case VideoDecodeBackend::Cuda: return "ffmpeg-cuda";
        case VideoDecodeBackend::D3d11va: return "ffmpeg-d3d11va";
        case VideoDecodeBackend::Dxva2: return "ffmpeg-dxva2";
        case VideoDecodeBackend::VideoToolbox: return "ffmpeg-videotoolbox";
        case VideoDecodeBackend::Software: return "ffmpeg-sw";
    }
    return "ffmpeg-sw";
}

inline std::vector<VideoDecodeBackend> desktop_decoder_probe_order_for_os(DesktopDecoderOs os,
                                                                          bool force_software) {
    if (force_software) return {VideoDecodeBackend::Software};
    switch (os) {
        case DesktopDecoderOs::Windows:
            return {VideoDecodeBackend::D3d11va, VideoDecodeBackend::Dxva2,
                    VideoDecodeBackend::Cuda, VideoDecodeBackend::Software};
        case DesktopDecoderOs::MacOS:
            return {VideoDecodeBackend::VideoToolbox, VideoDecodeBackend::Software};
        case DesktopDecoderOs::Linux:
        default:
            return {VideoDecodeBackend::Vaapi, VideoDecodeBackend::Vdpau,
                    VideoDecodeBackend::Cuda, VideoDecodeBackend::Software};
    }
}

inline std::vector<VideoDecodeBackend> desktop_decoder_probe_order(bool force_software) {
    return desktop_decoder_probe_order_for_os(current_desktop_decoder_os(), force_software);
}

enum class DesktopHwFailureKind : uint8_t {
    None = 0,
    TransferError,    // av_hwframe_transfer_data failed
    BackendExternal,  // AVERROR_EXTERNAL or hardware device failure
    DecodeError,      // avcodec_send_packet / avcodec_receive_frame error (e.g. AVERROR_INVALIDDATA)
};

// Pure policy distinguishing real hardware backend failure from isolated mid-stream bitstream
// corruption (e.g. a single truncated UDP packet producing AVERROR_INVALIDDATA on a working HW
// decoder, which should recover via PLI without permanently disabling VAAPI/VDPAU/CUDA).
class DesktopHwFailureTracker {
public:
    static constexpr int kConsecutiveDecodeErrorThreshold = 3;

    void reset() {
        has_decoded_hw_frame_ = false;
        consecutive_decode_errors_ = 0;
    }

    void note_hw_frame_decoded() {
        has_decoded_hw_frame_ = true;
        consecutive_decode_errors_ = 0;
    }

    // Returns true when the error should trigger a one-shot fallback from HW to SW decode.
    bool note_error(DesktopHwFailureKind kind) {
        switch (kind) {
            case DesktopHwFailureKind::None:
                return false;
            case DesktopHwFailureKind::TransferError:
            case DesktopHwFailureKind::BackendExternal:
                return true;
            case DesktopHwFailureKind::DecodeError:
                if (!has_decoded_hw_frame_) return true;
                ++consecutive_decode_errors_;
                return consecutive_decode_errors_ >= kConsecutiveDecodeErrorThreshold;
        }
        return false;
    }

    bool has_decoded_hw_frame() const { return has_decoded_hw_frame_; }
    int consecutive_decode_errors() const { return consecutive_decode_errors_; }

private:
    bool has_decoded_hw_frame_ = false;
    int consecutive_decode_errors_ = 0;
};

enum class DesktopVideoDecision : uint8_t {
    Accept,
    DropEpoch,
    DropBackground,
    DropGate,
};

struct DesktopVideoOffer {
    DesktopVideoDecision decision = DesktopVideoDecision::DropGate;
    int64_t pts_us = 0;
};

class DesktopMediaSinkPolicy {
public:
    static constexpr int kVideoClockHz = 90000;
    static constexpr int64_t kMinFrameDeltaUs = 4166;    // 240 fps ceiling
    static constexpr int64_t kMaxFrameDeltaUs = 500000;  // 2 fps floor
    static constexpr int kMaxConsecutiveErrors = 8;
    static constexpr uint64_t kCounterCap = 1000000000ull;
    static constexpr int kMinAudioTargetMs = 20;
    static constexpr int kMaxAudioTargetMs = 200;

    DesktopMediaSinkPolicy() { reset(); }

    void reset() {
        feed_epoch_ = 0;
        background_ = false;
        decoder_primed_ = false;
        await_keyframe_ = true;
        need_keyframe_ = false;
        audio_reset_pending_ = false;
        sw_fallback_used_ = false;
        fatal_ = false;
        consecutive_errors_ = 0;
        video_next_pts_us_ = 0;
        video_fallback_delta_us_ = 16667;
        video_last_delta_us_ = 16667;
        have_video_rtp_ = false;
        video_last_rtp_ = 0;
        video_fed_ = 0;
        video_errors_ = 0;
        video_dropped_epoch_ = 0;
        video_dropped_background_ = 0;
        video_dropped_gate_ = 0;
        video_resync_requests_ = 0;
    }

    void set_feed_epoch(uint64_t epoch) {
        if (epoch == feed_epoch_) return;
        feed_epoch_ = epoch;
        await_keyframe_ = true;
    }

    void set_background(bool background) {
        if (background == background_) return;
        background_ = background;
        await_keyframe_ = true;
        if (!background) {
            arm_keyframe_request();
            audio_reset_pending_ = true;
        }
    }

    void set_video_info(int width, int height, int fps) {
        (void)width;
        (void)height;
        const int64_t delta =
            fps > 0 ? static_cast<int64_t>(std::llround(1000000.0 / static_cast<double>(fps))) : 16667;
        video_fallback_delta_us_ = std::clamp(delta, kMinFrameDeltaUs, kMaxFrameDeltaUs);
        if (!have_video_rtp_) video_last_delta_us_ = video_fallback_delta_us_;
    }

    DesktopVideoOffer offer_video(uint64_t feed_epoch, bool keyframe, uint32_t rtp_ts,
                                  const DesktopH264AccessUnit &au) {
        DesktopVideoOffer out;
        if (!feed_epoch_current(feed_epoch)) {
            add_bounded(video_dropped_epoch_, 1);
            out.decision = DesktopVideoDecision::DropEpoch;
            return out;
        }
        if (background_) {
            await_keyframe_ = true;
            add_bounded(video_dropped_background_, 1);
            out.decision = DesktopVideoDecision::DropBackground;
            return out;
        }
        const bool is_idr = keyframe || au.has_idr;
        if (!decoder_primed_) {
            if (!is_idr || !au.valid_csd()) {
                await_keyframe_ = true;
                arm_keyframe_request();
                add_bounded(video_dropped_gate_, 1);
                out.decision = DesktopVideoDecision::DropGate;
                return out;
            }
        } else if (await_keyframe_ && !is_idr) {
            arm_keyframe_request();
            add_bounded(video_dropped_gate_, 1);
            out.decision = DesktopVideoDecision::DropGate;
            return out;
        }
        out.decision = DesktopVideoDecision::Accept;
        out.pts_us = advance_pts_us(rtp_ts);
        return out;
    }

    // Two-phase commit: call only after the packet was actually accepted by the decoder.
    void note_video_fed(bool keyframe, bool has_csd = false) {
        if (keyframe) {
            if (has_csd) decoder_primed_ = true;
            await_keyframe_ = false;
            need_keyframe_ = false;
        }
        add_bounded(video_fed_, 1);
    }

    void note_video_success() { consecutive_errors_ = 0; }

    // Bounded single runtime HW -> SW fallback per session. Returns true when caller should
    // recreate the decoder in software mode and wait for a fresh SPS+PPS+IDR.
    bool request_software_fallback(VideoDecodeBackend current_backend) {
        if (current_backend == VideoDecodeBackend::Software || sw_fallback_used_ || fatal_) {
            return false;
        }
        sw_fallback_used_ = true;
        decoder_primed_ = false;
        await_keyframe_ = true;
        arm_keyframe_request();
        return true;
    }

    // Returns true when transient recovery should continue; marks fatal at kMaxConsecutiveErrors.
    bool note_decoder_error() {
        await_keyframe_ = true;
        add_bounded(video_errors_, 1);
        ++consecutive_errors_;
        if (consecutive_errors_ >= kMaxConsecutiveErrors) {
            fatal_ = true;
            need_keyframe_ = false;
            return false;
        }
        arm_keyframe_request();
        return true;
    }

    bool take_keyframe_request() {
        if (background_ || fatal_) {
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

    bool feed_epoch_current(uint64_t epoch) const { return epoch == feed_epoch_; }
    bool background() const { return background_; }
    bool decoder_primed() const { return decoder_primed_; }
    bool awaiting_keyframe() const { return await_keyframe_; }
    bool keyframe_request_pending() const { return need_keyframe_; }
    bool audio_reset_pending() const { return audio_reset_pending_; }
    bool sw_fallback_used() const { return sw_fallback_used_; }
    bool fatal() const { return fatal_; }
    int consecutive_errors() const { return consecutive_errors_; }

    uint64_t video_fed() const { return video_fed_; }
    uint64_t video_errors() const { return video_errors_; }
    uint64_t video_dropped_epoch() const { return video_dropped_epoch_; }
    uint64_t video_dropped_background() const { return video_dropped_background_; }
    uint64_t video_dropped_gate() const { return video_dropped_gate_; }
    uint64_t video_resync_requests() const { return video_resync_requests_; }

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
        if (background_ || fatal_) return;
        if (!need_keyframe_) {
            need_keyframe_ = true;
            add_bounded(video_resync_requests_, 1);
        }
    }

    int64_t advance_pts_us(uint32_t rtp_ts) {
        int64_t delta_us = video_fallback_delta_us_;
        if (!have_video_rtp_) {
            have_video_rtp_ = true;
            video_last_rtp_ = rtp_ts;
        } else {
            const int32_t rtp_delta = static_cast<int32_t>(rtp_ts - video_last_rtp_);
            if (rtp_delta > 0) {
                video_last_rtp_ = rtp_ts;
                const double us = (static_cast<double>(rtp_delta) * 1000000.0) /
                                  static_cast<double>(kVideoClockHz);
                delta_us = std::clamp(static_cast<int64_t>(std::llround(us)),
                                      kMinFrameDeltaUs, kMaxFrameDeltaUs);
            } else {
                delta_us = video_last_delta_us_;
            }
        }
        video_last_delta_us_ = delta_us;
        const int64_t pts = video_next_pts_us_;
        video_next_pts_us_ += delta_us;
        return pts;
    }

    uint64_t feed_epoch_ = 0;
    bool background_ = false;
    bool decoder_primed_ = false;
    bool await_keyframe_ = true;
    bool need_keyframe_ = false;
    bool audio_reset_pending_ = false;
    bool sw_fallback_used_ = false;
    bool fatal_ = false;
    int consecutive_errors_ = 0;

    int64_t video_next_pts_us_ = 0;
    int64_t video_fallback_delta_us_ = 16667;
    int64_t video_last_delta_us_ = 16667;
    bool have_video_rtp_ = false;
    uint32_t video_last_rtp_ = 0;

    uint64_t video_fed_ = 0;
    uint64_t video_errors_ = 0;
    uint64_t video_dropped_epoch_ = 0;
    uint64_t video_dropped_background_ = 0;
    uint64_t video_dropped_gate_ = 0;
    uint64_t video_resync_requests_ = 0;
};

// ---- Lock-free SPSC audio ring & click-free callback engine -----------------------------------

inline int clamp_desktop_audio_target_ms(int target_ms) {
    return std::clamp(target_ms, DesktopMediaSinkPolicy::kMinAudioTargetMs,
                      DesktopMediaSinkPolicy::kMaxAudioTargetMs);
}

inline int decimate_desktop_pcm_linear(const int16_t *in, int in_frames, int channels,
                                       int out_frames, int16_t *out) {
    if (!in || !out || in_frames <= 0 || channels <= 0 || out_frames <= 0) return 0;
    if (out_frames >= in_frames) {
        if (in != out) {
            std::memcpy(out, in,
                        static_cast<size_t>(in_frames) * static_cast<size_t>(channels) * sizeof(int16_t));
        }
        return in_frames;
    }
    if (out_frames == 1) {
        for (int c = 0; c < channels; ++c) out[c] = in[c];
        return 1;
    }
    const uint64_t last_in = static_cast<uint64_t>(in_frames - 1);
    const uint64_t denom = static_cast<uint64_t>(out_frames - 1);
    const int64_t half = static_cast<int64_t>(denom / 2u);
    for (int i = 0; i < out_frames; ++i) {
        const uint64_t num = static_cast<uint64_t>(i) * last_in;
        const int idx0 = static_cast<int>(num / denom);
        const uint64_t rem = num % denom;
        const int idx1 = (rem != 0 && idx0 + 1 < in_frames) ? (idx0 + 1) : idx0;
        const size_t base0 = static_cast<size_t>(idx0) * static_cast<size_t>(channels);
        const size_t base1 = static_cast<size_t>(idx1) * static_cast<size_t>(channels);
        const size_t out_base = static_cast<size_t>(i) * static_cast<size_t>(channels);
        for (int c = 0; c < channels; ++c) {
            const int64_t s0 = in[base0 + static_cast<size_t>(c)];
            const int64_t s1 = in[base1 + static_cast<size_t>(c)];
            const int64_t delta = s1 - s0;
            const int64_t round = delta >= 0 ? half : -half;
            const int64_t interp =
                s0 + (delta * static_cast<int64_t>(rem) + round) / static_cast<int64_t>(denom);
            out[out_base + static_cast<size_t>(c)] =
                static_cast<int16_t>(std::clamp<int64_t>(interp, -32768, 32767));
        }
    }
    return out_frames;
}

class DesktopAudioRing {
public:
    static constexpr uint32_t kSampleRate = 48000;
    static constexpr uint32_t kChannels = 2;
    static constexpr uint32_t kFramesPerMs = 48;
    // Power-of-two capacity: 16384 stereo frames (~341.3 ms at 48 kHz = 64 KiB).
    static constexpr uint32_t kCapacityFrames = 16384;
    static constexpr uint32_t kMask = kCapacityFrames - 1;

    static_assert((kCapacityFrames & (kCapacityFrames - 1)) == 0,
                  "kCapacityFrames must be a power of two");

    DesktopAudioRing() = default;
    DesktopAudioRing(const DesktopAudioRing &) = delete;
    DesktopAudioRing &operator=(const DesktopAudioRing &) = delete;

    // Must only be called when consumer callback is stopped.
    void reset(uint32_t initial_pos = 0) {
        write_pos_.store(initial_pos, std::memory_order_relaxed);
        read_pos_.store(initial_pos, std::memory_order_relaxed);
        trim_target_frames_.store(0u, std::memory_order_relaxed);
    }

    uint32_t producer_available() const {
        const uint32_t w = write_pos_.load(std::memory_order_relaxed);
        const uint32_t r = read_pos_.load(std::memory_order_acquire);
        return w - r;
    }

    uint32_t consumer_available() const {
        const uint32_t r = read_pos_.load(std::memory_order_relaxed);
        const uint32_t w = write_pos_.load(std::memory_order_acquire);
        return w - r;
    }

    uint32_t push(const int16_t *pcm, uint32_t frames) {
        if (!pcm || frames == 0) return 0u;
        const uint32_t w = write_pos_.load(std::memory_order_relaxed);
        const uint32_t r = read_pos_.load(std::memory_order_acquire);
        const uint32_t used = w - r;
        const uint32_t free_frames = used < kCapacityFrames ? (kCapacityFrames - used) : 0u;
        const uint32_t to_write = std::min(frames, free_frames);
        if (to_write == 0) return 0u;
        const uint32_t idx = w & kMask;
        const uint32_t first = std::min(to_write, kCapacityFrames - idx);
        std::memcpy(buffer_.data() + static_cast<size_t>(idx) * kChannels, pcm,
                    static_cast<size_t>(first) * kChannels * sizeof(int16_t));
        const uint32_t second = to_write - first;
        if (second > 0) {
            std::memcpy(buffer_.data(), pcm + static_cast<size_t>(first) * kChannels,
                        static_cast<size_t>(second) * kChannels * sizeof(int16_t));
        }
        write_pos_.store(w + to_write, std::memory_order_release);
        return to_write;
    }

    uint32_t pop(int16_t *out, uint32_t frames) {
        if (!out || frames == 0) return 0u;
        const uint32_t r = read_pos_.load(std::memory_order_relaxed);
        const uint32_t w = write_pos_.load(std::memory_order_acquire);
        const uint32_t avail = w - r;
        const uint32_t to_read = std::min(frames, avail);
        if (to_read == 0) return 0u;
        const uint32_t idx = r & kMask;
        const uint32_t first = std::min(to_read, kCapacityFrames - idx);
        std::memcpy(out, buffer_.data() + static_cast<size_t>(idx) * kChannels,
                    static_cast<size_t>(first) * kChannels * sizeof(int16_t));
        const uint32_t second = to_read - first;
        if (second > 0) {
            std::memcpy(out + static_cast<size_t>(first) * kChannels, buffer_.data(),
                        static_cast<size_t>(second) * kChannels * sizeof(int16_t));
        }
        read_pos_.store(r + to_read, std::memory_order_release);
        return to_read;
    }

    void request_trim_to(uint32_t target_frames) {
        const uint32_t clamped = std::clamp(target_frames, 1u, kCapacityFrames);
        trim_target_frames_.store(clamped, std::memory_order_release);
    }

    uint32_t consume_trim_request() {
        const uint32_t target = trim_target_frames_.exchange(0u, std::memory_order_acq_rel);
        if (target == 0) return 0u;
        const uint32_t r = read_pos_.load(std::memory_order_relaxed);
        const uint32_t w = write_pos_.load(std::memory_order_acquire);
        const uint32_t avail = w - r;
        if (avail <= target) return 0u;
        const uint32_t skipped = avail - target;
        read_pos_.store(r + skipped, std::memory_order_release);
        return skipped;
    }

private:
    alignas(64) std::atomic<uint32_t> write_pos_{0};
    alignas(64) std::atomic<uint32_t> read_pos_{0};
    alignas(64) std::atomic<uint32_t> trim_target_frames_{0};
    std::array<int16_t, kCapacityFrames * kChannels> buffer_{};
};

struct DesktopAudioThresholds {
    uint32_t target_frames = 0;
    uint32_t prefill_frames = 0;
    uint32_t drift_low_frames = 0;
    uint32_t drift_high_frames = 0;
    uint32_t drop_frames = 0;
    uint32_t clear_backlog_frames = 0;
};

struct DesktopAudioPushResult {
    uint32_t frames_pushed = 0;
    uint32_t frames_dropped = 0;
    uint32_t queued_frames_after = 0;
    bool shed = false;
    bool trimmed = false;
    bool prefill_ready = false;
};

inline DesktopAudioThresholds desktop_audio_thresholds(int target_ms) {
    const int clamped_ms = clamp_desktop_audio_target_ms(target_ms);
    const uint32_t fpm = DesktopAudioRing::kFramesPerMs;
    const uint32_t cap_ceiling = DesktopAudioRing::kCapacityFrames - (20u * fpm);

    DesktopAudioThresholds th;
    th.target_frames = static_cast<uint32_t>(clamped_ms) * fpm;
    th.prefill_frames = static_cast<uint32_t>(std::clamp(clamped_ms, 20, 100)) * fpm;
    th.drift_low_frames = static_cast<uint32_t>(clamped_ms + 20) * fpm;
    th.drift_high_frames = static_cast<uint32_t>(clamped_ms + 80) * fpm;
    th.drop_frames = static_cast<uint32_t>(clamped_ms + 100) * fpm;
    const uint32_t raw_clear = static_cast<uint32_t>(std::max(clamped_ms + 180, 260)) * fpm;
    th.clear_backlog_frames = std::min(raw_clear, cap_ceiling);
    return th;
}

class DesktopAudioEngine {
public:
    static constexpr uint32_t kSampleRate = DesktopAudioRing::kSampleRate;
    static constexpr uint32_t kChannels = DesktopAudioRing::kChannels;
    static constexpr uint32_t kFramesPerMs = DesktopAudioRing::kFramesPerMs;
    static constexpr uint32_t kFadeFrames = 144;  // 3 ms linear ramp at 48 kHz

    DesktopAudioEngine() {
        producer_scratch_.reserve(static_cast<size_t>(kFramesPerMs * 60u) * kChannels);
        reset();
    }

    DesktopAudioEngine(const DesktopAudioEngine &) = delete;
    DesktopAudioEngine &operator=(const DesktopAudioEngine &) = delete;

    // Must only be called when the SDL audio callback is paused/closed.
    void reset(uint32_t initial_pos = 0) {
        ring_.reset(initial_pos);
        prefill_ready_.store(false, std::memory_order_relaxed);
        underrun_count_.store(0u, std::memory_order_relaxed);
        trimmed_frames_.store(0u, std::memory_order_relaxed);
        last_frame_[0] = last_frame_[1] = 0;
        fade_out_start_[0] = fade_out_start_[1] = 0;
        fade_out_remaining_ = 0;
        fade_in_origin_[0] = fade_in_origin_[1] = 0;
        fade_in_pos_ = 0;
    }

    DesktopAudioPushResult push_pcm(const int16_t *pcm, int frames, int target_ms) {
        DesktopAudioPushResult res;
        if (!pcm || frames <= 0) return res;
        const DesktopAudioThresholds th = desktop_audio_thresholds(target_ms);
        const uint32_t queued = ring_.producer_available();
        const uint32_t in_frames = static_cast<uint32_t>(frames);

        if (queued > th.clear_backlog_frames) {
            ring_.request_trim_to(th.target_frames);
            res.trimmed = true;
            const uint32_t pushed = ring_.push(pcm, in_frames);
            res.frames_pushed = pushed;
            res.frames_dropped = in_frames - pushed;
        } else if (queued > th.drop_frames) {
            res.frames_dropped = in_frames;
            res.queued_frames_after = queued;
            res.prefill_ready = prefill_ready_.load(std::memory_order_relaxed);
            return res;
        } else if (prefill_ready_.load(std::memory_order_relaxed) &&
                   queued >= th.drift_low_frames && frames >= 64) {
            const int min_shed = std::max(1, frames / 64);
            const int max_shed = std::max(min_shed, frames / 32);
            const uint32_t span = th.drift_high_frames > th.drift_low_frames
                                      ? (th.drift_high_frames - th.drift_low_frames)
                                      : 1u;
            const uint32_t excess = std::min(queued - th.drift_low_frames, span);
            const int shed = min_shed +
                             static_cast<int>((static_cast<uint64_t>(max_shed - min_shed) * excess) / span);
            const int clamped_shed = std::clamp(shed, min_shed, std::min(max_shed, frames - 1));
            const int target_out = frames - clamped_shed;
            const size_t needed = static_cast<size_t>(target_out) * kChannels;
            if (producer_scratch_.size() < needed) producer_scratch_.resize(needed);
            const int decimated = decimate_desktop_pcm_linear(
                pcm, frames, static_cast<int>(kChannels), target_out, producer_scratch_.data());
            const uint32_t dec_u = static_cast<uint32_t>(std::max(0, decimated));
            const uint32_t pushed = ring_.push(producer_scratch_.data(), dec_u);
            res.frames_pushed = pushed;
            res.frames_dropped = dec_u - pushed;
            res.shed = true;
        } else {
            const uint32_t pushed = ring_.push(pcm, in_frames);
            res.frames_pushed = pushed;
            res.frames_dropped = in_frames - pushed;
        }

        res.queued_frames_after = ring_.producer_available();
        if (!prefill_ready_.load(std::memory_order_relaxed) &&
            res.queued_frames_after >= th.prefill_frames) {
            prefill_ready_.store(true, std::memory_order_release);
        }
        res.prefill_ready = prefill_ready_.load(std::memory_order_relaxed);
        return res;
    }

    // Real-time SDL audio callback: zero locks, allocations, logging, or I/O.
    void render_callback(int16_t *out, int32_t num_frames) {
        if (!out || num_frames <= 0) return;
        const uint32_t want = static_cast<uint32_t>(num_frames);

        const uint32_t skipped = ring_.consume_trim_request();
        if (skipped > 0) {
            trimmed_frames_.fetch_add(skipped, std::memory_order_relaxed);
            fade_out_remaining_ = 0;
            fade_in_origin_[0] = last_frame_[0];
            fade_in_origin_[1] = last_frame_[1];
            fade_in_pos_ = 0;
        }

        if (!prefill_ready_.load(std::memory_order_acquire)) {
            std::memset(out, 0, static_cast<size_t>(want) * kChannels * sizeof(int16_t));
            last_frame_[0] = last_frame_[1] = 0;
            fade_out_remaining_ = 0;
            fade_in_origin_[0] = fade_in_origin_[1] = 0;
            fade_in_pos_ = 0;
            return;
        }

        const uint32_t got = ring_.pop(out, want);
        if (got > 0) {
            if (fade_out_remaining_ > 0) {
                fade_out_remaining_ = 0;
                fade_in_origin_[0] = last_frame_[0];
                fade_in_origin_[1] = last_frame_[1];
                fade_in_pos_ = 0;
            }
            if (fade_in_pos_ < kFadeFrames) {
                uint32_t i = 0;
                while (i < got && fade_in_pos_ < kFadeFrames) {
                    const int32_t w_new = static_cast<int32_t>(fade_in_pos_);
                    const int32_t w_old = static_cast<int32_t>(kFadeFrames - fade_in_pos_);
                    const size_t base = static_cast<size_t>(i) * kChannels;
                    for (uint32_t c = 0; c < kChannels; ++c) {
                        const int32_t s = out[base + c];
                        const int32_t blended =
                            (static_cast<int32_t>(fade_in_origin_[c]) * w_old + s * w_new) /
                            static_cast<int32_t>(kFadeFrames);
                        out[base + c] = static_cast<int16_t>(blended);
                    }
                    ++fade_in_pos_;
                    ++i;
                }
            }
            const size_t last_base = static_cast<size_t>(got - 1u) * kChannels;
            last_frame_[0] = out[last_base];
            last_frame_[1] = out[last_base + 1u];
        }

        if (got < want) {
            underrun_count_.fetch_add(1u, std::memory_order_relaxed);
            if (fade_out_remaining_ == 0 && (last_frame_[0] != 0 || last_frame_[1] != 0)) {
                fade_out_start_[0] = last_frame_[0];
                fade_out_start_[1] = last_frame_[1];
                fade_out_remaining_ = kFadeFrames;
            }
            uint32_t idx = got;
            while (idx < want && fade_out_remaining_ > 0) {
                --fade_out_remaining_;
                const int32_t scale = static_cast<int32_t>(fade_out_remaining_);
                const size_t base = static_cast<size_t>(idx) * kChannels;
                for (uint32_t c = 0; c < kChannels; ++c) {
                    const int16_t v = static_cast<int16_t>(
                        (static_cast<int32_t>(fade_out_start_[c]) * scale) /
                        static_cast<int32_t>(kFadeFrames));
                    out[base + c] = v;
                    last_frame_[c] = v;
                }
                ++idx;
            }
            if (idx < want) {
                const uint32_t zeros = want - idx;
                std::memset(out + static_cast<size_t>(idx) * kChannels, 0,
                            static_cast<size_t>(zeros) * kChannels * sizeof(int16_t));
                last_frame_[0] = last_frame_[1] = 0;
            }
            if (fade_out_remaining_ == 0) {
                fade_in_origin_[0] = fade_in_origin_[1] = 0;
                fade_in_pos_ = 0;
            }
        }
    }

    uint32_t queued_frames() const { return ring_.producer_available(); }
    bool prefill_ready() const { return prefill_ready_.load(std::memory_order_acquire); }
    uint32_t underrun_count() const { return underrun_count_.load(std::memory_order_relaxed); }
    uint32_t take_trimmed_frames() { return trimmed_frames_.exchange(0u, std::memory_order_relaxed); }

private:
    DesktopAudioRing ring_;
    std::vector<int16_t> producer_scratch_;

    alignas(64) std::atomic<bool> prefill_ready_{false};
    alignas(64) std::atomic<uint32_t> underrun_count_{0};
    alignas(64) std::atomic<uint32_t> trimmed_frames_{0};

    int16_t last_frame_[kChannels]{0, 0};
    int16_t fade_out_start_[kChannels]{0, 0};
    uint32_t fade_out_remaining_ = 0;
    int16_t fade_in_origin_[kChannels]{0, 0};
    uint32_t fade_in_pos_ = 0;
};

}  // namespace xs::desktop
