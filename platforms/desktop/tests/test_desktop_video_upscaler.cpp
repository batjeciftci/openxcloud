// Deterministic host unit tests for Desktop GPU video upscaling policy:
// mode/sharpness normalization, RCAS exp2(-stops) attenuation math, EASU pass eligibility,
// logical-to-physical OpenGL viewport mapping, startup OpenGL driver hinting, and fail-closed
// fallback state machine.
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>

#include "adapters/desktop_video_upscaler_policy.hpp"

using namespace xs::desktop;

namespace {

int g_checks = 0;
int g_fail = 0;

#define CHECK(cond)                                                                     \
    do {                                                                                \
        ++g_checks;                                                                     \
        if (!(cond)) {                                                                  \
            ++g_fail;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
        }                                                                               \
    } while (0)

#define CHECK_EQ(a, b)                                                                  \
    do {                                                                                \
        ++g_checks;                                                                     \
        auto _a = (a);                                                                  \
        auto _b = (b);                                                                  \
        if (!(_a == _b)) {                                                              \
            ++g_fail;                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                               \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                                            \
    do {                                                                                 \
        ++g_checks;                                                                      \
        const float _a = (a);                                                            \
        const float _b = (b);                                                            \
        if (!(std::fabs(_a - _b) <= (eps))) {                                            \
            ++g_fail;                                                                    \
            std::fprintf(stderr, "FAIL %s:%d: %f ~= %f\n", __FILE__, __LINE__, _a, _b);  \
        }                                                                                \
    } while (0)

void test_mode_and_sharpness_normalization() {
    CHECK_EQ(normalize_upscaling_mode(0), DesktopVideoUpscalingMode::Off);
    CHECK_EQ(normalize_upscaling_mode(1), DesktopVideoUpscalingMode::Rcas);
    CHECK_EQ(normalize_upscaling_mode(2), DesktopVideoUpscalingMode::Fsr1);
    CHECK_EQ(normalize_upscaling_mode(-1), DesktopVideoUpscalingMode::Off);
    CHECK_EQ(normalize_upscaling_mode(3), DesktopVideoUpscalingMode::Off);
    CHECK_EQ(normalize_upscaling_mode(999), DesktopVideoUpscalingMode::Off);

    CHECK_EQ(std::string(upscaling_mode_name(DesktopVideoUpscalingMode::Off)), "off");
    CHECK_EQ(std::string(upscaling_mode_name(DesktopVideoUpscalingMode::Rcas)), "rcas");
    CHECK_EQ(std::string(upscaling_mode_name(DesktopVideoUpscalingMode::Fsr1)), "fsr1");

    CHECK_EQ(normalize_sharpness_pct(-50), 0);
    CHECK_EQ(normalize_sharpness_pct(0), 0);
    CHECK_EQ(normalize_sharpness_pct(50), 50);
    CHECK_EQ(normalize_sharpness_pct(100), 100);
    CHECK_EQ(normalize_sharpness_pct(250), 100);
}

void test_rcas_sharpness_attenuation_math() {
    // stops = 2.0 * (1 - pct/100)
    CHECK_NEAR(rcas_stops_from_sharpness_pct(100), 0.0f, 1e-5f);
    CHECK_NEAR(rcas_stops_from_sharpness_pct(75), 0.5f, 1e-5f);
    CHECK_NEAR(rcas_stops_from_sharpness_pct(50), 1.0f, 1e-5f);
    CHECK_NEAR(rcas_stops_from_sharpness_pct(25), 1.5f, 1e-5f);
    CHECK_NEAR(rcas_stops_from_sharpness_pct(0), 2.0f, 1e-5f);

    // exp2(-stops) clamped safely even on negative/huge/NaN/Inf inputs.
    CHECK_NEAR(rcas_attenuation_from_stops(0.0f), 1.0f, 1e-5f);
    CHECK_NEAR(rcas_attenuation_from_stops(1.0f), 0.5f, 1e-5f);
    CHECK_NEAR(rcas_attenuation_from_stops(2.0f), 0.25f, 1e-5f);
    CHECK_NEAR(rcas_attenuation_from_stops(-5.0f), 1.0f, 1e-5f);
    CHECK(rcas_attenuation_from_stops(100.0f) >= 0.0f);
    CHECK(rcas_attenuation_from_stops(100.0f) <= 1.0f);
    CHECK_NEAR(rcas_attenuation_from_stops(std::numeric_limits<float>::quiet_NaN()), 0.0f, 1e-5f);
    CHECK_NEAR(rcas_attenuation_from_stops(std::numeric_limits<float>::infinity()), 0.0f, 1e-5f);

    // Strictly monotonic user sharpness curve: 0% -> 0.0 (unsharpened), 25..100% -> exp2(-stops).
    const float s0 = rcas_sharpness_attenuation(0);
    const float s25 = rcas_sharpness_attenuation(25);
    const float s50 = rcas_sharpness_attenuation(50);
    const float s75 = rcas_sharpness_attenuation(75);
    const float s100 = rcas_sharpness_attenuation(100);
    CHECK_NEAR(s0, 0.0f, 1e-5f);
    CHECK_NEAR(s25, std::exp2(-1.5f), 1e-5f);
    CHECK_NEAR(s50, 0.5f, 1e-5f);
    CHECK_NEAR(s75, std::exp2(-0.5f), 1e-5f);
    CHECK_NEAR(s100, 1.0f, 1e-5f);
    CHECK(s0 < s25 && s25 < s50 && s50 < s75 && s75 < s100);
    CHECK_NEAR(rcas_sharpness_attenuation(-10), 0.0f, 1e-5f);
    CHECK_NEAR(rcas_sharpness_attenuation(200), 1.0f, 1e-5f);
}

void test_easu_eligibility_and_pass_planner() {
    // EASU runs only when output is strictly larger than source.
    CHECK(should_run_easu(1280, 720, 1920, 1080));
    CHECK(should_run_easu(1920, 1080, 2560, 1440));
    CHECK(should_run_easu(1920, 1080, 3840, 2160));
    CHECK(should_run_easu(1280, 720, 1281, 720));
    CHECK(should_run_easu(1280, 720, 1280, 721));
    CHECK(!should_run_easu(1920, 1080, 1920, 1080));
    CHECK(!should_run_easu(1920, 1080, 1280, 720));
    CHECK(!should_run_easu(1920, 1080, 420, 236));
    CHECK(!should_run_easu(0, 1080, 1920, 1080));
    CHECK(!should_run_easu(1920, 1080, 0, 1080));

    // Mode Off: Bypass for CPU frames, lightweight YuvOnly for DMABUF zero-copy.
    CHECK_EQ(plan_upscaler_passes(DesktopVideoUpscalingMode::Off, 1280, 720, 1920, 1080, false),
             DesktopUpscalerPassPlan::Bypass);
    CHECK_EQ(plan_upscaler_passes(DesktopVideoUpscalingMode::Off, 1280, 720, 1920, 1080, true),
             DesktopUpscalerPassPlan::YuvOnly);

    // Mode RCAS: always 1-pass RcasOnly regardless of scale ratio.
    CHECK_EQ(plan_upscaler_passes(DesktopVideoUpscalingMode::Rcas, 1280, 720, 1920, 1080, false),
             DesktopUpscalerPassPlan::RcasOnly);
    CHECK_EQ(plan_upscaler_passes(DesktopVideoUpscalingMode::Rcas, 1920, 1080, 1920, 1080, true),
             DesktopUpscalerPassPlan::RcasOnly);

    // Mode FSR 1.0: 2-pass EASU+RCAS when upscaling; 1-pass RCAS when 1:1 or downscaling (PiP).
    CHECK_EQ(plan_upscaler_passes(DesktopVideoUpscalingMode::Fsr1, 1280, 720, 2560, 1440, false),
             DesktopUpscalerPassPlan::EasuAndRcas);
    CHECK_EQ(plan_upscaler_passes(DesktopVideoUpscalingMode::Fsr1, 1920, 1080, 3840, 2160, true),
             DesktopUpscalerPassPlan::EasuAndRcas);
    CHECK_EQ(plan_upscaler_passes(DesktopVideoUpscalingMode::Fsr1, 1920, 1080, 1920, 1080, false),
             DesktopUpscalerPassPlan::RcasOnly);
    CHECK_EQ(plan_upscaler_passes(DesktopVideoUpscalingMode::Fsr1, 1920, 1080, 420, 236, true),
             DesktopUpscalerPassPlan::RcasOnly);

    // Invalid dimensions always Bypass.
    CHECK_EQ(plan_upscaler_passes(DesktopVideoUpscalingMode::Fsr1, 0, 720, 1920, 1080, true),
             DesktopUpscalerPassPlan::Bypass);
}

void test_renderer_detection_and_startup_hint() {
    CHECK(is_opengl_sdl_renderer_name("opengl"));
    CHECK(is_opengl_sdl_renderer_name("OpenGL"));
    CHECK(is_opengl_sdl_renderer_name("opengles2"));
    CHECK(is_opengl_sdl_renderer_name("opengles"));
    CHECK(!is_opengl_sdl_renderer_name("metal"));
    CHECK(!is_opengl_sdl_renderer_name("direct3d11"));
    CHECK(!is_opengl_sdl_renderer_name("direct3d"));
    CHECK(!is_opengl_sdl_renderer_name("software"));
    CHECK(!is_opengl_sdl_renderer_name(""));

    // Startup OpenGL hint triggers only on Windows/macOS when persisted video_upscaling > 0.
    CHECK(!should_hint_opengl_renderer_for_startup(DesktopOs::Linux, 0));
    CHECK(!should_hint_opengl_renderer_for_startup(DesktopOs::Linux, 1));
    CHECK(!should_hint_opengl_renderer_for_startup(DesktopOs::Linux, 2));
    CHECK(!should_hint_opengl_renderer_for_startup(DesktopOs::Windows, 0));
    CHECK(should_hint_opengl_renderer_for_startup(DesktopOs::Windows, 1));
    CHECK(should_hint_opengl_renderer_for_startup(DesktopOs::Windows, 2));
    CHECK(!should_hint_opengl_renderer_for_startup(DesktopOs::MacOS, 0));
    CHECK(should_hint_opengl_renderer_for_startup(DesktopOs::MacOS, 1));
    CHECK(should_hint_opengl_renderer_for_startup(DesktopOs::MacOS, 2));
    CHECK(!should_hint_opengl_renderer_for_startup(DesktopOs::Windows, -1));
    CHECK(!should_hint_opengl_renderer_for_startup(DesktopOs::MacOS, 99));

    // Runtime restart-needed predicate: Windows D3D11 and macOS Metal require restart when
    // switching from Off to RCAS or FSR 1.0; OpenGL, Linux, and Off never require restart.
    CHECK(desktop_video_upscaling_requires_restart(DesktopOs::Windows, 1, "direct3d11"));
    CHECK(desktop_video_upscaling_requires_restart(DesktopOs::Windows, 2, "direct3d11"));
    CHECK(desktop_video_upscaling_requires_restart(DesktopOs::Windows, 1, "direct3d"));
    CHECK(desktop_video_upscaling_requires_restart(DesktopOs::Windows, 2, "software"));
    CHECK(desktop_video_upscaling_requires_restart(DesktopOs::Windows, 1, ""));
    CHECK(desktop_video_upscaling_requires_restart(DesktopOs::MacOS, 1, "metal"));
    CHECK(desktop_video_upscaling_requires_restart(DesktopOs::MacOS, 2, "metal"));
    CHECK(desktop_video_upscaling_requires_restart(DesktopOs::MacOS, 2, ""));

    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::Windows, 1, "opengl"));
    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::Windows, 2, "OpenGL"));
    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::Windows, 2, "opengles2"));
    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::MacOS, 1, "opengl"));
    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::MacOS, 2, "OpenGL"));

    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::Linux, 0, "opengl"));
    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::Linux, 1, "opengl"));
    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::Linux, 2, "opengl"));
    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::Linux, 2, "software"));
    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::Linux, 1, ""));

    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::Windows, 0, "direct3d11"));
    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::MacOS, 0, "metal"));
    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::Windows, -1, "direct3d11"));
    CHECK(!desktop_video_upscaling_requires_restart(DesktopOs::MacOS, 99, "metal"));
}

void test_gl_viewport_mapping() {
    // Fullscreen 1080p stream on 4K display: full 3840x2160 native output!
    {
        const auto vp = compute_gl_video_viewport(3840, 2160, 1920, 1080, false, {}, 1920, 1080,
                                                  static_cast<int>(DesktopAspectMode::Fit));
        CHECK_EQ(vp, (GlViewportRect{0, 0, 3840, 2160}));
    }
    // Fullscreen 16:9 stream on 21:9 ultrawide Fit vs Stretch.
    {
        const auto fit = compute_gl_video_viewport(2560, 1080, 1920, 1080, false, {}, 1920, 1080,
                                                   static_cast<int>(DesktopAspectMode::Fit));
        CHECK_EQ(fit, (GlViewportRect{320, 0, 1920, 1080}));
        const auto stretch = compute_gl_video_viewport(
            2560, 1080, 1920, 1080, false, {}, 1920, 1080,
            static_cast<int>(DesktopAspectMode::Stretch));
        CHECK_EQ(stretch, (GlViewportRect{0, 0, 2560, 1080}));
    }
    // PiP logical rect on 2x HiDPI 4K display (top-left logical -> bottom-left GL coords).
    {
        // Top-right PiP box at logical (1440, 80, 400, 225) in 1920x1080 -> 2x scale = (2880, 160, 800, 450)
        // OpenGL bottom-left y = 2160 - (160 + 450) = 1550.
        const auto pip = compute_gl_video_viewport(
            3840, 2160, 1920, 1080, true, VideoRect{1440, 80, 400, 225}, 1280, 720,
            static_cast<int>(DesktopAspectMode::Stretch));  // PiP always forces Fit
        CHECK_EQ(pip, (GlViewportRect{2880, 1550, 800, 450}));
    }
    // Invalid sizes return invalid rect.
    CHECK(!compute_gl_video_viewport(0, 1080, 1920, 1080, false, {}, 1280, 720, 0).valid());
    CHECK(!compute_gl_video_viewport(1920, 1080, 1920, 1080, true, VideoRect{0, 0, 0, 0}, 1280, 720,
                                     0)
               .valid());
}

void test_fail_closed_state_machine() {
    DesktopUpscalerStateMachine sm;
    CHECK_EQ(sm.health(), DesktopUpscalerHealth::Idle);
    CHECK(!sm.ready());
    CHECK(!sm.failed_closed());

    // Non-OpenGL renderer fails closed immediately and logs fallback only once.
    CHECK(!sm.begin_renderer("metal"));
    CHECK(sm.failed_closed());
    CHECK(!sm.renderer_supported());
    CHECK(sm.should_log_fallback());
    CHECK(!sm.should_log_fallback());

    // Switching to OpenGL resets latched failure and allows init.
    CHECK(sm.begin_renderer("opengl"));
    CHECK(!sm.failed_closed());
    CHECK(sm.renderer_supported());
    sm.mark_ready();
    CHECK(sm.ready());
    CHECK(!sm.should_log_fallback());

    // Shader/FBO failure latches FailedClosed across subsequent calls until reset().
    sm.mark_failed("FBO incomplete");
    CHECK(sm.failed_closed());
    CHECK(!sm.begin_renderer("opengl"));
    CHECK(sm.should_log_fallback());
    CHECK(!sm.should_log_fallback());
    CHECK_EQ(sm.fallback_reason(), std::string("FBO incomplete"));

    // [P0-3A-2] Shader init failure after begin_renderer("opengl") must stay latched across
    // repeated begin_renderer("opengl") calls (preserving renderer_name_ & fallback_logged_).
    sm.reset();
    CHECK(sm.begin_renderer("opengl"));
    CHECK_EQ(sm.renderer_name(), std::string("opengl"));
    sm.mark_failed("GLSL shader compile/link failed");
    CHECK(sm.failed_closed());
    CHECK(sm.renderer_supported());
    CHECK(sm.should_log_fallback());
    for (int frame = 0; frame < 5; ++frame) {
        CHECK(!sm.begin_renderer("opengl"));
        CHECK(sm.failed_closed());
        CHECK_EQ(sm.renderer_name(), std::string("opengl"));
        CHECK(!sm.should_log_fallback());
    }

    // Device reset clears latched failure cleanly.
    sm.reset();
    CHECK_EQ(sm.health(), DesktopUpscalerHealth::Idle);
    CHECK(sm.begin_renderer("opengles2"));
    sm.mark_ready();
    CHECK(sm.ready());
}

void test_vao_dialect_and_stride_guards() {
    // [P0-3A-1] macOS OpenGL 2.1 legacy context exports glGenVertexArrays via OpenGL.framework,
    // but VAOs must stay disabled below GL 3.0 to avoid GL_INVALID_OPERATION / VAO 0 corruption.
    CHECK(!desktop_should_use_gl_vao(2, true));
    CHECK(!desktop_should_use_gl_vao(2, false));
    CHECK(!desktop_should_use_gl_vao(1, true));
    CHECK(desktop_should_use_gl_vao(3, true));
    CHECK(desktop_should_use_gl_vao(4, true));
    CHECK(!desktop_should_use_gl_vao(3, false));

    // [P1-3A-4] GLES 2.0 and Desktop GL < 2.1 are rejected cleanly; Desktop GL >= 2.1 & GLES >= 3.0 supported.
    CHECK_EQ(select_desktop_gl_shader_dialect(true, 2, 0, false), DesktopGlShaderDialect::Unsupported);
    CHECK_EQ(select_desktop_gl_shader_dialect(true, 2, 0, true), DesktopGlShaderDialect::Unsupported);
    CHECK_EQ(select_desktop_gl_shader_dialect(true, 3, 0, true), DesktopGlShaderDialect::Glsl300Es);
    CHECK_EQ(select_desktop_gl_shader_dialect(true, 3, 2, false), DesktopGlShaderDialect::Glsl300Es);
    CHECK_EQ(select_desktop_gl_shader_dialect(false, 2, 0, false), DesktopGlShaderDialect::Unsupported);
    CHECK_EQ(select_desktop_gl_shader_dialect(false, 2, 1, false), DesktopGlShaderDialect::Glsl120);
    CHECK_EQ(select_desktop_gl_shader_dialect(false, 3, 0, true), DesktopGlShaderDialect::Glsl130);
    CHECK_EQ(select_desktop_gl_shader_dialect(false, 3, 3, true), DesktopGlShaderDialect::Glsl330Core);
    CHECK_EQ(select_desktop_gl_shader_dialect(false, 3, 3, false), DesktopGlShaderDialect::Glsl130);
    CHECK_EQ(select_desktop_gl_shader_dialect(false, 4, 6, true), DesktopGlShaderDialect::Glsl330Core);

    // [P1-3A-4] Non-packed plane strides fail closed when GL_UNPACK_ROW_LENGTH is unavailable
    // or when stride is not an exact multiple of pixel_bytes.
    CHECK(desktop_plane_stride_supported(1920, 1920, 1, false));
    CHECK(desktop_plane_stride_supported(960, 1920, 2, false));
    CHECK(!desktop_plane_stride_supported(1920, 2048, 1, false));
    CHECK(!desktop_plane_stride_supported(960, 2048, 2, false));
    CHECK(desktop_plane_stride_supported(1920, 2048, 1, true));
    CHECK(desktop_plane_stride_supported(960, 2048, 2, true));
    CHECK(!desktop_plane_stride_supported(960, 1921, 2, true));
    CHECK(!desktop_plane_stride_supported(1920, 1900, 1, true));
    CHECK(!desktop_plane_stride_supported(0, 0, 1, true));
}

}  // namespace

int main() {
    test_mode_and_sharpness_normalization();
    test_rcas_sharpness_attenuation_math();
    test_easu_eligibility_and_pass_planner();
    test_renderer_detection_and_startup_hint();
    test_gl_viewport_mapping();
    test_fail_closed_state_machine();
    test_vao_dialect_and_stride_guards();
    std::printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
