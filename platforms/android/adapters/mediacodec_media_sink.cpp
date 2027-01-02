#include "adapters/mediacodec_media_sink.hpp"

#if defined(__ANDROID__)

#include <android/native_window.h>
#include <dlfcn.h>
#include <media/NdkMediaFormat.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

#include "adapters/android_fsr_policy.hpp"
#include "adapters/android_jni_bridge.hpp"
#include "ports/log_port.hpp"

namespace xs::android {
namespace {

constexpr uint32_t kMediaCodecFlagKeyFrame = 1;
constexpr int64_t kDequeueInputTimeoutUs = 10000;
// Brief bounded retries on TRY_AGAIN_LATER avoid dropping a frame (and waiting 250-500 ms for the
// next IDR) when the decoder is only momentarily busy.
constexpr int64_t kDequeueInputRetryTimeoutUs = 5000;
constexpr int kDequeueInputRetryAttempts = 5;
constexpr int64_t kDequeueOutputTimeoutUs = 10000;

int64_t steady_now_us() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

using SetOutputSurfaceFn = media_status_t (*)(AMediaCodec *, ANativeWindow *);
using FormatGetRectFn = bool (*)(AMediaFormat *, const char *, int32_t *, int32_t *, int32_t *,
                                 int32_t *);

// libmediandk.so only exports AMediaCodec_setOutputSurface starting at API 24 despite the header
// comment; resolve via process-lifetime dlsym (never dlclose) to preserve minSdk 21 linkage.
SetOutputSurfaceFn load_set_output_surface_fn(int api_level) {
    if (api_level < 24) return nullptr;
    static const SetOutputSurfaceFn kFn = []() -> SetOutputSurfaceFn {
        if (void *sym = dlsym(RTLD_DEFAULT, "AMediaCodec_setOutputSurface")) {
            return reinterpret_cast<SetOutputSurfaceFn>(sym);
        }
        void *h = dlopen("libmediandk.so", RTLD_NOLOAD | RTLD_NOW);
        if (!h) h = dlopen("libmediandk.so", RTLD_NOW);
        return h ? reinterpret_cast<SetOutputSurfaceFn>(dlsym(h, "AMediaCodec_setOutputSurface"))
                 : nullptr;
    }();
    return kFn;
}

// libmediandk.so only exports AMediaFormat_getRect starting at API 28; resolve via
// process-lifetime dlsym (never dlclose) to preserve minSdk 21 linkage.
FormatGetRectFn load_format_get_rect_fn(int api_level) {
    if (api_level < 28) return nullptr;
    static const FormatGetRectFn kFn = []() -> FormatGetRectFn {
        if (void *sym = dlsym(RTLD_DEFAULT, "AMediaFormat_getRect")) {
            return reinterpret_cast<FormatGetRectFn>(sym);
        }
        void *h = dlopen("libmediandk.so", RTLD_NOLOAD | RTLD_NOW);
        if (!h) h = dlopen("libmediandk.so", RTLD_NOW);
        return h ? reinterpret_cast<FormatGetRectFn>(dlsym(h, "AMediaFormat_getRect")) : nullptr;
    }();
    return kFn;
}

}  // namespace

MediaCodecMediaSink::MediaCodecMediaSink(ports::AudioDecoderPort &audio, int api_level)
    : audio_(audio), api_level_(api_level), aaudio_(api_level) {
    jni::set_video_surface_callback(
        [this](bool ready, uint64_t generation) { on_surface_changed(ready, generation); });
}

MediaCodecMediaSink::~MediaCodecMediaSink() {
    jni::set_video_surface_callback({});
    close();
}

void MediaCodecMediaSink::on_surface_changed(bool ready, uint64_t generation) {
    if (!ready) {
        std::lock_guard<std::mutex> codec_lock(codec_mutex_);
        stop_decoder_locked();
        std::lock_guard<std::mutex> policy_lock(policy_mutex_);
        policy_.set_surface_ready(false);
        return;
    }
    std::lock_guard<std::mutex> codec_lock(codec_mutex_);
    const bool replaced = (codec_ != nullptr && generation != configured_surface_gen_);
    if (replaced) {
        bool hot_swapped = false;
        const SetOutputSurfaceFn fn = load_set_output_surface_fn(api_level_);
        if (fn != nullptr) {
            uint64_t actual_gen = 0;
            ANativeWindow *next_win = jni::acquire_video_window(&actual_gen);
            if (next_win != nullptr) {
                const media_status_t st = fn(codec_, next_win);
                ANativeWindow_release(next_win);
                if (surface_swap_action(api_level_, true, st == AMEDIA_OK) ==
                    SurfaceSwapAction::HotSwapped) {
                    configured_surface_gen_ = actual_gen;
                    hot_swapped = true;
                    LOGI("video", "AMediaCodec output surface hot-swapped (gen=%llu)",
                         static_cast<unsigned long long>(actual_gen));
                } else {
                    LOGW("video",
                         "AMediaCodec_setOutputSurface failed (%d); falling back to decoder reconfigure",
                         static_cast<int>(st));
                }
            }
        }
        if (hot_swapped) {
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            policy_.note_surface_hot_swapped();
            return;
        }
        LOGI("video", "Android video surface replaced while running; rebinding MediaCodec (api=%d)",
             api_level_);
        stop_decoder_locked();
    }
    std::lock_guard<std::mutex> policy_lock(policy_mutex_);
    if (replaced) {
        policy_.note_surface_replaced();
    } else {
        policy_.set_surface_ready(true);
    }
}

void MediaCodecMediaSink::set_video_info(int width, int height, int fps) {
    {
        std::lock_guard<std::mutex> lock(codec_mutex_);
        if (width > 0) video_width_ = width;
        if (height > 0) video_height_ = height;
        if (fps > 0) video_fps_ = fps;
    }
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.set_video_info(width, height, fps);
    }
    // Activate the hardware video SurfaceView only when a stream starts so boot stays single-surface.
    if (width > 0 && height > 0) {
        jni::set_video_source_size(width, height);
    }
    jni::set_video_visible(true);
}

bool MediaCodecMediaSink::supports_video_resolution(int width, int height) const {
    if (width <= 0 || height <= 0) return false;
    return width <= 3840 && height <= 2160;
}

void MediaCodecMediaSink::set_audio_target_ms(int ms) {
    audio_target_ms_.store(clamp_audio_target_ms(ms), std::memory_order_release);
}

void MediaCodecMediaSink::set_feed_epoch(uint64_t epoch) {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    policy_.set_feed_epoch(epoch);
}

void MediaCodecMediaSink::set_background(bool bg) {
    if (bg) {
        // Set before taking codec_mutex_: a feed thread holding it polls this to abort its retries.
        background_.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> codec_lock(codec_mutex_);
            stop_decoder_locked();
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            policy_.set_background(true);
            policy_.note_decoder_unconfigured();
        }
        std::lock_guard<std::mutex> audio_lock(audio_mutex_);
        // Stop and close AAudio on background so Android releases the MMAP hardware fast-track.
        aaudio_.on_background();
        if (audio_dev_ != 0) {
            SDL_PauseAudioDevice(audio_dev_, 1);
            SDL_ClearQueuedAudio(audio_dev_);
        }
        audio_paused_ = true;
        audio_fade_pending_ = true;
    } else {
        {
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            policy_.set_background(false);
        }
        background_.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> audio_lock(audio_mutex_);
        // Stay paused: audio_packet() unpauses once the prefill threshold is queued.
        if (audio_dev_ != 0) {
            SDL_PauseAudioDevice(audio_dev_, 1);
            SDL_ClearQueuedAudio(audio_dev_);
        }
        audio_paused_ = true;
        audio_fade_pending_ = true;
    }
}

void MediaCodecMediaSink::set_display_area(int x, int y, int w, int h) {
    jni::set_video_visible(true);
    jni::set_video_rect(x, y, w, h);
}

void MediaCodecMediaSink::set_aspect_ratio(int mode) {
    const int clamped = (mode == static_cast<int>(VideoAspectMode::Stretch)) ? 1 : 0;
    jni::set_video_aspect_mode(clamped);
}

void MediaCodecMediaSink::set_upscaling_config(int mode, int sharpness_pct) {
    const int clamped_mode = clamp_android_upscaling_mode(mode);
    const int clamped_sharpness = clamp_android_sharpness_pct(sharpness_pct);
    jni::set_video_upscaling(clamped_mode, clamped_sharpness);
}

bool MediaCodecMediaSink::take_pip_failure() { return pip_failed_.exchange(false, std::memory_order_acq_rel); }

bool MediaCodecMediaSink::take_keyframe_request() {
    if (output_error_.exchange(false, std::memory_order_acq_rel)) {
        std::lock_guard<std::mutex> lock(codec_mutex_);
        handle_decoder_error_locked("dequeueOutputBuffer");
    }
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return policy_.take_keyframe_request();
}

bool MediaCodecMediaSink::failed() const { return failed_.load(std::memory_order_acquire); }

uint64_t MediaCodecMediaSink::fed() const {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return policy_.video_fed();
}

uint64_t MediaCodecMediaSink::errors() const {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return policy_.video_errors();
}

uint64_t MediaCodecMediaSink::audio_feed_errors() const {
    return audio_feed_errors_.load(std::memory_order_acquire);
}

uint64_t MediaCodecMediaSink::audio_dropped() const { return audio_dropped_.load(std::memory_order_acquire); }

uint64_t MediaCodecMediaSink::audio_decoded() const { return audio_.decoded(); }

uint64_t MediaCodecMediaSink::audio_concealed() const { return audio_.concealed(); }

uint64_t MediaCodecMediaSink::audio_decode_errors() const { return audio_.errors(); }

double MediaCodecMediaSink::audio_feed_rate() const {
    const int64_t start = audio_start_us_.load(std::memory_order_acquire);
    if (start <= 0) return 0.0;
    const double elapsed = static_cast<double>(steady_now_us() - start) / 1000000.0;
    if (elapsed <= 0.1) return 0.0;
    return static_cast<double>(audio_fed_samples_.load(std::memory_order_acquire)) / elapsed;
}

void MediaCodecMediaSink::record_audio_buffer_bytes(uint32_t bytes) {
    std::lock_guard<std::mutex> lock(buffer_range_mutex_);
    buffer_min_bytes_ = std::min(buffer_min_bytes_, static_cast<unsigned>(bytes));
    buffer_max_bytes_ = std::max(buffer_max_bytes_, static_cast<unsigned>(bytes));
}

std::pair<unsigned, unsigned> MediaCodecMediaSink::take_buffer_range() {
    std::lock_guard<std::mutex> lock(buffer_range_mutex_);
    const auto range = std::make_pair(buffer_min_bytes_, buffer_max_bytes_);
    buffer_min_bytes_ = ~0u;
    buffer_max_bytes_ = 0u;
    return range;
}

std::string MediaCodecMediaSink::video_backend() const { return "mediacodec"; }

void MediaCodecMediaSink::close() {
    {
        std::lock_guard<std::mutex> lock(codec_mutex_);
        stop_decoder_locked();
    }
    {
        std::lock_guard<std::mutex> lock(audio_mutex_);
        aaudio_.close();
        close_audio_locked();
    }
    audio_.reset();
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        const bool surf = policy_.surface_ready();
        policy_.reset();
        policy_.set_surface_ready(surf);
    }
    background_.store(false, std::memory_order_release);
    failed_.store(false, std::memory_order_release);
    pip_failed_.store(false, std::memory_order_release);
    video_flowing_.store(false, std::memory_order_release);
    audio_feed_errors_.store(0, std::memory_order_release);
    audio_dropped_.store(0, std::memory_order_release);
    audio_fed_samples_.store(0, std::memory_order_release);
    audio_start_us_.store(0, std::memory_order_release);
    video_feed_timing_.reset();
    audio_feed_timing_.reset();
    audio_buffer_query_timing_.reset();
    take_buffer_range();
    jni::set_video_visible(false);
    jni::set_video_rect(0, 0, 0, 0);
}

void MediaCodecMediaSink::set_wake_callback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(wake_mutex_);
    wake_ = std::move(cb);
}

bool MediaCodecMediaSink::video_flowing() const { return video_flowing_.load(std::memory_order_acquire); }

void MediaCodecMediaSink::notify_wake() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(wake_mutex_);
        cb = wake_;
    }
    if (cb) cb();
}

void MediaCodecMediaSink::stop_decoder_locked() {
    stop_output_.store(true, std::memory_order_release);
    if (output_thread_.joinable()) output_thread_.join();
    if (codec_) {
        AMediaCodec_stop(codec_);
        AMediaCodec_delete(codec_);
        codec_ = nullptr;
    }
    configured_surface_gen_ = 0;
    output_error_.store(false, std::memory_order_release);
    video_flowing_.store(false, std::memory_order_release);
}

bool MediaCodecMediaSink::configure_decoder_locked(const H264Csd &csd) {
    stop_decoder_locked();
    uint64_t surface_gen = 0;
    ANativeWindow *window = jni::acquire_video_window(&surface_gen);
    if (!window) {
        LOGW("video", "MediaCodec configure deferred: video surface unavailable");
        return false;
    }

    std::vector<MediaCodecConfigureAttempt> attempts;
    {
        std::lock_guard<std::mutex> policy_lock(policy_mutex_);
        attempts = policy_.configure_attempts(api_level_);
    }
    AMediaCodec *started_codec = nullptr;
    const char *started_tier = nullptr;
    bool started_low_latency = false;
    bool low_latency_failed_this_call = false;

    for (const auto &attempt : attempts) {
        // Recreate a fresh AMediaCodec per tier: a failed configure can leave a codec in Error state.
        AMediaCodec *codec = AMediaCodec_createDecoderByType("video/avc");
        if (!codec) {
            LOGE("video", "AMediaCodec_createDecoderByType(video/avc) failed on tier %s", attempt.label);
            break;
        }

        AMediaFormat *fmt = AMediaFormat_new();
        if (!fmt) {
            LOGE("video", "AMediaFormat_new failed on tier %s", attempt.label);
            AMediaCodec_delete(codec);
            break;
        }
        AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, "video/avc");
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, video_width_);
        AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, video_height_);
        if (attempt.set_max_input_size) {
            AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_MAX_INPUT_SIZE,
                                  std::max(video_width_ * video_height_, 1024 * 1024));
        }
        if (csd.valid()) {
            AMediaFormat_setBuffer(fmt, "csd-0", csd.sps.data(), csd.sps.size());
            AMediaFormat_setBuffer(fmt, "csd-1", csd.pps.data(), csd.pps.size());
        }
        if (attempt.set_low_latency) {
            AMediaFormat_setInt32(fmt, kMediaCodecKeyLowLatency, 1);
        }

        const media_status_t cfg_status = AMediaCodec_configure(codec, fmt, window, nullptr, 0);
        AMediaFormat_delete(fmt);
        if (cfg_status != AMEDIA_OK) {
            if (attempt.set_low_latency) {
                low_latency_failed_this_call = true;
                LOGW("video",
                     "AMediaCodec_configure tier=%s failed (%d) for %dx%d; retrying without low-latency",
                     attempt.label, static_cast<int>(cfg_status), video_width_, video_height_);
            } else {
                LOGW("video", "AMediaCodec_configure tier=%s failed (%d) for %dx%d", attempt.label,
                     static_cast<int>(cfg_status), video_width_, video_height_);
            }
            AMediaCodec_delete(codec);
            continue;
        }

        const media_status_t start_status = AMediaCodec_start(codec);
        if (start_status != AMEDIA_OK) {
            if (attempt.set_low_latency) {
                low_latency_failed_this_call = true;
                LOGW("video",
                     "AMediaCodec_start tier=%s failed (%d); retrying without low-latency",
                     attempt.label, static_cast<int>(start_status));
            } else {
                LOGW("video", "AMediaCodec_start tier=%s failed (%d)", attempt.label,
                     static_cast<int>(start_status));
            }
            AMediaCodec_delete(codec);
            continue;
        }

        started_codec = codec;
        started_tier = attempt.label;
        started_low_latency = attempt.set_low_latency;
        break;
    }

    ANativeWindow_release(window);
    if (!started_codec) {
        {
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            policy_.note_low_latency_configure_outcome(api_level_, false, false,
                                                       low_latency_failed_this_call);
        }
        LOGE("video", "All AMediaCodec configure tiers failed for %dx%d", video_width_, video_height_);
        return false;
    }

    LowLatencyDecodeStatus ll_status = LowLatencyDecodeStatus::SkippedApiTooLow;
    {
        std::lock_guard<std::mutex> policy_lock(policy_mutex_);
        ll_status = policy_.note_low_latency_configure_outcome(api_level_, true, started_low_latency,
                                                              low_latency_failed_this_call);
    }

    codec_ = started_codec;
    configured_surface_gen_ = surface_gen;
    output_error_.store(false, std::memory_order_release);
    stop_output_.store(false, std::memory_order_release);
    output_thread_ = std::thread([this, started_codec] { output_loop(started_codec); });
    LOGI("video", "AMediaCodec H.264 decoder started (%dx%d@%d, api=%d, tier=%s, low_latency=%s)",
         video_width_, video_height_, video_fps_, api_level_,
         started_tier ? started_tier : "unknown", low_latency_status_name(ll_status));
    return true;
}

void MediaCodecMediaSink::output_loop(AMediaCodec *codec) {
    while (!stop_output_.load(std::memory_order_acquire)) {
        AMediaCodecBufferInfo info{};
        const ssize_t idx = AMediaCodec_dequeueOutputBuffer(codec, &info, kDequeueOutputTimeoutUs);
        if (idx >= 0) {
            const bool render = info.size > 0;
            AMediaCodec_releaseOutputBuffer(codec, static_cast<size_t>(idx), render);
            if (render && !video_flowing_.exchange(true, std::memory_order_acq_rel)) {
                std::lock_guard<std::mutex> policy_lock(policy_mutex_);
                policy_.note_video_success();
            }
        } else if (idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            AMediaFormat *out_fmt = AMediaCodec_getOutputFormat(codec);
            if (out_fmt) {
                int32_t w = 0, h = 0;
                AMediaFormat_getInt32(out_fmt, AMEDIAFORMAT_KEY_WIDTH, &w);
                AMediaFormat_getInt32(out_fmt, AMEDIAFORMAT_KEY_HEIGHT, &h);
                int32_t crop_l = 0, crop_t = 0, crop_r = 0, crop_b = 0;
                bool has_crop = false;
                if (const FormatGetRectFn get_rect = load_format_get_rect_fn(api_level_)) {
                    has_crop = get_rect(out_fmt, "crop", &crop_l, &crop_t, &crop_r, &crop_b);
                }
                if (!has_crop) {
                    has_crop = AMediaFormat_getInt32(out_fmt, "crop-left", &crop_l) &&
                               AMediaFormat_getInt32(out_fmt, "crop-top", &crop_t) &&
                               AMediaFormat_getInt32(out_fmt, "crop-right", &crop_r) &&
                               AMediaFormat_getInt32(out_fmt, "crop-bottom", &crop_b);
                }
                if (has_crop && crop_r >= crop_l && crop_b >= crop_t) {
                    w = crop_r - crop_l + 1;
                    h = crop_b - crop_t + 1;
                }
                LOGI("video", "AMediaCodec output format: %dx%d", w, h);
                if (w > 0 && h > 0) {
                    jni::set_video_source_size(w, h);
                }
                AMediaFormat_delete(out_fmt);
            }
        } else if (idx == AMEDIACODEC_INFO_TRY_AGAIN_LATER || idx == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) {
            continue;
        } else {
            if (!stop_output_.load(std::memory_order_acquire)) {
                LOGW("video", "AMediaCodec_dequeueOutputBuffer error %zd", idx);
                video_flowing_.store(false, std::memory_order_release);
                output_error_.store(true, std::memory_order_release);
            }
            break;
        }
    }
}

void MediaCodecMediaSink::handle_decoder_error_locked(const char *where) {
    LOGW("video", "MediaCodec error in %s; resetting decoder", where);
    stop_decoder_locked();
    bool now_fatal = false;
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        if (!policy_.note_decoder_error()) now_fatal = true;
    }
    if (now_fatal) {
        failed_.store(true, std::memory_order_release);
        notify_wake();
    }
}

bool MediaCodecMediaSink::video_frame(const std::byte *data, size_t size, bool keyframe, uint32_t rtp_ts,
                                      uint64_t feed_epoch) {
    if (!data || size == 0 || failed_.load(std::memory_order_acquire)) return false;

    if (output_error_.exchange(false, std::memory_order_acq_rel)) {
        std::lock_guard<std::mutex> lock(codec_mutex_);
        handle_decoder_error_locked("dequeueOutputBuffer");
        if (failed_.load(std::memory_order_acquire)) return false;
    }

    const auto *bytes = reinterpret_cast<const uint8_t *>(data);
    const H264Csd frame_csd = extract_h264_csd(bytes, size);
    const bool is_idr = keyframe || annex_b_has_idr(bytes, size);

    MediaCodecVideoOffer offer;
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        offer = policy_.offer_video(feed_epoch, is_idr, rtp_ts, frame_csd);
    }
    if (offer.decision != MediaCodecVideoDecision::Accept &&
        offer.decision != MediaCodecVideoDecision::NeedConfigure) {
        return false;
    }

    return timed_debug_call(video_feed_timing_, [&]() -> bool {
        std::lock_guard<std::mutex> lock(codec_mutex_);
        if (output_error_.exchange(false, std::memory_order_acq_rel)) {
            handle_decoder_error_locked("dequeueOutputBuffer");
            return false;
        }
        if (offer.decision == MediaCodecVideoDecision::NeedConfigure) {
            if (!configure_decoder_locked(frame_csd)) {
                handle_decoder_error_locked("configure");
                return false;
            }
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            policy_.note_decoder_configured(frame_csd);
        } else if (!codec_) {
            return false;
        }

        ssize_t in_idx = AMediaCodec_dequeueInputBuffer(codec_, kDequeueInputTimeoutUs);
        DequeueInputResult dequeue =
            classify_dequeue_input_result(in_idx, AMEDIACODEC_INFO_TRY_AGAIN_LATER);
        // Background or a stale epoch aborts the feed without counting a drop or arming a keyframe request.
        const auto feed_aborted = [&]() {
            if (background_.load(std::memory_order_acquire)) return true;
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            return policy_.background() || !policy_.feed_epoch_current(feed_epoch);
        };
        bool aborted = false;
        for (int retry = 0; dequeue == DequeueInputResult::TryAgainLater && retry < kDequeueInputRetryAttempts;
             ++retry) {
            if (feed_aborted()) {
                aborted = true;
                break;
            }
            in_idx = AMediaCodec_dequeueInputBuffer(codec_, kDequeueInputRetryTimeoutUs);
            dequeue = classify_dequeue_input_result(in_idx, AMEDIACODEC_INFO_TRY_AGAIN_LATER);
        }
        if (aborted) return false;
        if (dequeue == DequeueInputResult::BufferReady && feed_aborted()) {
            // Hand the unused input buffer back empty; the decoder is about to be stopped or re-armed.
            AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(in_idx), 0, 0,
                                         static_cast<uint64_t>(offer.pts_us), 0);
            return false;
        }
        if (dequeue == DequeueInputResult::TryAgainLater) {
            uint64_t drops = 0;
            {
                std::lock_guard<std::mutex> policy_lock(policy_mutex_);
                policy_.note_video_input_dropped();
                drops = policy_.video_dropped_input();
            }
            if (drops <= 5 || (drops % 60) == 0) {
                LOGW("video",
                     "MediaCodec input full (TRY_AGAIN_LATER); dropped frame and requested keyframe (drops=%llu)",
                     static_cast<unsigned long long>(drops));
            }
            return false;
        }
        if (dequeue == DequeueInputResult::Error) {
            LOGW("video", "AMediaCodec_dequeueInputBuffer error %zd", in_idx);
            handle_decoder_error_locked("dequeueInputBuffer");
            return false;
        }

        size_t buf_size = 0;
        uint8_t *buf = AMediaCodec_getInputBuffer(codec_, static_cast<size_t>(in_idx), &buf_size);
        if (!buf || buf_size < size) {
            AMediaCodec_queueInputBuffer(codec_, static_cast<size_t>(in_idx), 0, 0,
                                         static_cast<uint64_t>(offer.pts_us), 0);
            {
                std::lock_guard<std::mutex> policy_lock(policy_mutex_);
                policy_.note_video_input_dropped();
            }
            LOGW("video", "MediaCodec input buffer too small (%zu < %zu); requested keyframe", buf_size, size);
            return false;
        }
        std::memcpy(buf, bytes, size);
        const uint32_t flags = is_idr ? kMediaCodecFlagKeyFrame : 0u;
        const media_status_t st = AMediaCodec_queueInputBuffer(
            codec_, static_cast<size_t>(in_idx), 0, size, static_cast<uint64_t>(offer.pts_us), flags);
        if (st != AMEDIA_OK) {
            handle_decoder_error_locked("queueInputBuffer");
            return false;
        }
        {
            std::lock_guard<std::mutex> policy_lock(policy_mutex_);
            if (!policy_.background() && policy_.feed_epoch_current(feed_epoch)) {
                policy_.note_video_fed(is_idr);
            }
        }
        return true;
    });
}

bool MediaCodecMediaSink::ensure_audio_open_locked() {
    if (audio_dev_ != 0) return true;
    if (!audio_subsystem_init_ && (SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            LOGW("audio", "SDL_INIT_AUDIO failed: %s", SDL_GetError());
            return false;
        }
        audio_subsystem_init_ = true;
    }
    SDL_AudioSpec want{};
    want.freq = ports::AudioDecoderPort::kSampleRate;
    want.format = AUDIO_S16SYS;
    want.channels = ports::AudioDecoderPort::kChannels;
    want.samples = 480;  // 10 ms at 48 kHz
    SDL_AudioSpec have{};
    audio_dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
    if (audio_dev_ == 0) {
        LOGW("audio", "SDL_OpenAudioDevice failed: %s", SDL_GetError());
        return false;
    }
    // SDL opens devices paused; audio_packet() unpauses after the prefill threshold is queued.
    audio_paused_ = true;
    audio_fade_pending_ = true;
    audio_device_buffer_bytes_ = have.size;
    // Reserve one 20 ms 48 kHz stereo frame so fade-ins never allocate on the audio worker thread.
    const size_t min_fade_samples =
        static_cast<size_t>(ports::AudioDecoderPort::kSampleRate / 50) *
        static_cast<size_t>(ports::AudioDecoderPort::kChannels);
    if (audio_fade_buf_.capacity() < min_fade_samples) audio_fade_buf_.reserve(min_fade_samples);
    LOGI("audio", "Android SDL audio opened (%d Hz, %d ch, samples=%u, buf=%u B, driver=%s)", have.freq,
         static_cast<int>(have.channels), static_cast<unsigned>(have.samples), static_cast<unsigned>(have.size),
         SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?");
    return true;
}

void MediaCodecMediaSink::close_audio_locked() {
    if (audio_dev_ != 0) {
        SDL_PauseAudioDevice(audio_dev_, 1);
        SDL_ClearQueuedAudio(audio_dev_);
        SDL_CloseAudioDevice(audio_dev_);
        audio_dev_ = 0;
    }
    audio_device_buffer_bytes_ = 0;
    audio_fade_buf_.clear();
    if (audio_subsystem_init_) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        audio_subsystem_init_ = false;
    }
}

void MediaCodecMediaSink::on_audio_device_removed(uint32_t device_id) {
    if (device_id == 0) return;
    std::lock_guard<std::mutex> lock(audio_mutex_);
    if (audio_dev_ != 0 && static_cast<uint32_t>(audio_dev_) == device_id) {
        LOGW("audio", "Android audio device %u removed; reopening on next packet", device_id);
        close_audio_locked();
        // policy_mutex_ is a leaf lock (never takes audio_mutex_ or codec_mutex_).
        std::lock_guard<std::mutex> policy_lock(policy_mutex_);
        policy_.reset_audio_drop_streak();
    }
}

bool MediaCodecMediaSink::audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts, uint64_t feed_epoch) {
    if (!data || size == 0) return false;
    bool need_audio_reset = false;
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        if (!policy_.feed_epoch_current(feed_epoch) || policy_.background()) return false;
        need_audio_reset = policy_.take_audio_reset_pending();
    }

    return timed_debug_call(audio_feed_timing_, [&]() -> bool {
        if (need_audio_reset) {
            {
                std::lock_guard<std::mutex> lock(audio_mutex_);
                aaudio_.reset_stream();
                if (audio_dev_ != 0) {
                    SDL_PauseAudioDevice(audio_dev_, 1);
                    SDL_ClearQueuedAudio(audio_dev_);
                }
                audio_paused_ = true;
                audio_fade_pending_ = true;
            }
            audio_.reset();
        }
        bool queued_any = false;
        audio_.decode(data, size, rtp_ts, [&](const int16_t *pcm, int samples_per_channel) {
            if (!pcm || samples_per_channel <= 0) return;
            std::lock_guard<std::mutex> lock(audio_mutex_);
            // set_background(true) sets this before pausing; re-check here so a late packet cannot unpause.
            if (background_.load(std::memory_order_acquire)) return;
            const int target_ms = audio_target_ms_.load(std::memory_order_acquire);
            const int64_t now_ms = steady_now_us() / 1000;

            if (aaudio_.eligible() && audio_dev_ == 0) {
                {
                    // policy_mutex_ is a leaf lock (never takes audio_mutex_ or codec_mutex_).
                    std::lock_guard<std::mutex> policy_lock(policy_mutex_);
                    if (!policy_.feed_epoch_current(feed_epoch) || policy_.background()) return;
                }
                const AAudioPushOutcome outcome = aaudio_.push_pcm(
                    pcm, samples_per_channel, target_ms, now_ms, &audio_buffer_query_timing_);
                if (outcome.status == AAudioPushOutcome::Status::Pushed) {
                    if (outcome.frames_dropped > 0) {
                        audio_dropped_.fetch_add(outcome.frames_dropped, std::memory_order_relaxed);
                    }
                    if (outcome.has_buffer_sample) {
                        record_audio_buffer_bytes(outcome.total_queued_bytes);
                    }
                    if (outcome.frames_pushed > 0) {
                        int64_t expected = 0;
                        audio_start_us_.compare_exchange_strong(expected, steady_now_us(),
                                                                std::memory_order_acq_rel);
                        audio_fed_samples_.fetch_add(outcome.frames_pushed, std::memory_order_relaxed);
                        queued_any = true;
                    }
                    return;
                }
                if (outcome.status == AAudioPushOutcome::Status::BackoffSkip) {
                    if (outcome.frames_dropped > 0) {
                        audio_dropped_.fetch_add(outcome.frames_dropped, std::memory_order_relaxed);
                    }
                    return;
                }
                if (outcome.status == AAudioPushOutcome::Status::Error) {
                    audio_feed_errors_.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                // Status::FallbackToSdl falls through transparently to the SDL2 audio path.
            }

            if (!ensure_audio_open_locked()) {
                audio_feed_errors_.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            const uint32_t queued = static_cast<uint32_t>(timed_debug_call(
                audio_buffer_query_timing_, [&] { return SDL_GetQueuedAudioSize(audio_dev_); }));
            AudioQueueDecision decision = AudioQueueDecision::Queue;
            {
                // policy_mutex_ is a leaf lock (never takes audio_mutex_ or codec_mutex_).
                std::lock_guard<std::mutex> policy_lock(policy_mutex_);
                if (!policy_.feed_epoch_current(feed_epoch) || policy_.background()) return;
                decision = policy_.classify_audio_queue_step(
                    queued, target_ms, now_ms, ports::AudioDecoderPort::kSampleRate,
                    ports::AudioDecoderPort::kChannels, audio_device_buffer_bytes_);
            }
            record_audio_buffer_bytes(queued + audio_device_buffer_bytes_);
            const AudioQueueRecoveryAction action = audio_queue_recovery_action(decision, audio_paused_);
            if (!action.queue_packet) {
                audio_dropped_.fetch_add(static_cast<uint64_t>(samples_per_channel), std::memory_order_relaxed);
                if (action.arm_fade_in) audio_fade_pending_ = true;
                return;
            }
            if (action.clear_queue) {
                if (action.pause_device) SDL_PauseAudioDevice(audio_dev_, 1);
                audio_paused_ = action.next_paused;
                SDL_ClearQueuedAudio(audio_dev_);
                audio_dropped_.fetch_add(
                    queued / (static_cast<uint32_t>(ports::AudioDecoderPort::kChannels) * 2u),
                    std::memory_order_relaxed);
                if (action.arm_fade_in) audio_fade_pending_ = true;
            }
            const uint32_t effective_queued = action.clear_queue ? 0u : queued;
            const int shed_frames =
                audio_paused_
                    ? 0
                    : audio_drift_shed_frames(effective_queued, samples_per_channel, target_ms,
                                              ports::AudioDecoderPort::kSampleRate,
                                              ports::AudioDecoderPort::kChannels,
                                              audio_device_buffer_bytes_);
            int out_frames = samples_per_channel;
            const int16_t *queue_pcm = pcm;
            if (shed_frames > 0 && shed_frames < samples_per_channel) {
                out_frames = samples_per_channel - shed_frames;
                const size_t out_samples = static_cast<size_t>(out_frames) *
                                           static_cast<size_t>(ports::AudioDecoderPort::kChannels);
                audio_fade_buf_.resize(out_samples);
                out_frames = decimate_pcm_linear(pcm, samples_per_channel,
                                                 ports::AudioDecoderPort::kChannels, out_frames,
                                                 audio_fade_buf_.data());
                if (audio_fade_pending_) {
                    apply_pcm_fade_in(audio_fade_buf_.data(), out_frames,
                                      ports::AudioDecoderPort::kChannels);
                }
                queue_pcm = audio_fade_buf_.data();
            } else if (audio_fade_pending_) {
                const size_t sample_count = static_cast<size_t>(samples_per_channel) *
                                            static_cast<size_t>(ports::AudioDecoderPort::kChannels);
                audio_fade_buf_.assign(pcm, pcm + sample_count);
                apply_pcm_fade_in(audio_fade_buf_.data(), samples_per_channel,
                                  ports::AudioDecoderPort::kChannels);
                queue_pcm = audio_fade_buf_.data();
            }
            const Uint32 out_bytes = static_cast<Uint32>(out_frames * ports::AudioDecoderPort::kChannels *
                                                         static_cast<int>(sizeof(int16_t)));
            if (SDL_QueueAudio(audio_dev_, queue_pcm, out_bytes) != 0) {
                audio_feed_errors_.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            audio_fade_pending_ = false;
            if (audio_paused_ && !background_.load(std::memory_order_acquire) &&
                audio_prefill_reached(static_cast<uint32_t>(SDL_GetQueuedAudioSize(audio_dev_)), target_ms,
                                      ports::AudioDecoderPort::kSampleRate,
                                      ports::AudioDecoderPort::kChannels, audio_device_buffer_bytes_)) {
                SDL_PauseAudioDevice(audio_dev_, 0);
                audio_paused_ = false;
            }
            int64_t expected = 0;
            audio_start_us_.compare_exchange_strong(expected, steady_now_us(), std::memory_order_acq_rel);
            audio_fed_samples_.fetch_add(static_cast<uint64_t>(out_frames), std::memory_order_relaxed);
            queued_any = true;
        });
        return queued_any;
    });
}

FeedTimingStats MediaCodecMediaSink::video_feed_timing() const { return video_feed_timing_.snapshot(); }

FeedTimingStats MediaCodecMediaSink::audio_feed_timing() const { return audio_feed_timing_.snapshot(); }

FeedTimingStats MediaCodecMediaSink::audio_buffer_query_timing() const {
    return audio_buffer_query_timing_.snapshot();
}

}  // namespace xs::android

#endif  // defined(__ANDROID__)
