#include "adapters/ffmpeg_video_decoder.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
#if defined(__linux__) && defined(__has_include)
#if __has_include(<libavutil/hwcontext_drm.h>)
#include <libavutil/hwcontext_drm.h>
#define XC_DESKTOP_HAVE_VAAPI_DRM_PRIME 1
#endif
#endif
}

#if defined(__linux__)
#include <dlfcn.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string_view>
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

#if defined(__linux__) && defined(XC_DESKTOP_HAVE_VAAPI_DRM_PRIME)

// Standard Khronos EGL & Linux DRM FourCC constants (zero build-time libegl-dev / libdrm-dev dep).
using XcEglDisplay = void *;
using XcEglContext = void *;
using XcEglImageKhr = void *;
using XcEglClientBuffer = void *;
using XcEglInt = int32_t;
using XcEglEnum = uint32_t;
using XcEglBool = uint32_t;

constexpr XcEglDisplay kEglNoDisplay = nullptr;
constexpr XcEglContext kEglNoContext = nullptr;
constexpr XcEglImageKhr kEglNoImageKhr = nullptr;
constexpr XcEglInt kEglNone = 0x3038;
constexpr XcEglInt kEglExtensions = 0x3055;
constexpr XcEglInt kEglHeight = 0x3056;
constexpr XcEglInt kEglWidth = 0x3057;
constexpr XcEglEnum kEglLinuxDmaBufExt = 0x3270;
constexpr XcEglInt kEglLinuxDrmFourccExt = 0x3271;
constexpr XcEglInt kEglDmaBufPlane0FdExt = 0x3272;
constexpr XcEglInt kEglDmaBufPlane0OffsetExt = 0x3273;
constexpr XcEglInt kEglDmaBufPlane0PitchExt = 0x3274;
constexpr XcEglInt kEglDmaBufPlane0ModifierLoExt = 0x3443;
constexpr XcEglInt kEglDmaBufPlane0ModifierHiExt = 0x3444;

constexpr uint32_t fourcc_code(char a, char b, char c, char d) {
    return static_cast<uint32_t>(static_cast<uint8_t>(a)) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(d)) << 24);
}

// DRM_FORMAT_R8: single 8-bit R channel (Y plane).
// DRM_FORMAT_GR88: [15:0] G:R 8:8 little-endian (byte 0 = R = U/Cb, byte 1 = G = V/Cr).
constexpr uint32_t kDrmFormatR8 = fourcc_code('R', '8', ' ', ' ');
constexpr uint32_t kDrmFormatGr88 = fourcc_code('G', 'R', '8', '8');
constexpr uint32_t kDrmFormatNv12 = fourcc_code('N', 'V', '1', '2');
constexpr uint64_t kDrmFormatModLinear = 0ULL;
constexpr uint64_t kDrmFormatModInvalid = 0x00ffffffffffffffULL;

constexpr unsigned int kGlTexture2D = 0x0DE1;
constexpr unsigned int kGlTextureBinding2D = 0x8069;
constexpr unsigned int kGlTextureMinFilter = 0x2801;
constexpr unsigned int kGlTextureMagFilter = 0x2800;
constexpr unsigned int kGlTextureWrapS = 0x2802;
constexpr unsigned int kGlTextureWrapT = 0x2803;
constexpr int kGlLinear = 0x2601;
constexpr int kGlClampToEdge = 0x812F;

using PfnEglGetCurrentDisplay = XcEglDisplay (*)();
using PfnEglGetCurrentContext = XcEglContext (*)();
using PfnEglQueryString = const char *(*)(XcEglDisplay, XcEglInt);
using PfnEglGetProcAddress = void *(*)(const char *);
using PfnEglCreateImageKhr = XcEglImageKhr (*)(XcEglDisplay, XcEglContext, XcEglEnum,
                                               XcEglClientBuffer, const XcEglInt *);
using PfnEglDestroyImageKhr = XcEglBool (*)(XcEglDisplay, XcEglImageKhr);
using PfnGlEglImageTargetTexture2DOes = void (*)(unsigned int, void *);
using PfnGlGenTextures = void (*)(int, unsigned int *);
using PfnGlDeleteTextures = void (*)(int, const unsigned int *);
using PfnGlBindTexture = void (*)(unsigned int, unsigned int);
using PfnGlTexParameteri = void (*)(unsigned int, unsigned int, int);
using PfnGlGetIntegerv = void (*)(unsigned int, int *);
using PfnGlGetError = unsigned int (*)();

bool has_extension_token(const char *exts, std::string_view token) {
    if (!exts || token.empty()) return false;
    const std::string_view sv(exts);
    size_t pos = 0;
    while (pos < sv.size()) {
        while (pos < sv.size() && sv[pos] == ' ') ++pos;
        const size_t start = pos;
        while (pos < sv.size() && sv[pos] != ' ') ++pos;
        if (sv.substr(start, pos - start) == token) return true;
    }
    return false;
}

struct EglRuntimeApi {
    bool probed = false;
    bool loaded = false;
    void *lib_egl = nullptr;  // process-lifetime handle; never dlclosed on Mesa
    PfnEglGetCurrentDisplay get_current_display = nullptr;
    PfnEglGetCurrentContext get_current_context = nullptr;
    PfnEglQueryString query_string = nullptr;
    PfnEglGetProcAddress get_proc_address = nullptr;
    PfnEglCreateImageKhr create_image_khr = nullptr;
    PfnEglDestroyImageKhr destroy_image_khr = nullptr;

    bool ensure_loaded() {
        if (probed) return loaded;
        probed = true;
        lib_egl = ::dlopen("libEGL.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (!lib_egl) return false;
        get_current_display =
            reinterpret_cast<PfnEglGetCurrentDisplay>(::dlsym(lib_egl, "eglGetCurrentDisplay"));
        get_current_context =
            reinterpret_cast<PfnEglGetCurrentContext>(::dlsym(lib_egl, "eglGetCurrentContext"));
        query_string = reinterpret_cast<PfnEglQueryString>(::dlsym(lib_egl, "eglQueryString"));
        get_proc_address =
            reinterpret_cast<PfnEglGetProcAddress>(::dlsym(lib_egl, "eglGetProcAddress"));
        if (!get_current_display || !get_current_context || !query_string || !get_proc_address) {
            return false;
        }
        create_image_khr =
            reinterpret_cast<PfnEglCreateImageKhr>(get_proc_address("eglCreateImageKHR"));
        destroy_image_khr =
            reinterpret_cast<PfnEglDestroyImageKhr>(get_proc_address("eglDestroyImageKHR"));
        loaded = (create_image_khr != nullptr && destroy_image_khr != nullptr);
        return loaded;
    }
};

EglRuntimeApi &egl_runtime() {
    static EglRuntimeApi api;
    return api;
}

struct DrmPlaneSpec {
    int fd = -1;
    int offset = 0;
    int pitch = 0;
    uint64_t modifier = kDrmFormatModInvalid;
    uint32_t fourcc = 0;
    int width = 0;
    int height = 0;
};

bool extract_nv12_drm_planes(const AVDRMFrameDescriptor &desc, int frame_w, int frame_h,
                             DrmPlaneSpec &y_out, DrmPlaneSpec &uv_out) {
    if (frame_w <= 0 || frame_h <= 0) return false;
    if (desc.nb_objects <= 0 || desc.nb_objects > AV_DRM_MAX_PLANES) return false;
    if (desc.nb_layers <= 0 || desc.nb_layers > AV_DRM_MAX_PLANES) return false;

    auto fill_plane = [&](const AVDRMPlaneDescriptor &plane, uint32_t fourcc, int w, int h,
                          DrmPlaneSpec &dst) -> bool {
        if (plane.object_index < 0 || plane.object_index >= desc.nb_objects) return false;
        const AVDRMObjectDescriptor &obj = desc.objects[plane.object_index];
        if (obj.fd < 0 || plane.offset < 0 || plane.pitch <= 0) return false;
        dst.fd = obj.fd;
        dst.offset = static_cast<int>(plane.offset);
        dst.pitch = static_cast<int>(plane.pitch);
        dst.modifier = obj.format_modifier;
        dst.fourcc = fourcc;
        dst.width = w;
        dst.height = h;
        return true;
    };

    const int uv_w = (frame_w + 1) / 2;
    const int uv_h = (frame_h + 1) / 2;

    // Separate layers (VA_EXPORT_SURFACE_SEPARATE_LAYERS): R8 + GR88.
    if (desc.nb_layers == 2 && desc.layers[0].nb_planes == 1 && desc.layers[1].nb_planes == 1 &&
        desc.layers[0].format == kDrmFormatR8 && desc.layers[1].format == kDrmFormatGr88) {
        return fill_plane(desc.layers[0].planes[0], kDrmFormatR8, frame_w, frame_h, y_out) &&
               fill_plane(desc.layers[1].planes[0], kDrmFormatGr88, uv_w, uv_h, uv_out);
    }

    // Composed layer (VA_EXPORT_SURFACE_COMPOSED_LAYERS): single NV12 layer with 2 planes.
    if (desc.nb_layers == 1 && desc.layers[0].format == kDrmFormatNv12 &&
        desc.layers[0].nb_planes == 2) {
        return fill_plane(desc.layers[0].planes[0], kDrmFormatR8, frame_w, frame_h, y_out) &&
               fill_plane(desc.layers[0].planes[1], kDrmFormatGr88, uv_w, uv_h, uv_out);
    }

    return false;
}

#endif  // defined(__linux__) && defined(XC_DESKTOP_HAVE_VAAPI_DRM_PRIME)

}  // namespace

struct FfmpegVideoDecoder::LinuxDmabufImporter {
#if defined(__linux__) && defined(XC_DESKTOP_HAVE_VAAPI_DRM_PRIME)
    XcEglDisplay display = kEglNoDisplay;
    bool initialized = false;
    bool has_modifiers = false;
    bool verified_target_bind = false;
    PfnGlEglImageTargetTexture2DOes image_target_tex2d = nullptr;
    PfnGlGenTextures gl_gen_textures = nullptr;
    PfnGlDeleteTextures gl_delete_textures = nullptr;
    PfnGlBindTexture gl_bind_texture = nullptr;
    PfnGlTexParameteri gl_tex_parameteri = nullptr;
    PfnGlGetIntegerv gl_get_integerv = nullptr;
    PfnGlGetError gl_get_error = nullptr;

    unsigned int y_tex = 0;
    unsigned int uv_tex = 0;
    XcEglImageKhr y_img = kEglNoImageKhr;
    XcEglImageKhr uv_img = kEglNoImageKhr;

    ~LinuxDmabufImporter() { reset(); }

    bool ensure_init(SDL_Renderer *renderer) {
        if (initialized) return true;
        if (!renderer) return false;
        SDL_RenderFlush(renderer);

        EglRuntimeApi &egl = egl_runtime();
        if (!egl.ensure_loaded()) return false;

        XcEglDisplay dpy = egl.get_current_display();
        XcEglContext ctx = egl.get_current_context();
        if (dpy == kEglNoDisplay || ctx == kEglNoContext) {
            return false;
        }
        const char *exts = egl.query_string(dpy, kEglExtensions);
        const bool has_image_base =
            has_extension_token(exts, "EGL_KHR_image_base") ||
            has_extension_token(exts, "EGL_KHR_image");
        if (!has_image_base || !has_extension_token(exts, "EGL_EXT_image_dma_buf_import")) {
            return false;
        }
        has_modifiers = has_extension_token(exts, "EGL_EXT_image_dma_buf_import_modifiers");

        void *target_sym = SDL_GL_GetProcAddress("glEGLImageTargetTexture2DOES");
        if (!target_sym) target_sym = egl.get_proc_address("glEGLImageTargetTexture2DOES");
        image_target_tex2d = reinterpret_cast<PfnGlEglImageTargetTexture2DOes>(target_sym);
        gl_gen_textures =
            reinterpret_cast<PfnGlGenTextures>(SDL_GL_GetProcAddress("glGenTextures"));
        gl_delete_textures =
            reinterpret_cast<PfnGlDeleteTextures>(SDL_GL_GetProcAddress("glDeleteTextures"));
        gl_bind_texture =
            reinterpret_cast<PfnGlBindTexture>(SDL_GL_GetProcAddress("glBindTexture"));
        gl_tex_parameteri =
            reinterpret_cast<PfnGlTexParameteri>(SDL_GL_GetProcAddress("glTexParameteri"));
        gl_get_integerv =
            reinterpret_cast<PfnGlGetIntegerv>(SDL_GL_GetProcAddress("glGetIntegerv"));
        gl_get_error = reinterpret_cast<PfnGlGetError>(SDL_GL_GetProcAddress("glGetError"));
        if (!image_target_tex2d || !gl_gen_textures || !gl_delete_textures || !gl_bind_texture ||
            !gl_tex_parameteri || !gl_get_integerv || !gl_get_error) {
            return false;
        }

        int prev_tex = 0;
        gl_get_integerv(kGlTextureBinding2D, &prev_tex);
        unsigned int tids[2] = {0, 0};
        gl_gen_textures(2, tids);
        y_tex = tids[0];
        uv_tex = tids[1];
        for (unsigned int tid : tids) {
            gl_bind_texture(kGlTexture2D, tid);
            gl_tex_parameteri(kGlTexture2D, kGlTextureMinFilter, kGlLinear);
            gl_tex_parameteri(kGlTexture2D, kGlTextureMagFilter, kGlLinear);
            gl_tex_parameteri(kGlTexture2D, kGlTextureWrapS, kGlClampToEdge);
            gl_tex_parameteri(kGlTexture2D, kGlTextureWrapT, kGlClampToEdge);
        }
        gl_bind_texture(kGlTexture2D, static_cast<unsigned int>(prev_tex));
        if (y_tex == 0 || uv_tex == 0) {
            reset();
            return false;
        }
        display = dpy;
        initialized = true;
        return true;
    }

    XcEglImageKhr create_plane_image(const DrmPlaneSpec &p) {
        if (p.modifier != kDrmFormatModInvalid && p.modifier != kDrmFormatModLinear &&
            !has_modifiers) {
            return kEglNoImageKhr;
        }
        XcEglInt attrs[20];
        int n = 0;
        attrs[n++] = kEglWidth;
        attrs[n++] = p.width;
        attrs[n++] = kEglHeight;
        attrs[n++] = p.height;
        attrs[n++] = kEglLinuxDrmFourccExt;
        attrs[n++] = static_cast<XcEglInt>(p.fourcc);
        attrs[n++] = kEglDmaBufPlane0FdExt;
        attrs[n++] = p.fd;
        attrs[n++] = kEglDmaBufPlane0OffsetExt;
        attrs[n++] = p.offset;
        attrs[n++] = kEglDmaBufPlane0PitchExt;
        attrs[n++] = p.pitch;
        if (has_modifiers && p.modifier != kDrmFormatModInvalid) {
            attrs[n++] = kEglDmaBufPlane0ModifierLoExt;
            attrs[n++] = static_cast<XcEglInt>(p.modifier & 0xffffffffu);
            attrs[n++] = kEglDmaBufPlane0ModifierHiExt;
            attrs[n++] = static_cast<XcEglInt>((p.modifier >> 32) & 0xffffffffu);
        }
        attrs[n++] = kEglNone;
        return egl_runtime().create_image_khr(display, kEglNoContext, kEglLinuxDmaBufExt, nullptr,
                                              attrs);
    }

    bool import_frame(SDL_Renderer *renderer, const AVFrame *drm_frame) {
        if (!drm_frame || drm_frame->format != AV_PIX_FMT_DRM_PRIME || !drm_frame->data[0]) {
            return false;
        }
        if (!ensure_init(renderer)) return false;

        const auto *desc = reinterpret_cast<const AVDRMFrameDescriptor *>(drm_frame->data[0]);
        DrmPlaneSpec y_spec{};
        DrmPlaneSpec uv_spec{};
        if (!extract_nv12_drm_planes(*desc, drm_frame->width, drm_frame->height, y_spec, uv_spec)) {
            return false;
        }

        XcEglImageKhr new_y_img = create_plane_image(y_spec);
        if (new_y_img == kEglNoImageKhr) return false;
        XcEglImageKhr new_uv_img = create_plane_image(uv_spec);
        if (new_uv_img == kEglNoImageKhr) {
            egl_runtime().destroy_image_khr(display, new_y_img);
            return false;
        }

        SDL_RenderFlush(renderer);
        if (!verified_target_bind) {
            while (gl_get_error() != 0u) {}
        }
        int prev_tex = 0;
        gl_get_integerv(kGlTextureBinding2D, &prev_tex);
        gl_bind_texture(kGlTexture2D, y_tex);
        image_target_tex2d(kGlTexture2D, new_y_img);
        gl_bind_texture(kGlTexture2D, uv_tex);
        image_target_tex2d(kGlTexture2D, new_uv_img);
        gl_bind_texture(kGlTexture2D, static_cast<unsigned int>(prev_tex));

        if (!verified_target_bind) {
            if (gl_get_error() != 0u) {
                egl_runtime().destroy_image_khr(display, new_y_img);
                egl_runtime().destroy_image_khr(display, new_uv_img);
                return false;
            }
            verified_target_bind = true;
        }

        release_images();
        y_img = new_y_img;
        uv_img = new_uv_img;
        return true;
    }

    void release_images() {
        EglRuntimeApi &egl = egl_runtime();
        if (display != kEglNoDisplay && egl.destroy_image_khr) {
            if (y_img != kEglNoImageKhr) egl.destroy_image_khr(display, y_img);
            if (uv_img != kEglNoImageKhr) egl.destroy_image_khr(display, uv_img);
        }
        y_img = kEglNoImageKhr;
        uv_img = kEglNoImageKhr;
    }

    void reset() {
        release_images();
        if (gl_delete_textures) {
            unsigned int tids[2] = {y_tex, uv_tex};
            if (y_tex != 0 || uv_tex != 0) gl_delete_textures(2, tids);
        }
        y_tex = 0;
        uv_tex = 0;
        display = kEglNoDisplay;
        initialized = false;
        has_modifiers = false;
        verified_target_bind = false;
    }

    bool has_textures() const {
        return initialized && y_tex != 0 && uv_tex != 0 && y_img != kEglNoImageKhr &&
               uv_img != kEglNoImageKhr;
    }
#else
    bool import_frame(SDL_Renderer *, const AVFrame *) { return false; }
    void release_images() {}
    void reset() {}
    bool has_textures() const { return false; }
    unsigned int y_tex = 0;
    unsigned int uv_tex = 0;
#endif
};

FfmpegVideoDecoder::FfmpegVideoDecoder()
    : dmabuf_importer_(std::make_unique<LinuxDmabufImporter>()) {}

FfmpegVideoDecoder::~FfmpegVideoDecoder() {
    reset_render_resources();
    close();
}

void FfmpegVideoDecoder::set_upscaling(int mode, int sharpness_pct) {
    const auto norm_mode = normalize_upscaling_mode(mode);
    const int norm_sharp = normalize_sharpness_pct(sharpness_pct);
    upscaling_mode_.store(static_cast<int>(norm_mode), std::memory_order_release);
    upscaling_sharpness_pct_.store(norm_sharp, std::memory_order_release);
}

bool FfmpegVideoDecoder::vaapi_zero_copy_active() const {
    return backend_.load(std::memory_order_acquire) == VideoDecodeBackend::Vaapi &&
           dmabuf_state_.load(std::memory_order_acquire) ==
               static_cast<uint8_t>(DmabufState::Active);
}

void FfmpegVideoDecoder::note_dmabuf_active() {
    dmabuf_state_.store(static_cast<uint8_t>(DmabufState::Active), std::memory_order_release);
    uint8_t prev = dmabuf_log_state_.exchange(1u, std::memory_order_acq_rel);
    if (prev != 1u) {
        LOGI("video", "video: vaapi zero-copy dmabuf active");
    }
}

void FfmpegVideoDecoder::note_dmabuf_cpu_fallback() {
    dmabuf_state_.store(static_cast<uint8_t>(DmabufState::FallbackCpu), std::memory_order_release);
    uint8_t prev = dmabuf_log_state_.exchange(2u, std::memory_order_acq_rel);
    if (prev != 2u) {
        LOGI("video", "video: vaapi cpu-transfer fallback");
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
    clear_frames();
    std::lock_guard<std::mutex> lock(codec_mutex_);
    close_codec_locked();
}

void FfmpegVideoDecoder::clear_frames() {
    AVFrame *stale_dmabuf = nullptr;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        latest_frame_.width = 0;
        latest_frame_.height = 0;
        latest_frame_.layout = PixelLayout::None;
        latest_frame_.data.clear();
        stale_dmabuf = latest_dmabuf_frame_;
        latest_dmabuf_frame_ = nullptr;
        has_frame_.store(false, std::memory_order_release);
    }
    if (stale_dmabuf) av_frame_free(&stale_dmabuf);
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
    dmabuf_state_.store(static_cast<uint8_t>(DmabufState::Unknown), std::memory_order_release);
    dmabuf_log_state_.store(0u, std::memory_order_release);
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
    const VideoDecodeBackend cur_backend = backend_.load(std::memory_order_acquire);
    const bool is_hw = (cur_backend != VideoDecodeBackend::Software);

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
                     video_decode_backend_name(cur_backend), av_err_string(recv_rc).c_str());
                if (is_hw) {
                    const auto kind = (recv_rc == AVERROR_EXTERNAL)
                                          ? DesktopHwFailureKind::BackendExternal
                                          : DesktopHwFailureKind::DecodeError;
                    if (hw_failure_tracker_.note_error(kind)) out.hw_failed = true;
                }
                break;
            }

            AVFrame *exported_drm = nullptr;
            bool skip_cpu_transfer = false;
            DesktopYuvColorMode drm_color_mode = select_yuv_color_mode(
                map_av_colorspace(frame_->colorspace),
                map_av_color_range(frame_->color_range, frame_->format),
                frame_->width, frame_->height);

#if defined(__linux__) && defined(XC_DESKTOP_HAVE_VAAPI_DRM_PRIME)
            if (cur_backend == VideoDecodeBackend::Vaapi && hw_pix_fmt_ >= 0 &&
                frame_->format == hw_pix_fmt_) {
                const auto dmabuf_st =
                    static_cast<DmabufState>(dmabuf_state_.load(std::memory_order_acquire));
                if (dmabuf_st != DmabufState::FallbackCpu) {
                    AVFrame *drm = av_frame_alloc();
                    if (drm) {
                        drm->format = AV_PIX_FMT_DRM_PRIME;
                        const int map_rc = av_hwframe_map(drm, frame_, AV_HWFRAME_MAP_READ);
                        if (map_rc == 0 && drm->data[0] != nullptr) {
                            if (drm->width <= 0) drm->width = frame_->width;
                            if (drm->height <= 0) drm->height = frame_->height;
                            exported_drm = drm;
                            // Skip CPU transfer once main-thread EGL/DMABUF import is confirmed active.
                            // On the initial Unknown probe frame we keep CPU fallback ready so a
                            // GLX/non-EGL renderer never drops frame #1.
                            skip_cpu_transfer = (dmabuf_st == DmabufState::Active);
                        } else {
                            av_frame_free(&drm);
                            note_dmabuf_cpu_fallback();
                        }
                    }
                }
            }
#endif

            if (skip_cpu_transfer && exported_drm) {
                if (is_hw) hw_failure_tracker_.note_hw_frame_decoded();
                AVFrame *old_drm = nullptr;
                {
                    std::lock_guard<std::mutex> flock(frame_mutex_);
                    old_drm = latest_dmabuf_frame_;
                    latest_dmabuf_frame_ = exported_drm;
                    latest_dmabuf_color_mode_ = drm_color_mode;
                    latest_frame_.width = 0;
                    latest_frame_.height = 0;
                    latest_frame_.layout = PixelLayout::None;
                    latest_frame_.data.clear();
                    const uint32_t next_seq = frame_seq_.load(std::memory_order_relaxed) + 1u;
                    frame_seq_.store(next_seq == 0u ? 1u : next_seq, std::memory_order_release);
                    has_frame_.store(true, std::memory_order_release);
                }
                if (old_drm) av_frame_free(&old_drm);
                out.frame_published = true;
                av_frame_unref(frame_);
                continue;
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
                AVFrame *old_drm = nullptr;
                {
                    std::lock_guard<std::mutex> flock(frame_mutex_);
                    old_drm = latest_dmabuf_frame_;
                    latest_dmabuf_frame_ = exported_drm;
                    latest_dmabuf_color_mode_ = staging_frame_.color_mode;
                    exported_drm = nullptr;
                    latest_frame_.width = staging_frame_.width;
                    latest_frame_.height = staging_frame_.height;
                    latest_frame_.layout = staging_frame_.layout;
                    latest_frame_.color_mode = staging_frame_.color_mode;
                    latest_frame_.data.swap(staging_frame_.data);
                    const uint32_t next_seq = frame_seq_.load(std::memory_order_relaxed) + 1u;
                    frame_seq_.store(next_seq == 0u ? 1u : next_seq, std::memory_order_release);
                    has_frame_.store(true, std::memory_order_release);
                }
                if (old_drm) av_frame_free(&old_drm);
                out.frame_published = true;
            }
            if (exported_drm) av_frame_free(&exported_drm);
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
             video_decode_backend_name(cur_backend), av_err_string(send_rc).c_str());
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
    if (!has_frame_.load(std::memory_order_acquire)) {
        release_idle_render_frame();
        return false;
    }
    const uint32_t seq = frame_seq_.load(std::memory_order_acquire);
    if (seq == 0u) return false;

    const DesktopVideoUpscalingMode upscale_mode =
        normalize_upscaling_mode(upscaling_mode_.load(std::memory_order_acquire));
    const int sharpness_pct =
        normalize_sharpness_pct(upscaling_sharpness_pct_.load(std::memory_order_acquire));

    if (seq != uploaded_seq_ || (active_dmabuf_frame_ == nullptr && upload_frame_.data.empty())) {
        AVFrame *new_drm = nullptr;
        DesktopYuvColorMode new_drm_color = DesktopYuvColorMode::Bt709;
        bool copied_cpu = false;
        {
            std::lock_guard<std::mutex> flock(frame_mutex_);
            if (latest_dmabuf_frame_) {
                new_drm = latest_dmabuf_frame_;
                latest_dmabuf_frame_ = nullptr;
                new_drm_color = latest_dmabuf_color_mode_;
            }
            if (latest_frame_.width > 0 && latest_frame_.height > 0 && !latest_frame_.data.empty()) {
                upload_frame_.width = latest_frame_.width;
                upload_frame_.height = latest_frame_.height;
                upload_frame_.layout = latest_frame_.layout;
                upload_frame_.color_mode = latest_frame_.color_mode;
                upload_frame_.data = latest_frame_.data;
                copied_cpu = true;
            }
            uploaded_seq_ = frame_seq_.load(std::memory_order_relaxed);
        }

        if (new_drm) {
            const bool gl_ok = upscaler_.ensure_ready(renderer);
            if (gl_ok && dmabuf_importer_ && dmabuf_importer_->import_frame(renderer, new_drm)) {
                if (active_dmabuf_frame_) av_frame_free(&active_dmabuf_frame_);
                active_dmabuf_frame_ = new_drm;
                active_dmabuf_color_mode_ = new_drm_color;
                // Drop Frame #1 probe CPU buffer so mid-stream fallback never flashes stale pixels.
                upload_frame_.data.clear();
                upload_frame_.width = 0;
                upload_frame_.height = 0;
                upload_frame_.layout = PixelLayout::None;
                note_dmabuf_active();
            } else {
                av_frame_free(&new_drm);
                if (dmabuf_importer_) dmabuf_importer_->release_images();
                if (active_dmabuf_frame_) av_frame_free(&active_dmabuf_frame_);
                note_dmabuf_cpu_fallback();
            }
        } else if (copied_cpu) {
            if (dmabuf_importer_) dmabuf_importer_->release_images();
            if (active_dmabuf_frame_) av_frame_free(&active_dmabuf_frame_);
        }
    }

    // Fast path 1: Linux VA-API -> OpenGL DMABUF/EGL zero-copy (Off / RCAS / FSR 1.0).
    if (active_dmabuf_frame_ && dmabuf_importer_ && dmabuf_importer_->has_textures()) {
        DesktopVideoUpscaler::ExternalNv12View ext;
        ext.width = active_dmabuf_frame_->width;
        ext.height = active_dmabuf_frame_->height;
        ext.color_mode = active_dmabuf_color_mode_;
        ext.y_tex = dmabuf_importer_->y_tex;
        ext.uv_tex = dmabuf_importer_->uv_tex;
        if (upscaler_.render_external_nv12(renderer, ext, dst, aspect_mode, upscale_mode,
                                           sharpness_pct)) {
            return true;
        }
        // If no SDL render target blocked GL and the GL pipeline failed, drop back to CPU frames.
        if (SDL_GetRenderTarget(renderer) == nullptr) {
            dmabuf_importer_->release_images();
            av_frame_free(&active_dmabuf_frame_);
            note_dmabuf_cpu_fallback();
        }
    }

    const int w = upload_frame_.width;
    const int h = upload_frame_.height;
    const PixelLayout layout = upload_frame_.layout;
    const DesktopYuvColorMode color_mode = upload_frame_.color_mode;
    if (w <= 0 || h <= 0 || layout == PixelLayout::None || upload_frame_.data.empty()) {
        return false;
    }

    // Fast path 2: CPU frame -> OpenGL GPU upscaler (RCAS / FSR 1.0).
    if (upscale_mode != DesktopVideoUpscalingMode::Off) {
        const size_t y_bytes = static_cast<size_t>(w) * static_cast<size_t>(h);
        const int uv_w = (w + 1) / 2;
        const int uv_h = (h + 1) / 2;
        DesktopVideoUpscaler::CpuFrameView view;
        view.width = w;
        view.height = h;
        view.color_mode = color_mode;
        view.frame_seq = uploaded_seq_;
        view.y_plane = upload_frame_.data.data();
        view.y_stride = w;
        if (layout == PixelLayout::Nv12) {
            view.layout = DesktopVideoUpscaler::CpuPixelLayout::Nv12;
            view.uv_or_u_plane = upload_frame_.data.data() + y_bytes;
            view.uv_or_u_stride = uv_w * 2;
        } else {
            const size_t plane_uv_bytes = static_cast<size_t>(uv_w) * static_cast<size_t>(uv_h);
            view.layout = DesktopVideoUpscaler::CpuPixelLayout::Iyuv;
            view.uv_or_u_plane = upload_frame_.data.data() + y_bytes;
            view.uv_or_u_stride = uv_w;
            view.v_plane = view.uv_or_u_plane + plane_uv_bytes;
            view.v_stride = uv_w;
        }
        if (upscaler_.render_cpu_frame(renderer, view, dst, aspect_mode, upscale_mode,
                                       sharpness_pct)) {
            return true;
        }
    }

    // Standard path / fallback: SDL2 streaming YUV texture + SDL_RenderCopy.
    ScopedSdlYuvMode yuv_mode_guard(to_sdl_yuv_mode(color_mode));

    bool need_sdl_upload = (sdl_uploaded_seq_ != uploaded_seq_);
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
        need_sdl_upload = true;
    }

    if (need_sdl_upload) {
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
        sdl_uploaded_seq_ = uploaded_seq_;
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

void FfmpegVideoDecoder::release_idle_render_frame() {
    if (has_frame_.load(std::memory_order_acquire)) return;
    if (dmabuf_importer_) dmabuf_importer_->release_images();
    if (active_dmabuf_frame_) av_frame_free(&active_dmabuf_frame_);
    upload_frame_.data.clear();
    upload_frame_.width = 0;
    upload_frame_.height = 0;
    upload_frame_.layout = PixelLayout::None;
}

void FfmpegVideoDecoder::reset_render_resources() {
    if (dmabuf_importer_) dmabuf_importer_->reset();
    if (active_dmabuf_frame_) av_frame_free(&active_dmabuf_frame_);
    upload_frame_.data.clear();
    upload_frame_.width = 0;
    upload_frame_.height = 0;
    upload_frame_.layout = PixelLayout::None;
    upscaler_.reset();
    if (tex_) {
        SDL_DestroyTexture(tex_);
        tex_ = nullptr;
    }
    tex_w_ = 0;
    tex_h_ = 0;
    tex_layout_ = PixelLayout::None;
    tex_color_mode_ = DesktopYuvColorMode::Bt709;
    uploaded_seq_ = 0;
    sdl_uploaded_seq_ = 0;
    dmabuf_state_.store(static_cast<uint8_t>(DmabufState::Unknown), std::memory_order_release);
    dmabuf_log_state_.store(0u, std::memory_order_release);
}

}  // namespace xs::desktop
