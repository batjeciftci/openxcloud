#include "adapters/desktop_video_upscaler.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "ports/log_port.hpp"

namespace xs::desktop {

namespace {

#if defined(_WIN32)
#define XC_GL_APIENTRY __stdcall
#else
#define XC_GL_APIENTRY
#endif

using GLenum = unsigned int;
using GLboolean = unsigned char;
using GLbitfield = unsigned int;
using GLint = int;
using GLuint = unsigned int;
using GLsizei = int;
using GLfloat = float;
using GLchar = char;
using GLubyte = unsigned char;
using GLsizeiptr = ptrdiff_t;

// Standard OpenGL / OpenGL ES constants (self-contained: zero link-time GL library deps).
constexpr GLenum kGlFalse = 0;
constexpr GLenum kGlTriangleStrip = 0x0005;
constexpr GLenum kGlUnsignedByte = 0x1401;
constexpr GLenum kGlFloat = 0x1406;
constexpr GLenum kGlBlend = 0x0BE2;
constexpr GLenum kGlCullFace = 0x0B44;
constexpr GLenum kGlDepthTest = 0x0B71;
constexpr GLenum kGlStencilTest = 0x0B90;
constexpr GLenum kGlScissorTest = 0x0C11;
constexpr GLenum kGlViewport = 0x0BA2;
constexpr GLenum kGlScissorBox = 0x0C10;
constexpr GLenum kGlUnpackRowLength = 0x0CF2;
constexpr GLenum kGlUnpackAlignment = 0x0CF5;
constexpr GLenum kGlTexture2D = 0x0DE1;
constexpr GLenum kGlTextureBinding2D = 0x8069;
constexpr GLenum kGlTextureMinFilter = 0x2801;
constexpr GLenum kGlTextureMagFilter = 0x2800;
constexpr GLenum kGlTextureWrapS = 0x2802;
constexpr GLenum kGlTextureWrapT = 0x2803;
constexpr GLint kGlLinear = 0x2601;
constexpr GLint kGlClampToEdge = 0x812F;
constexpr GLenum kGlTexture0 = 0x84C0;
constexpr GLenum kGlActiveTexture = 0x84E0;
constexpr GLenum kGlRed = 0x1903;
constexpr GLenum kGlRgba = 0x1908;
constexpr GLenum kGlRgba8 = 0x8058;
constexpr GLenum kGlRg = 0x8227;
constexpr GLenum kGlR8 = 0x8229;
constexpr GLenum kGlRg8 = 0x822B;
constexpr GLenum kGlVersion = 0x1F02;
constexpr GLenum kGlArrayBuffer = 0x8892;
constexpr GLenum kGlArrayBufferBinding = 0x8894;
constexpr GLenum kGlStaticDraw = 0x88E4;
constexpr GLenum kGlVertexArrayBinding = 0x85B5;
constexpr GLenum kGlVertexAttribArrayEnabled = 0x8622;
constexpr GLenum kGlFragmentShader = 0x8B30;
constexpr GLenum kGlVertexShader = 0x8B31;
constexpr GLenum kGlCompileStatus = 0x8B81;
constexpr GLenum kGlLinkStatus = 0x8B82;
constexpr GLenum kGlInfoLogLength = 0x8B84;
constexpr GLenum kGlCurrentProgram = 0x8B8D;
constexpr GLenum kGlFramebuffer = 0x8D40;
constexpr GLenum kGlFramebufferBinding = 0x8CA6;
constexpr GLenum kGlColorAttachment0 = 0x8CE0;
constexpr GLenum kGlFramebufferComplete = 0x8CD5;

using PfnGlGetError = GLenum(XC_GL_APIENTRY *)();
using PfnGlGetString = const GLubyte *(XC_GL_APIENTRY *)(GLenum);
using PfnGlGetIntegerv = void(XC_GL_APIENTRY *)(GLenum, GLint *);
using PfnGlIsEnabled = GLboolean(XC_GL_APIENTRY *)(GLenum);
using PfnGlEnable = void(XC_GL_APIENTRY *)(GLenum);
using PfnGlDisable = void(XC_GL_APIENTRY *)(GLenum);
using PfnGlViewport = void(XC_GL_APIENTRY *)(GLint, GLint, GLsizei, GLsizei);
using PfnGlScissor = void(XC_GL_APIENTRY *)(GLint, GLint, GLsizei, GLsizei);
using PfnGlPixelStorei = void(XC_GL_APIENTRY *)(GLenum, GLint);
using PfnGlActiveTexture = void(XC_GL_APIENTRY *)(GLenum);
using PfnGlGenTextures = void(XC_GL_APIENTRY *)(GLsizei, GLuint *);
using PfnGlDeleteTextures = void(XC_GL_APIENTRY *)(GLsizei, const GLuint *);
using PfnGlBindTexture = void(XC_GL_APIENTRY *)(GLenum, GLuint);
using PfnGlTexParameteri = void(XC_GL_APIENTRY *)(GLenum, GLenum, GLint);
using PfnGlTexImage2D = void(XC_GL_APIENTRY *)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint,
                                               GLenum, GLenum, const void *);
using PfnGlTexSubImage2D = void(XC_GL_APIENTRY *)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei,
                                                  GLenum, GLenum, const void *);
using PfnGlDrawArrays = void(XC_GL_APIENTRY *)(GLenum, GLint, GLsizei);
using PfnGlCreateShader = GLuint(XC_GL_APIENTRY *)(GLenum);
using PfnGlDeleteShader = void(XC_GL_APIENTRY *)(GLuint);
using PfnGlShaderSource = void(XC_GL_APIENTRY *)(GLuint, GLsizei, const GLchar *const *,
                                                 const GLint *);
using PfnGlCompileShader = void(XC_GL_APIENTRY *)(GLuint);
using PfnGlGetShaderiv = void(XC_GL_APIENTRY *)(GLuint, GLenum, GLint *);
using PfnGlGetShaderInfoLog = void(XC_GL_APIENTRY *)(GLuint, GLsizei, GLsizei *, GLchar *);
using PfnGlCreateProgram = GLuint(XC_GL_APIENTRY *)();
using PfnGlDeleteProgram = void(XC_GL_APIENTRY *)(GLuint);
using PfnGlAttachShader = void(XC_GL_APIENTRY *)(GLuint, GLuint);
using PfnGlBindAttribLocation = void(XC_GL_APIENTRY *)(GLuint, GLuint, const GLchar *);
using PfnGlLinkProgram = void(XC_GL_APIENTRY *)(GLuint);
using PfnGlGetProgramiv = void(XC_GL_APIENTRY *)(GLuint, GLenum, GLint *);
using PfnGlGetProgramInfoLog = void(XC_GL_APIENTRY *)(GLuint, GLsizei, GLsizei *, GLchar *);
using PfnGlUseProgram = void(XC_GL_APIENTRY *)(GLuint);
using PfnGlGetUniformLocation = GLint(XC_GL_APIENTRY *)(GLuint, const GLchar *);
using PfnGlUniform1i = void(XC_GL_APIENTRY *)(GLint, GLint);
using PfnGlUniform1f = void(XC_GL_APIENTRY *)(GLint, GLfloat);
using PfnGlUniform2f = void(XC_GL_APIENTRY *)(GLint, GLfloat, GLfloat);
using PfnGlGenBuffers = void(XC_GL_APIENTRY *)(GLsizei, GLuint *);
using PfnGlDeleteBuffers = void(XC_GL_APIENTRY *)(GLsizei, const GLuint *);
using PfnGlBindBuffer = void(XC_GL_APIENTRY *)(GLenum, GLuint);
using PfnGlBufferData = void(XC_GL_APIENTRY *)(GLenum, GLsizeiptr, const void *, GLenum);
using PfnGlEnableVertexAttribArray = void(XC_GL_APIENTRY *)(GLuint);
using PfnGlDisableVertexAttribArray = void(XC_GL_APIENTRY *)(GLuint);
using PfnGlVertexAttribPointer = void(XC_GL_APIENTRY *)(GLuint, GLint, GLenum, GLboolean, GLsizei,
                                                        const void *);
using PfnGlGetVertexAttribiv = void(XC_GL_APIENTRY *)(GLuint, GLenum, GLint *);
using PfnGlGenVertexArrays = void(XC_GL_APIENTRY *)(GLsizei, GLuint *);
using PfnGlDeleteVertexArrays = void(XC_GL_APIENTRY *)(GLsizei, const GLuint *);
using PfnGlBindVertexArray = void(XC_GL_APIENTRY *)(GLuint);
using PfnGlGenFramebuffers = void(XC_GL_APIENTRY *)(GLsizei, GLuint *);
using PfnGlDeleteFramebuffers = void(XC_GL_APIENTRY *)(GLsizei, const GLuint *);
using PfnGlBindFramebuffer = void(XC_GL_APIENTRY *)(GLenum, GLuint);
using PfnGlFramebufferTexture2D = void(XC_GL_APIENTRY *)(GLenum, GLenum, GLenum, GLuint, GLint);
using PfnGlCheckFramebufferStatus = GLenum(XC_GL_APIENTRY *)(GLenum);

template <typename Fn>
bool load_gl_proc(Fn &out, const char *name, const char *alt_name = nullptr) {
    void *sym = SDL_GL_GetProcAddress(name);
    if (!sym && alt_name) sym = SDL_GL_GetProcAddress(alt_name);
    out = reinterpret_cast<Fn>(sym);
    return out != nullptr;
}

void parse_gl_version(const char *ver, bool &is_gles_out, int &major_out, int &minor_out) {
    major_out = 2;
    minor_out = 0;
    if (!ver) return;
    if (std::strstr(ver, "OpenGL ES") != nullptr) {
        is_gles_out = true;
    }
    const char *p = ver;
    while (*p && !std::isdigit(static_cast<unsigned char>(*p))) ++p;
    int maj = 0;
    int min = 0;
    if (std::sscanf(p, "%d.%d", &maj, &min) >= 1 && maj > 0) {
        major_out = maj;
        minor_out = min;
    }
}

std::string vertex_shader_source(DesktopGlShaderDialect dialect) {
    std::string s;
    switch (dialect) {
        case DesktopGlShaderDialect::Glsl330Core:
            s += "#version 330 core\n";
            s += "layout(location = 0) in vec2 a_pos;\n";
            s += "out vec2 v_uv;\n";
            break;
        case DesktopGlShaderDialect::Glsl300Es:
            s += "#version 300 es\nprecision highp float;\n";
            s += "layout(location = 0) in vec2 a_pos;\n";
            s += "out vec2 v_uv;\n";
            break;
        case DesktopGlShaderDialect::Glsl130:
            s += "#version 130\n";
            s += "in vec2 a_pos;\n";
            s += "out vec2 v_uv;\n";
            break;
        case DesktopGlShaderDialect::Glsl120:
            s += "#version 120\n";
            s += "attribute vec2 a_pos;\n";
            s += "varying vec2 v_uv;\n";
            break;
        case DesktopGlShaderDialect::Unsupported:
            return {};
    }
    s += "uniform float u_flip_y;\n"
         "void main() {\n"
         "    vec2 uv = a_pos * 0.5 + 0.5;\n"
         "    v_uv = vec2(uv.x, mix(uv.y, 1.0 - uv.y, u_flip_y));\n"
         "    gl_Position = vec4(a_pos, 0.0, 1.0);\n"
         "}\n";
    return s;
}

std::string fragment_preamble(DesktopGlShaderDialect dialect) {
    switch (dialect) {
        case DesktopGlShaderDialect::Glsl330Core:
            return "#version 330 core\n"
                   "in vec2 v_uv;\n"
                   "out vec4 xc_frag_color;\n"
                   "#define XC_TEX2D(s, uv) texture((s), (uv))\n"
                   "#define XC_OUT(c) xc_frag_color = (c)\n";
        case DesktopGlShaderDialect::Glsl300Es:
            return "#version 300 es\n"
                   "precision highp float;\n"
                   "in vec2 v_uv;\n"
                   "out vec4 xc_frag_color;\n"
                   "#define XC_TEX2D(s, uv) texture((s), (uv))\n"
                   "#define XC_OUT(c) xc_frag_color = (c)\n";
        case DesktopGlShaderDialect::Glsl130:
            return "#version 130\n"
                   "in vec2 v_uv;\n"
                   "out vec4 xc_frag_color;\n"
                   "#define XC_TEX2D(s, uv) texture((s), (uv))\n"
                   "#define XC_OUT(c) xc_frag_color = (c)\n";
        case DesktopGlShaderDialect::Glsl120:
            return "#version 120\n"
                   "varying vec2 v_uv;\n"
                   "#define XC_TEX2D(s, uv) texture2D((s), (uv))\n"
                   "#define XC_OUT(c) gl_FragColor = (c)\n";
        case DesktopGlShaderDialect::Unsupported:
            return {};
    }
    return {};
}

// Shared YUV -> RGB sampler honoring BT.601 limited, BT.709 limited, and JPEG full-range matrices
// across NV12 (2-plane R8 + RG8) and IYUV (3-plane R8 + R8 + R8).
constexpr const char *kYuvSamplerChunk = R"GLSL(
uniform sampler2D u_tex0;
uniform sampler2D u_tex1;
uniform sampler2D u_tex2;
uniform int u_pixel_layout;  // 0 = NV12, 1 = IYUV
uniform int u_color_mode;    // 0 = BT.601, 1 = BT.709, 2 = JPEG

vec3 sample_yuv_rgb(vec2 uv) {
    vec2 c_uv = clamp(uv, vec2(0.0), vec2(1.0));
    float y_raw = XC_TEX2D(u_tex0, c_uv).r;
    float u_raw;
    float v_raw;
    if (u_pixel_layout == 0) {
        vec2 chroma = XC_TEX2D(u_tex1, c_uv).rg;
        u_raw = chroma.x;
        v_raw = chroma.y;
    } else {
        u_raw = XC_TEX2D(u_tex1, c_uv).r;
        v_raw = XC_TEX2D(u_tex2, c_uv).r;
    }
    vec3 rgb;
    if (u_color_mode == 2) {
        float y = y_raw;
        float cb = u_raw - 0.5;
        float cr = v_raw - 0.5;
        rgb = vec3(
            y + 1.402000 * cr,
            y - 0.344136 * cb - 0.714136 * cr,
            y + 1.772000 * cb
        );
    } else if (u_color_mode == 0) {
        float y = (y_raw - 0.0627451) * 1.1643836;
        float cb = (u_raw - 0.5019608) * 1.1383929;
        float cr = (v_raw - 0.5019608) * 1.1383929;
        rgb = vec3(
            y + 1.402000 * cr,
            y - 0.344136 * cb - 0.714136 * cr,
            y + 1.772000 * cb
        );
    } else {
        float y = (y_raw - 0.0627451) * 1.1643836;
        float cb = (u_raw - 0.5019608) * 1.1383929;
        float cr = (v_raw - 0.5019608) * 1.1383929;
        rgb = vec3(
            y + 1.574800 * cr,
            y - 0.187324 * cb - 0.468124 * cr,
            y + 1.855600 * cb
        );
    }
    return clamp(rgb, vec3(0.0), vec3(1.0));
}
)GLSL";

// Shared clean-room RCAS 5-tap contrast-adaptive sharpening filter with anti-ringing lobe clamp.
constexpr const char *kRcasFilterChunk = R"GLSL(
float fsr_luma(vec3 c) {
    return 0.5 * c.r + c.g + 0.5 * c.b;
}

vec3 apply_rcas(vec3 b, vec3 d, vec3 e, vec3 f, vec3 h, float sharpness) {
    if (sharpness <= 0.0001) {
        return clamp(e, vec3(0.0), vec3(1.0));
    }
    float lb = fsr_luma(b);
    float ld = fsr_luma(d);
    float le = fsr_luma(e);
    float lf = fsr_luma(f);
    float lh = fsr_luma(h);

    // Local noise detection attenuates sharpening on flat/noisy areas.
    float nz = 0.25 * (lb + ld + lf + lh) - le;
    float range_l = max(max(max(lb, ld), max(lf, lh)), le) -
                    min(min(min(lb, ld), min(lf, lh)), le);
    float noise_damp = clamp(abs(nz) / max(range_l, 1e-4), 0.0, 1.0);
    noise_damp = -0.5 * noise_damp + 1.0;

    // Anti-ringing lobe bounds including center sample e in the numerators (AMD FSR 1.0 FsrRcasF).
    vec3 mn4 = min(min(b, d), min(f, h));
    vec3 mx4 = max(max(b, d), max(f, h));
    vec3 mn5 = min(mn4, e);
    vec3 mx5 = max(mx4, e);
    vec3 hit_min = mn5 / max(4.0 * mx4, vec3(1e-4));
    vec3 hit_max = (1.0 - mx5) / min(4.0 * mn4 - 4.0, vec3(-1e-4));
    vec3 lobe_rgb = max(-hit_min, hit_max);
    float max_lobe = max(lobe_rgb.r, max(lobe_rgb.g, lobe_rgb.b));

    // RCAS limit: -(0.25 - 1/16) = -0.1875 guarantees non-ringing stability.
    float lobe = max(-0.1875, min(max_lobe, 0.0)) * sharpness * noise_damp;
    vec3 out_rgb = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
    return clamp(out_rgb, vec3(0.0), vec3(1.0));
}
)GLSL";

std::string build_yuv_only_fragment(DesktopGlShaderDialect dialect) {
    return fragment_preamble(dialect) + kYuvSamplerChunk + R"GLSL(
void main() {
    XC_OUT(vec4(sample_yuv_rgb(v_uv), 1.0));
}
)GLSL";
}

std::string build_rcas_yuv_fragment(DesktopGlShaderDialect dialect) {
    return fragment_preamble(dialect) + kYuvSamplerChunk + kRcasFilterChunk + R"GLSL(
uniform vec2 u_inv_src_size;
uniform float u_sharpness;

void main() {
    vec2 dx = vec2(u_inv_src_size.x, 0.0);
    vec2 dy = vec2(0.0, u_inv_src_size.y);
    vec3 b = sample_yuv_rgb(v_uv - dy);
    vec3 d = sample_yuv_rgb(v_uv - dx);
    vec3 e = sample_yuv_rgb(v_uv);
    vec3 f = sample_yuv_rgb(v_uv + dx);
    vec3 h = sample_yuv_rgb(v_uv + dy);
    XC_OUT(vec4(apply_rcas(b, d, e, f, h, u_sharpness), 1.0));
}
)GLSL";
}

std::string build_rcas_rgb_fragment(DesktopGlShaderDialect dialect) {
    return fragment_preamble(dialect) + kRcasFilterChunk + R"GLSL(
uniform sampler2D u_tex0;
uniform vec2 u_inv_src_size;
uniform float u_sharpness;

void main() {
    vec2 dx = vec2(u_inv_src_size.x, 0.0);
    vec2 dy = vec2(0.0, u_inv_src_size.y);
    vec3 b = XC_TEX2D(u_tex0, clamp(v_uv - dy, vec2(0.0), vec2(1.0))).rgb;
    vec3 d = XC_TEX2D(u_tex0, clamp(v_uv - dx, vec2(0.0), vec2(1.0))).rgb;
    vec3 e = XC_TEX2D(u_tex0, clamp(v_uv, vec2(0.0), vec2(1.0))).rgb;
    vec3 f = XC_TEX2D(u_tex0, clamp(v_uv + dx, vec2(0.0), vec2(1.0))).rgb;
    vec3 h = XC_TEX2D(u_tex0, clamp(v_uv + dy, vec2(0.0), vec2(1.0))).rgb;
    XC_OUT(vec4(apply_rcas(b, d, e, f, h, u_sharpness), 1.0));
}
)GLSL";
}

// Clean-room AMD FSR 1.0 EASU (12-tap Edge-Adaptive Spatial Upsampling with directional
// elliptical Lanczos-2 reconstruction and 2x2 inner-quad anti-ringing clamp).
std::string build_easu_yuv_fragment(DesktopGlShaderDialect dialect) {
    return fragment_preamble(dialect) + kYuvSamplerChunk + R"GLSL(
uniform vec2 u_src_size;
uniform vec2 u_inv_src_size;

float easu_luma(vec3 c) {
    return 0.5 * c.r + c.g + 0.5 * c.b;
}

void easu_grad(inout vec2 dir, inout float len, vec2 pp, bool bi_s, bool bi_t, bool bi_u,
               bool bi_v, float l_a, float l_b, float l_c, float l_d, float l_e) {
    float w = 0.0;
    if (bi_s) w = (1.0 - pp.x) * (1.0 - pp.y);
    if (bi_t) w = pp.x * (1.0 - pp.y);
    if (bi_u) w = (1.0 - pp.x) * pp.y;
    if (bi_v) w = pp.x * pp.y;

    float dc = l_d - l_c;
    float cb = l_c - l_b;
    float len_x = max(abs(dc), abs(cb));
    float dir_x = l_d - l_b;
    dir.x += dir_x * w;
    float norm_x = (len_x > 1e-5) ? clamp(abs(dir_x) / len_x, 0.0, 1.0) : 0.0;
    norm_x *= norm_x;
    len += norm_x * w;

    float ec = l_e - l_c;
    float ca = l_c - l_a;
    float len_y = max(abs(ec), abs(ca));
    float dir_y = l_e - l_a;
    dir.y += dir_y * w;
    float norm_y = (len_y > 1e-5) ? clamp(abs(dir_y) / len_y, 0.0, 1.0) : 0.0;
    norm_y *= norm_y;
    len += norm_y * w;
}

void easu_tap(inout vec3 accum_c, inout float accum_w, vec2 off, vec2 dir, vec2 lobe_len,
              float lob, float clp, vec3 color) {
    vec2 rot = vec2(off.x * dir.x + off.y * dir.y, -off.x * dir.y + off.y * dir.x);
    rot *= lobe_len;
    float d2 = min(dot(rot, rot), clp);
    // Lanczos-2 negative-lobe polynomial approximation: (25/16 * (2/5*d2 - 1)^2 - 9/16) * (lob*d2 - 1)^2
    float w_b = 0.4 * d2 - 1.0;
    float w_a = lob * d2 - 1.0;
    w_b *= w_b;
    w_a *= w_a;
    w_b = 1.5625 * w_b - 0.5625;
    float w = w_b * w_a;
    accum_c += color * w;
    accum_w += w;
}

vec3 tap_src(vec2 base, vec2 delta) {
    return sample_yuv_rgb((base + delta + vec2(0.5)) * u_inv_src_size);
}

void main() {
    vec2 pp = v_uv * u_src_size - vec2(0.5);
    vec2 fp = floor(pp);
    pp -= fp;

    // 12-tap cross neighborhood around inner 2x2 quad (f, g, j, k):
    //       b c
    //     e f g h
    //     i j k l
    //       n o
    vec3 tb = tap_src(fp, vec2( 0.0, -1.0));
    vec3 tc = tap_src(fp, vec2( 1.0, -1.0));
    vec3 te = tap_src(fp, vec2(-1.0,  0.0));
    vec3 tf = tap_src(fp, vec2( 0.0,  0.0));
    vec3 tg = tap_src(fp, vec2( 1.0,  0.0));
    vec3 th = tap_src(fp, vec2( 2.0,  0.0));
    vec3 ti = tap_src(fp, vec2(-1.0,  1.0));
    vec3 tj = tap_src(fp, vec2( 0.0,  1.0));
    vec3 tk = tap_src(fp, vec2( 1.0,  1.0));
    vec3 tl = tap_src(fp, vec2( 2.0,  1.0));
    vec3 tn = tap_src(fp, vec2( 0.0,  2.0));
    vec3 to = tap_src(fp, vec2( 1.0,  2.0));

    float lb = easu_luma(tb);
    float lc = easu_luma(tc);
    float le = easu_luma(te);
    float lf = easu_luma(tf);
    float lg = easu_luma(tg);
    float lh = easu_luma(th);
    float li = easu_luma(ti);
    float lj = easu_luma(tj);
    float lk = easu_luma(tk);
    float ll = easu_luma(tl);
    float ln = easu_luma(tn);
    float lo = easu_luma(to);

    vec2 dir = vec2(0.0);
    float len = 0.0;
    easu_grad(dir, len, pp, true,  false, false, false, lb, le, lf, lg, lj);
    easu_grad(dir, len, pp, false, true,  false, false, lc, lf, lg, lh, lk);
    easu_grad(dir, len, pp, false, false, true,  false, lf, li, lj, lk, ln);
    easu_grad(dir, len, pp, false, false, false, true,  lg, lj, lk, ll, lo);

    float dir_r = dot(dir, dir);
    if (dir_r < 3.0517578e-5) {
        dir = vec2(1.0, 0.0);
        len = 0.0;
    } else {
        dir *= inversesqrt(dir_r);
    }

    len *= 0.5;
    len *= len;
    float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));
    vec2 lobe_len = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 + ((1.0 / 4.0 - 0.04) - 0.5) * len;
    float clp = 1.0 / lob;

    vec3 accum_c = vec3(0.0);
    float accum_w = 0.0;
    easu_tap(accum_c, accum_w, vec2( 0.0, -1.0) - pp, dir, lobe_len, lob, clp, tb);
    easu_tap(accum_c, accum_w, vec2( 1.0, -1.0) - pp, dir, lobe_len, lob, clp, tc);
    easu_tap(accum_c, accum_w, vec2(-1.0,  0.0) - pp, dir, lobe_len, lob, clp, te);
    easu_tap(accum_c, accum_w, vec2( 0.0,  0.0) - pp, dir, lobe_len, lob, clp, tf);
    easu_tap(accum_c, accum_w, vec2( 1.0,  0.0) - pp, dir, lobe_len, lob, clp, tg);
    easu_tap(accum_c, accum_w, vec2( 2.0,  0.0) - pp, dir, lobe_len, lob, clp, th);
    easu_tap(accum_c, accum_w, vec2(-1.0,  1.0) - pp, dir, lobe_len, lob, clp, ti);
    easu_tap(accum_c, accum_w, vec2( 0.0,  1.0) - pp, dir, lobe_len, lob, clp, tj);
    easu_tap(accum_c, accum_w, vec2( 1.0,  1.0) - pp, dir, lobe_len, lob, clp, tk);
    easu_tap(accum_c, accum_w, vec2( 2.0,  1.0) - pp, dir, lobe_len, lob, clp, tl);
    easu_tap(accum_c, accum_w, vec2( 0.0,  2.0) - pp, dir, lobe_len, lob, clp, tn);
    easu_tap(accum_c, accum_w, vec2( 1.0,  2.0) - pp, dir, lobe_len, lob, clp, to);

    // Strict anti-ringing clamp against inner 2x2 quad (f, g, j, k).
    vec3 min4 = min(min(tf, tg), min(tj, tk));
    vec3 max4 = max(max(tf, tg), max(tj, tk));
    vec3 color = (abs(accum_w) > 1e-5) ? (accum_c / accum_w) : tf;
    color = clamp(color, min4, max4);
    XC_OUT(vec4(clamp(color, vec3(0.0), vec3(1.0)), 1.0));
}
)GLSL";
}

}  // namespace

struct DesktopVideoUpscaler::GlApi {
    PfnGlGetError get_error = nullptr;
    PfnGlGetString get_string = nullptr;
    PfnGlGetIntegerv get_integerv = nullptr;
    PfnGlIsEnabled is_enabled = nullptr;
    PfnGlEnable enable = nullptr;
    PfnGlDisable disable = nullptr;
    PfnGlViewport viewport = nullptr;
    PfnGlScissor scissor = nullptr;
    PfnGlPixelStorei pixel_storei = nullptr;
    PfnGlActiveTexture active_texture = nullptr;
    PfnGlGenTextures gen_textures = nullptr;
    PfnGlDeleteTextures delete_textures = nullptr;
    PfnGlBindTexture bind_texture = nullptr;
    PfnGlTexParameteri tex_parameteri = nullptr;
    PfnGlTexImage2D tex_image2d = nullptr;
    PfnGlTexSubImage2D tex_sub_image2d = nullptr;
    PfnGlDrawArrays draw_arrays = nullptr;
    PfnGlCreateShader create_shader = nullptr;
    PfnGlDeleteShader delete_shader = nullptr;
    PfnGlShaderSource shader_source = nullptr;
    PfnGlCompileShader compile_shader = nullptr;
    PfnGlGetShaderiv get_shaderiv = nullptr;
    PfnGlGetShaderInfoLog get_shader_info_log = nullptr;
    PfnGlCreateProgram create_program = nullptr;
    PfnGlDeleteProgram delete_program = nullptr;
    PfnGlAttachShader attach_shader = nullptr;
    PfnGlBindAttribLocation bind_attrib_location = nullptr;
    PfnGlLinkProgram link_program = nullptr;
    PfnGlGetProgramiv get_programiv = nullptr;
    PfnGlGetProgramInfoLog get_program_info_log = nullptr;
    PfnGlUseProgram use_program = nullptr;
    PfnGlGetUniformLocation get_uniform_location = nullptr;
    PfnGlUniform1i uniform1i = nullptr;
    PfnGlUniform1f uniform1f = nullptr;
    PfnGlUniform2f uniform2f = nullptr;
    PfnGlGenBuffers gen_buffers = nullptr;
    PfnGlDeleteBuffers delete_buffers = nullptr;
    PfnGlBindBuffer bind_buffer = nullptr;
    PfnGlBufferData buffer_data = nullptr;
    PfnGlEnableVertexAttribArray enable_vertex_attrib_array = nullptr;
    PfnGlDisableVertexAttribArray disable_vertex_attrib_array = nullptr;
    PfnGlVertexAttribPointer vertex_attrib_pointer = nullptr;
    PfnGlGetVertexAttribiv get_vertex_attribiv = nullptr;
    PfnGlGenVertexArrays gen_vertex_arrays = nullptr;
    PfnGlDeleteVertexArrays delete_vertex_arrays = nullptr;
    PfnGlBindVertexArray bind_vertex_array = nullptr;
    PfnGlGenFramebuffers gen_framebuffers = nullptr;
    PfnGlDeleteFramebuffers delete_framebuffers = nullptr;
    PfnGlBindFramebuffer bind_framebuffer = nullptr;
    PfnGlFramebufferTexture2D framebuffer_texture2d = nullptr;
    PfnGlCheckFramebufferStatus check_framebuffer_status = nullptr;

    bool load() {
        bool ok = true;
        ok &= load_gl_proc(get_error, "glGetError");
        ok &= load_gl_proc(get_string, "glGetString");
        ok &= load_gl_proc(get_integerv, "glGetIntegerv");
        ok &= load_gl_proc(is_enabled, "glIsEnabled");
        ok &= load_gl_proc(enable, "glEnable");
        ok &= load_gl_proc(disable, "glDisable");
        ok &= load_gl_proc(viewport, "glViewport");
        ok &= load_gl_proc(scissor, "glScissor");
        ok &= load_gl_proc(pixel_storei, "glPixelStorei");
        ok &= load_gl_proc(active_texture, "glActiveTexture", "glActiveTextureARB");
        ok &= load_gl_proc(gen_textures, "glGenTextures");
        ok &= load_gl_proc(delete_textures, "glDeleteTextures");
        ok &= load_gl_proc(bind_texture, "glBindTexture");
        ok &= load_gl_proc(tex_parameteri, "glTexParameteri");
        ok &= load_gl_proc(tex_image2d, "glTexImage2D");
        ok &= load_gl_proc(tex_sub_image2d, "glTexSubImage2D");
        ok &= load_gl_proc(draw_arrays, "glDrawArrays");
        ok &= load_gl_proc(create_shader, "glCreateShader");
        ok &= load_gl_proc(delete_shader, "glDeleteShader");
        ok &= load_gl_proc(shader_source, "glShaderSource");
        ok &= load_gl_proc(compile_shader, "glCompileShader");
        ok &= load_gl_proc(get_shaderiv, "glGetShaderiv");
        ok &= load_gl_proc(get_shader_info_log, "glGetShaderInfoLog");
        ok &= load_gl_proc(create_program, "glCreateProgram");
        ok &= load_gl_proc(delete_program, "glDeleteProgram");
        ok &= load_gl_proc(attach_shader, "glAttachShader");
        ok &= load_gl_proc(bind_attrib_location, "glBindAttribLocation");
        ok &= load_gl_proc(link_program, "glLinkProgram");
        ok &= load_gl_proc(get_programiv, "glGetProgramiv");
        ok &= load_gl_proc(get_program_info_log, "glGetProgramInfoLog");
        ok &= load_gl_proc(use_program, "glUseProgram");
        ok &= load_gl_proc(get_uniform_location, "glGetUniformLocation");
        ok &= load_gl_proc(uniform1i, "glUniform1i");
        ok &= load_gl_proc(uniform1f, "glUniform1f");
        ok &= load_gl_proc(uniform2f, "glUniform2f");
        ok &= load_gl_proc(gen_buffers, "glGenBuffers", "glGenBuffersARB");
        ok &= load_gl_proc(delete_buffers, "glDeleteBuffers", "glDeleteBuffersARB");
        ok &= load_gl_proc(bind_buffer, "glBindBuffer", "glBindBufferARB");
        ok &= load_gl_proc(buffer_data, "glBufferData", "glBufferDataARB");
        ok &= load_gl_proc(enable_vertex_attrib_array, "glEnableVertexAttribArray");
        ok &= load_gl_proc(disable_vertex_attrib_array, "glDisableVertexAttribArray");
        ok &= load_gl_proc(vertex_attrib_pointer, "glVertexAttribPointer");
        ok &= load_gl_proc(get_vertex_attribiv, "glGetVertexAttribiv");
        ok &= load_gl_proc(gen_framebuffers, "glGenFramebuffers", "glGenFramebuffersEXT");
        ok &= load_gl_proc(delete_framebuffers, "glDeleteFramebuffers", "glDeleteFramebuffersEXT");
        ok &= load_gl_proc(bind_framebuffer, "glBindFramebuffer", "glBindFramebufferEXT");
        ok &= load_gl_proc(framebuffer_texture2d, "glFramebufferTexture2D",
                           "glFramebufferTexture2DEXT");
        ok &= load_gl_proc(check_framebuffer_status, "glCheckFramebufferStatus",
                           "glCheckFramebufferStatusEXT");

        // Optional VAO functions (mandatory in Core Profile, absent in legacy GL 2.1 / GLES 2.0).
        (void)load_gl_proc(gen_vertex_arrays, "glGenVertexArrays", "glGenVertexArraysAPPLE");
        (void)load_gl_proc(delete_vertex_arrays, "glDeleteVertexArrays",
                           "glDeleteVertexArraysAPPLE");
        (void)load_gl_proc(bind_vertex_array, "glBindVertexArray", "glBindVertexArrayAPPLE");
        return ok;
    }
};

struct DesktopVideoUpscaler::SavedGlState {
    GLint program = 0;
    GLint fbo = 0;
    GLint viewport[4] = {0, 0, 0, 0};
    GLint scissor_box[4] = {0, 0, 0, 0};
    GLboolean scissor_enabled = kGlFalse;
    GLboolean blend_enabled = kGlFalse;
    GLboolean depth_enabled = kGlFalse;
    GLboolean cull_enabled = kGlFalse;
    GLboolean stencil_enabled = kGlFalse;
    GLint active_texture = static_cast<GLint>(kGlTexture0);
    GLint tex2d[3] = {0, 0, 0};
    GLint array_buffer = 0;
    GLint vao = 0;
    GLint attrib0_enabled = 0;
    GLint unpack_alignment = 4;
    GLint unpack_row_length = 0;
};

DesktopVideoUpscaler::DesktopVideoUpscaler() : gl_(new GlApi()) {}

DesktopVideoUpscaler::~DesktopVideoUpscaler() {
    reset();
    delete gl_;
    gl_ = nullptr;
}

void DesktopVideoUpscaler::save_gl_state(SavedGlState &s) const {
    gl_->get_integerv(kGlCurrentProgram, &s.program);
    gl_->get_integerv(kGlFramebufferBinding, &s.fbo);
    gl_->get_integerv(kGlViewport, s.viewport);
    gl_->get_integerv(kGlScissorBox, s.scissor_box);
    s.scissor_enabled = gl_->is_enabled(kGlScissorTest);
    s.blend_enabled = gl_->is_enabled(kGlBlend);
    s.depth_enabled = gl_->is_enabled(kGlDepthTest);
    s.cull_enabled = gl_->is_enabled(kGlCullFace);
    s.stencil_enabled = gl_->is_enabled(kGlStencilTest);
    gl_->get_integerv(kGlActiveTexture, &s.active_texture);
    for (int i = 0; i < 3; ++i) {
        gl_->active_texture(kGlTexture0 + static_cast<GLenum>(i));
        gl_->get_integerv(kGlTextureBinding2D, &s.tex2d[i]);
    }
    gl_->active_texture(static_cast<GLenum>(s.active_texture));
    gl_->get_integerv(kGlArrayBufferBinding, &s.array_buffer);
    if (has_vao_) {
        gl_->get_integerv(kGlVertexArrayBinding, &s.vao);
    } else {
        gl_->get_vertex_attribiv(0, kGlVertexAttribArrayEnabled, &s.attrib0_enabled);
    }
    gl_->get_integerv(kGlUnpackAlignment, &s.unpack_alignment);
    if (has_unpack_row_length_) {
        gl_->get_integerv(kGlUnpackRowLength, &s.unpack_row_length);
    }
}

void DesktopVideoUpscaler::restore_gl_state(const SavedGlState &s) const {
    gl_->bind_framebuffer(kGlFramebuffer, static_cast<GLuint>(s.fbo));
    gl_->viewport(s.viewport[0], s.viewport[1], s.viewport[2], s.viewport[3]);
    gl_->scissor(s.scissor_box[0], s.scissor_box[1], s.scissor_box[2], s.scissor_box[3]);
    if (s.scissor_enabled) gl_->enable(kGlScissorTest);
    else gl_->disable(kGlScissorTest);
    if (s.blend_enabled) gl_->enable(kGlBlend);
    else gl_->disable(kGlBlend);
    if (s.depth_enabled) gl_->enable(kGlDepthTest);
    else gl_->disable(kGlDepthTest);
    if (s.cull_enabled) gl_->enable(kGlCullFace);
    else gl_->disable(kGlCullFace);
    if (s.stencil_enabled) gl_->enable(kGlStencilTest);
    else gl_->disable(kGlStencilTest);
    for (int i = 0; i < 3; ++i) {
        gl_->active_texture(kGlTexture0 + static_cast<GLenum>(i));
        gl_->bind_texture(kGlTexture2D, static_cast<GLuint>(s.tex2d[i]));
    }
    gl_->active_texture(static_cast<GLenum>(s.active_texture));
    if (has_vao_) {
        gl_->bind_vertex_array(static_cast<GLuint>(s.vao));
    } else if (!s.attrib0_enabled) {
        gl_->disable_vertex_attrib_array(0);
    }
    gl_->bind_buffer(kGlArrayBuffer, static_cast<GLuint>(s.array_buffer));
    gl_->pixel_storei(kGlUnpackAlignment, s.unpack_alignment);
    if (has_unpack_row_length_) {
        gl_->pixel_storei(kGlUnpackRowLength, s.unpack_row_length);
    }
    gl_->use_program(static_cast<GLuint>(s.program));
}

bool DesktopVideoUpscaler::compile_programs(DesktopGlShaderDialect dialect) {
    if (dialect == DesktopGlShaderDialect::Unsupported) return false;

    auto compile_shader = [&](GLenum type, const std::string &src, const char *label) -> GLuint {
        GLuint sh = gl_->create_shader(type);
        if (!sh) return 0;
        const GLchar *ptr = src.c_str();
        const GLint len = static_cast<GLint>(src.size());
        gl_->shader_source(sh, 1, &ptr, &len);
        gl_->compile_shader(sh);
        GLint ok = 0;
        gl_->get_shaderiv(sh, kGlCompileStatus, &ok);
        if (!ok) {
            GLint log_len = 0;
            gl_->get_shaderiv(sh, kGlInfoLogLength, &log_len);
            std::string log(static_cast<size_t>(std::max(log_len, 1)), '\0');
            GLsizei written = 0;
            gl_->get_shader_info_log(sh, static_cast<GLsizei>(log.size()), &written, log.data());
            LOGW("video", "GLSL compile failed (%s): %s", label, log.c_str());
            gl_->delete_shader(sh);
            return 0;
        }
        return sh;
    };

    auto link_program = [&](const std::string &vs_src, const std::string &fs_src,
                            const char *label) -> GLuint {
        GLuint vs = compile_shader(kGlVertexShader, vs_src, label);
        if (!vs) return 0;
        GLuint fs = compile_shader(kGlFragmentShader, fs_src, label);
        if (!fs) {
            gl_->delete_shader(vs);
            return 0;
        }
        GLuint prog = gl_->create_program();
        if (!prog) {
            gl_->delete_shader(vs);
            gl_->delete_shader(fs);
            return 0;
        }
        gl_->attach_shader(prog, vs);
        gl_->attach_shader(prog, fs);
        gl_->bind_attrib_location(prog, 0, "a_pos");
        gl_->link_program(prog);
        gl_->delete_shader(vs);
        gl_->delete_shader(fs);
        GLint ok = 0;
        gl_->get_programiv(prog, kGlLinkStatus, &ok);
        if (!ok) {
            GLint log_len = 0;
            gl_->get_programiv(prog, kGlInfoLogLength, &log_len);
            std::string log(static_cast<size_t>(std::max(log_len, 1)), '\0');
            GLsizei written = 0;
            gl_->get_program_info_log(prog, static_cast<GLsizei>(log.size()), &written, log.data());
            LOGW("video", "GLSL link failed (%s): %s", label, log.c_str());
            gl_->delete_program(prog);
            return 0;
        }
        return prog;
    };

    const std::string vs = vertex_shader_source(dialect);
    prog_yuv_ = link_program(vs, build_yuv_only_fragment(dialect), "yuv");
    prog_rcas_yuv_ = link_program(vs, build_rcas_yuv_fragment(dialect), "rcas-yuv");
    prog_easu_yuv_ = link_program(vs, build_easu_yuv_fragment(dialect), "easu-yuv");
    prog_rcas_rgb_ = link_program(vs, build_rcas_rgb_fragment(dialect), "rcas-rgb");
    if (!prog_yuv_ || !prog_rcas_yuv_ || !prog_easu_yuv_ || !prog_rcas_rgb_) {
        return false;
    }
    return true;
}

bool DesktopVideoUpscaler::init_gl_locked(SDL_Renderer *renderer, bool is_gles) {
    // Flush SDL once so the renderer's GL context is guaranteed current on the main thread.
    SDL_RenderFlush(renderer);
    if (!gl_->load()) {
        state_.mark_failed("missing required OpenGL entry points");
        return false;
    }
    const char *ver = reinterpret_cast<const char *>(gl_->get_string(kGlVersion));
    if (!ver || ver[0] == '\0') {
        state_.mark_failed("no current OpenGL context");
        return false;
    }
    bool detected_gles = is_gles;
    int gl_major = 2;
    int gl_minor = 0;
    parse_gl_version(ver, detected_gles, gl_major, gl_minor);
    is_gles_ = detected_gles;
    const bool has_vao_procs =
        gl_->gen_vertex_arrays && gl_->delete_vertex_arrays && gl_->bind_vertex_array;
    has_vao_ = desktop_should_use_gl_vao(gl_major, has_vao_procs);
    has_unpack_row_length_ = !is_gles_ || gl_major >= 3;

    DesktopGlShaderDialect dialect =
        select_desktop_gl_shader_dialect(is_gles_, gl_major, gl_minor, has_vao_);
    if (dialect == DesktopGlShaderDialect::Unsupported) {
        destroy_gl_objects();
        state_.mark_failed(is_gles_ ? "OpenGL ES 3.0+ required" : "OpenGL 2.1+ required");
        return false;
    }

    SavedGlState saved{};
    save_gl_state(saved);

    // Fullscreen quad triangle strip in NDC (-1..1).
    static constexpr float kQuadVerts[8] = {
        -1.0f, -1.0f,
         1.0f, -1.0f,
        -1.0f,  1.0f,
         1.0f,  1.0f,
    };

    if (has_vao_) {
        while (gl_->get_error() != 0u) {}
        gl_->gen_vertex_arrays(1, &vao_);
        if (vao_ != 0 && gl_->get_error() == 0u) {
            gl_->bind_vertex_array(vao_);
        } else {
            vao_ = 0;
            has_vao_ = false;
            dialect = select_desktop_gl_shader_dialect(is_gles_, gl_major, gl_minor, false);
        }
    }
    gl_->gen_buffers(1, &vbo_);
    gl_->bind_buffer(kGlArrayBuffer, vbo_);
    gl_->buffer_data(kGlArrayBuffer, static_cast<GLsizeiptr>(sizeof(kQuadVerts)), kQuadVerts,
                     kGlStaticDraw);
    if (has_vao_) {
        gl_->enable_vertex_attrib_array(0);
        gl_->vertex_attrib_pointer(0, 2, kGlFloat, kGlFalse, 2 * static_cast<GLsizei>(sizeof(float)),
                                   nullptr);
    }

    const bool ok = compile_programs(dialect);
    restore_gl_state(saved);
    if (!ok) {
        destroy_gl_objects();
        state_.mark_failed("GLSL shader compile/link failed");
        return false;
    }

    bound_renderer_ = renderer;
    state_.mark_ready();
    LOGI("video", "Desktop GPU upscaler ready (renderer=%s, gl=%s, vao=%s)",
         state_.renderer_name().c_str(), ver, has_vao_ ? "yes" : "no");
    return true;
}

bool DesktopVideoUpscaler::ensure_ready(SDL_Renderer *renderer) {
    if (!renderer) return false;
    if (bound_renderer_ != nullptr && bound_renderer_ != renderer) {
        reset();
    }
    SDL_RendererInfo info{};
    if (SDL_GetRendererInfo(renderer, &info) != 0 || !info.name) {
        state_.mark_failed("SDL_GetRendererInfo failed");
        if (state_.should_log_fallback()) {
            LOGW("video", "Desktop GPU upscaling unavailable (%s); falling back to SDL scaling",
                 state_.fallback_reason().c_str());
        }
        return false;
    }
    const std::string_view rname(info.name);
    if (!state_.begin_renderer(rname)) {
        if (state_.should_log_fallback()) {
            if (!state_.renderer_supported()) {
                LOGI("video",
                     "Desktop GPU upscaling requires OpenGL renderer (active=%s); using standard SDL scaling",
                     info.name);
            } else {
                LOGW("video", "Desktop GPU upscaling disabled (%s); using standard SDL scaling",
                     state_.fallback_reason().c_str());
            }
        }
        return false;
    }
    if (state_.ready()) return true;

    const bool is_gles = (rname == "opengles2" || rname == "opengles");
    if (!init_gl_locked(renderer, is_gles)) {
        if (state_.should_log_fallback()) {
            LOGW("video", "Desktop GPU upscaler init failed (%s); falling back to SDL scaling",
                 state_.fallback_reason().c_str());
        }
        return false;
    }
    return true;
}

bool DesktopVideoUpscaler::ensure_cpu_textures(const CpuFrameView &frame) {
    if (frame.width <= 0 || frame.height <= 0 || !frame.y_plane || !frame.uv_or_u_plane) {
        return false;
    }
    const bool is_iyuv = (frame.layout == CpuPixelLayout::Iyuv);
    if (is_iyuv && !frame.v_plane) return false;

    const int uv_w = (frame.width + 1) / 2;
    const int uv_h = (frame.height + 1) / 2;
    const bool stride_ok =
        desktop_plane_stride_supported(frame.width, frame.y_stride, 1, has_unpack_row_length_) &&
        (is_iyuv
             ? (desktop_plane_stride_supported(uv_w, frame.uv_or_u_stride, 1,
                                               has_unpack_row_length_) &&
                desktop_plane_stride_supported(uv_w, frame.v_stride, 1, has_unpack_row_length_))
             : desktop_plane_stride_supported(uv_w, frame.uv_or_u_stride, 2,
                                              has_unpack_row_length_));
    if (!stride_ok) {
        state_.mark_failed("unsupported unpacked plane stride");
        if (state_.should_log_fallback()) {
            LOGW("video", "Desktop GPU upscaler disabled (%s); falling back to SDL scaling",
                 state_.fallback_reason().c_str());
        }
        return false;
    }

    const bool realloc = !cpu_textures_allocated_ || cpu_w_ != frame.width ||
                         cpu_h_ != frame.height || cpu_layout_ != frame.layout;
    const bool need_upload = realloc || frame.frame_seq == 0 || frame.frame_seq != cpu_uploaded_seq_;

    if (realloc) {
        if (cpu_textures_allocated_) {
            gl_->delete_textures(3, cpu_tex_);
            cpu_tex_[0] = cpu_tex_[1] = cpu_tex_[2] = 0;
            cpu_textures_allocated_ = false;
        }
        gl_->gen_textures(3, cpu_tex_);
        for (int i = 0; i < 3; ++i) {
            gl_->bind_texture(kGlTexture2D, cpu_tex_[i]);
            gl_->tex_parameteri(kGlTexture2D, kGlTextureMinFilter, kGlLinear);
            gl_->tex_parameteri(kGlTexture2D, kGlTextureMagFilter, kGlLinear);
            gl_->tex_parameteri(kGlTexture2D, kGlTextureWrapS, kGlClampToEdge);
            gl_->tex_parameteri(kGlTexture2D, kGlTextureWrapT, kGlClampToEdge);
        }
        cpu_w_ = frame.width;
        cpu_h_ = frame.height;
        cpu_layout_ = frame.layout;
        cpu_textures_allocated_ = true;
    }

    if (need_upload) {
        gl_->pixel_storei(kGlUnpackAlignment, 1);

        auto upload_plane = [&](GLuint tex, GLint internal_fmt, GLenum fmt, int w, int h,
                                const uint8_t *data, int stride, int pixel_bytes) {
            gl_->bind_texture(kGlTexture2D, tex);
            if (has_unpack_row_length_) {
                const int row_pixels =
                    (stride > w * pixel_bytes) ? (stride / pixel_bytes) : 0;
                gl_->pixel_storei(kGlUnpackRowLength, row_pixels);
            }
            if (realloc) {
                gl_->tex_image2d(kGlTexture2D, 0, internal_fmt, w, h, 0, fmt, kGlUnsignedByte,
                                 data);
            } else {
                gl_->tex_sub_image2d(kGlTexture2D, 0, 0, 0, w, h, fmt, kGlUnsignedByte, data);
            }
        };

        if (realloc) {
            while (gl_->get_error() != 0u) {}
        }
        upload_plane(cpu_tex_[0], static_cast<GLint>(kGlR8), kGlRed, frame.width, frame.height,
                     frame.y_plane, frame.y_stride, 1);
        if (!is_iyuv) {
            upload_plane(cpu_tex_[1], static_cast<GLint>(kGlRg8), kGlRg, uv_w, uv_h,
                         frame.uv_or_u_plane, frame.uv_or_u_stride, 2);
        } else {
            upload_plane(cpu_tex_[1], static_cast<GLint>(kGlR8), kGlRed, uv_w, uv_h,
                         frame.uv_or_u_plane, frame.uv_or_u_stride, 1);
            upload_plane(cpu_tex_[2], static_cast<GLint>(kGlR8), kGlRed, uv_w, uv_h,
                         frame.v_plane, frame.v_stride, 1);
        }
        if (has_unpack_row_length_) {
            gl_->pixel_storei(kGlUnpackRowLength, 0);
        }
        if (realloc && gl_->get_error() != 0u) {
            gl_->delete_textures(3, cpu_tex_);
            cpu_tex_[0] = cpu_tex_[1] = cpu_tex_[2] = 0;
            cpu_textures_allocated_ = false;
            state_.mark_failed("OpenGL R8/RG8 texture allocation failed");
            if (state_.should_log_fallback()) {
                LOGW("video", "Desktop GPU upscaler disabled (%s); falling back to SDL scaling",
                     state_.fallback_reason().c_str());
            }
            return false;
        }
        cpu_uploaded_seq_ = frame.frame_seq;
    }
    return true;
}

bool DesktopVideoUpscaler::ensure_intermediate_fbo(int width, int height) {
    if (width <= 0 || height <= 0) return false;
    if (fbo_ != 0 && fbo_tex_ != 0 && fbo_w_ == width && fbo_h_ == height) return true;

    if (fbo_tex_ != 0) {
        gl_->delete_textures(1, &fbo_tex_);
        fbo_tex_ = 0;
    }
    if (fbo_ == 0) {
        gl_->gen_framebuffers(1, &fbo_);
    }
    gl_->gen_textures(1, &fbo_tex_);
    gl_->bind_texture(kGlTexture2D, fbo_tex_);
    gl_->tex_parameteri(kGlTexture2D, kGlTextureMinFilter, kGlLinear);
    gl_->tex_parameteri(kGlTexture2D, kGlTextureMagFilter, kGlLinear);
    gl_->tex_parameteri(kGlTexture2D, kGlTextureWrapS, kGlClampToEdge);
    gl_->tex_parameteri(kGlTexture2D, kGlTextureWrapT, kGlClampToEdge);
    gl_->tex_image2d(kGlTexture2D, 0, static_cast<GLint>(kGlRgba8), width, height, 0, kGlRgba,
                     kGlUnsignedByte, nullptr);

    gl_->bind_framebuffer(kGlFramebuffer, fbo_);
    gl_->framebuffer_texture2d(kGlFramebuffer, kGlColorAttachment0, kGlTexture2D, fbo_tex_, 0);
    const GLenum status = gl_->check_framebuffer_status(kGlFramebuffer);
    if (status != kGlFramebufferComplete) {
        LOGW("video", "Desktop GPU upscaler intermediate FBO incomplete (status=0x%x)", status);
        gl_->delete_textures(1, &fbo_tex_);
        fbo_tex_ = 0;
        fbo_w_ = 0;
        fbo_h_ = 0;
        return false;
    }
    fbo_w_ = width;
    fbo_h_ = height;
    return true;
}

bool DesktopVideoUpscaler::render_pipeline(SDL_Renderer *renderer, int src_w, int src_h,
                                           int pixel_layout_id, DesktopYuvColorMode color_mode,
                                           uint32_t tex0, uint32_t tex1, uint32_t tex2,
                                           const CpuFrameView *cpu_frame, const SDL_Rect *dst,
                                           int aspect_mode, DesktopVideoUpscalingMode mode,
                                           int sharpness_pct, bool external_dmabuf) {
    if (!renderer || src_w <= 0 || src_h <= 0) return false;
    // Never bypass SDL render-target textures (e.g. cached UI layers).
    if (SDL_GetRenderTarget(renderer) != nullptr) return false;

    int out_w = 0;
    int out_h = 0;
    if (SDL_GetRendererOutputSize(renderer, &out_w, &out_h) != 0 || out_w <= 0 || out_h <= 0) {
        return false;
    }
    int log_w = 0;
    int log_h = 0;
    SDL_RenderGetLogicalSize(renderer, &log_w, &log_h);
    const VideoRect logical_dst =
        dst ? VideoRect{dst->x, dst->y, dst->w, dst->h} : VideoRect{};
    const GlViewportRect vp = compute_gl_video_viewport(
        out_w, out_h, log_w, log_h, dst != nullptr, logical_dst, src_w, src_h, aspect_mode);
    if (!vp.valid()) return false;

    const DesktopUpscalerPassPlan plan =
        plan_upscaler_passes(mode, src_w, src_h, vp.w, vp.h, external_dmabuf);
    if (plan == DesktopUpscalerPassPlan::Bypass) return false;

    if (!ensure_ready(renderer)) return false;

    SDL_RenderFlush(renderer);

    SavedGlState saved{};
    save_gl_state(saved);

    if (cpu_frame != nullptr) {
        if (!ensure_cpu_textures(*cpu_frame)) {
            restore_gl_state(saved);
            return false;
        }
        tex0 = cpu_tex_[0];
        tex1 = cpu_tex_[1];
        tex2 = cpu_tex_[2];
    }

    gl_->disable(kGlBlend);
    gl_->disable(kGlDepthTest);
    gl_->disable(kGlCullFace);
    gl_->disable(kGlStencilTest);

    auto bind_quad = [&]() {
        if (has_vao_) {
            gl_->bind_vertex_array(vao_);
        } else {
            gl_->bind_buffer(kGlArrayBuffer, vbo_);
            gl_->enable_vertex_attrib_array(0);
            gl_->vertex_attrib_pointer(0, 2, kGlFloat, kGlFalse,
                                       2 * static_cast<GLsizei>(sizeof(float)), nullptr);
        }
    };

    auto bind_yuv_textures = [&](GLuint prog) {
        gl_->active_texture(kGlTexture0);
        gl_->bind_texture(kGlTexture2D, tex0);
        gl_->active_texture(kGlTexture0 + 1);
        gl_->bind_texture(kGlTexture2D, tex1);
        gl_->active_texture(kGlTexture0 + 2);
        gl_->bind_texture(kGlTexture2D, tex2 != 0 ? tex2 : tex1);
        gl_->uniform1i(gl_->get_uniform_location(prog, "u_tex0"), 0);
        gl_->uniform1i(gl_->get_uniform_location(prog, "u_tex1"), 1);
        gl_->uniform1i(gl_->get_uniform_location(prog, "u_tex2"), 2);
        gl_->uniform1i(gl_->get_uniform_location(prog, "u_pixel_layout"), pixel_layout_id);
        gl_->uniform1i(gl_->get_uniform_location(prog, "u_color_mode"),
                       static_cast<int>(color_mode));
    };

    const float sharpness = rcas_sharpness_attenuation(sharpness_pct);
    bool drew = false;

    if (plan == DesktopUpscalerPassPlan::EasuAndRcas) {
        gl_->disable(kGlScissorTest);
        if (ensure_intermediate_fbo(vp.w, vp.h)) {
            // Pass 1: EASU 12-tap edge-adaptive directional upsampling -> intermediate FBO.
            gl_->bind_framebuffer(kGlFramebuffer, fbo_);
            gl_->viewport(0, 0, vp.w, vp.h);
            gl_->use_program(prog_easu_yuv_);
            bind_yuv_textures(prog_easu_yuv_);
            gl_->uniform1f(gl_->get_uniform_location(prog_easu_yuv_, "u_flip_y"), 1.0f);
            gl_->uniform2f(gl_->get_uniform_location(prog_easu_yuv_, "u_src_size"),
                           static_cast<float>(src_w), static_cast<float>(src_h));
            gl_->uniform2f(gl_->get_uniform_location(prog_easu_yuv_, "u_inv_src_size"),
                           1.0f / static_cast<float>(src_w), 1.0f / static_cast<float>(src_h));
            bind_quad();
            gl_->draw_arrays(kGlTriangleStrip, 0, 4);

            // Pass 2: RCAS 5-tap contrast-adaptive sharpening -> original framebuffer.
            gl_->bind_framebuffer(kGlFramebuffer, static_cast<GLuint>(saved.fbo));
            if (saved.scissor_enabled) {
                gl_->enable(kGlScissorTest);
                gl_->scissor(saved.scissor_box[0], saved.scissor_box[1], saved.scissor_box[2],
                             saved.scissor_box[3]);
            }
            gl_->viewport(vp.x, vp.y, vp.w, vp.h);
            gl_->use_program(prog_rcas_rgb_);
            gl_->active_texture(kGlTexture0);
            gl_->bind_texture(kGlTexture2D, fbo_tex_);
            gl_->uniform1i(gl_->get_uniform_location(prog_rcas_rgb_, "u_tex0"), 0);
            gl_->uniform1f(gl_->get_uniform_location(prog_rcas_rgb_, "u_flip_y"), 0.0f);
            gl_->uniform2f(gl_->get_uniform_location(prog_rcas_rgb_, "u_inv_src_size"),
                           1.0f / static_cast<float>(vp.w), 1.0f / static_cast<float>(vp.h));
            gl_->uniform1f(gl_->get_uniform_location(prog_rcas_rgb_, "u_sharpness"), sharpness);
            bind_quad();
            gl_->draw_arrays(kGlTriangleStrip, 0, 4);
            drew = true;
        } else {
            // FBO allocation failed: fail closed to standard SDL path unless DMABUF requires GL.
            state_.mark_failed("intermediate FBO creation failed");
            if (state_.should_log_fallback()) {
                LOGW("video", "Desktop GPU upscaler FBO failed; falling back to SDL scaling");
            }
        }
    } else if (plan == DesktopUpscalerPassPlan::RcasOnly) {
        gl_->bind_framebuffer(kGlFramebuffer, static_cast<GLuint>(saved.fbo));
        if (saved.scissor_enabled) {
            gl_->enable(kGlScissorTest);
            gl_->scissor(saved.scissor_box[0], saved.scissor_box[1], saved.scissor_box[2],
                         saved.scissor_box[3]);
        } else {
            gl_->disable(kGlScissorTest);
        }
        gl_->viewport(vp.x, vp.y, vp.w, vp.h);
        gl_->use_program(prog_rcas_yuv_);
        bind_yuv_textures(prog_rcas_yuv_);
        gl_->uniform1f(gl_->get_uniform_location(prog_rcas_yuv_, "u_flip_y"), 1.0f);
        gl_->uniform2f(gl_->get_uniform_location(prog_rcas_yuv_, "u_inv_src_size"),
                       1.0f / static_cast<float>(src_w), 1.0f / static_cast<float>(src_h));
        gl_->uniform1f(gl_->get_uniform_location(prog_rcas_yuv_, "u_sharpness"), sharpness);
        bind_quad();
        gl_->draw_arrays(kGlTriangleStrip, 0, 4);
        drew = true;
    } else if (plan == DesktopUpscalerPassPlan::YuvOnly) {
        gl_->bind_framebuffer(kGlFramebuffer, static_cast<GLuint>(saved.fbo));
        if (saved.scissor_enabled) {
            gl_->enable(kGlScissorTest);
            gl_->scissor(saved.scissor_box[0], saved.scissor_box[1], saved.scissor_box[2],
                         saved.scissor_box[3]);
        } else {
            gl_->disable(kGlScissorTest);
        }
        gl_->viewport(vp.x, vp.y, vp.w, vp.h);
        gl_->use_program(prog_yuv_);
        bind_yuv_textures(prog_yuv_);
        gl_->uniform1f(gl_->get_uniform_location(prog_yuv_, "u_flip_y"), 1.0f);
        bind_quad();
        gl_->draw_arrays(kGlTriangleStrip, 0, 4);
        drew = true;
    }

    restore_gl_state(saved);
    return drew;
}

bool DesktopVideoUpscaler::render_cpu_frame(SDL_Renderer *renderer, const CpuFrameView &frame,
                                            const SDL_Rect *dst, int aspect_mode,
                                            DesktopVideoUpscalingMode mode, int sharpness_pct) {
    if (mode == DesktopVideoUpscalingMode::Off) return false;
    const int layout_id = (frame.layout == CpuPixelLayout::Nv12) ? 0 : 1;
    return render_pipeline(renderer, frame.width, frame.height, layout_id, frame.color_mode, 0, 0,
                           0, &frame, dst, aspect_mode, mode, sharpness_pct, false);
}

bool DesktopVideoUpscaler::render_external_nv12(SDL_Renderer *renderer,
                                                const ExternalNv12View &view, const SDL_Rect *dst,
                                                int aspect_mode, DesktopVideoUpscalingMode mode,
                                                int sharpness_pct) {
    if (view.y_tex == 0 || view.uv_tex == 0) return false;
    return render_pipeline(renderer, view.width, view.height, 0, view.color_mode, view.y_tex,
                           view.uv_tex, view.uv_tex, nullptr, dst, aspect_mode, mode, sharpness_pct,
                           true);
}

void DesktopVideoUpscaler::destroy_gl_objects() {
    if (gl_ && gl_->delete_program) {
        if (prog_yuv_) gl_->delete_program(prog_yuv_);
        if (prog_rcas_yuv_) gl_->delete_program(prog_rcas_yuv_);
        if (prog_easu_yuv_) gl_->delete_program(prog_easu_yuv_);
        if (prog_rcas_rgb_) gl_->delete_program(prog_rcas_rgb_);
    }
    prog_yuv_ = prog_rcas_yuv_ = prog_easu_yuv_ = prog_rcas_rgb_ = 0;

    if (gl_ && gl_->delete_framebuffers && fbo_) {
        gl_->delete_framebuffers(1, &fbo_);
    }
    fbo_ = 0;
    if (gl_ && gl_->delete_textures && fbo_tex_) {
        gl_->delete_textures(1, &fbo_tex_);
    }
    fbo_tex_ = 0;
    fbo_w_ = fbo_h_ = 0;

    if (gl_ && gl_->delete_textures && cpu_textures_allocated_) {
        gl_->delete_textures(3, cpu_tex_);
    }
    cpu_tex_[0] = cpu_tex_[1] = cpu_tex_[2] = 0;
    cpu_w_ = cpu_h_ = 0;
    cpu_uploaded_seq_ = 0;
    cpu_textures_allocated_ = false;

    if (gl_ && gl_->delete_buffers && vbo_) {
        gl_->delete_buffers(1, &vbo_);
    }
    vbo_ = 0;
    if (gl_ && has_vao_ && gl_->delete_vertex_arrays && vao_) {
        gl_->delete_vertex_arrays(1, &vao_);
    }
    vao_ = 0;

    bound_renderer_ = nullptr;
    is_gles_ = false;
    has_vao_ = false;
    has_unpack_row_length_ = false;
}

void DesktopVideoUpscaler::reset() {
    destroy_gl_objects();
    state_.reset();
}

}  // namespace xs::desktop
