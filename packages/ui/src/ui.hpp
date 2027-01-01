// On-screen UI on an SDL_Renderer: TrueType text (stb_truetype, using the TV's own fonts at
// runtime), anti-aliased shapes, vector icons and QR codes. Layout is in a 1920x1080 logical
// canvas; every texture and cache is bounded and owned by Ui.
#pragma once

#include <SDL2/SDL.h>

#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "bounded_lru.hpp"
#include "layer_cache_state.hpp"
#include "motion.hpp"
#include "setting_row.hpp"
#include "viewport_policy.hpp"

namespace xs::ui {

struct Color {
    uint8_t r, g, b, a = 255;
};

enum class Weight { Light, Regular, Bold };
enum class Align { Left, Center, Right };
enum class Glyph { Cross, Circle, Square, Triangle };

struct DecodedImage {
    int width = 0, height = 0;
    std::vector<uint8_t> rgba;  // RGBA32 bytes, preserved aspect ratio
};

// Pure CPU JPEG/PNG decode (thread-safe; no SDL calls) for background artwork decoding.
DecodedImage decode_image(const std::string &bytes);

class Font;

class Ui {
public:
    // Loads fonts from the first directory that has them (TV: /usr/share/fonts).
    Ui(SDL_Renderer *renderer, const std::vector<std::string> &font_dirs);
    ~Ui();

    SDL_Renderer *renderer() const { return ren_; }
    // Logical layout canvas (1920x1080 unless SDL logical size says otherwise) and real output pixels.
    int width() const { return logical_w_; }
    int height() const { return logical_h_; }
    int output_width() const { return out_w_; }
    int output_height() const { return out_h_; }

    // Re-reads renderer scale/logical and output size (called once per frame by begin_frame()).
    void refresh_render_state();
    uint64_t render_state_key() const;

    // Logical safe-area insets (always {0,0,0,0} on TV). Rescales cleanly when UI scale changes.
    void set_safe_insets_logical(SafeInsets insets);
    SafeInsets safe_insets() const { return safe_insets_; }
    // Applies a new logical viewport size (and rescales safe insets from the 100% base canvas).
    // Returns true when logical dimensions or safe insets changed.
    bool set_logical_viewport(int logical_w, int logical_h, int base_w, int base_h);

    // Active form factor (defaults to Tv for zero-regression on webOS/Tizen/Android TV).
    void set_form_factor(ports::FormFactor ff) {
        form_factor_ = ff;
        if (ff == ports::FormFactor::Tv) {
            touch_mode_ = false;
        } else if (!touch_mode_explicit_) {
            touch_mode_ = (ff == ports::FormFactor::Phone);
        }
    }
    ports::FormFactor form_factor() const { return form_factor_; }
    LayoutMode layout_mode() const { return compute_layout_mode(form_factor_, logical_w_, logical_h_); }

    // Touch-first interaction mode: suppresses 10-foot TV focus rings on portable touchscreens
    // while keeping TV (FormFactor::Tv) permanently false.
    void set_touch_mode(bool enabled) {
        touch_mode_explicit_ = true;
        touch_mode_ = resolve_touch_input_mode(form_factor_, enabled);
    }
    bool touch_mode() const { return resolve_touch_input_mode(form_factor_, touch_mode_); }

    // Accessibility controls: high-contrast borders/muted text/focus rings and UI text scale.
    void set_accessibility(bool high_contrast, int text_scale);
    bool high_contrast() const { return high_contrast_; }
    int text_scale() const { return text_scale_; }

    // Full-screen retained layer cache: renders the current screen region to an output-size
    // target texture when the renderer supports targets, then blits it with one draw call.
    // Callers fall back to direct drawing when caching is unsupported or too large.
    bool cached_layer_supported() const;
    bool draw_cached_layer(uint64_t key);
    bool begin_cached_layer(uint64_t key);
    void end_cached_layer();
    void release_cached_layer();
    // Drops rendered text textures, measure cache, and retained layer (e.g. on live language change).
    void clear_text_caches();
    // Drops all GPU-backed textures and cached layers (e.g. after SDL_RENDER_DEVICE_RESET).
    void clear_caches();

    // Optional video underlay renderer for single-surface platforms (dst == nullptr for full
    // canvas, or logical rect for PiP). Default empty preserves transparent hole-punching.
    void set_video_underlay_hook(std::function<void(SDL_Renderer *, const SDL_Rect *dst)> hook) {
        video_underlay_hook_ = std::move(hook);
    }

    // Host measurement hooks: count of SDL draw submissions issued by Ui since reset.
    uint64_t draw_calls() const { return draw_calls_; }
    void reset_draw_calls() { draw_calls_ = 0; }

    void clear(Color c);
    void fill(int x, int y, int w, int h, Color c);
    void rounded(int x, int y, int w, int h, int radius, Color c);
    // Anti-aliased hollow rounded border (used for glass borders and exact-radius XDS focus rings).
    void rounded_outline(int x, int y, int w, int h, int radius, int thickness, Color c);
    // Analytical SDF soft glowing white XDS focus ring halo (4px ring + 4px gap + 12px outer halo).
    void focus_ring_halo(int x, int y, int w, int h, int radius, float alpha_factor = 1.0f,
                         Color c = {255, 255, 255, 255});
    // Anti-aliased gamepad face-button glyph centred at (cx, cy), fitting a size x size box.
    void glyph(Glyph g, int cx, int cy, int size, Color c);
    // Cached vector/Fluent/brand icon centred at (cx, cy), fitting a size x size box.
    void icon(Icon ic, int cx, int cy, int size, Color c);
    // Draws a cached icon into an explicit destination rectangle (for non-square badges).
    void icon_rect(Icon ic, int x, int y, int w, int h, Color c);

    // Draws UTF-8 text with its top-left (or top-centre / top-right) at x,y. Returns the width.
    int text(const std::string &s, int x, int y, int size, Color c, Weight w = Weight::Regular,
             Align align = Align::Left, int tracking = 0);
    int measure(const std::string &s, int size, Weight w = Weight::Regular, int tracking = 0);
    // Same as text()/measure() without the i18n lookup, for already-translated strings and
    // wrapped line fragments that must not be translated again per word.
    int text_raw(const std::string &s, int x, int y, int size, Color c, Weight w = Weight::Regular,
                 Align align = Align::Left, int tracking = 0);
    int measure_raw(const std::string &s, int size, Weight w = Weight::Regular, int tracking = 0);
    int measure_raw_uncached(const std::string &s, int size, Weight w = Weight::Regular, int tracking = 0);
    // Rendered logical pixel height of a single line at `size` (includes 720p/4K raster density).
    int line_height(int size, Weight w = Weight::Regular);

    // Cached linear gradient fill (horizontal or vertical) and radial ambient glow.
    void gradient(int x, int y, int w, int h, Color a, Color b, bool horizontal = false);
    void glow(int cx, int cy, int rx, int ry, Color c);
    // Bayer-dithered radial ambient hero wash (geometry-cached, tinted via ColorMod/AlphaMod).
    void radial_wash(int x, int y, int w, int h, float cx_norm, float cy_norm, float rx_norm, float ry_norm,
                     Color peak_color);
    // Smooth 3-stop vertical/horizontal fade scrims (1D cached textures).
    void vertical_fade(int x, int y, int w, int h, Color base_color, float s0, float s1, float s2,
                       uint8_t a0, uint8_t a1, uint8_t a2);
    void vertical_scrim(int x, int y, int w, int h, float s0, float s1, float s2, uint8_t a0, uint8_t a1,
                        uint8_t a2);
    void horizontal_scrim(int x, int y, int w, int h, Color base_color, float s0, float s1, float s2,
                          uint8_t a0, uint8_t a1, uint8_t a2);
    // Analytical SDF vertical-gradient rounded rect (for frosted glass controls over hero art).
    void vertical_gradient_rounded(int x, int y, int w, int h, int radius, Color top, Color bottom);
    // Dark diagonal shimmer loading skeleton surface (#FFFFFF1A -> #FFFFFF3A).
    void shimmer_rect(int x, int y, int w, int h, int radius, float phase, Color mask_bg = {6, 7, 9, 255});
    // Rounded progress bar, determinate comet-glow bar, and one-way indeterminate sweep bar.
    void progress_bar(int x, int y, int w, int h, float progress01, Color track, Color fill);
    void comet_progress_bar(int x, int y, int w, int h, float progress01, double t = 0.0,
                            MotionTier tier = MotionTier::Fluid);
    void indeterminate_comet_bar(int x, int y, int w, int h, float start01, float end01);
    // Small corner masks matching rounded radii: covers the square corners outside r with bg.
    void mask_corners(int x, int y, int w, int h, int r, Color bg);
    // Punches a transparent hole through the current UI backbuffer (for hardware video PiP).
    void clear_rect_transparent(int x, int y, int w, int h);

    // QR code of `data` with quiet zone, on a white rounded square of side `size` at x,y.
    bool qr(const std::string &data, int x, int y, int size);

    // Decodes a JPEG/PNG into a texture (caller owns it; SDL_DestroyTexture). `circle` centre-crops
    // to a square and masks a circle; `corner_radius` (>0) masks rounded corners. Null on failure.
    SDL_Texture *load_image(const std::string &bytes, bool circle, int corner_radius = 0);
    // Same decode, but flattens RGB to opaque white while preserving alpha (monochrome brand chrome).
    SDL_Texture *load_image_white(const std::string &bytes, bool circle = false, int corner_radius = 0);
    // Uploads already-decoded RGBA pixels (main thread only; caller owns the returned texture).
    SDL_Texture *load_image_rgba(const uint8_t *rgba, int w, int h);
    // Draws at the given rect preserving aspect ratio: cover crops to fill; fit letterboxes.
    void image(SDL_Texture *tex, int x, int y, int w, int h);
    void image_cover(SDL_Texture *tex, int x, int y, int w, int h);
    void image_cover_alpha(SDL_Texture *tex, int x, int y, int w, int h, uint8_t alpha);
    void image_fit(SDL_Texture *tex, int x, int y, int w, int h);
    // Draws `tex` fitted in (x,y,w,h) tinted with `base_tint`, then overlays the bottom
    // `fill_fraction` (clamped 0..1) tinted with `fill_tint` using matching sub-rects.
    void image_vertical_fill(SDL_Texture *tex, int x, int y, int w, int h, float fill_fraction,
                             Color base_tint, Color fill_tint);

    // Pointer hover/hit-testing for Magic Remote / mouse. begin_frame clears last frame's targets;
    // screens call hover(id, rect) while drawing; hit_at() returns the topmost target at a point.
    struct HitRegion {
        int id, x, y, w, h;
    };
    void begin_frame();
    void set_pointer(int x, int y, bool active);
    bool pointer_active() const { return pointer_active_; }
    bool hover(int id, int x, int y, int w, int h);
    void set_hover_enabled(bool enabled) { hover_enabled_ = enabled; }
    int hit_at(int x, int y) const;
    // Centre of the most recently drawn hit region with this id (for semantic pointer automation).
    bool hit_center(int id, int &x, int &y) const;

    // Rotating arc spinner: `t` in seconds.
    void spinner(int cx, int cy, int radius, double t, Color c);

private:
    static constexpr size_t kTextCacheMax = 512;
    static constexpr size_t kTextCacheMaxBytes = 8u * 1024u * 1024u;
    static constexpr size_t kRoundedMaskMax = 64;
    static constexpr size_t kRoundedMaskMaxBytes = 2u * 1024u * 1024u;
    static constexpr size_t kFocusHaloMax = 36;
    static constexpr size_t kFocusHaloMaxBytes = 4u * 1024u * 1024u;
    static constexpr size_t kLayerMaxBytes = 12u * 1024u * 1024u;

    struct Cached {
        SDL_Texture *tex = nullptr;
        int w = 0, h = 0;
    };
    struct MaskEntry {
        SDL_Texture *tex = nullptr;
        size_t bytes = 0;
    };
    struct CornerEntry {
        SDL_Texture *tex[4] = {nullptr, nullptr, nullptr, nullptr};
        std::list<int>::iterator lru;
    };
    struct CornerRingEntry {
        SDL_Texture *tex[4] = {nullptr, nullptr, nullptr, nullptr};
        std::list<uint64_t>::iterator lru;
    };
    struct GradKey {
        uint32_t a = 0, b = 0;
        bool horizontal = false;
        bool operator==(const GradKey &o) const { return a == o.a && b == o.b && horizontal == o.horizontal; }
    };
    struct GradHash {
        size_t operator()(const GradKey &k) const {
            uint64_t h = static_cast<uint64_t>(k.a) * 11400714819323198485ull ^ k.b;
            h ^= k.horizontal ? 0x9e3779b97f4a7c15ull : 0;
            return static_cast<size_t>(h ^ (h >> 32));
        }
    };

    Font &font(Weight w);
    // Pixels per logical unit: the renderer's scale (2/3 on webOS 4, whose UI plane is 1280x720
    // behind our 1920x1080 logical size). Text and shapes are rasterised at real pixel size and
    // placed on whole pixels, so the scaler never drops rows of an anti-aliased edge.
    float k() const;
    int text_px(int logical_size) const;
    SDL_FRect snap(float x, float y, float w, float h) const;
    void fill_px(int px, int py, int pw, int ph, Color c);
    MaskEntry *rounded_mask_entry(int pw, int ph, int pr, double radius_px);
    CornerEntry *corner_entry(double radius_px, int extent);
    CornerRingEntry *corner_ring_entry(double radius_px, int extent, double thickness_px);
    SDL_Texture *corner_mask(int which);
    SDL_Texture *icon_texture(Icon ic);
    SDL_Texture *glow_texture();
    SDL_Texture *radial_wash_texture(float cx_norm, float cy_norm, float rx_norm, float ry_norm);
    SDL_Texture *focus_halo_texture(int pw, int ph, double radius_px, bool is_pill, int &pad_px);
    SDL_Texture *fade_1d_texture(bool horizontal, Color base_color, float s0, float s1, float s2,
                                 uint8_t a0, uint8_t a1, uint8_t a2);
    SDL_Texture *spinner_texture();
    SDL_Texture *gradient_texture(Color a, Color b, bool horizontal);
    void draw_shape(SDL_Texture *t, const SDL_FRect &dst, Color c);
    Cached &store_text(const std::string &s, int pixel_size, Weight w, int tracking_px, const std::string &key);
    std::unordered_map<uint64_t, MaskEntry> rounded_masks_;
    BoundedLru<uint64_t> mask_lru_{kRoundedMaskMax, kRoundedMaskMaxBytes};
    std::unordered_map<uint64_t, MaskEntry> focus_halos_;
    BoundedLru<uint64_t> focus_halo_lru_{kFocusHaloMax, kFocusHaloMaxBytes};
    std::unordered_map<uint64_t, SDL_Texture *> radial_washes_;
    std::list<uint64_t> radial_wash_order_;
    std::unordered_map<std::string, SDL_Texture *> fades_1d_;
    std::list<std::string> fade_1d_order_;
    std::unordered_map<std::string, SDL_Texture *> vgrad_boxes_;
    std::list<std::string> vgrad_order_;
    std::unordered_map<int, CornerEntry> corners_;
    std::list<int> corner_lru_;
    std::unordered_map<uint64_t, CornerRingEntry> corner_rings_;
    std::list<uint64_t> corner_ring_lru_;
    std::unordered_map<int, SDL_Texture *> glyphs_;
    std::unordered_map<int, SDL_Texture *> icons_;
    std::unordered_map<GradKey, SDL_Texture *, GradHash> gradients_;
    std::list<GradKey> gradient_order_;
    SDL_Texture *corner_masks_[4] = {nullptr, nullptr, nullptr, nullptr};
    SDL_Texture *glow_tex_ = nullptr;
    SDL_Texture *spinner_tex_ = nullptr;
    SDL_Texture *layer_tex_ = nullptr;
    LayerCacheState layer_state_;
    int layer_w_ = 0, layer_h_ = 0;
    Cached &render(const std::string &s, int size, Weight w, int tracking_px = 0);

    SDL_Renderer *ren_;
    int logical_w_ = 1920, logical_h_ = 1080, out_w_ = 1920, out_h_ = 1080;
    SafeInsets safe_insets_{};
    SafeInsets base_safe_insets_{};
    int safe_base_w_ = 0, safe_base_h_ = 0;
    ports::FormFactor form_factor_ = ports::FormFactor::Tv;
    float scale_ = 1.0f, scale_y_ = 1.0f;
    uint64_t draw_calls_ = 0;
    std::unique_ptr<Font> light_, regular_, bold_;
    std::unordered_map<std::string, Cached> cache_;
    BoundedLru<std::string> text_lru_{kTextCacheMax, kTextCacheMaxBytes};
    std::unordered_map<std::string, int> measure_cache_;
    BoundedLru<std::string> measure_lru_{8192, 8u * 1024u * 1024u};
    std::vector<HitRegion> hits_;
    int pointer_x_ = 0, pointer_y_ = 0;
    bool pointer_active_ = false;
    bool hover_enabled_ = true;
    bool high_contrast_ = false;
    int text_scale_ = 0;
    bool touch_mode_ = false;
    bool touch_mode_explicit_ = false;
    std::function<void(SDL_Renderer *, const SDL_Rect *dst)> video_underlay_hook_;
};

}  // namespace xs::ui
