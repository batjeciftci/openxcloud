// FFmpeg H.264 HW/SW low-latency video decoder (VAAPI -> VDPAU -> CUDA -> Software) paired with
// main-thread-only SDL2 streaming texture upload and rendering.
#pragma once

#include <SDL2/SDL.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "adapters/desktop_media_sink_policy.hpp"

struct AVBufferRef;
struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace xs::desktop {

class FfmpegVideoDecoder {
public:
    enum class PixelLayout : uint8_t {
        None = 0,
        Nv12,
        Iyuv,
    };

    struct DecodedFrame {
        int width = 0;
        int height = 0;
        PixelLayout layout = PixelLayout::None;
        DesktopYuvColorMode color_mode = DesktopYuvColorMode::Bt709;
        std::vector<uint8_t> data;
    };

    struct DecodeResult {
        bool packet_accepted = false;
        bool frame_published = false;
        bool hw_failed = false;
    };

    FfmpegVideoDecoder() = default;
    ~FfmpegVideoDecoder();

    FfmpegVideoDecoder(const FfmpegVideoDecoder &) = delete;
    FfmpegVideoDecoder &operator=(const FfmpegVideoDecoder &) = delete;

    // Opens the H.264 decoder using VAAPI -> VDPAU -> CUDA -> Software probe chain unless force_software
    // (or XC_DESKTOP_SW_DECODE=1) is set. Safe to call on the video worker thread.
    bool open(bool force_software = false);
    // Recreates the decoder strictly in CPU software mode (runtime fallback after HW error).
    bool reopen_software();
    // Flushes internal FFmpeg state without destroying the context (e.g. background resume).
    void flush();
    // Closes FFmpeg contexts and clears pending CPU frames. Never touches SDL_Texture.
    void close();
    void clear_frames();

    bool is_open() const { return opened_.load(std::memory_order_acquire); }
    VideoDecodeBackend active_backend() const { return backend_.load(std::memory_order_acquire); }
    std::string backend_name() const { return video_decode_backend_name(active_backend()); }

    // Decodes one H.264 Annex B access unit and publishes the latest frame for main-thread render.
    DecodeResult decode(const uint8_t *data, size_t size, int64_t pts_us, bool keyframe);

    // Strictly main-thread only: uploads latest frame to reusable SDL_Texture and renders it into
    // dst (logical rect for PiP) or the full logical canvas (dst == nullptr, honoring aspect_mode).
    bool render(SDL_Renderer *renderer, const SDL_Rect *dst, int aspect_mode);
    // Strictly main-thread only: destroys SDL_Texture (on SDL_RENDER_DEVICE_RESET or shutdown).
    void reset_render_resources();

    bool has_frame() const { return has_frame_.load(std::memory_order_acquire); }

private:
    bool open_backend_locked(VideoDecodeBackend target);
    void close_codec_locked();
    bool extract_frame_locked(AVFrame *src, DecodedFrame &out);

    std::mutex codec_mutex_;
    AVCodecContext *ctx_ = nullptr;
    AVBufferRef *hw_device_ctx_ = nullptr;
    AVFrame *frame_ = nullptr;
    AVFrame *sw_frame_ = nullptr;
    AVPacket *pkt_ = nullptr;
    SwsContext *sws_ctx_ = nullptr;
    int sws_src_w_ = 0;
    int sws_src_h_ = 0;
    int sws_src_fmt_ = -1;
    int hw_pix_fmt_ = -1;
    DesktopHwFailureTracker hw_failure_tracker_;
    DecodedFrame staging_frame_;

    std::atomic<bool> opened_{false};
    std::atomic<VideoDecodeBackend> backend_{VideoDecodeBackend::Software};

    // Leaf lock shared between decoder thread (publish) and main thread (upload swap).
    // frame_seq_ is strictly monotonic across sessions so Session 2 frame 1 can never collide
    // with Session 1 uploaded_seq_; has_frame_ gates presence across clear_frames().
    std::mutex frame_mutex_;
    DecodedFrame latest_frame_;
    std::atomic<uint32_t> frame_seq_{0};
    std::atomic<bool> has_frame_{false};

    // Strictly main-thread-only SDL rendering state.
    DecodedFrame upload_frame_;
    uint32_t uploaded_seq_ = 0;
    SDL_Texture *tex_ = nullptr;
    int tex_w_ = 0;
    int tex_h_ = 0;
    PixelLayout tex_layout_ = PixelLayout::None;
    DesktopYuvColorMode tex_color_mode_ = DesktopYuvColorMode::Bt709;
};

}  // namespace xs::desktop
