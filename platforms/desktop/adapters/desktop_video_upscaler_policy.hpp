// Pure Desktop GPU video upscaling & sharpening policy: mode/sharpness normalization,
// FidelityFX RCAS attenuation math, EASU pass eligibility, logical-to-physical viewport
// mapping, OpenGL renderer detection, and fail-closed fallback state machine.
// Pure C++17: zero SDL2, OpenGL, FFmpeg, or OS headers; host-testable.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

#include "adapters/desktop_media_sink_policy.hpp"
#include "adapters/desktop_platform_info.hpp"

namespace xs::desktop {

enum class DesktopVideoUpscalingMode : int {
    Off = 0,
    Rcas = 1,
    Fsr1 = 2,
};

enum class DesktopUpscalerPassPlan : uint8_t {
    Bypass = 0,
    YuvOnly = 1,
    RcasOnly = 2,
    EasuAndRcas = 3,
};

enum class DesktopUpscalerHealth : uint8_t {
    Idle = 0,
    Ready = 1,
    FailedClosed = 2,
};

enum class DesktopGlShaderDialect : uint8_t {
    Unsupported = 0,
    Glsl330Core = 1,
    Glsl130 = 2,
    Glsl120 = 3,
    Glsl300Es = 4,
};

// VAOs are only enabled on OpenGL / OpenGL ES 3.0+. macOS OpenGL.framework exports core
// glGenVertexArrays via dlsym even on SDL2's OpenGL 2.1 legacy context where calling it
// fails with GL_INVALID_OPERATION and leaves VAO 0.
inline bool desktop_should_use_gl_vao(int gl_major, bool has_vao_procs) {
    return gl_major >= 3 && has_vao_procs;
}

// Gates Desktop GPU shaders to Desktop OpenGL >= 2.1 and OpenGL ES >= 3.0 (rejecting
// GLES 2.0 where R8/RG8/RGBA8 sized formats are invalid).
inline DesktopGlShaderDialect select_desktop_gl_shader_dialect(bool is_gles, int gl_major,
                                                               int gl_minor, bool has_vao) {
    if (is_gles) {
        return (gl_major >= 3) ? DesktopGlShaderDialect::Glsl300Es
                               : DesktopGlShaderDialect::Unsupported;
    }
    if (gl_major > 3 || (gl_major == 3 && gl_minor >= 3)) {
        return has_vao ? DesktopGlShaderDialect::Glsl330Core : DesktopGlShaderDialect::Glsl130;
    }
    if (gl_major >= 3) {
        return DesktopGlShaderDialect::Glsl130;
    }
    if (gl_major == 2 && gl_minor >= 1) {
        return DesktopGlShaderDialect::Glsl120;
    }
    return DesktopGlShaderDialect::Unsupported;
}

// Validates CPU texture upload plane stride against GL_UNPACK_ROW_LENGTH availability.
// Fails closed instead of silently uploading misaligned rows when unpacked strides lack support.
inline bool desktop_plane_stride_supported(int width, int stride, int pixel_bytes,
                                           bool has_unpack_row_length) {
    if (width <= 0 || pixel_bytes <= 0) return false;
    const int tight_bytes = width * pixel_bytes;
    if (stride < tight_bytes) return false;
    if (stride == tight_bytes) return true;
    if (!has_unpack_row_length) return false;
    return (stride % pixel_bytes) == 0;
}

inline DesktopVideoUpscalingMode normalize_upscaling_mode(int mode) {
    switch (mode) {
        case 1: return DesktopVideoUpscalingMode::Rcas;
        case 2: return DesktopVideoUpscalingMode::Fsr1;
        default: return DesktopVideoUpscalingMode::Off;
    }
}

inline const char *upscaling_mode_name(DesktopVideoUpscalingMode mode) {
    switch (mode) {
        case DesktopVideoUpscalingMode::Off: return "off";
        case DesktopVideoUpscalingMode::Rcas: return "rcas";
        case DesktopVideoUpscalingMode::Fsr1: return "fsr1";
    }
    return "off";
}

inline int normalize_sharpness_pct(int sharpness_pct) {
    return std::clamp(sharpness_pct, 0, 100);
}

// Converts user sharpness percentage [0..100] to RCAS attenuation stops [2.0..0.0].
// 100% -> 0.0 stops (strongest sharpening), 50% -> 1.0 stop, 0% -> 2.0 stops.
inline float rcas_stops_from_sharpness_pct(int sharpness_pct) {
    const int pct = normalize_sharpness_pct(sharpness_pct);
    return 2.0f * (1.0f - static_cast<float>(pct) / 100.0f);
}

// Standard RCAS attenuation curve exp2(-stops), clamped safely to [0.0, 1.0].
inline float rcas_attenuation_from_stops(float stops) {
    if (!std::isfinite(stops)) return 0.0f;
    const float clamped_stops = std::clamp(stops, 0.0f, 8.0f);
    return std::clamp(std::exp2(-clamped_stops), 0.0f, 1.0f);
}

// Effective RCAS sharpness factor in [0.0, 1.0] for user percentage [0..100].
// 0% explicitly disables RCAS sharpening (0.0) so FSR 1.0 EASU can run unsharpened if desired.
inline float rcas_sharpness_attenuation(int sharpness_pct) {
    const int pct = normalize_sharpness_pct(sharpness_pct);
    if (pct <= 0) return 0.0f;
    return rcas_attenuation_from_stops(rcas_stops_from_sharpness_pct(pct));
}

// EASU only runs when destination is strictly larger than source in at least one dimension.
// When output <= source (1:1 or downscale/PiP), skip EASU to save an FBO pass and 12-tap filter.
inline bool should_run_easu(int src_w, int src_h, int dst_w, int dst_h) {
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return false;
    return dst_w > src_w || dst_h > src_h;
}

inline DesktopUpscalerPassPlan plan_upscaler_passes(DesktopVideoUpscalingMode mode, int src_w,
                                                    int src_h, int dst_w, int dst_h,
                                                    bool external_dmabuf) {
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) {
        return DesktopUpscalerPassPlan::Bypass;
    }
    switch (mode) {
        case DesktopVideoUpscalingMode::Off:
            return external_dmabuf ? DesktopUpscalerPassPlan::YuvOnly
                                   : DesktopUpscalerPassPlan::Bypass;
        case DesktopVideoUpscalingMode::Rcas:
            return DesktopUpscalerPassPlan::RcasOnly;
        case DesktopVideoUpscalingMode::Fsr1:
            return should_run_easu(src_w, src_h, dst_w, dst_h)
                       ? DesktopUpscalerPassPlan::EasuAndRcas
                       : DesktopUpscalerPassPlan::RcasOnly;
    }
    return DesktopUpscalerPassPlan::Bypass;
}

inline bool is_opengl_sdl_renderer_name(std::string_view name) {
    if (name.empty()) return false;
    std::string lower;
    lower.reserve(name.size());
    for (unsigned char c : name) {
        lower.push_back(static_cast<char>(std::tolower(c)));
    }
    return lower == "opengl" || lower == "opengles2" || lower == "opengles";
}

// On Windows (D3D11 default) and macOS (Metal default), hint SDL_HINT_RENDER_DRIVER=opengl
// at startup only when persisted video_upscaling > 0 so default Off stays on native Metal/D3D11.
inline bool should_hint_opengl_renderer_for_startup(DesktopOs os, int persisted_video_upscaling) {
    if (normalize_upscaling_mode(persisted_video_upscaling) == DesktopVideoUpscalingMode::Off) {
        return false;
    }
    return os == DesktopOs::Windows || os == DesktopOs::MacOS;
}

// True when enabling target_mode requires an app restart to recreate the SDL renderer on OpenGL
// (Windows D3D11 and macOS Metal switching from Off to RCAS or FSR 1.0).
inline bool desktop_video_upscaling_requires_restart(DesktopOs os, int target_mode,
                                                     std::string_view active_sdl_renderer_name) {
    if (os != DesktopOs::Windows && os != DesktopOs::MacOS) return false;
    if (normalize_upscaling_mode(target_mode) == DesktopVideoUpscalingMode::Off) return false;
    return !is_opengl_sdl_renderer_name(active_sdl_renderer_name);
}

struct GlViewportRect {
    int x = 0;  // OpenGL bottom-left origin X (physical pixels)
    int y = 0;  // OpenGL bottom-left origin Y (physical pixels)
    int w = 0;
    int h = 0;

    bool valid() const { return w > 0 && h > 0; }
    bool operator==(const GlViewportRect &o) const {
        return x == o.x && y == o.y && w == o.w && h == o.h;
    }
    bool operator!=(const GlViewportRect &o) const { return !(*this == o); }
};

// Maps a top-left logical rect (or fullscreen when has_logical_dst == false) into a physical
// OpenGL bottom-left viewport rect for backbuffer dimensions (out_w, out_h).
inline GlViewportRect compute_gl_video_viewport(int out_w, int out_h, int log_w, int log_h,
                                                bool has_logical_dst, VideoRect logical_dst,
                                                int src_w, int src_h, int aspect_mode) {
    if (out_w <= 0 || out_h <= 0 || src_w <= 0 || src_h <= 0) return {};

    VideoRect phys_rect{};
    if (!has_logical_dst) {
        phys_rect = compute_video_dest_rect(0, 0, out_w, out_h, src_w, src_h, aspect_mode);
    } else {
        if (logical_dst.w <= 0 || logical_dst.h <= 0) return {};
        // PiP always fits inside the logical destination box.
        const VideoRect fit_logical = compute_video_dest_rect(
            logical_dst.x, logical_dst.y, logical_dst.w, logical_dst.h, src_w, src_h,
            static_cast<int>(DesktopAspectMode::Fit));
        if (fit_logical.w <= 0 || fit_logical.h <= 0) return {};

        if (log_w > 0 && log_h > 0) {
            const double sx = static_cast<double>(out_w) / static_cast<double>(log_w);
            const double sy = static_cast<double>(out_h) / static_cast<double>(log_h);
            const double scale = std::min(sx, sy);
            const double vp_w = static_cast<double>(log_w) * scale;
            const double vp_h = static_cast<double>(log_h) * scale;
            const double vp_x = (static_cast<double>(out_w) - vp_w) * 0.5;
            const double vp_y = (static_cast<double>(out_h) - vp_h) * 0.5;

            const int px0 = static_cast<int>(std::lround(vp_x + static_cast<double>(fit_logical.x) * scale));
            const int py0 = static_cast<int>(std::lround(vp_y + static_cast<double>(fit_logical.y) * scale));
            const int px1 = static_cast<int>(
                std::lround(vp_x + static_cast<double>(fit_logical.x + fit_logical.w) * scale));
            const int py1 = static_cast<int>(
                std::lround(vp_y + static_cast<double>(fit_logical.y + fit_logical.h) * scale));
            phys_rect = {px0, py0, std::max(0, px1 - px0), std::max(0, py1 - py0)};
        } else {
            phys_rect = fit_logical;
        }
    }

    if (phys_rect.w <= 0 || phys_rect.h <= 0) return {};
    const int gl_y = out_h - (phys_rect.y + phys_rect.h);
    return {phys_rect.x, gl_y, phys_rect.w, phys_rect.h};
}

// Fail-closed capability & fallback tracker for the main-thread GPU upscaler.
// Prevents per-frame GL init retries or log spam once a renderer or shader path fails;
// reset() clears the latched failure on SDL_RENDER_DEVICE_RESET or renderer switch.
class DesktopUpscalerStateMachine {
public:
    void reset() {
        health_ = DesktopUpscalerHealth::Idle;
        renderer_name_.clear();
        renderer_supported_ = false;
        fallback_reason_.clear();
        fallback_logged_ = false;
    }

    // Evaluates renderer identity. Returns true if GL initialization/use is permitted.
    bool begin_renderer(std::string_view renderer_name) {
        if (renderer_name != renderer_name_) {
            reset();
            renderer_name_ = std::string(renderer_name);
            renderer_supported_ = is_opengl_sdl_renderer_name(renderer_name);
            if (!renderer_supported_) {
                health_ = DesktopUpscalerHealth::FailedClosed;
                fallback_reason_ = "non-opengl renderer";
            }
        }
        return health_ != DesktopUpscalerHealth::FailedClosed && renderer_supported_;
    }

    void mark_ready() {
        if (renderer_supported_) {
            health_ = DesktopUpscalerHealth::Ready;
            fallback_reason_.clear();
        }
    }

    void mark_failed(std::string_view reason) {
        health_ = DesktopUpscalerHealth::FailedClosed;
        fallback_reason_ = std::string(reason);
    }

    bool should_log_fallback() {
        if (health_ != DesktopUpscalerHealth::FailedClosed || fallback_logged_) return false;
        fallback_logged_ = true;
        return true;
    }

    DesktopUpscalerHealth health() const { return health_; }
    bool ready() const { return health_ == DesktopUpscalerHealth::Ready; }
    bool failed_closed() const { return health_ == DesktopUpscalerHealth::FailedClosed; }
    bool renderer_supported() const { return renderer_supported_; }
    const std::string &renderer_name() const { return renderer_name_; }
    const std::string &fallback_reason() const { return fallback_reason_; }

private:
    DesktopUpscalerHealth health_ = DesktopUpscalerHealth::Idle;
    std::string renderer_name_;
    bool renderer_supported_ = false;
    std::string fallback_reason_;
    bool fallback_logged_ = false;
};

}  // namespace xs::desktop
