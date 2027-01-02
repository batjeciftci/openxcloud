// Main-thread OpenGL GPU video upscaler for Desktop:
//  - Dynamically loads OpenGL / GLES functions via SDL_GL_GetProcAddress (zero new link libs)
//  - Clean-room AMD FSR 1.0 (12-tap edge-adaptive Lanczos-2 EASU + 5-tap RCAS with anti-ringing)
//  - Standalone RCAS sharpening and direct YUV->RGB (for Linux VA-API EGL/DMABUF zero-copy)
//  - Saves and restores full GL state around SDL_RenderFlush so SDL2 UI / HUD / PiP stay intact.
#pragma once

#include <SDL2/SDL.h>

#include <cstdint>
#include <string>

#include "adapters/desktop_media_sink_policy.hpp"
#include "adapters/desktop_video_upscaler_policy.hpp"

namespace xs::desktop {

class DesktopVideoUpscaler {
public:
    enum class CpuPixelLayout : uint8_t {
        Nv12 = 0,
        Iyuv = 1,
    };

    struct CpuFrameView {
        int width = 0;
        int height = 0;
        CpuPixelLayout layout = CpuPixelLayout::Nv12;
        DesktopYuvColorMode color_mode = DesktopYuvColorMode::Bt709;
        const uint8_t *y_plane = nullptr;
        int y_stride = 0;
        const uint8_t *uv_or_u_plane = nullptr;
        int uv_or_u_stride = 0;
        const uint8_t *v_plane = nullptr;
        int v_stride = 0;
        uint32_t frame_seq = 0;
    };

    struct ExternalNv12View {
        int width = 0;
        int height = 0;
        DesktopYuvColorMode color_mode = DesktopYuvColorMode::Bt709;
        uint32_t y_tex = 0;
        uint32_t uv_tex = 0;
    };

    DesktopVideoUpscaler();
    ~DesktopVideoUpscaler();

    DesktopVideoUpscaler(const DesktopVideoUpscaler &) = delete;
    DesktopVideoUpscaler &operator=(const DesktopVideoUpscaler &) = delete;

    // Ensures OpenGL functions and shaders are ready for `renderer`. Returns false (fail-closed)
    // when active SDL renderer is not OpenGL/GLES or GL init fails.
    bool ensure_ready(SDL_Renderer *renderer);

    // Renders a CPU NV12/IYUV frame using RCAS or FSR 1.0 (EASU + RCAS).
    // Returns false when bypassed or unavailable so caller falls back cleanly to SDL_RenderCopy.
    bool render_cpu_frame(SDL_Renderer *renderer, const CpuFrameView &frame, const SDL_Rect *dst,
                          int aspect_mode, DesktopVideoUpscalingMode mode, int sharpness_pct);

    // Renders already-bound GL_TEXTURE_2D Y (R8) + UV (RG8) textures (e.g. Linux VA-API DMABUF)
    // using YUV-only (Off), RCAS, or FSR 1.0 (EASU + RCAS).
    bool render_external_nv12(SDL_Renderer *renderer, const ExternalNv12View &view,
                              const SDL_Rect *dst, int aspect_mode,
                              DesktopVideoUpscalingMode mode, int sharpness_pct);

    // Strictly main-thread only: destroys all GL programs, FBOs, VAOs, VBOs, and textures.
    void reset();

    bool ready() const { return state_.ready(); }
    bool failed_closed() const { return state_.failed_closed(); }
    const std::string &renderer_name() const { return state_.renderer_name(); }

private:
    struct GlApi;
    struct SavedGlState;

    bool init_gl_locked(SDL_Renderer *renderer, bool is_gles);
    void destroy_gl_objects();
    bool compile_programs(DesktopGlShaderDialect dialect);
    bool ensure_cpu_textures(const CpuFrameView &frame);
    bool ensure_intermediate_fbo(int width, int height);
    bool render_pipeline(SDL_Renderer *renderer, int src_w, int src_h, int pixel_layout_id,
                         DesktopYuvColorMode color_mode, uint32_t tex0, uint32_t tex1,
                         uint32_t tex2, const CpuFrameView *cpu_frame, const SDL_Rect *dst,
                         int aspect_mode, DesktopVideoUpscalingMode mode, int sharpness_pct,
                         bool external_dmabuf);
    void save_gl_state(SavedGlState &saved) const;
    void restore_gl_state(const SavedGlState &saved) const;

    GlApi *gl_ = nullptr;
    DesktopUpscalerStateMachine state_;
    SDL_Renderer *bound_renderer_ = nullptr;
    bool is_gles_ = false;
    bool has_vao_ = false;
    bool has_unpack_row_length_ = false;

    uint32_t prog_yuv_ = 0;
    uint32_t prog_rcas_yuv_ = 0;
    uint32_t prog_easu_yuv_ = 0;
    uint32_t prog_rcas_rgb_ = 0;

    uint32_t vao_ = 0;
    uint32_t vbo_ = 0;

    uint32_t fbo_ = 0;
    uint32_t fbo_tex_ = 0;
    int fbo_w_ = 0;
    int fbo_h_ = 0;

    uint32_t cpu_tex_[3] = {0, 0, 0};
    int cpu_w_ = 0;
    int cpu_h_ = 0;
    CpuPixelLayout cpu_layout_ = CpuPixelLayout::Nv12;
    uint32_t cpu_uploaded_seq_ = 0;
    bool cpu_textures_allocated_ = false;
};

}  // namespace xs::desktop
