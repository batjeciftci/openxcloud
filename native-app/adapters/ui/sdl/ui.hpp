// On-screen UI on an SDL_Renderer: TrueType text (stb_truetype, using the TV's own fonts at
// runtime), anti-aliased shapes, vector icons and QR codes. Layout is in a 1920x1080 logical
// canvas; every texture and cache is bounded and owned by Ui.
#pragma once

#include <SDL2/SDL.h>

#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace xs::ui {

struct Color {
    uint8_t r, g, b, a = 255;
};

// OpenXCloud console palette: one tinted-neutral ink ramp for surfaces and text, one brand
// green accent used only for active/primary state, muted semantic colors for state.
namespace colors {
constexpr Color kAbyss{6, 7, 10};
constexpr Color kInk{10, 12, 16};
constexpr Color kSurface{17, 20, 25};
constexpr Color kSurfaceHi{26, 30, 38};
constexpr Color kSnow{238, 241, 246};
constexpr Color kFog{180, 188, 200};
constexpr Color kSteel{138, 146, 158};
constexpr Color kSlate{70, 76, 86};
constexpr Color kHairline{255, 255, 255, 22};
constexpr Color kHairlineHi{255, 255, 255, 56};
constexpr Color kHoverRing{255, 255, 255, 144};
constexpr Color kIon{86, 200, 146};
constexpr Color kIonDeep{38, 130, 94};
constexpr Color kIonSoft{28, 44, 38};
constexpr Color kCyan{136, 184, 208};
constexpr Color kCyanSoft{28, 38, 48};
constexpr Color kAmber{224, 172, 92};
constexpr Color kAmberSoft{56, 44, 28};
constexpr Color kCoral{224, 94, 106};
constexpr Color kCoralSoft{64, 28, 34};
constexpr Color kViolet{150, 146, 172};
constexpr Color kWhite{255, 255, 255};
constexpr Color kBlack{0, 0, 0};
}  // namespace colors

enum class Weight { Light, Regular, Bold };
enum class Align { Left, Center, Right };
enum class Glyph { Cross, Circle, Square, Triangle };

enum class Icon {
    Cloud, Console, Search, Settings, Play, Controller, Audio, Display, Signal, Gauge,
    Layout, Target, Reset, SignOut, Warning, Info, Pause, PictureInPicture, Check,
    Power, Exit, ChevronRight, ChevronLeft, User, Globe,
    Brand, ChevronUp, ChevronDown, Keyboard, Bluetooth
};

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

    void clear(Color c);
    void fill(int x, int y, int w, int h, Color c);
    void rounded(int x, int y, int w, int h, int radius, Color c);
    void outline(int x, int y, int w, int h, int thickness, Color c);
    // Anti-aliased gamepad face-button glyph centred at (cx, cy), fitting a size x size box.
    void glyph(Glyph g, int cx, int cy, int size, Color c);
    // Cached vector icon centred at (cx, cy), fitting a size x size box.
    void icon(Icon ic, int cx, int cy, int size, Color c);

    // Draws UTF-8 text with its top-left (or top-centre / top-right) at x,y. Returns the width.
    int text(const std::string &s, int x, int y, int size, Color c, Weight w = Weight::Regular,
             Align align = Align::Left, int tracking = 0);
    int measure(const std::string &s, int size, Weight w = Weight::Regular, int tracking = 0);
    // Rendered logical pixel height of a single line at `size` (includes 720p/4K raster density).
    int line_height(int size, Weight w = Weight::Regular);

    // Cached linear gradient fill (horizontal or vertical) and radial ambient glow.
    void gradient(int x, int y, int w, int h, Color a, Color b, bool horizontal = false);
    void glow(int cx, int cy, int rx, int ry, Color c);
    // Small corner masks matching rounded radii: covers the square corners outside r with bg.
    void mask_corners(int x, int y, int w, int h, int r, Color bg);
    // Punches a transparent hole through the current UI backbuffer (for hardware video PiP).
    void clear_rect_transparent(int x, int y, int w, int h);

    // QR code of `data` with quiet zone, on a white rounded square of side `size` at x,y.
    bool qr(const std::string &data, int x, int y, int size);

    // Decodes a JPEG/PNG into a texture (caller owns it; SDL_DestroyTexture). `circle` centre-crops
    // to a square and masks a circle; `corner_radius` (>0) masks rounded corners. Null on failure.
    SDL_Texture *load_image(const std::string &bytes, bool circle, int corner_radius = 0);
    // Uploads already-decoded RGBA pixels (main thread only; caller owns the returned texture).
    SDL_Texture *load_image_rgba(const uint8_t *rgba, int w, int h);
    // Draws at the given rect preserving aspect ratio: cover crops to fill; fit letterboxes.
    void image(SDL_Texture *tex, int x, int y, int w, int h);
    void image_cover(SDL_Texture *tex, int x, int y, int w, int h);
    void image_fit(SDL_Texture *tex, int x, int y, int w, int h);

    // Rounded rectangle outline of thickness t drawn outside the box (focus highlight).
    void focus_ring(int x, int y, int w, int h, int radius, int t, Color c);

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
    struct Cached {
        SDL_Texture *tex;
        int w, h;
        std::list<std::string>::iterator lru;
    };
    struct ShapeEntry {
        SDL_Texture *tex;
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
    SDL_Texture *shape(int pw, int ph, int pr, int pt);  // rounded rect (pt = 0) or ring of thickness pt
    SDL_Texture *corner_mask(int which);
    SDL_Texture *icon_texture(Icon ic);
    SDL_Texture *glow_texture();
    SDL_Texture *spinner_texture();
    SDL_Texture *gradient_texture(Color a, Color b, bool horizontal);
    void draw_shape(SDL_Texture *t, const SDL_FRect &dst, Color c);
    std::unordered_map<uint64_t, ShapeEntry> shapes_;
    std::list<uint64_t> shape_lru_;
    std::unordered_map<int, SDL_Texture *> glyphs_;
    std::unordered_map<int, SDL_Texture *> icons_;
    std::unordered_map<GradKey, SDL_Texture *, GradHash> gradients_;
    std::list<GradKey> gradient_order_;
    SDL_Texture *corner_masks_[4] = {nullptr, nullptr, nullptr, nullptr};
    SDL_Texture *glow_tex_ = nullptr;
    SDL_Texture *spinner_tex_ = nullptr;
    Cached &render(const std::string &s, int size, Weight w, int tracking_px = 0);

    SDL_Renderer *ren_;
    int logical_w_ = 1920, logical_h_ = 1080, out_w_ = 1920, out_h_ = 1080;
    std::unique_ptr<Font> light_, regular_, bold_;
    std::unordered_map<std::string, Cached> cache_;
    std::list<std::string> lru_;
    std::unordered_map<std::string, int> measure_cache_;
    std::vector<HitRegion> hits_;
    int pointer_x_ = 0, pointer_y_ = 0;
    bool pointer_active_ = false;
    bool hover_enabled_ = true;
};

}  // namespace xs::ui
