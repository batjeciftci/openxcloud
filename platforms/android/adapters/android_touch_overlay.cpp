#include "adapters/android_touch_overlay.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <vector>

namespace xs::android {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr int kCircleSegments = 32;
constexpr int kCornerSegments = 8;

struct Rgba {
    uint8_t r, g, b, a;
};

// Palette matching OpenXCloud XDS tokens (#7CF25A Signal Lime active highlight).
constexpr Rgba kGlassFill{18, 20, 24, 108};
constexpr Rgba kGlassFillSubtle{18, 20, 24, 78};
constexpr Rgba kGlassBorder{255, 255, 255, 118};
constexpr Rgba kGlassBorderSubtle{255, 255, 255, 82};
constexpr Rgba kActiveLime{124, 242, 90, 232};     // #7CF25A
constexpr Rgba kActiveLimeFill{124, 242, 90, 68};
constexpr Rgba kKnobIdle{236, 240, 245, 150};
constexpr Rgba kKnobActive{124, 242, 90, 210};
constexpr Rgba kLabelWhite{248, 250, 252, 224};
constexpr Rgba kLabelMuted{226, 232, 240, 178};

// Subtle Xbox face button tints on translucent dark glass.
constexpr Rgba kTintA{50, 180, 90, 220};    // green
constexpr Rgba kTintB{224, 74, 74, 220};    // red
constexpr Rgba kTintX{56, 146, 232, 220};   // blue
constexpr Rgba kTintY{232, 184, 56, 220};   // amber

SDL_Color to_sdl(Rgba c) { return {c.r, c.g, c.b, c.a}; }

// Simple RAII saver to render edge-to-edge in physical pixels and restore caller state.
struct RendererStateGuard {
    SDL_Renderer *ren = nullptr;
    int saved_lw = 0;
    int saved_lh = 0;
    SDL_BlendMode saved_blend = SDL_BLENDMODE_BLEND;
    Uint8 saved_r = 0;
    Uint8 saved_g = 0;
    Uint8 saved_b = 0;
    Uint8 saved_a = 0;
    int out_w = 0;
    int out_h = 0;

    explicit RendererStateGuard(SDL_Renderer *r) : ren(r) {
        if (!ren) return;
        SDL_RenderGetLogicalSize(ren, &saved_lw, &saved_lh);
        SDL_GetRenderDrawBlendMode(ren, &saved_blend);
        SDL_GetRenderDrawColor(ren, &saved_r, &saved_g, &saved_b, &saved_a);
        SDL_GetRendererOutputSize(ren, &out_w, &out_h);
        if (saved_lw != 0 || saved_lh != 0) {
            SDL_RenderSetLogicalSize(ren, 0, 0);
        }
        SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    }

    ~RendererStateGuard() {
        if (!ren) return;
        if (saved_lw != 0 || saved_lh != 0) {
            SDL_RenderSetLogicalSize(ren, saved_lw, saved_lh);
        }
        SDL_SetRenderDrawColor(ren, saved_r, saved_g, saved_b, saved_a);
        SDL_SetRenderDrawBlendMode(ren, saved_blend);
    }
};

void push_filled_circle(std::vector<SDL_Vertex> &verts, std::vector<int> &indices,
                        float cx, float cy, float r, Rgba color, int segments = kCircleSegments) {
    const int base = static_cast<int>(verts.size());
    const SDL_Color col = to_sdl(color);
    verts.push_back({{cx, cy}, col, {0, 0}});
    for (int i = 0; i <= segments; ++i) {
        const float ang = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(segments);
        verts.push_back({{cx + std::cos(ang) * r, cy + std::sin(ang) * r}, col, {0, 0}});
    }
    for (int i = 1; i <= segments; ++i) {
        indices.push_back(base);
        indices.push_back(base + i);
        indices.push_back(base + i + 1);
    }
}

void push_ring(std::vector<SDL_Vertex> &verts, std::vector<int> &indices,
               float cx, float cy, float r_outer, float thickness, Rgba color,
               int segments = kCircleSegments) {
    const float r_inner = std::max(0.0f, r_outer - thickness);
    const int base = static_cast<int>(verts.size());
    const SDL_Color col = to_sdl(color);
    for (int i = 0; i <= segments; ++i) {
        const float ang = (2.0f * kPi * static_cast<float>(i)) / static_cast<float>(segments);
        const float ca = std::cos(ang);
        const float sa = std::sin(ang);
        verts.push_back({{cx + ca * r_outer, cy + sa * r_outer}, col, {0, 0}});
        verts.push_back({{cx + ca * r_inner, cy + sa * r_inner}, col, {0, 0}});
    }
    for (int i = 0; i < segments; ++i) {
        const int a = base + i * 2;
        indices.push_back(a);
        indices.push_back(a + 1);
        indices.push_back(a + 2);
        indices.push_back(a + 1);
        indices.push_back(a + 3);
        indices.push_back(a + 2);
    }
}

void push_filled_pill(std::vector<SDL_Vertex> &verts, std::vector<int> &indices,
                      float x, float y, float w, float h, float r, Rgba color) {
    if (w <= 0.0f || h <= 0.0f) return;
    const float rad = std::min(r, std::min(w, h) * 0.5f);
    const float cx_mid = x + w * 0.5f;
    const float cy_mid = y + h * 0.5f;
    const int base = static_cast<int>(verts.size());
    const SDL_Color col = to_sdl(color);
    verts.push_back({{cx_mid, cy_mid}, col, {0, 0}});

    const struct {
        float cx, cy, start_ang;
    } corners[4] = {
        {x + w - rad, y + rad, -kPi * 0.5f},
        {x + w - rad, y + h - rad, 0.0f},
        {x + rad, y + h - rad, kPi * 0.5f},
        {x + rad, y + rad, kPi},
    };
    int ring_count = 0;
    for (const auto &c : corners) {
        for (int i = 0; i <= kCornerSegments; ++i) {
            const float ang = c.start_ang + (kPi * 0.5f * static_cast<float>(i)) / static_cast<float>(kCornerSegments);
            verts.push_back({{c.cx + std::cos(ang) * rad, c.cy + std::sin(ang) * rad}, col, {0, 0}});
            ++ring_count;
        }
    }
    for (int i = 1; i < ring_count; ++i) {
        indices.push_back(base);
        indices.push_back(base + i);
        indices.push_back(base + i + 1);
    }
    indices.push_back(base);
    indices.push_back(base + ring_count);
    indices.push_back(base + 1);
}

void push_pill_outline(std::vector<SDL_Vertex> &verts, std::vector<int> &indices,
                       float x, float y, float w, float h, float r, float thickness, Rgba color) {
    if (w <= 0.0f || h <= 0.0f) return;
    const float rad_out = std::min(r, std::min(w, h) * 0.5f);
    const float rad_in = std::max(0.0f, rad_out - thickness);
    const int base = static_cast<int>(verts.size());
    const SDL_Color col = to_sdl(color);

    const struct {
        float cx, cy, start_ang;
    } corners[4] = {
        {x + w - rad_out, y + rad_out, -kPi * 0.5f},
        {x + w - rad_out, y + h - rad_out, 0.0f},
        {x + rad_out, y + h - rad_out, kPi * 0.5f},
        {x + rad_out, y + rad_out, kPi},
    };
    int ring_count = 0;
    for (const auto &c : corners) {
        for (int i = 0; i <= kCornerSegments; ++i) {
            const float ang = c.start_ang + (kPi * 0.5f * static_cast<float>(i)) / static_cast<float>(kCornerSegments);
            const float ca = std::cos(ang);
            const float sa = std::sin(ang);
            verts.push_back({{c.cx + ca * rad_out, c.cy + sa * rad_out}, col, {0, 0}});
            verts.push_back({{c.cx + ca * rad_in, c.cy + sa * rad_in}, col, {0, 0}});
            ++ring_count;
        }
    }
    for (int i = 0; i < ring_count; ++i) {
        const int next = (i + 1) % ring_count;
        const int a = base + i * 2;
        const int b = base + next * 2;
        indices.push_back(a);
        indices.push_back(a + 1);
        indices.push_back(b);
        indices.push_back(a + 1);
        indices.push_back(b + 1);
        indices.push_back(b);
    }
}

void push_line(std::vector<SDL_Vertex> &verts, std::vector<int> &indices,
               float x0, float y0, float x1, float y1, float thickness, Rgba color) {
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len = std::hypot(dx, dy);
    if (len < 1e-4f) return;
    const float nx = (-dy / len) * (thickness * 0.5f);
    const float ny = (dx / len) * (thickness * 0.5f);
    const int base = static_cast<int>(verts.size());
    const SDL_Color col = to_sdl(color);
    verts.push_back({{x0 + nx, y0 + ny}, col, {0, 0}});
    verts.push_back({{x0 - nx, y0 - ny}, col, {0, 0}});
    verts.push_back({{x1 - nx, y1 - ny}, col, {0, 0}});
    verts.push_back({{x1 + nx, y1 + ny}, col, {0, 0}});
    indices.push_back(base);
    indices.push_back(base + 1);
    indices.push_back(base + 2);
    indices.push_back(base);
    indices.push_back(base + 2);
    indices.push_back(base + 3);
}

void push_triangle(std::vector<SDL_Vertex> &verts, std::vector<int> &indices,
                   float x0, float y0, float x1, float y1, float x2, float y2, Rgba color) {
    const int base = static_cast<int>(verts.size());
    const SDL_Color col = to_sdl(color);
    verts.push_back({{x0, y0}, col, {0, 0}});
    verts.push_back({{x1, y1}, col, {0, 0}});
    verts.push_back({{x2, y2}, col, {0, 0}});
    indices.push_back(base);
    indices.push_back(base + 1);
    indices.push_back(base + 2);
}

// Vector stroke glyphs for A/B/X/Y/L/R/T/3 (zero texture allocations, DPI-independent).
void push_char(std::vector<SDL_Vertex> &verts, std::vector<int> &indices,
               char ch, float cx, float cy, float h, float stroke, Rgba col) {
    const float w = h * 0.68f;
    const float x0 = cx - w * 0.5f;
    const float x1 = cx + w * 0.5f;
    const float y0 = cy - h * 0.5f;
    const float y1 = cy + h * 0.5f;
    const float ym = cy;
    switch (ch) {
        case 'A':
            push_line(verts, indices, x0, y1, cx, y0, stroke, col);
            push_line(verts, indices, cx, y0, x1, y1, stroke, col);
            push_line(verts, indices, x0 + w * 0.2f, y0 + h * 0.64f, x1 - w * 0.2f, y0 + h * 0.64f, stroke, col);
            break;
        case 'B':
            push_line(verts, indices, x0, y0, x0, y1, stroke, col);
            push_line(verts, indices, x0, y0, x1 - w * 0.14f, y0, stroke, col);
            push_line(verts, indices, x1 - w * 0.14f, y0, x1, y0 + h * 0.22f, stroke, col);
            push_line(verts, indices, x1, y0 + h * 0.22f, x1 - w * 0.12f, ym, stroke, col);
            push_line(verts, indices, x0, ym, x1 - w * 0.12f, ym, stroke, col);
            push_line(verts, indices, x1 - w * 0.12f, ym, x1, y0 + h * 0.76f, stroke, col);
            push_line(verts, indices, x1, y0 + h * 0.76f, x1 - w * 0.14f, y1, stroke, col);
            push_line(verts, indices, x0, y1, x1 - w * 0.14f, y1, stroke, col);
            break;
        case 'X':
            push_line(verts, indices, x0, y0, x1, y1, stroke, col);
            push_line(verts, indices, x1, y0, x0, y1, stroke, col);
            break;
        case 'Y':
            push_line(verts, indices, x0, y0, cx, ym, stroke, col);
            push_line(verts, indices, x1, y0, cx, ym, stroke, col);
            push_line(verts, indices, cx, ym, cx, y1, stroke, col);
            break;
        case 'L':
            push_line(verts, indices, x0, y0, x0, y1, stroke, col);
            push_line(verts, indices, x0, y1, x1, y1, stroke, col);
            break;
        case 'R':
            push_line(verts, indices, x0, y0, x0, y1, stroke, col);
            push_line(verts, indices, x0, y0, x1 - w * 0.14f, y0, stroke, col);
            push_line(verts, indices, x1 - w * 0.14f, y0, x1, y0 + h * 0.25f, stroke, col);
            push_line(verts, indices, x1, y0 + h * 0.25f, x1 - w * 0.14f, ym, stroke, col);
            push_line(verts, indices, x0, ym, x1 - w * 0.14f, ym, stroke, col);
            push_line(verts, indices, x0 + w * 0.42f, ym, x1, y1, stroke, col);
            break;
        case 'T':
            push_line(verts, indices, x0, y0, x1, y0, stroke, col);
            push_line(verts, indices, cx, y0, cx, y1, stroke, col);
            break;
        case '3':
            push_line(verts, indices, x0, y0, x1 - w * 0.12f, y0, stroke, col);
            push_line(verts, indices, x1 - w * 0.12f, y0, x1, y0 + h * 0.22f, stroke, col);
            push_line(verts, indices, x1, y0 + h * 0.22f, x1 - w * 0.12f, ym, stroke, col);
            push_line(verts, indices, x0 + w * 0.20f, ym, x1 - w * 0.12f, ym, stroke, col);
            push_line(verts, indices, x1 - w * 0.12f, ym, x1, y0 + h * 0.78f, stroke, col);
            push_line(verts, indices, x1, y0 + h * 0.78f, x1 - w * 0.12f, y1, stroke, col);
            push_line(verts, indices, x0, y1, x1 - w * 0.12f, y1, stroke, col);
            break;
        default:
            break;
    }
}

// Three-bar quick-settings/menu glyph (distinct from Xbox Menu's three plain equal bars).
void push_quick_menu_glyph(std::vector<SDL_Vertex> &verts, std::vector<int> &indices,
                           float cx, float cy, float ph, float stroke_px, Rgba col) {
    const float bw = ph * 0.30f;
    const float bh = ph * 0.19f;
    const float line_t = stroke_px * 0.78f;
    const float dot_r = stroke_px * 0.85f;
    push_line(verts, indices, cx - bw, cy - bh, cx + bw, cy - bh, line_t, col);
    push_line(verts, indices, cx - bw, cy, cx + bw, cy, line_t, col);
    push_line(verts, indices, cx - bw, cy + bh, cx + bw, cy + bh, line_t, col);
    push_filled_circle(verts, indices, cx - bw * 0.36f, cy - bh, dot_r, col, 10);
    push_filled_circle(verts, indices, cx + bw * 0.36f, cy, dot_r, col, 10);
    push_filled_circle(verts, indices, cx - bw * 0.14f, cy + bh, dot_r, col, 10);
}

void push_short_label(std::vector<SDL_Vertex> &verts, std::vector<int> &indices,
                      std::string_view text, float cx, float cy, float h, float stroke, Rgba col) {
    if (text.empty()) return;
    const float step = h * 0.88f;
    const float start_x = cx - step * (static_cast<float>(text.size() - 1) * 0.5f);
    for (size_t i = 0; i < text.size(); ++i) {
        push_char(verts, indices, text[i], start_x + step * static_cast<float>(i), cy, h, stroke, col);
    }
}

Rgba face_tint(TouchControlId id) {
    switch (id) {
        case TouchControlId::A: return kTintA;
        case TouchControlId::B: return kTintB;
        case TouchControlId::X: return kTintX;
        case TouchControlId::Y: return kTintY;
        default: return kGlassBorder;
    }
}

}  // namespace

void AndroidTouchOverlay::clear_transparent(SDL_Renderer *renderer) const {
    if (!renderer) return;
    RendererStateGuard guard(renderer);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
    SDL_RenderClear(renderer);
}

void AndroidTouchOverlay::render(SDL_Renderer *renderer, const AndroidTouchGamepad &gamepad) const {
    if (!renderer) return;
    const TouchVisibility vis = gamepad.visibility();
    if (vis == TouchVisibility::Hidden) return;

    RendererStateGuard guard(renderer);
    if (guard.out_w <= 0 || guard.out_h <= 0) return;

    const float w = static_cast<float>(guard.out_w);
    const float h = static_cast<float>(guard.out_h);
    const float border_px = std::max(2.0f, h * 0.0032f);
    const float stroke_px = std::max(2.0f, h * 0.0038f);

    verts_.clear();
    indices_.clear();
    if (verts_.capacity() < 1024) verts_.reserve(1024);
    if (indices_.capacity() < 2048) indices_.reserve(2048);
    auto &verts = verts_;
    auto &indices = indices_;

    if (vis == TouchVisibility::Collapsed) {
        // Subtle low-opacity collapsed mini-bar at top center: QuickMenu + ShowHandle.
        if (gamepad.quick_menu_enabled()) {
            const bool qm_pressed = gamepad.is_control_pressed(TouchControlId::QuickMenu);
            const TouchPixelRect qr =
                control_to_pixel_rect(gamepad.collapsed_quick_menu(), guard.out_w, guard.out_h);
            const float qx = static_cast<float>(qr.x);
            const float qy = static_cast<float>(qr.y);
            const float qw = static_cast<float>(qr.w);
            const float qh = static_cast<float>(qr.h);
            push_filled_pill(verts, indices, qx, qy, qw, qh, qh * 0.5f,
                             qm_pressed ? kActiveLimeFill : kGlassFillSubtle);
            push_pill_outline(verts, indices, qx, qy, qw, qh, qh * 0.5f, border_px * 0.8f,
                              qm_pressed ? kActiveLime : kGlassBorderSubtle);
            push_quick_menu_glyph(verts, indices, qx + qw * 0.5f, qy + qh * 0.5f, qh, stroke_px,
                                  qm_pressed ? kActiveLime : kLabelMuted);
        }

        const TouchPixelRect r = control_to_pixel_rect(gamepad.show_handle(), guard.out_w, guard.out_h);
        const float rx = static_cast<float>(r.x);
        const float ry = static_cast<float>(r.y);
        const float rw = static_cast<float>(r.w);
        const float rh = static_cast<float>(r.h);
        push_filled_pill(verts, indices, rx, ry, rw, rh, rh * 0.5f, kGlassFillSubtle);
        push_pill_outline(verts, indices, rx, ry, rw, rh, rh * 0.5f, border_px * 0.8f, kGlassBorderSubtle);
        // Tiny chevron-down icon to indicate tap to expand controls.
        const float cx = rx + rw * 0.5f;
        const float cy = ry + rh * 0.52f;
        const float aw = rh * 0.28f;
        const float ah = rh * 0.14f;
        push_line(verts, indices, cx - aw, cy - ah, cx, cy + ah, stroke_px * 0.85f, kLabelMuted);
        push_line(verts, indices, cx, cy + ah, cx + aw, cy - ah, stroke_px * 0.85f, kLabelMuted);
        if (!verts.empty()) {
            SDL_RenderGeometry(renderer, nullptr, verts.data(), static_cast<int>(verts.size()),
                               indices.data(), static_cast<int>(indices.size()));
        }
        return;
    }

    // Draw analog stick bases & moving thumb knobs first.
    const auto sticks = gamepad.stick_visuals();
    for (const auto &s : sticks) {
        const float bcx = s.base_cx * w;
        const float bcy = s.base_cy * h;
        const float br = s.base_ry * h;
        const float kcx = s.knob_cx * w;
        const float kcy = s.knob_cy * h;
        const float kr = br * 0.42f;
        push_filled_circle(verts, indices, bcx, bcy, br, s.active ? Rgba{18, 20, 24, 132} : kGlassFill);
        push_ring(verts, indices, bcx, bcy, br, border_px, s.active ? kActiveLime : kGlassBorder);

        // Subtle inner cardinal guide ticks.
        const float t_in = br * 0.72f;
        const float t_out = br * 0.86f;
        const Rgba tick_col{255, 255, 255, 64};
        push_line(verts, indices, bcx, bcy - t_out, bcx, bcy - t_in, border_px * 0.8f, tick_col);
        push_line(verts, indices, bcx, bcy + t_in, bcx, bcy + t_out, border_px * 0.8f, tick_col);
        push_line(verts, indices, bcx - t_out, bcy, bcx - t_in, bcy, border_px * 0.8f, tick_col);
        push_line(verts, indices, bcx + t_in, bcy, bcx + t_out, bcy, border_px * 0.8f, tick_col);

        push_filled_circle(verts, indices, kcx, kcy, kr, s.active ? kActiveLimeFill : Rgba{255, 255, 255, 48});
        push_ring(verts, indices, kcx, kcy, kr, border_px * 1.15f, s.active ? kKnobActive : kKnobIdle);
    }

    // Draw shoulders, top-center bar, D-pad arrows, A/B/X/Y diamond, and L3/R3 buttons.
    for (const auto &c : gamepad.controls()) {
        if (c.id == TouchControlId::LeftStick || c.id == TouchControlId::RightStick) continue;
        if (c.id == TouchControlId::HideToggle && !gamepad.collapse_enabled()) continue;
        if (c.id == TouchControlId::QuickMenu && !gamepad.quick_menu_enabled()) continue;
        const bool pressed = gamepad.is_control_pressed(c.id);
        const TouchPixelRect r = control_to_pixel_rect(c, guard.out_w, guard.out_h);
        const float cx = c.cx * w;
        const float cy = c.cy * h;

        if (c.shape == TouchControlShape::Circle) {
            const float rad = c.ry * h;
            const bool is_face = (c.id == TouchControlId::A || c.id == TouchControlId::B ||
                                  c.id == TouchControlId::X || c.id == TouchControlId::Y);
            const bool is_stick_click = (c.id == TouchControlId::LS || c.id == TouchControlId::RS);
            const Rgba tint = face_tint(c.id);
            const Rgba fill = pressed ? kActiveLimeFill : kGlassFill;
            const Rgba ring = pressed ? kActiveLime : (is_face ? tint : kGlassBorder);
            push_filled_circle(verts, indices, cx, cy, rad, fill);
            push_ring(verts, indices, cx, cy, rad, border_px * (is_face ? 1.15f : 1.0f), ring);

            if (is_face) {
                const Rgba label_col = pressed ? kActiveLime : tint;
                push_char(verts, indices, c.label[0], cx, cy, rad * 0.88f, stroke_px * 1.05f, label_col);
            } else if (is_stick_click) {
                const Rgba label_col = pressed ? kActiveLime : kLabelWhite;
                push_short_label(verts, indices, c.label, cx, cy, rad * 0.68f, stroke_px * 0.90f, label_col);
            } else {
                // D-pad directional triangle arrow.
                const float aw = rad * 0.38f;
                const Rgba arrow_col = pressed ? kActiveLime : kLabelWhite;
                if (c.id == TouchControlId::DpadUp) {
                    push_triangle(verts, indices, cx, cy - aw, cx - aw, cy + aw * 0.7f, cx + aw, cy + aw * 0.7f, arrow_col);
                } else if (c.id == TouchControlId::DpadDown) {
                    push_triangle(verts, indices, cx, cy + aw, cx - aw, cy - aw * 0.7f, cx + aw, cy - aw * 0.7f, arrow_col);
                } else if (c.id == TouchControlId::DpadLeft) {
                    push_triangle(verts, indices, cx - aw, cy, cx + aw * 0.7f, cy - aw, cx + aw * 0.7f, cy + aw, arrow_col);
                } else if (c.id == TouchControlId::DpadRight) {
                    push_triangle(verts, indices, cx + aw, cy, cx - aw * 0.7f, cy - aw, cx - aw * 0.7f, cy + aw, arrow_col);
                }
            }
            continue;
        }

        // Pill controls (LT, LB, RT, RB, QuickMenu, View, Guide, Menu, HideToggle).
        const float px = static_cast<float>(r.x);
        const float py = static_cast<float>(r.y);
        const float pw = static_cast<float>(r.w);
        const float ph = static_cast<float>(r.h);
        const Rgba fill = pressed ? kActiveLimeFill : kGlassFill;
        const Rgba ring = pressed ? kActiveLime : kGlassBorder;
        const Rgba ink = pressed ? kActiveLime : kLabelWhite;
        push_filled_pill(verts, indices, px, py, pw, ph, ph * 0.48f, fill);
        push_pill_outline(verts, indices, px, py, pw, ph, ph * 0.48f, border_px, ring);

        if (c.id == TouchControlId::LT || c.id == TouchControlId::LB ||
            c.id == TouchControlId::RT || c.id == TouchControlId::RB) {
            push_short_label(verts, indices, c.label, cx, cy, ph * 0.44f, stroke_px * 0.9f, ink);
        } else if (c.id == TouchControlId::QuickMenu) {
            push_quick_menu_glyph(verts, indices, cx, cy, ph, stroke_px,
                                  pressed ? kActiveLime : kLabelMuted);
        } else if (c.id == TouchControlId::View) {
            // Two overlapping windows glyph (neutral View icon).
            const float s = ph * 0.24f;
            push_pill_outline(verts, indices, cx - s * 1.15f, cy - s * 0.95f, s * 1.35f, s * 1.25f, 2.0f, border_px * 0.75f, ink);
            push_pill_outline(verts, indices, cx - s * 0.15f, cy - s * 0.25f, s * 1.35f, s * 1.25f, 2.0f, border_px * 0.75f, ink);
        } else if (c.id == TouchControlId::Menu) {
            // Three horizontal bars glyph (neutral Menu icon).
            const float bw = ph * 0.34f;
            const float bh = ph * 0.18f;
            push_line(verts, indices, cx - bw, cy - bh, cx + bw, cy - bh, stroke_px * 0.8f, ink);
            push_line(verts, indices, cx - bw, cy, cx + bw, cy, stroke_px * 0.8f, ink);
            push_line(verts, indices, cx - bw, cy + bh, cx + bw, cy + bh, stroke_px * 0.8f, ink);
        } else if (c.id == TouchControlId::Guide) {
            // Platform-neutral guide button glyph: outer circle with clean cross-hair mark.
            const float gr = ph * 0.30f;
            push_ring(verts, indices, cx, cy, gr, border_px * 0.9f, pressed ? kActiveLime : Rgba{124, 242, 90, 210});
            push_line(verts, indices, cx - gr * 0.45f, cy - gr * 0.45f, cx + gr * 0.45f, cy + gr * 0.45f, stroke_px * 0.75f, ink);
            push_line(verts, indices, cx + gr * 0.45f, cy - gr * 0.45f, cx - gr * 0.45f, cy + gr * 0.45f, stroke_px * 0.75f, ink);
        } else if (c.id == TouchControlId::HideToggle) {
            // Clean collapse/hide eye-bar icon (horizontal dash + chevron up).
            const float aw = ph * 0.26f;
            const float ah = ph * 0.14f;
            push_line(verts, indices, cx - aw, cy + ah * 0.4f, cx, cy - ah, stroke_px * 0.8f, kLabelMuted);
            push_line(verts, indices, cx, cy - ah, cx + aw, cy + ah * 0.4f, stroke_px * 0.8f, kLabelMuted);
        }
    }

    if (!verts.empty()) {
        SDL_RenderGeometry(renderer, nullptr, verts.data(), static_cast<int>(verts.size()),
                           indices.data(), static_cast<int>(indices.size()));
    }
}

}  // namespace xs::android
