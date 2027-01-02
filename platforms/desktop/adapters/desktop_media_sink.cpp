#include "adapters/desktop_media_sink.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "ports/log_port.hpp"

namespace xs::desktop {

namespace {

int64_t monotonic_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

DesktopMediaSink::DesktopMediaSink(ports::AudioDecoderPort &audio_decoder)
    : audio_(audio_decoder) {}

DesktopMediaSink::~DesktopMediaSink() {
    {
        std::lock_guard<std::mutex> lock(wake_mutex_);
        wake_cb_ = nullptr;
    }
    {
        std::lock_guard<std::mutex> lock(frame_ready_mutex_);
        frame_ready_cb_ = nullptr;
    }
    close();
}

void DesktopMediaSink::set_feed_epoch(uint64_t epoch) {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    policy_.set_feed_epoch(epoch);
}

void DesktopMediaSink::set_video_info(int width, int height, int fps) {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    policy_.set_video_info(width, height, fps);
}

bool DesktopMediaSink::supports_video_resolution(int width, int height) const {
    return width > 0 && height > 0 && width <= 3840 && height <= 2160;
}

void DesktopMediaSink::set_audio_target_ms(int ms) {
    audio_target_ms_.store(clamp_desktop_audio_target_ms(ms), std::memory_order_release);
}

void DesktopMediaSink::set_aspect_ratio(int mode) {
    aspect_mode_.store(mode == static_cast<int>(DesktopAspectMode::Stretch) ? 1 : 0,
                       std::memory_order_release);
}

void DesktopMediaSink::set_video_upscaling(int mode, int sharpness_pct) {
    decoder_.set_upscaling(mode, sharpness_pct);
}

void DesktopMediaSink::set_display_area(int x, int y, int w, int h) {
    // Desktop composites video directly into SDL via Ui::set_video_underlay_hook() using
    // the exact PiP or full logical rect during App::draw().
    (void)x;
    (void)y;
    (void)w;
    (void)h;
}

void DesktopMediaSink::set_background(bool bg) {
    background_.store(bg, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        policy_.set_background(bg);
    }
    if (bg) {
        {
            std::lock_guard<std::mutex> vlock(video_mutex_);
            decoder_.flush();
        }
        {
            std::lock_guard<std::mutex> alock(audio_mutex_);
            if (audio_dev_ != 0) {
                SDL_PauseAudioDevice(audio_dev_, 1);
                SDL_LockAudioDevice(audio_dev_);
                audio_engine_.reset();
                SDL_UnlockAudioDevice(audio_dev_);
            }
        }
    }
}

bool DesktopMediaSink::video_frame(const std::byte *data, size_t size, bool keyframe,
                                   uint32_t rtp_ts, uint64_t feed_epoch) {
    if (!data || size == 0 || failed_.load(std::memory_order_acquire)) return false;
    if (background_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(policy_mutex_);
        const auto au = inspect_desktop_h264(reinterpret_cast<const uint8_t *>(data), size);
        (void)policy_.offer_video(feed_epoch, keyframe, rtp_ts, au);
        return false;
    }

    const auto *bytes = reinterpret_cast<const uint8_t *>(data);
    const DesktopH264AccessUnit au = inspect_desktop_h264(bytes, size);

    bool wake_needed = false;
    bool frame_published = false;
    bool accepted = false;

    {
        std::lock_guard<std::mutex> vlock(video_mutex_);
        DesktopVideoOffer offer;
        bool force_sw = false;
        {
            std::lock_guard<std::mutex> plock(policy_mutex_);
            offer = policy_.offer_video(feed_epoch, keyframe, rtp_ts, au);
            force_sw = policy_.sw_fallback_used();
        }
        if (offer.decision != DesktopVideoDecision::Accept) {
            return false;
        }

        if (!decoder_.is_open()) {
            if (!decoder_.open(force_sw)) {
                std::lock_guard<std::mutex> plock(policy_mutex_);
                if (!policy_.note_decoder_error()) {
                    failed_.store(true, std::memory_order_release);
                    wake_needed = true;
                }
                goto finish;
            }
        }

        FfmpegVideoDecoder::DecodeResult dec = timed_debug_call(video_timing_, [&] {
            return decoder_.decode(bytes, size, offer.pts_us, keyframe || au.has_idr);
        });

        if (dec.hw_failed) {
            const VideoDecodeBackend cur_backend = decoder_.active_backend();
            bool do_sw_fallback = false;
            {
                std::lock_guard<std::mutex> plock(policy_mutex_);
                do_sw_fallback = policy_.request_software_fallback(cur_backend);
            }
            if (do_sw_fallback) {
                if (decoder_.reopen_software()) {
                    // If this access unit already contains SPS+PPS+IDR, decode it immediately
                    // on the newly opened software decoder for seamless zero-drop recovery.
                    if ((keyframe || au.has_idr) && au.valid_csd()) {
                        dec = decoder_.decode(bytes, size, offer.pts_us, true);
                    } else {
                        goto finish;
                    }
                } else {
                    std::lock_guard<std::mutex> plock(policy_mutex_);
                    if (!policy_.note_decoder_error()) {
                        failed_.store(true, std::memory_order_release);
                        wake_needed = true;
                    }
                    goto finish;
                }
            }
        }

        frame_published = dec.frame_published;
        if (dec.packet_accepted) {
            accepted = true;
            std::lock_guard<std::mutex> plock(policy_mutex_);
            if (policy_.feed_epoch_current(feed_epoch) && !policy_.background()) {
                policy_.note_video_fed(keyframe || au.has_idr, au.valid_csd());
                if (dec.frame_published) {
                    policy_.note_video_success();
                    video_flowing_.store(true, std::memory_order_release);
                }
            }
        } else {
            std::lock_guard<std::mutex> plock(policy_mutex_);
            if (!policy_.note_decoder_error()) {
                failed_.store(true, std::memory_order_release);
                wake_needed = true;
            }
        }
    }

finish:
    if (wake_needed) notify_wake();
    if (frame_published) notify_frame_ready();
    return accepted;
}

void SDLCALL DesktopMediaSink::sdl_audio_callback(void *userdata, Uint8 *stream, int len) {
    if (!stream || len <= 0) return;
    auto *engine = static_cast<DesktopAudioEngine *>(userdata);
    if (!engine) {
        std::memset(stream, 0, static_cast<size_t>(len));
        return;
    }
    const int32_t frames = len / static_cast<int>(DesktopAudioEngine::kChannels * sizeof(int16_t));
    engine->render_callback(reinterpret_cast<int16_t *>(stream), frames);
}

bool DesktopMediaSink::ensure_audio_open_locked() {
    if (audio_dev_ != 0) return true;
    // Never call SDL_InitSubSystem(SDL_INIT_AUDIO) off the main thread; main_desktop.cpp owns
    // SDL subsystem init/quit strictly on the main thread.
    if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) == 0) {
        return false;
    }
    SDL_AudioSpec want{};
    want.freq = ports::AudioDecoderPort::kSampleRate;
    want.format = AUDIO_S16SYS;
    want.channels = ports::AudioDecoderPort::kChannels;
    want.samples = 480;  // 10 ms callback period at 48 kHz
    want.callback = sdl_audio_callback;
    want.userdata = &audio_engine_;

    SDL_AudioSpec have{};
    audio_dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
    if (audio_dev_ == 0) {
        LOGW("audio", "Desktop SDL_OpenAudioDevice failed: %s", SDL_GetError());
        return false;
    }
    audio_device_buffer_bytes_ = have.size;
    audio_engine_.reset();
    SDL_PauseAudioDevice(audio_dev_, 0);
    const char *driver = SDL_GetCurrentAudioDriver();
    LOGI("audio", "Desktop audio opened (driver=%s, %d Hz, %d ch, samples=%u, buf=%u B)",
         driver ? driver : "unknown", have.freq, have.channels,
         static_cast<unsigned>(have.samples), static_cast<unsigned>(have.size));
    return true;
}

void DesktopMediaSink::close_audio_locked() {
    if (audio_dev_ != 0) {
        SDL_PauseAudioDevice(audio_dev_, 1);
        SDL_CloseAudioDevice(audio_dev_);
        audio_dev_ = 0;
    }
    audio_device_buffer_bytes_ = 0;
    audio_engine_.reset();
}

void DesktopMediaSink::on_audio_device_removed(uint32_t device_id) {
    if (device_id == 0) return;
    std::lock_guard<std::mutex> alock(audio_mutex_);
    if (audio_dev_ != 0 && static_cast<uint32_t>(audio_dev_) == device_id) {
        LOGW("audio", "Desktop audio device %u removed; reopening on next packet", device_id);
        close_audio_locked();
    }
}

bool DesktopMediaSink::audio_packet(const std::byte *data, size_t size, uint32_t rtp_ts,
                                    uint64_t feed_epoch) {
    if (!data || size == 0 || failed_.load(std::memory_order_acquire)) return false;
    bool need_reset = false;
    {
        std::lock_guard<std::mutex> plock(policy_mutex_);
        if (!policy_.feed_epoch_current(feed_epoch) || policy_.background()) return false;
        need_reset = policy_.take_audio_reset_pending();
    }
    if (need_reset) {
        {
            std::lock_guard<std::mutex> alock(audio_mutex_);
            if (audio_dev_ != 0) {
                SDL_PauseAudioDevice(audio_dev_, 1);
                SDL_LockAudioDevice(audio_dev_);
                audio_engine_.reset();
                SDL_UnlockAudioDevice(audio_dev_);
                SDL_PauseAudioDevice(audio_dev_, 0);
            }
        }
        audio_.reset();
    }

    bool fed_any = false;
    const int target_ms = audio_target_ms_.load(std::memory_order_acquire);
    audio_.decode(data, size, rtp_ts, [&](const int16_t *pcm, int samples_per_channel) {
        if (!pcm || samples_per_channel <= 0) return;
        std::lock_guard<std::mutex> alock(audio_mutex_);
        if (background_.load(std::memory_order_acquire)) return;
        if (!ensure_audio_open_locked()) {
            audio_feed_errors_.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (SDL_GetAudioDeviceStatus(audio_dev_) == SDL_AUDIO_PAUSED) {
            SDL_PauseAudioDevice(audio_dev_, 0);
        }
        const DesktopAudioPushResult push = timed_debug_call(audio_timing_, [&] {
            return audio_engine_.push_pcm(pcm, samples_per_channel, target_ms);
        });
        if (push.frames_pushed > 0) {
            fed_any = true;
            audio_frames_fed_.fetch_add(push.frames_pushed, std::memory_order_relaxed);
            const int64_t now = monotonic_ms();
            int64_t expected = 0;
            (void)audio_first_feed_ms_.compare_exchange_strong(expected, now, std::memory_order_acq_rel);
            audio_last_feed_ms_.store(now, std::memory_order_release);
        }
        const uint32_t trimmed = audio_engine_.take_trimmed_frames();
        if (push.frames_dropped > 0 || trimmed > 0) {
            audio_dropped_.fetch_add(static_cast<uint64_t>(push.frames_dropped) + trimmed,
                                     std::memory_order_relaxed);
        }
        const unsigned total_bytes =
            static_cast<unsigned>(push.queued_frames_after * DesktopAudioEngine::kChannels * sizeof(int16_t)) +
            audio_device_buffer_bytes_;
        {
            std::lock_guard<std::mutex> block(buffer_range_mutex_);
            if (!buf_have_sample_) {
                buf_min_bytes_ = total_bytes;
                buf_max_bytes_ = total_bytes;
                buf_have_sample_ = true;
            } else {
                buf_min_bytes_ = std::min(buf_min_bytes_, total_bytes);
                buf_max_bytes_ = std::max(buf_max_bytes_, total_bytes);
            }
        }
    });
    return fed_any;
}

bool DesktopMediaSink::take_keyframe_request() {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return policy_.take_keyframe_request();
}

uint64_t DesktopMediaSink::fed() const {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return policy_.video_fed();
}

uint64_t DesktopMediaSink::errors() const {
    std::lock_guard<std::mutex> lock(policy_mutex_);
    return policy_.video_errors();
}

double DesktopMediaSink::audio_feed_rate() const {
    const int64_t first = audio_first_feed_ms_.load(std::memory_order_acquire);
    const int64_t last = audio_last_feed_ms_.load(std::memory_order_acquire);
    const uint64_t frames = audio_frames_fed_.load(std::memory_order_acquire);
    if (first <= 0 || last <= first || frames == 0) return 0.0;
    const double secs = static_cast<double>(last - first) / 1000.0;
    return secs > 0.0 ? static_cast<double>(frames) / secs : 0.0;
}

std::pair<unsigned, unsigned> DesktopMediaSink::take_buffer_range() {
    std::lock_guard<std::mutex> lock(buffer_range_mutex_);
    if (!buf_have_sample_) return {0u, 0u};
    const auto out = std::make_pair(buf_min_bytes_, buf_max_bytes_);
    buf_min_bytes_ = 0;
    buf_max_bytes_ = 0;
    buf_have_sample_ = false;
    return out;
}

std::string DesktopMediaSink::video_backend() const { return decoder_.backend_name(); }

void DesktopMediaSink::close() {
    background_.store(false, std::memory_order_release);
    failed_.store(false, std::memory_order_release);
    video_flowing_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> vlock(video_mutex_);
        decoder_.close();
    }
    {
        std::lock_guard<std::mutex> alock(audio_mutex_);
        close_audio_locked();
    }
    audio_.reset();
    {
        std::lock_guard<std::mutex> plock(policy_mutex_);
        policy_.reset();
    }
    {
        std::lock_guard<std::mutex> block(buffer_range_mutex_);
        buf_min_bytes_ = 0;
        buf_max_bytes_ = 0;
        buf_have_sample_ = false;
    }
    audio_feed_errors_.store(0, std::memory_order_release);
    audio_dropped_.store(0, std::memory_order_release);
    audio_frames_fed_.store(0, std::memory_order_release);
    audio_first_feed_ms_.store(0, std::memory_order_release);
    audio_last_feed_ms_.store(0, std::memory_order_release);
    video_timing_.reset();
    audio_timing_.reset();
}

void DesktopMediaSink::set_wake_callback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(wake_mutex_);
    wake_cb_ = std::move(cb);
}

void DesktopMediaSink::set_frame_ready_callback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(frame_ready_mutex_);
    frame_ready_cb_ = std::move(cb);
}

void DesktopMediaSink::render_video(SDL_Renderer *renderer, const SDL_Rect *dst) {
    (void)decoder_.render(renderer, dst, aspect_mode_.load(std::memory_order_acquire));
}

void DesktopMediaSink::reset_render_resources() { decoder_.reset_render_resources(); }

void DesktopMediaSink::release_idle_video_frame() { decoder_.release_idle_render_frame(); }

void DesktopMediaSink::notify_wake() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(wake_mutex_);
        cb = wake_cb_;
    }
    if (cb) cb();
}

void DesktopMediaSink::notify_frame_ready() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(frame_ready_mutex_);
        cb = frame_ready_cb_;
    }
    if (cb) cb();
}

}  // namespace xs::desktop
