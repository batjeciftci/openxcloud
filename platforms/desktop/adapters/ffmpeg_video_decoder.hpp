// FFmpeg H.264 HW/SW low-latency video decoder (VAAPI -> VDPAU -> CUDA -> Software) paired with
// main-thread-only OpenGL GPU upscaling (AMD FSR 1.0 EASU+RCAS / RCAS), Linux VA-API -> OpenGL
// DMABUF/EGL zero-copy texture import, and SDL2 streaming texture fallback.
#pragma once

#include <SDL2/SDL.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "adapters/desktop_media_sink_policy.hpp"
#include "adapters/desktop_video_upscaler.hpp"
#include "adapters/desktop_video_upscaler_policy.hpp"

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

    FfmpegVideoDecoder();
    ~FfmpegVideoDecoder();

    FfmpegVideoDecoder(const FfmpegVideoDecoder &) = delete;
    FfmpegVideoDecoder &operator=(const FfmpegVideoDecoder &) = delete;

    // Opens the H.264 decoder using per-OS HW probe chain unless force_software
    // (or XC_DESKTOP_SW_DECODE=1) is set. Safe to call on the video worker thread.
    bool open(bool force_software = false);
    // Recreates the decoder strictly in CPU software mode (runtime fallback after HW error).
    bool reopen_software();
    // Flushes internal FFmpeg state without destroying the context (e.g. background resume).
    void flush();
    // Closes FFmpeg contexts and clears pending frames. Never touches GL/SDL resources.
    void close();
    void clear_frames();

    // Thread-safe live update of GPU upscaling mode (0=Off, 1=RCAS, 2=FSR 1.0) & sharpness [0..100].
    void set_upscaling(int mode, int sharpness_pct);

    bool is_open() const { return opened_.load(std::memory_order_acquire); }
    VideoDecodeBackend active_backend() const { return backend_.load(std::memory_order_acquire); }
    std::string backend_name() const { return video_decode_backend_name(active_backend()); }
    bool vaapi_zero_copy_active() const;

    // Decodes one H.264 Annex B access unit and publishes the latest frame for main-thread render.
    DecodeResult decode(const uint8_t *data, size_t size, int64_t pts_us, bool keyframe);

    // Strictly main-thread only: renders latest frame via VA-API EGL/DMABUF zero-copy or CPU
    // upload through OpenGL FSR 1.0/RCAS shader (falling back automatically to SDL_RenderCopy).
    bool render(SDL_Renderer *renderer, const SDL_Rect *dst, int aspect_mode);
    // Strictly main-thread only: destroys SDL_Texture, GL programs/FBOs, and EGL DMABUF images.
    void reset_render_resources();
    // Strictly main-thread only: releases pinned active DMABUF frame & CPU upload buffer when idle
    // (no active stream frame) without tearing down compiled GL shaders/FBOs.
    void release_idle_render_frame();

    bool has_frame() const { return has_frame_.load(std::memory_order_acquire); }

private:
    struct LinuxDmabufImporter;

    enum class DmabufState : uint8_t {
        Unknown = 0,
        Active = 1,
        FallbackCpu = 2,
    };

    bool open_backend_locked(VideoDecodeBackend target);
    void close_codec_locked();
    bool extract_frame_locked(AVFrame *src, DecodedFrame &out);
    void note_dmabuf_active();
    void note_dmabuf_cpu_fallback();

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
    std::atomic<int> upscaling_mode_{0};
    std::atomic<int> upscaling_sharpness_pct_{50};
    std::atomic<uint8_t> dmabuf_state_{static_cast<uint8_t>(DmabufState::Unknown)};
    std::atomic<uint8_t> dmabuf_log_state_{0};

    // Leaf lock shared between decoder thread (publish) and main thread (upload swap).
    // frame_seq_ is strictly monotonic across sessions so Session 2 frame 1 can never collide
    // with Session 1 uploaded_seq_; has_frame_ gates presence across clear_frames().
    std::mutex frame_mutex_;
    DecodedFrame latest_frame_;
    AVFrame *latest_dmabuf_frame_ = nullptr;
    DesktopYuvColorMode latest_dmabuf_color_mode_ = DesktopYuvColorMode::Bt709;
    std::atomic<uint32_t> frame_seq_{0};
    std::atomic<bool> has_frame_{false};

    // Strictly main-thread-only rendering state.
    DecodedFrame upload_frame_;
    uint32_t uploaded_seq_ = 0;
    uint32_t sdl_uploaded_seq_ = 0;
    AVFrame *active_dmabuf_frame_ = nullptr;
    DesktopYuvColorMode active_dmabuf_color_mode_ = DesktopYuvColorMode::Bt709;
    SDL_Texture *tex_ = nullptr;
    int tex_w_ = 0;
    int tex_h_ = 0;
    PixelLayout tex_layout_ = PixelLayout::None;
    DesktopYuvColorMode tex_color_mode_ = DesktopYuvColorMode::Bt709;
    DesktopVideoUpscaler upscaler_;
    std::unique_ptr<LinuxDmabufImporter> dmabuf_importer_;
};

}  // namespace xs::desktop
