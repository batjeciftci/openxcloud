#include "adapters/ffmpeg_video_decoder.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "ports/log_port.hpp"

namespace xs::desktop {

namespace {

bool env_forces_software_decode() {
    const char *v = std::getenv("XC_DESKTOP_SW_DECODE");
    return v && v[0] != '\0' && std::strcmp(v, "0") != 0;
}

AVHWDeviceType to_av_hwdevice_type(VideoDecodeBackend backend) {
    switch (backend) {
        case VideoDecodeBackend::Vaapi: return AV_HWDEVICE_TYPE_VAAPI;
        case VideoDecodeBackend::Vdpau: return AV_HWDEVICE_TYPE_VDPAU;
        case VideoDecodeBackend::Cuda: return AV_HWDEVICE_TYPE_CUDA;
        case VideoDecodeBackend::D3d11va: return AV_HWDEVICE_TYPE_D3D11VA;
        case VideoDecodeBackend::Dxva2: return AV_HWDEVICE_TYPE_DXVA2;
        case VideoDecodeBackend::VideoToolbox: return AV_HWDEVICE_TYPE_VIDEOTOOLBOX;
        case VideoDecodeBackend::Software: return AV_HWDEVICE_TYPE_NONE;
    }
    return AV_HWDEVICE_TYPE_NONE;
}

AVPixelFormat select_hw_pix_fmt(AVCodecContext *ctx, const AVPixelFormat *pix_fmts) {
    const auto want = static_cast<AVPixelFormat>(reinterpret_cast<intptr_t>(ctx->opaque));
    for (const AVPixelFormat *p = pix_fmts; p && *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == want) return *p;
    }
    return AV_PIX_FMT_NONE;
}

std::string av_err_string(int errnum) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(errnum, buf, sizeof(buf));
    return std::string(buf);
}

DesktopColorSpace map_av_colorspace(AVColorSpace cs) {
    switch (cs) {
        case AVCOL_SPC_BT709: return DesktopColorSpace::Bt709;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M: return DesktopColorSpace::Bt601;
        default: return DesktopColorSpace::Unspecified;
    }
}

DesktopColorRange map_av_color_range(AVColorRange cr, int pix_fmt) {
    if (pix_fmt == AV_PIX_FMT_YUVJ420P) return DesktopColorRange::Full;
    switch (cr) {
        case AVCOL_RANGE_JPEG: return DesktopColorRange::Full;
        case AVCOL_RANGE_MPEG: return DesktopColorRange::Limited;
        default: return DesktopColorRange::Unspecified;
    }
}

SDL_YUV_CONVERSION_MODE to_sdl_yuv_mode(DesktopYuvColorMode mode) {
    switch (mode) {
        case DesktopYuvColorMode::Bt601: return SDL_YUV_CONVERSION_BT601;
        case DesktopYuvColorMode::Bt709: return SDL_YUV_CONVERSION_BT709;
        case DesktopYuvColorMode::Jpeg: return SDL_YUV_CONVERSION_JPEG;
    }
    return SDL_YUV_CONVERSION_BT709;
}

class ScopedSdlYuvMode {
public:
    explicit ScopedSdlYuvMode(SDL_YUV_CONVERSION_MODE mode)
        : prev_(SDL_GetYUVConversionMode()) {
        SDL_SetYUVConversionMode(mode);
    }
    ~ScopedSdlYuvMode() { SDL_SetYUVConversionMode(prev_); }

    ScopedSdlYuvMode(const ScopedSdlYuvMode &) = delete;
    ScopedSdlYuvMode &operator=(const ScopedSdlYuvMode &) = delete;

private:
    SDL_YUV_CONVERSION_MODE prev_;
};

}  // namespace

FfmpegVideoDecoder::~FfmpegVideoDecoder() {
    close();
    // Caller must call reset_render_resources() on the main thread before SDL_DestroyRenderer.
    if (tex_) {
        SDL_DestroyTexture(tex_);
        tex_ = nullptr;
    }
}

bool FfmpegVideoDecoder::open(bool force_software) {
    std::lock_guard<std::mutex> lock(codec_mutex_);
    if (ctx_) return true;
    const bool sw_only = force_software || env_forces_software_decode();
    for (VideoDecodeBackend candidate : desktop_decoder_probe_order(sw_only)) {
        if (open_backend_locked(candidate)) {
            LOGI("video", "FFmpeg H.264 decoder opened (backend=%s)",
                 video_decode_backend_name(candidate));
            return true;
        }
    }
    LOGE("video", "FFmpeg H.264 decoder failed to open on all backends");
    return false;
}

bool FfmpegVideoDecoder::reopen_software() {
    std::lock_guard<std::mutex> lock(codec_mutex_);
    close_codec_locked();
    if (open_backend_locked(VideoDecodeBackend::Software)) {
        LOGW("video", "FFmpeg H.264 decoder switched to software fallback (ffmpeg-sw)");
        return true;
    }
    LOGE("video", "FFmpeg H.264 software fallback open failed");
    return false;
}

void FfmpegVideoDecoder::flush() {
    std::lock_guard<std::mutex> lock(codec_mutex_);
    if (ctx_) avcodec_flush_buffers(ctx_);
}

void FfmpegVideoDecoder::close() {
    {
        std::lock_guard<std::mutex> lock(codec_mutex_);
        close_codec_locked();
    }
    clear_frames();
}

void FfmpegVideoDecoder::clear_frames() {
    std::lock_guard<std::mutex> lock(frame_mutex_);
    latest_frame_.width = 0;
    latest_frame_.height = 0;
    latest_frame_.layout = PixelLayout::None;
    latest_frame_.data.clear();
    has_frame_.store(false, std::memory_order_release);
}

bool FfmpegVideoDecoder::open_backend_locked(VideoDecodeBackend target) {
    close_codec_locked();
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!codec) {
        LOGE("video", "FFmpeg H.264 decoder (AV_CODEC_ID_H264) not found");
        return false;
    }

    AVBufferRef *hw_dev = nullptr;
    AVPixelFormat hw_fmt = AV_PIX_FMT_NONE;
    if (target != VideoDecodeBackend::Software) {
        const AVHWDeviceType hw_type = to_av_hwdevice_type(target);
        for (int i = 0;; ++i) {
            const AVCodecHWConfig *cfg = avcodec_get_hw_config(codec, i);
            if (!cfg) break;
            if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0 &&
                cfg->device_type == hw_type) {
                hw_fmt = cfg->pix_fmt;
                break;
            }
        }
        if (hw_fmt == AV_PIX_FMT_NONE) {
            LOGD("video", "FFmpeg backend %s has no H.264 HW config; skipping",
                 video_decode_backend_name(target));
            return false;
        }
        const int rc = av_hwdevice_ctx_create(&hw_dev, hw_type, nullptr, nullptr, 0);
        if (rc < 0 || !hw_dev) {
            LOGI("video", "FFmpeg backend %s unavailable (%s); trying next",
                 video_decode_backend_name(target), av_err_string(rc).c_str());
            return false;
        }
    }

    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    if (!ctx) {
        if (hw_dev) av_buffer_unref(&hw_dev);
        return false;
    }
    ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx->flags2 |= AV_CODEC_FLAG2_FAST;
    if (target == VideoDecodeBackend::Software) {
        const unsigned hw_threads = std::thread::hardware_concurrency();
        ctx->thread_type = FF_THREAD_SLICE;
        ctx->thread_count = static_cast<int>(std::clamp(hw_threads == 0 ? 2u : hw_threads, 1u, 4u));
    } else {
        ctx->thread_count = 1;
        ctx->hw_device_ctx = av_buffer_ref(hw_dev);
        if (!ctx->hw_device_ctx) {
            avcodec_free_context(&ctx);
            av_buffer_unref(&hw_dev);
            return false;
        }
        ctx->opaque = reinterpret_cast<void *>(static_cast<intptr_t>(hw_fmt));
        ctx->get_format = select_hw_pix_fmt;
    }

    const int open_rc = avcodec_open2(ctx, codec, nullptr);
    if (open_rc < 0) {
        LOGW("video", "avcodec_open2 failed for %s: %s",
             video_decode_backend_name(target), av_err_string(open_rc).c_str());
        avcodec_free_context(&ctx);
        if (hw_dev) av_buffer_unref(&hw_dev);
        return false;
    }

    AVFrame *frame = av_frame_alloc();
    AVFrame *sw_frame = av_frame_alloc();
    AVPacket *pkt = av_packet_alloc();
    if (!frame || !sw_frame || !pkt) {
        if (frame) av_frame_free(&frame);
        if (sw_frame) av_frame_free(&sw_frame);
        if (pkt) av_packet_free(&pkt);
        avcodec_free_context(&ctx);
        if (hw_dev) av_buffer_unref(&hw_dev);
        return false;
    }

    ctx_ = ctx;
    hw_device_ctx_ = hw_dev;
    hw_pix_fmt_ = static_cast<int>(hw_fmt);
    frame_ = frame;
    sw_frame_ = sw_frame;
    pkt_ = pkt;
    backend_.store(target, std::memory_order_release);
    opened_.store(true, std::memory_order_release);
    return true;
}

void FfmpegVideoDecoder::close_codec_locked() {
    opened_.store(false, std::memory_order_release);
    if (sws_ctx_) {
        sws_freeContext(sws_ctx_);
        sws_ctx_ = nullptr;
    }
    sws_src_w_ = 0;
    sws_src_h_ = 0;
    sws_src_fmt_ = -1;
    if (pkt_) av_packet_free(&pkt_);
    if (sw_frame_) av_frame_free(&sw_frame_);
    if (frame_) av_frame_free(&frame_);
    if (ctx_) avcodec_free_context(&ctx_);
    if (hw_device_ctx_) av_buffer_unref(&hw_device_ctx_);
    hw_pix_fmt_ = -1;
    hw_failure_tracker_.reset();
    staging_frame_.width = 0;
    staging_frame_.height = 0;
    staging_frame_.layout = PixelLayout::None;
    staging_frame_.data.clear();
}

bool FfmpegVideoDecoder::extract_frame_locked(AVFrame *src, DecodedFrame &out) {
    if (!src || src->width <= 0 || src->height <= 0) return false;
    const int w = src->width;
    const int h = src->height;
    const int uv_h = (h + 1) / 2;
    const int uv_w = (w + 1) / 2;

    if (src->format == AV_PIX_FMT_NV12) {
        if (!src->data[0] || !src->data[1]) return false;
        const size_t y_bytes = static_cast<size_t>(w) * static_cast<size_t>(h);
        const size_t uv_bytes = static_cast<size_t>(uv_w * 2) * static_cast<size_t>(uv_h);
        out.width = w;
        out.height = h;
        out.layout = PixelLayout::Nv12;
        out.data.resize(y_bytes + uv_bytes);
        uint8_t *dst_y = out.data.data();
        for (int row = 0; row < h; ++row) {
            std::memcpy(dst_y + static_cast<size_t>(row) * static_cast<size_t>(w),
                        src->data[0] + static_cast<ptrdiff_t>(row) * src->linesize[0],
                        static_cast<size_t>(w));
        }
        uint8_t *dst_uv = out.data.data() + y_bytes;
        const size_t uv_row_bytes = static_cast<size_t>(uv_w * 2);
        for (int row = 0; row < uv_h; ++row) {
            std::memcpy(dst_uv + static_cast<size_t>(row) * uv_row_bytes,
                        src->data[1] + static_cast<ptrdiff_t>(row) * src->linesize[1],
                        uv_row_bytes);
        }
        return true;
    }

    if (src->format == AV_PIX_FMT_YUV420P || src->format == AV_PIX_FMT_YUVJ420P) {
        if (!src->data[0] || !src->data[1] || !src->data[2]) return false;
        const size_t y_bytes = static_cast<size_t>(w) * static_cast<size_t>(h);
        const size_t plane_uv_bytes = static_cast<size_t>(uv_w) * static_cast<size_t>(uv_h);
        out.width = w;
        out.height = h;
        out.layout = PixelLayout::Iyuv;
        out.data.resize(y_bytes + plane_uv_bytes * 2u);
        uint8_t *dst_y = out.data.data();
        for (int row = 0; row < h; ++row) {
            std::memcpy(dst_y + static_cast<size_t>(row) * static_cast<size_t>(w),
                        src->data[0] + static_cast<ptrdiff_t>(row) * src->linesize[0],
                        static_cast<size_t>(w));
        }
        uint8_t *dst_u = out.data.data() + y_bytes;
        uint8_t *dst_v = dst_u + plane_uv_bytes;
        for (int row = 0; row < uv_h; ++row) {
            std::memcpy(dst_u + static_cast<size_t>(row) * static_cast<size_t>(uv_w),
                        src->data[1] + static_cast<ptrdiff_t>(row) * src->linesize[1],
                        static_cast<size_t>(uv_w));
            std::memcpy(dst_v + static_cast<size_t>(row) * static_cast<size_t>(uv_w),
                        src->data[2] + static_cast<ptrdiff_t>(row) * src->linesize[2],
                        static_cast<size_t>(uv_w));
        }
        return true;
    }

    // Fallback pixel-format conversion (e.g. 10-bit P010 or YUV422P) via cached SwsContext -> NV12.
    if (!sws_ctx_ || sws_src_w_ != w || sws_src_h_ != h || sws_src_fmt_ != src->format) {
        sws_ctx_ = sws_getCachedContext(sws_ctx_, w, h, static_cast<AVPixelFormat>(src->format),
                                        w, h, AV_PIX_FMT_NV12, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws_ctx_) return false;
        sws_src_w_ = w;
        sws_src_h_ = h;
        sws_src_fmt_ = src->format;
    }
    const size_t y_bytes = static_cast<size_t>(w) * static_cast<size_t>(h);
    const size_t uv_bytes = static_cast<size_t>(uv_w * 2) * static_cast<size_t>(uv_h);
    out.width = w;
    out.height = h;
    out.layout = PixelLayout::Nv12;
    out.data.resize(y_bytes + uv_bytes);
    uint8_t *dst_planes[4] = {out.data.data(), out.data.data() + y_bytes, nullptr, nullptr};
    int dst_strides[4] = {w, uv_w * 2, 0, 0};
    const int scaled_h = sws_scale(sws_ctx_, src->data, src->linesize, 0, h, dst_planes, dst_strides);
    return scaled_h == h;
}

FfmpegVideoDecoder::DecodeResult FfmpegVideoDecoder::decode(const uint8_t *data, size_t size,
                                                            int64_t pts_us, bool keyframe) {
    DecodeResult res;
    if (!data || size == 0) return res;

    std::lock_guard<std::mutex> lock(codec_mutex_);
    if (!ctx_ || !pkt_ || !frame_ || !sw_frame_) return res;
    const bool is_hw = (backend_.load(std::memory_order_acquire) != VideoDecodeBackend::Software);

    if (size > static_cast<size_t>(INT32_MAX - AV_INPUT_BUFFER_PADDING_SIZE)) return res;
    av_packet_unref(pkt_);
    if (av_new_packet(pkt_, static_cast<int>(size)) < 0) return res;
    std::memcpy(pkt_->data, data, size);
    pkt_->pts = pts_us;
    pkt_->dts = pts_us;
    if (keyframe) pkt_->flags |= AV_PKT_FLAG_KEY;

    auto drain_frames = [&](DecodeResult &out) {
        for (;;) {
            const int recv_rc = avcodec_receive_frame(ctx_, frame_);
            if (recv_rc == AVERROR(EAGAIN) || recv_rc == AVERROR_EOF) break;
            if (recv_rc < 0) {
                LOGW("video", "avcodec_receive_frame failed (%s): %s",
                     video_decode_backend_name(backend_.load(std::memory_order_acquire)),
                     av_err_string(recv_rc).c_str());
                if (is_hw) {
                    const auto kind = (recv_rc == AVERROR_EXTERNAL)
                                          ? DesktopHwFailureKind::BackendExternal
                                          : DesktopHwFailureKind::DecodeError;
                    if (hw_failure_tracker_.note_error(kind)) out.hw_failed = true;
                }
                break;
            }

            AVFrame *cpu_frame = frame_;
            bool transfer_ok = true;
            if (hw_pix_fmt_ >= 0 && frame_->format == hw_pix_fmt_) {
                av_frame_unref(sw_frame_);
                sw_frame_->format = AV_PIX_FMT_NV12;
                int tr_rc = av_hwframe_transfer_data(sw_frame_, frame_, 0);
                if (tr_rc < 0) {
                    av_frame_unref(sw_frame_);
                    sw_frame_->format = AV_PIX_FMT_NONE;
                    tr_rc = av_hwframe_transfer_data(sw_frame_, frame_, 0);
                }
                if (tr_rc < 0) {
                    LOGW("video", "av_hwframe_transfer_data failed: %s", av_err_string(tr_rc).c_str());
                    transfer_ok = false;
                    if (is_hw && hw_failure_tracker_.note_error(DesktopHwFailureKind::TransferError)) {
                        out.hw_failed = true;
                    }
                } else {
                    cpu_frame = sw_frame_;
                }
            }

            if (transfer_ok && extract_frame_locked(cpu_frame, staging_frame_)) {
                // Read color metadata from the decoded AVFrame first because
                // av_hwframe_transfer_data() copies pixel planes without copying color props.
                DesktopColorSpace space = map_av_colorspace(frame_->colorspace);
                if (space == DesktopColorSpace::Unspecified && cpu_frame != frame_) {
                    space = map_av_colorspace(cpu_frame->colorspace);
                }
                DesktopColorRange range = map_av_color_range(frame_->color_range, cpu_frame->format);
                if (range == DesktopColorRange::Unspecified && cpu_frame != frame_) {
                    range = map_av_color_range(cpu_frame->color_range, cpu_frame->format);
                }
                staging_frame_.color_mode =
                    select_yuv_color_mode(space, range, staging_frame_.width, staging_frame_.height);
                if (is_hw) hw_failure_tracker_.note_hw_frame_decoded();
                {
                    std::lock_guard<std::mutex> flock(frame_mutex_);
                    latest_frame_.width = staging_frame_.width;
                    latest_frame_.height = staging_frame_.height;
                    latest_frame_.layout = staging_frame_.layout;
                    latest_frame_.color_mode = staging_frame_.color_mode;
                    latest_frame_.data.swap(staging_frame_.data);
                    const uint32_t next_seq = frame_seq_.load(std::memory_order_relaxed) + 1u;
                    frame_seq_.store(next_seq == 0u ? 1u : next_seq, std::memory_order_release);
                    has_frame_.store(true, std::memory_order_release);
                }
                out.frame_published = true;
            }
            av_frame_unref(frame_);
            if (cpu_frame == sw_frame_) av_frame_unref(sw_frame_);
        }
    };

    int send_rc = avcodec_send_packet(ctx_, pkt_);
    if (send_rc == AVERROR(EAGAIN)) {
        // Output queue full: keep pkt_ alive, drain pending frames, then retry once.
        drain_frames(res);
        if (!res.hw_failed) {
            send_rc = avcodec_send_packet(ctx_, pkt_);
        }
    }
    av_packet_unref(pkt_);
    if (send_rc < 0) {
        LOGW("video", "avcodec_send_packet failed (%s): %s",
             video_decode_backend_name(backend_.load(std::memory_order_acquire)),
             av_err_string(send_rc).c_str());
        if (is_hw && !res.hw_failed) {
            const auto kind = (send_rc == AVERROR_EXTERNAL)
                                  ? DesktopHwFailureKind::BackendExternal
                                  : DesktopHwFailureKind::DecodeError;
            if (hw_failure_tracker_.note_error(kind)) res.hw_failed = true;
        }
        return res;
    }
    res.packet_accepted = true;
    drain_frames(res);

    return res;
}

bool FfmpegVideoDecoder::render(SDL_Renderer *renderer, const SDL_Rect *dst, int aspect_mode) {
    if (!renderer) return false;
    if (!has_frame_.load(std::memory_order_acquire)) return false;
    const uint32_t seq = frame_seq_.load(std::memory_order_acquire);
    if (seq == 0u) return false;

    bool need_upload = false;
    if (seq != uploaded_seq_ || upload_frame_.data.empty()) {
        std::lock_guard<std::mutex> flock(frame_mutex_);
        if (latest_frame_.width <= 0 || latest_frame_.height <= 0 || latest_frame_.data.empty()) {
            return false;
        }
        upload_frame_.width = latest_frame_.width;
        upload_frame_.height = latest_frame_.height;
        upload_frame_.layout = latest_frame_.layout;
        upload_frame_.color_mode = latest_frame_.color_mode;
        upload_frame_.data = latest_frame_.data;
        uploaded_seq_ = frame_seq_.load(std::memory_order_relaxed);
        need_upload = true;
    }

    const int w = upload_frame_.width;
    const int h = upload_frame_.height;
    const PixelLayout layout = upload_frame_.layout;
    const DesktopYuvColorMode color_mode = upload_frame_.color_mode;
    if (w <= 0 || h <= 0 || layout == PixelLayout::None) return false;

    // Set SDL2's YUV conversion matrix before texture creation, upload, and draw, and restore
    // the previous mode on exit so non-video rendering is never affected.
    ScopedSdlYuvMode yuv_mode_guard(to_sdl_yuv_mode(color_mode));

    if (!tex_ || tex_w_ != w || tex_h_ != h || tex_layout_ != layout ||
        tex_color_mode_ != color_mode) {
        if (tex_) {
            SDL_DestroyTexture(tex_);
            tex_ = nullptr;
        }
        const Uint32 sdl_fmt =
            (layout == PixelLayout::Nv12) ? SDL_PIXELFORMAT_NV12 : SDL_PIXELFORMAT_IYUV;
        tex_ = SDL_CreateTexture(renderer, sdl_fmt, SDL_TEXTUREACCESS_STREAMING, w, h);
        if (!tex_) {
            LOGW("video", "SDL_CreateTexture(%dx%d) failed: %s", w, h, SDL_GetError());
            tex_w_ = tex_h_ = 0;
            tex_layout_ = PixelLayout::None;
            tex_color_mode_ = DesktopYuvColorMode::Bt709;
            return false;
        }
        SDL_SetTextureBlendMode(tex_, SDL_BLENDMODE_NONE);
        SDL_SetTextureScaleMode(tex_, SDL_ScaleModeLinear);
        tex_w_ = w;
        tex_h_ = h;
        tex_layout_ = layout;
        tex_color_mode_ = color_mode;
        need_upload = true;
    }

    if (need_upload) {
        const size_t y_bytes = static_cast<size_t>(w) * static_cast<size_t>(h);
        const int uv_w = (w + 1) / 2;
        const int uv_h = (h + 1) / 2;
        int rc = -1;
        if (layout == PixelLayout::Nv12) {
            const uint8_t *y_plane = upload_frame_.data.data();
            const uint8_t *uv_plane = y_plane + y_bytes;
            rc = SDL_UpdateNVTexture(tex_, nullptr, y_plane, w, uv_plane, uv_w * 2);
        } else {
            const size_t plane_uv_bytes = static_cast<size_t>(uv_w) * static_cast<size_t>(uv_h);
            const uint8_t *y_plane = upload_frame_.data.data();
            const uint8_t *u_plane = y_plane + y_bytes;
            const uint8_t *v_plane = u_plane + plane_uv_bytes;
            rc = SDL_UpdateYUVTexture(tex_, nullptr, y_plane, w, u_plane, uv_w, v_plane, uv_w);
        }
        if (rc != 0) {
            LOGW("video", "SDL video texture update failed: %s", SDL_GetError());
            return false;
        }
    }

    int container_x = 0;
    int container_y = 0;
    int container_w = 0;
    int container_h = 0;
    int effective_aspect = aspect_mode;
    if (dst) {
        container_x = dst->x;
        container_y = dst->y;
        container_w = dst->w;
        container_h = dst->h;
        // PiP always fits cleanly inside the rounded PiP box.
        effective_aspect = static_cast<int>(DesktopAspectMode::Fit);
    } else {
        SDL_RenderGetLogicalSize(renderer, &container_w, &container_h);
        if (container_w <= 0 || container_h <= 0) {
            SDL_GetRendererOutputSize(renderer, &container_w, &container_h);
        }
    }
    const VideoRect rect =
        compute_video_dest_rect(container_x, container_y, container_w, container_h, w, h,
                                effective_aspect);
    if (rect.w <= 0 || rect.h <= 0) return false;
    const SDL_Rect sdl_dst{rect.x, rect.y, rect.w, rect.h};
    return SDL_RenderCopy(renderer, tex_, nullptr, &sdl_dst) == 0;
}

void FfmpegVideoDecoder::reset_render_resources() {
    if (tex_) {
        SDL_DestroyTexture(tex_);
        tex_ = nullptr;
    }
    tex_w_ = 0;
    tex_h_ = 0;
    tex_layout_ = PixelLayout::None;
    tex_color_mode_ = DesktopYuvColorMode::Bt709;
    uploaded_seq_ = 0;
}

}  // namespace xs::desktop
