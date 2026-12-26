#include "adapters/ui/sdl/ui.hpp"

#include "adapters/ui/sdl/i18n.hpp"
#include "adapters/ui/sdl/rounded_rect_mask.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

extern "C" {
#include "qrcodegen.h"
}

#include "core/ports/log_port.hpp"

namespace xs::ui {

namespace {
constexpr size_t kCornerMax = 48;    // rounded-rect corner masks kept as textures
constexpr size_t kGradientMax = 48;  // cached 1-D gradients

inline std::string text_key(int size, Weight w, int tracking_px, const std::string &s) {
    std::string key;
    key.resize(9 + s.size());
    uint32_t sz = static_cast<uint32_t>(size);
    uint32_t tr = static_cast<uint32_t>(tracking_px);
    uint8_t wt = static_cast<uint8_t>(w);
    memcpy(&key[0], &sz, 4);
    key[4] = static_cast<char>(wt);
    memcpy(&key[5], &tr, 4);
    if (!s.empty()) memcpy(&key[9], s.data(), s.size());
    return key;
}

inline uint32_t rgba32(Color c) {
    return (uint32_t(c.r) << 24) | (uint32_t(c.g) << 16) | (uint32_t(c.b) << 8) | c.a;
}

// Next code point from UTF-8 (invalid bytes come out as U+FFFD).
uint32_t next_cp(const std::string &s, size_t &i) {
    auto c = static_cast<unsigned char>(s[i++]);
    if (c < 0x80) return c;
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
    if (extra < 0) return 0xFFFD;
    uint32_t cp = c & (0x3F >> extra);
    for (int k = 0; k < extra; k++) {
        if (i >= s.size() || (static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) return 0xFFFD;
        cp = (cp << 6) | (static_cast<unsigned char>(s[i++]) & 0x3F);
    }
    return cp;
}
}  // namespace

class Font {
public:
    explicit Font(const std::string &path) {
        std::ifstream f(path, std::ios::binary);
        if (!f) throw std::runtime_error("cannot open font " + path);
        data_.assign(std::istreambuf_iterator<char>(f), {});
        if (!stbtt_InitFont(&info_, reinterpret_cast<const unsigned char *>(data_.data()),
                            stbtt_GetFontOffsetForIndex(reinterpret_cast<const unsigned char *>(data_.data()), 0)))
            throw std::runtime_error("bad font " + path);
    }

    struct Bitmap {
        int w = 0, h = 0;
        std::vector<uint8_t> alpha;
    };

    int line_height(int size) const {
        float scale = stbtt_ScaleForPixelHeight(&info_, static_cast<float>(size));
        int ascent, descent, gap;
        stbtt_GetFontVMetrics(&info_, &ascent, &descent, &gap);
        return static_cast<int>(std::ceil(ascent * scale)) + static_cast<int>(std::ceil(-descent * scale)) + 1;
    }

    // Lays out a line at pixel height `size` (cap-to-descender line box); measure_only skips raster.
    Bitmap layout(const std::string &s, int size, bool measure_only, int tracking_px = 0) {
        float scale = stbtt_ScaleForPixelHeight(&info_, static_cast<float>(size));
        int ascent, descent, gap;
        stbtt_GetFontVMetrics(&info_, &ascent, &descent, &gap);
        int base = static_cast<int>(std::ceil(ascent * scale));
        Bitmap bm;
        bm.h = base + static_cast<int>(std::ceil(-descent * scale)) + 1;

        std::vector<std::pair<int, float>> glyphs;  // glyph index, pen x
        float pen = 0;
        int prev = 0;
        for (size_t i = 0; i < s.size();) {
            int g = stbtt_FindGlyphIndex(&info_, static_cast<int>(next_cp(s, i)));
            if (prev) pen += scale * stbtt_GetGlyphKernAdvance(&info_, prev, g);
            glyphs.emplace_back(g, pen);
            int adv, lsb;
            stbtt_GetGlyphHMetrics(&info_, g, &adv, &lsb);
            pen += adv * scale + tracking_px;
            prev = g;
        }
        bm.w = static_cast<int>(std::ceil(pen)) + 2;
        if (measure_only) return bm;

        bm.alpha.assign(static_cast<size_t>(bm.w) * bm.h, 0);
        for (auto [g, x] : glyphs) {
            int x0, y0, x1, y1;
            float shift = x - std::floor(x);
            stbtt_GetGlyphBitmapBoxSubpixel(&info_, g, scale, scale, shift, 0, &x0, &y0, &x1, &y1);
            int gw = x1 - x0, gh = y1 - y0;
            if (gw <= 0 || gh <= 0) continue;
            std::vector<uint8_t> tmp(static_cast<size_t>(gw) * gh);
            stbtt_MakeGlyphBitmapSubpixel(&info_, tmp.data(), gw, gh, gw, scale, scale, shift, 0, g);
            int ox = static_cast<int>(std::floor(x)) + x0 + 1, oy = base + y0;
            for (int yy = 0; yy < gh; yy++) {
                int ty = oy + yy;
                if (ty < 0 || ty >= bm.h) continue;
                for (int xx = 0; xx < gw; xx++) {
                    int tx = ox + xx;
                    if (tx < 0 || tx >= bm.w) continue;
                    uint8_t &d = bm.alpha[static_cast<size_t>(ty) * bm.w + tx];
                    d = static_cast<uint8_t>(std::min(255, d + tmp[static_cast<size_t>(yy) * gw + xx]));
                }
            }
        }
        return bm;
    }

private:
    std::string data_;
    stbtt_fontinfo info_{};
};

Ui::Ui(SDL_Renderer *renderer, const std::vector<std::string> &font_dirs) : ren_(renderer) {
    refresh_render_state();
    SDL_SetRenderDrawBlendMode(ren_, SDL_BLENDMODE_BLEND);
    // LG's UI font where available (the TV), with fallbacks.
    auto load = [&](std::initializer_list<const char *> names) -> std::unique_ptr<Font> {
        for (const auto &dir : font_dirs)
            for (const char *n : names) {
                std::string path = dir + "/" + n;
                if (FILE *f = fopen(path.c_str(), "rb")) {
                    fclose(f);
                    LOGI("ui", "Font %s", path.c_str());
                    return std::make_unique<Font>(path);
                }
            }
        return nullptr;
    };
    regular_ = load({"LG_Display-Regular.ttf", "DroidSans.ttf", "DejaVuSans.ttf"});
    if (!regular_) throw std::runtime_error("no usable font found");
    light_ = load({"LG_Display-Light.ttf"});
    bold_ = load({"MuseoSans-Bold.ttf", "DroidSans-Bold.ttf", "DejaVuSans-Bold.ttf"});
}

Ui::~Ui() {
    for (auto &[key, c] : cache_) SDL_DestroyTexture(c.tex);
    for (auto &[key, m] : rounded_masks_) SDL_DestroyTexture(m.tex);
    for (auto &[key, e] : corners_)
        for (SDL_Texture *t : e.tex) SDL_DestroyTexture(t);
    for (auto &[key, e] : corner_rings_)
        for (SDL_Texture *t : e.tex) SDL_DestroyTexture(t);
    for (auto &[key, t] : glyphs_) SDL_DestroyTexture(t);
    for (auto &[key, t] : icons_) SDL_DestroyTexture(t);
    for (auto &[key, t] : gradients_) SDL_DestroyTexture(t);
    for (auto *t : corner_masks_) SDL_DestroyTexture(t);
    if (glow_tex_) SDL_DestroyTexture(glow_tex_);
    if (spinner_tex_) SDL_DestroyTexture(spinner_tex_);
    if (layer_tex_) SDL_DestroyTexture(layer_tex_);
}

float Ui::k() const { return scale_; }

void Ui::refresh_render_state() {
    if (!ren_) return;
    float sx = 1, sy = 1;
    SDL_RenderGetScale(ren_, &sx, &sy);
    scale_ = sx > 0 ? sx : 1.0f;
    scale_y_ = sy > 0 ? sy : 1.0f;
    int ow = 0, oh = 0;
    SDL_GetRendererOutputSize(ren_, &ow, &oh);
    if (ow > 0 && oh > 0 && (ow != out_w_ || oh != out_h_)) {
        out_w_ = ow;
        out_h_ = oh;
        release_cached_layer();
    }
    int lw = 0, lh = 0;
    SDL_RenderGetLogicalSize(ren_, &lw, &lh);
    if (lw > 0 && lh > 0) {
        logical_w_ = lw;
        logical_h_ = lh;
    }
}

void Ui::set_accessibility(bool high_contrast, int text_scale) {
    high_contrast_ = high_contrast;
    text_scale_ = std::clamp(text_scale, 0, 1);
}

uint64_t Ui::render_state_key() const {
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) {
        h ^= v;
        h *= 1099511628211ull;
    };
    mix(static_cast<uint64_t>(logical_w_));
    mix(static_cast<uint64_t>(logical_h_));
    mix(static_cast<uint64_t>(out_w_));
    mix(static_cast<uint64_t>(out_h_));
    mix(static_cast<uint64_t>(std::lround(scale_ * 10000.0f)));
    mix(static_cast<uint64_t>(std::lround(scale_y_ * 10000.0f)));
    mix(high_contrast_ ? 1u : 0u);
    mix(static_cast<uint64_t>(text_scale_));
    return h;
}

bool Ui::cached_layer_supported() const {
    if (!ren_ || !SDL_RenderTargetSupported(ren_)) return false;
    if (out_w_ <= 0 || out_h_ <= 0 || logical_w_ <= 0 || logical_h_ <= 0) return false;
    if (static_cast<int64_t>(out_w_) * logical_h_ != static_cast<int64_t>(out_h_) * logical_w_) return false;
    if (std::abs(scale_ - scale_y_) > 1e-4f) return false;
    if (std::abs(scale_ * static_cast<float>(logical_w_) - static_cast<float>(out_w_)) > 1.5f) return false;
    if (std::abs(scale_ * static_cast<float>(logical_h_) - static_cast<float>(out_h_)) > 1.5f) return false;
    const size_t bytes = static_cast<size_t>(out_w_) * static_cast<size_t>(out_h_) * 4u;
    return bytes <= kLayerMaxBytes;
}

bool Ui::draw_cached_layer(uint64_t key) {
    if (!layer_tex_ || !layer_state_.matches(key)) return false;
    if (layer_w_ != out_w_ || layer_h_ != out_h_) return false;
    SDL_SetTextureBlendMode(layer_tex_, SDL_BLENDMODE_NONE);
    SDL_FRect dst{0.0f, 0.0f, static_cast<float>(logical_w_), static_cast<float>(logical_h_)};
    SDL_RenderCopyF(ren_, layer_tex_, nullptr, &dst);
    ++draw_calls_;
    return true;
}

bool Ui::begin_cached_layer(uint64_t key) {
    if (layer_state_.capturing || !cached_layer_supported()) return false;
    if (!layer_tex_ || layer_w_ != out_w_ || layer_h_ != out_h_) {
        if (layer_tex_) SDL_DestroyTexture(layer_tex_);
        layer_state_.release();
        layer_tex_ = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, out_w_, out_h_);
        layer_w_ = layer_tex_ ? out_w_ : 0;
        layer_h_ = layer_tex_ ? out_h_ : 0;
        if (!layer_tex_) return false;
        SDL_SetTextureBlendMode(layer_tex_, SDL_BLENDMODE_NONE);
        SDL_SetTextureScaleMode(layer_tex_, SDL_ScaleModeNearest);
    }
    if (SDL_SetRenderTarget(ren_, layer_tex_) != 0) return false;
    if (SDL_RenderSetLogicalSize(ren_, 0, 0) != 0 || SDL_RenderSetScale(ren_, scale_, scale_) != 0) {
        SDL_SetRenderTarget(ren_, nullptr);
        SDL_RenderSetLogicalSize(ren_, logical_w_, logical_h_);
        return false;
    }
    // With the explicit scale active the viewport is expressed in logical coordinates; keeping
    // the output-resolution target fully covered requires the logical canvas rect.
    const SDL_Rect logical_viewport{0, 0, logical_w_, logical_h_};
    SDL_RenderSetViewport(ren_, &logical_viewport);
    if (!layer_state_.begin_capture(key)) return false;
    return true;
}

void Ui::end_cached_layer() {
    if (!layer_state_.capturing) return;
    SDL_SetRenderTarget(ren_, nullptr);
    SDL_RenderSetLogicalSize(ren_, logical_w_, logical_h_);
    layer_state_.finish_capture();
}

void Ui::release_cached_layer() {
    if (layer_state_.capturing) return;  // screen draw helpers may clear the active capture target
    if (layer_tex_) {
        SDL_DestroyTexture(layer_tex_);
        layer_tex_ = nullptr;
    }
    layer_w_ = layer_h_ = 0;
    layer_state_.release();
}

// Rasterise at the TV's real pixel density, with a gentle TV-size/density boost: 4K-class UI
// planes get slightly larger type, and 720p-class planes never rasterise labels below 14 px
// (soft output pixels made the old small help text hard to read from the couch).
int Ui::text_px(int logical_size) const {
    float d = 1.0f;
    if (out_h_ >= 1440) d = 1.06f;
    else if (out_h_ > 0 && out_h_ < 800) d = 1.03f;
    if (text_scale_ == 1) d *= 1.12f;
    int ps = std::max(1, static_cast<int>(std::lround(logical_size * d * k())));
    if (out_h_ > 0 && out_h_ < 1080 && logical_size >= 16 && ps < 14) ps = 14;
    if (out_h_ > 0 && out_h_ < 1080 && logical_size >= 11 && ps < 11) ps = 11;
    return ps;
}

// Logical rect whose edges land on whole output pixels.
SDL_FRect Ui::snap(float x, float y, float w, float h) const {
    float s = k();
    float x0 = std::round(x * s), y0 = std::round(y * s), x1 = std::round((x + w) * s), y1 = std::round((y + h) * s);
    return {x0 / s, y0 / s, (x1 - x0) / s, (y1 - y0) / s};
}

void Ui::fill_px(int px, int py, int pw, int ph, Color c) {
    float s = scale_;
    SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
    SDL_FRect r{px / s, py / s, pw / s, ph / s};
    SDL_RenderFillRectF(ren_, &r);
    ++draw_calls_;
}

Ui::MaskEntry *Ui::rounded_mask_entry(int pw, int ph, int pr, double radius_px) {
    const int r2 = static_cast<int>(std::lround(radius_px * 2.0));
    const uint64_t key = rounded_mask_key(pw, ph, r2);
    if (auto it = rounded_masks_.find(key); it != rounded_masks_.end()) {
        mask_lru_.touch(key);
        return &it->second;
    }
    if (!rounded_mask_cache_eligible(pw, ph)) return nullptr;
    const size_t count = static_cast<size_t>(pw) * static_cast<size_t>(ph);
    const size_t bytes = count * 4u;
    std::vector<uint32_t> px(count);
    fill_rounded_rect_mask_fast(px.data(), pw, ph, pr);
    SDL_Texture *t = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, pw, ph);
    if (!t || SDL_UpdateTexture(t, nullptr, px.data(), pw * 4) != 0) {
        if (t) SDL_DestroyTexture(t);
        return nullptr;
    }
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    std::vector<uint64_t> evicted;
    if (!mask_lru_.put(key, bytes, evicted)) {
        SDL_DestroyTexture(t);
        return nullptr;
    }
    for (uint64_t old_key : evicted) {
        auto old = rounded_masks_.find(old_key);
        if (old != rounded_masks_.end()) {
            SDL_DestroyTexture(old->second.tex);
            rounded_masks_.erase(old);
        }
    }
    MaskEntry &stored = rounded_masks_.emplace(key, MaskEntry{t, bytes}).first->second;
    return &stored;
}

// Anti-aliased corner coverage mask cached by effective radius (in half-pixel units). Only the
// corner box is rasterised; straight edges and the interior are solid fills in rounded().
Ui::CornerEntry *Ui::corner_entry(double radius_px, int extent) {
    const int key = static_cast<int>(std::lround(radius_px * 2.0));
    if (auto it = corners_.find(key); it != corners_.end()) {
        corner_lru_.splice(corner_lru_.begin(), corner_lru_, it->second.lru);
        return &it->second;
    }
    if (corners_.size() >= kCornerMax && !corner_lru_.empty()) {
        auto old = corners_.find(corner_lru_.back());
        if (old != corners_.end()) {
            for (SDL_Texture *t : old->second.tex) SDL_DestroyTexture(t);
            corners_.erase(old);
        }
        corner_lru_.pop_back();
    }
    const size_t count = static_cast<size_t>(extent) * extent;
    std::vector<uint32_t> corner(count), px(count);
    fill_rounded_corner_mask(corner.data(), extent, radius_px);
    CornerEntry entry;
    bool ok = true;
    for (int which = 0; which < 4 && ok; which++) {
        for (int y = 0; y < extent; y++)
            for (int x = 0; x < extent; x++) {
                const int sx = (which & 1) ? extent - 1 - x : x;
                const int sy = (which & 2) ? extent - 1 - y : y;
                px[static_cast<size_t>(y) * extent + x] = corner[static_cast<size_t>(sy) * extent + sx];
            }
        SDL_Texture *t = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, extent, extent);
        if (!t || SDL_UpdateTexture(t, nullptr, px.data(), extent * 4) != 0) {
            if (t) SDL_DestroyTexture(t);
            ok = false;
            break;
        }
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        entry.tex[which] = t;
    }
    if (!ok) {
        for (SDL_Texture *t : entry.tex) SDL_DestroyTexture(t);
        return nullptr;
    }
    corner_lru_.push_front(key);
    CornerEntry &stored = corners_.emplace(key, entry).first->second;
    stored.lru = corner_lru_.begin();
    return &stored;
}

Ui::CornerRingEntry *Ui::corner_ring_entry(double radius_px, int extent, double thickness_px) {
    const uint64_t key = (static_cast<uint64_t>(std::lround(radius_px * 2.0)) << 32) |
                         (static_cast<uint64_t>(std::lround(thickness_px * 2.0)) << 16) |
                         static_cast<uint64_t>(extent & 0xFFFF);
    if (auto it = corner_rings_.find(key); it != corner_rings_.end()) {
        corner_ring_lru_.splice(corner_ring_lru_.begin(), corner_ring_lru_, it->second.lru);
        return &it->second;
    }
    if (corner_rings_.size() >= kCornerMax && !corner_ring_lru_.empty()) {
        auto old = corner_rings_.find(corner_ring_lru_.back());
        if (old != corner_rings_.end()) {
            for (SDL_Texture *t : old->second.tex) SDL_DestroyTexture(t);
            corner_rings_.erase(old);
        }
        corner_ring_lru_.pop_back();
    }
    const size_t count = static_cast<size_t>(extent) * extent;
    std::vector<uint32_t> corner(count, 0), px(count, 0);
    fill_rounded_corner_ring_mask(corner.data(), extent, radius_px, thickness_px);
    CornerRingEntry entry;
    bool ok = true;
    for (int which = 0; which < 4 && ok; which++) {
        for (int y = 0; y < extent; y++)
            for (int x = 0; x < extent; x++) {
                const int sx = (which & 1) ? extent - 1 - x : x;
                const int sy = (which & 2) ? extent - 1 - y : y;
                px[static_cast<size_t>(y) * extent + x] = corner[static_cast<size_t>(sy) * extent + sx];
            }
        SDL_Texture *t = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, extent, extent);
        if (!t || SDL_UpdateTexture(t, nullptr, px.data(), extent * 4) != 0) {
            if (t) SDL_DestroyTexture(t);
            ok = false;
            break;
        }
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        entry.tex[which] = t;
    }
    if (!ok) {
        for (SDL_Texture *t : entry.tex) SDL_DestroyTexture(t);
        return nullptr;
    }
    corner_ring_lru_.push_front(key);
    CornerRingEntry &stored = corner_rings_.emplace(key, entry).first->second;
    stored.lru = corner_ring_lru_.begin();
    return &stored;
}

void Ui::draw_shape(SDL_Texture *t, const SDL_FRect &dst, Color c) {
    if (!t) return;
    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, c.a);
    SDL_RenderCopyF(ren_, t, nullptr, &dst);
    ++draw_calls_;
}

Font &Ui::font(Weight w) {
    if (w == Weight::Light && light_) return *light_;
    if (w == Weight::Bold && bold_) return *bold_;
    return *regular_;
}

void Ui::clear(Color c) {
    SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
    SDL_RenderClear(ren_);
    ++draw_calls_;
}

void Ui::fill(int x, int y, int w, int h, Color c) {
    SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
    SDL_FRect r = snap(x, y, w, h);
    SDL_RenderFillRectF(ren_, &r);
    ++draw_calls_;
}

void Ui::begin_frame() {
    refresh_render_state();
    hits_.clear();
    hover_enabled_ = true;
}

void Ui::set_pointer(int x, int y, bool active) {
    pointer_x_ = x;
    pointer_y_ = y;
    pointer_active_ = active;
}

bool Ui::hover(int id, int x, int y, int w, int h) {
    if (id == 0 || !hover_enabled_) return false;
    hits_.push_back({id, x, y, w, h});
    if (!pointer_active_) return false;
    return pointer_x_ >= x && pointer_x_ < x + w && pointer_y_ >= y && pointer_y_ < y + h;
}

int Ui::hit_at(int x, int y) const {
    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it)
        if (x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h) return it->id;
    return 0;
}

bool Ui::hit_center(int id, int &x, int &y) const {
    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it)
        if (it->id == id) {
            x = it->x + it->w / 2;
            y = it->y + it->h / 2;
            return true;
        }
    return false;
}

void Ui::glyph(Glyph g, int cx, int cy, int size, Color c) {
    int kind = static_cast<int>(g);
    SDL_Texture *t = nullptr;
    if (auto it = glyphs_.find(kind); it != glyphs_.end()) {
        t = it->second;
    } else {
        if (glyphs_.size() >= 8) {
            for (auto &[k, tex] : glyphs_) SDL_DestroyTexture(tex);
            glyphs_.clear();
        }
        constexpr int N = 128;
        std::vector<uint32_t> px(static_cast<size_t>(N) * N);
        auto seg = [](double px0, double py0, double ax, double ay, double bx, double by) {
            double vx = bx - ax, vy = by - ay, wx = px0 - ax, wy = py0 - ay;
            double t2 = std::clamp((wx * vx + wy * vy) / (vx * vx + vy * vy), 0.0, 1.0);
            return std::hypot(wx - t2 * vx, wy - t2 * vy);
        };
        constexpr double kHalf = 0.13;
        for (int y = 0; y < N; y++)
            for (int x = 0; x < N; x++) {
                double u = (x + 0.5) / N * 2 - 1, v = (y + 0.5) / N * 2 - 1;
                double d = 0;
                switch (g) {
                    case Glyph::Cross:
                        d = std::min(seg(u, v, -0.60, -0.60, 0.60, 0.60), seg(u, v, -0.60, 0.60, 0.60, -0.60));
                        break;
                    case Glyph::Circle:
                        d = std::abs(std::hypot(u, v) - 0.58);
                        break;
                    case Glyph::Square: {
                        double qx = std::abs(u) - (0.54 - 0.10), qy = std::abs(v) - (0.54 - 0.10);
                        double ox = std::max(qx, 0.0), oy = std::max(qy, 0.0);
                        double sd = std::hypot(ox, oy) + std::min(std::max(qx, qy), 0.0) - 0.10;
                        d = std::abs(sd);
                        break;
                    }
                    case Glyph::Triangle:
                        d = std::min({seg(u, v, 0.0, -0.60, -0.62, 0.54), seg(u, v, -0.62, 0.54, 0.62, 0.54),
                                      seg(u, v, 0.62, 0.54, 0.0, -0.60)});
                        break;
                }
                double cov = std::clamp(0.5 + (kHalf - d) * N / 2.0, 0.0, 1.0);
                px[static_cast<size_t>(y) * N + x] =
                    (uint32_t(std::lround(cov * 255)) << 24) | 0xFFFFFF;
            }
        t = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, N, N);
        if (!t) return;
        SDL_UpdateTexture(t, nullptr, px.data(), N * 4);
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
        glyphs_[kind] = t;
    }
    SDL_FRect dst = snap(cx - size / 2.0, cy - size / 2.0, size, size);
    draw_shape(t, dst, c);
}

void Ui::rounded(int x, int y, int w, int h, int r, Color c) {
    SDL_FRect d = snap(x, y, w, h);
    float sc = k();
    const int pw = static_cast<int>(std::lround(d.w * sc)), ph = static_cast<int>(std::lround(d.h * sc));
    if (pw <= 0 || ph <= 0) return;
    const int px0 = static_cast<int>(std::lround(d.x * sc)), py0 = static_cast<int>(std::lround(d.y * sc));
    const int pr = static_cast<int>(std::lround(r * sc));
    const double radius = rounded_effective_radius(pw, ph, pr);
    const int extent = rounded_corner_extent(pw, ph, pr);
    if (extent <= 0) {
        fill_px(px0, py0, pw, ph, c);
        return;
    }
    if (MaskEntry *mask = rounded_mask_entry(pw, ph, pr, radius)) {
        const float inv = 1.0f / sc;
        const SDL_FRect dst{px0 * inv, py0 * inv, pw * inv, ph * inv};
        draw_shape(mask->tex, dst, c);
        return;
    }
    CornerEntry *entry = corner_entry(radius, extent);
    if (entry) {
        const float inv = 1.0f / sc;
        const SDL_FRect tl{px0 * inv, py0 * inv, extent * inv, extent * inv};
        const SDL_FRect tr{(px0 + pw - extent) * inv, py0 * inv, extent * inv, extent * inv};
        const SDL_FRect bl{px0 * inv, (py0 + ph - extent) * inv, extent * inv, extent * inv};
        const SDL_FRect br{(px0 + pw - extent) * inv, (py0 + ph - extent) * inv, extent * inv, extent * inv};
        draw_shape(entry->tex[0], tl, c);
        draw_shape(entry->tex[1], tr, c);
        draw_shape(entry->tex[2], bl, c);
        draw_shape(entry->tex[3], br, c);
    }
    const int mid_w = pw - 2 * extent, mid_h = ph - 2 * extent;
    if (mid_w > 0) {
        fill_px(px0 + extent, py0, mid_w, extent, c);
        fill_px(px0 + extent, py0 + ph - extent, mid_w, extent, c);
    }
    if (mid_h > 0) {
        fill_px(px0, py0 + extent, extent, mid_h, c);
        fill_px(px0 + pw - extent, py0 + extent, extent, mid_h, c);
    }
    if (mid_w > 0 && mid_h > 0) fill_px(px0 + extent, py0 + extent, mid_w, mid_h, c);
}

void Ui::rounded_outline(int x, int y, int w, int h, int r, int thickness, Color c) {
    if (thickness <= 0 || c.a == 0) return;
    SDL_FRect d = snap(x, y, w, h);
    float sc = k();
    const int pw = static_cast<int>(std::lround(d.w * sc)), ph = static_cast<int>(std::lround(d.h * sc));
    if (pw <= 0 || ph <= 0) return;
    const int px0 = static_cast<int>(std::lround(d.x * sc)), py0 = static_cast<int>(std::lround(d.y * sc));
    const int pt = std::max(1, static_cast<int>(std::lround(thickness * sc)));
    if (pt * 2 >= pw || pt * 2 >= ph) {
        rounded(x, y, w, h, r, c);
        return;
    }
    const int pr = static_cast<int>(std::lround(r * sc));
    const double radius = rounded_effective_radius(pw, ph, pr);
    if (radius <= 0.0) {
        fill_px(px0, py0, pw, pt, c);
        fill_px(px0, py0 + ph - pt, pw, pt, c);
        fill_px(px0, py0 + pt, pt, ph - 2 * pt, c);
        fill_px(px0 + pw - pt, py0 + pt, pt, ph - 2 * pt, c);
        return;
    }
    const int extent = std::clamp(static_cast<int>(std::ceil(std::max(radius, static_cast<double>(pt)))),
                                  1, std::min(pw, ph) / 2);
    CornerRingEntry *entry = corner_ring_entry(radius, extent, static_cast<double>(pt));
    if (entry) {
        const float inv = 1.0f / sc;
        const SDL_FRect tl{px0 * inv, py0 * inv, extent * inv, extent * inv};
        const SDL_FRect tr{(px0 + pw - extent) * inv, py0 * inv, extent * inv, extent * inv};
        const SDL_FRect bl{px0 * inv, (py0 + ph - extent) * inv, extent * inv, extent * inv};
        const SDL_FRect br{(px0 + pw - extent) * inv, (py0 + ph - extent) * inv, extent * inv, extent * inv};
        draw_shape(entry->tex[0], tl, c);
        draw_shape(entry->tex[1], tr, c);
        draw_shape(entry->tex[2], bl, c);
        draw_shape(entry->tex[3], br, c);
    }
    const int mid_w = pw - 2 * extent, mid_h = ph - 2 * extent;
    if (mid_w > 0) {
        fill_px(px0 + extent, py0, mid_w, pt, c);
        fill_px(px0 + extent, py0 + ph - pt, mid_w, pt, c);
    }
    if (mid_h > 0) {
        fill_px(px0, py0 + extent, pt, mid_h, c);
        fill_px(px0 + pw - pt, py0 + extent, pt, mid_h, c);
    }
}

DecodedImage decode_image(const std::string &bytes) {
    DecodedImage out;
    int w = 0, h = 0, n = 0;
    unsigned char *px = stbi_load_from_memory(reinterpret_cast<const unsigned char *>(bytes.data()),
                                              static_cast<int>(bytes.size()), &w, &h, &n, 4);
    if (!px || w <= 0 || h <= 0) {
        if (px) stbi_image_free(px);
        return out;
    }
    out.width = w;
    out.height = h;
    out.rgba.assign(px, px + static_cast<size_t>(w) * h * 4);
    stbi_image_free(px);
    return out;
}

SDL_Texture *Ui::load_image_rgba(const uint8_t *rgba, int w, int h) {
    if (!rgba || w <= 0 || h <= 0) return nullptr;
    SDL_Texture *tex = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!tex) return nullptr;
    if (SDL_UpdateTexture(tex, nullptr, rgba, w * 4) != 0) {
        SDL_DestroyTexture(tex);
        return nullptr;
    }
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
    return tex;
}

namespace {
SDL_Texture *load_image_common(Ui &ui, const std::string &bytes, bool circle, int corner_radius, bool white) {
    DecodedImage im = decode_image(bytes);
    if (im.rgba.empty()) {
        LOGW("ui", "Image decode failed");
        return nullptr;
    }
    if (white) {
        for (size_t i = 0; i + 3 < im.rgba.size(); i += 4) {
            im.rgba[i] = 255;
            im.rgba[i + 1] = 255;
            im.rgba[i + 2] = 255;
        }
    }
    if (circle) {
        // Centre-crop to a square first so the circle stays circular and the image is not distorted.
        int side = std::min(im.width, im.height);
        int ox = (im.width - side) / 2, oy = (im.height - side) / 2;
        std::vector<uint8_t> sq(static_cast<size_t>(side) * side * 4);
        for (int y = 0; y < side; y++)
            memcpy(sq.data() + static_cast<size_t>(y) * side * 4,
                   im.rgba.data() + (static_cast<size_t>(oy + y) * im.width + ox) * 4,
                   static_cast<size_t>(side) * 4);
        im.width = im.height = side;
        im.rgba.swap(sq);
    }
    if (circle || corner_radius > 0) {
        double cx = im.width / 2.0, cy = im.height / 2.0;
        double r = std::min(im.width, im.height) / 2.0;
        double rad = std::min<double>(corner_radius, r);
        int x0 = static_cast<int>(rad), y0 = static_cast<int>(rad);
        for (int y = 0; y < im.height; y++) {
            unsigned char *row = im.rgba.data() + static_cast<size_t>(y) * im.width * 4;
            for (int x = 0; x < im.width; x++) {
                unsigned char *p = row + static_cast<size_t>(x) * 4;
                double a = p[3];
                if (circle) {
                    double d = std::hypot(x + 0.5 - cx, y + 0.5 - cy);
                    a *= std::clamp(r - d + 0.5, 0.0, 1.0);
                } else if (corner_radius > 0 && ((x < x0 || x >= im.width - x0) && (y < y0 || y >= im.height - y0))) {
                    double qx = std::abs(x + 0.5 - cx) - (im.width / 2.0 - rad);
                    double qy = std::abs(y + 0.5 - cy) - (im.height / 2.0 - rad);
                    double ox = std::max(qx, 0.0), oy = std::max(qy, 0.0);
                    double d = std::hypot(ox, oy) + std::min(std::max(qx, qy), 0.0) - rad;
                    a *= std::clamp(0.5 - d, 0.0, 1.0);
                }
                p[3] = static_cast<unsigned char>(a);
            }
        }
    }
    return ui.load_image_rgba(im.rgba.data(), im.width, im.height);
}
}  // namespace

SDL_Texture *Ui::load_image(const std::string &bytes, bool circle, int corner_radius) {
    return load_image_common(*this, bytes, circle, corner_radius, false);
}

SDL_Texture *Ui::load_image_white(const std::string &bytes, bool circle, int corner_radius) {
    return load_image_common(*this, bytes, circle, corner_radius, true);
}

void Ui::image(SDL_Texture *tex, int x, int y, int w, int h) {
    if (!tex) return;
    SDL_FRect dst = snap(x, y, w, h);
    SDL_RenderCopyF(ren_, tex, nullptr, &dst);
    ++draw_calls_;
}

void Ui::image_cover(SDL_Texture *tex, int x, int y, int w, int h) {
    image_cover_alpha(tex, x, y, w, h, 255);
}

void Ui::image_cover_alpha(SDL_Texture *tex, int x, int y, int w, int h, uint8_t alpha) {
    if (!tex || w <= 0 || h <= 0 || alpha == 0) return;
    int tw = 0, th = 0;
    if (SDL_QueryTexture(tex, nullptr, nullptr, &tw, &th) != 0 || tw <= 0 || th <= 0) return;
    double ta = static_cast<double>(tw) / th, da = static_cast<double>(w) / h;
    SDL_Rect src{0, 0, tw, th};
    if (ta > da) {
        src.w = static_cast<int>(std::lround(th * da));
        src.x = (tw - src.w) / 2;
    } else if (ta < da) {
        src.h = static_cast<int>(std::lround(tw / da));
        src.y = (th - src.h) / 2;
    }
    SDL_FRect dst = snap(x, y, w, h);
    if (alpha < 255) SDL_SetTextureAlphaMod(tex, alpha);
    SDL_RenderCopyF(ren_, tex, &src, &dst);
    if (alpha < 255) SDL_SetTextureAlphaMod(tex, 255);
    ++draw_calls_;
}

void Ui::image_fit(SDL_Texture *tex, int x, int y, int w, int h) {
    if (!tex || w <= 0 || h <= 0) return;
    int tw = 0, th = 0;
    if (SDL_QueryTexture(tex, nullptr, nullptr, &tw, &th) != 0 || tw <= 0 || th <= 0) return;
    double s = std::min(static_cast<double>(w) / tw, static_cast<double>(h) / th);
    int dw = static_cast<int>(std::lround(tw * s)), dh = static_cast<int>(std::lround(th * s));
    image(tex, x + (w - dw) / 2, y + (h - dh) / 2, dw, dh);
}

void Ui::image_vertical_fill(SDL_Texture *tex, int x, int y, int w, int h, float fill_fraction,
                             Color base_tint, Color fill_tint) {
    if (!tex || w <= 0 || h <= 0) return;
    int tw = 0, th = 0;
    if (SDL_QueryTexture(tex, nullptr, nullptr, &tw, &th) != 0 || tw <= 0 || th <= 0) return;
    const double s = std::min(static_cast<double>(w) / tw, static_cast<double>(h) / th);
    const int dw = static_cast<int>(std::lround(tw * s));
    const int dh = static_cast<int>(std::lround(th * s));
    const int dx = x + (w - dw) / 2;
    const int dy = y + (h - dh) / 2;

    if (base_tint.a > 0) {
        SDL_SetTextureColorMod(tex, base_tint.r, base_tint.g, base_tint.b);
        SDL_SetTextureAlphaMod(tex, base_tint.a);
        SDL_FRect full_dst = snap(dx, dy, dw, dh);
        SDL_RenderCopyF(ren_, tex, nullptr, &full_dst);
        ++draw_calls_;
    }

    const float f = std::clamp(fill_fraction, 0.0f, 1.0f);
    if (f > 0.0f) {
        const int src_h = std::clamp(static_cast<int>(std::lround(th * f)), 0, th);
        if (src_h > 0) {
            const int src_y = th - src_h;
            const float ratio = static_cast<float>(src_h) / static_cast<float>(th);
            const float dst_h = static_cast<float>(dh) * ratio;
            const float dst_y = static_cast<float>(dy + dh) - dst_h;
            SDL_Rect src{0, src_y, tw, src_h};
            SDL_FRect dst = snap(static_cast<float>(dx), dst_y, static_cast<float>(dw), dst_h);
            SDL_SetTextureColorMod(tex, fill_tint.r, fill_tint.g, fill_tint.b);
            SDL_SetTextureAlphaMod(tex, fill_tint.a);
            SDL_RenderCopyF(ren_, tex, &src, &dst);
            ++draw_calls_;
        }
    }

    SDL_SetTextureColorMod(tex, 255, 255, 255);
    SDL_SetTextureAlphaMod(tex, 255);
}

void Ui::mask_corners(int x, int y, int w, int h, int r, Color bg) {
    if (r <= 0 || w <= 0 || h <= 0) return;
    r = std::min(r, std::min(w, h) / 2);
    struct Q { int ox, oy, idx; };
    const Q qs[4] = {{0, 0, 0}, {1, 0, 1}, {0, 1, 2}, {1, 1, 3}};
    for (const Q &q : qs) {
        SDL_Texture *t = corner_mask(q.idx);
        if (!t) continue;
        SDL_FRect corner = snap(q.ox ? x + w - r : x, q.oy ? y + h - r : y, r, r);
        draw_shape(t, corner, bg);
    }
}

void Ui::clear_rect_transparent(int x, int y, int w, int h) {
    SDL_FRect dst = snap(x, y, w, h);
    SDL_SetRenderDrawBlendMode(ren_, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(ren_, 0, 0, 0, 0);
    SDL_RenderFillRectF(ren_, &dst);
    ++draw_calls_;
    SDL_SetRenderDrawBlendMode(ren_, SDL_BLENDMODE_BLEND);
}

SDL_Texture *Ui::corner_mask(int which) {
    if (which < 0 || which > 3) return nullptr;
    if (corner_masks_[which]) return corner_masks_[which];
    constexpr int N = 64;
    std::vector<uint8_t> px(static_cast<size_t>(N) * N * 4);
    for (int y = 0; y < N; y++) {
        for (int x = 0; x < N; x++) {
            float u = (x + 0.5f) / N, v = (y + 0.5f) / N;
            if (which & 1) u = 1.0f - u;
            if (which & 2) v = 1.0f - v;
            float d = std::hypot(u - 1.0f, v - 1.0f);
            float a = std::clamp((d - 1.0f) * N + 0.5f, 0.0f, 1.0f);
            size_t o = (static_cast<size_t>(y) * N + x) * 4;
            px[o] = px[o + 1] = px[o + 2] = 255;
            px[o + 3] = static_cast<uint8_t>(std::lround(a * 255));
        }
    }
    SDL_Texture *t = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, N, N);
    if (!t) return nullptr;
    SDL_UpdateTexture(t, nullptr, px.data(), N * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    corner_masks_[which] = t;
    return t;
}

SDL_Texture *Ui::glow_texture() {
    if (glow_tex_) return glow_tex_;
    constexpr int N = 128;
    std::vector<uint8_t> px(static_cast<size_t>(N) * N * 4);
    for (int y = 0; y < N; y++) {
        for (int x = 0; x < N; x++) {
            float u = (x + 0.5f) / N * 2.0f - 1.0f, v = (y + 0.5f) / N * 2.0f - 1.0f;
            float d = std::clamp(1.0f - std::hypot(u, v), 0.0f, 1.0f);
            float a = d * d * (3.0f - 2.0f * d);
            size_t o = (static_cast<size_t>(y) * N + x) * 4;
            px[o] = px[o + 1] = px[o + 2] = 255;
            px[o + 3] = static_cast<uint8_t>(std::lround(a * 255));
        }
    }
    SDL_Texture *t = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, N, N);
    if (!t) return nullptr;
    SDL_UpdateTexture(t, nullptr, px.data(), N * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    glow_tex_ = t;
    return t;
}

void Ui::glow(int cx, int cy, int rx, int ry, Color c) {
    SDL_Texture *t = glow_texture();
    if (!t || rx <= 0 || ry <= 0) return;
    SDL_FRect dst = snap(cx - rx, cy - ry, rx * 2, ry * 2);
    draw_shape(t, dst, c);
}

SDL_Texture *Ui::gradient_texture(Color a, Color b, bool horizontal) {
    GradKey key{rgba32(a), rgba32(b), horizontal};
    if (auto it = gradients_.find(key); it != gradients_.end()) return it->second;
    if (gradients_.size() >= kGradientMax && !gradient_order_.empty()) {
        GradKey old = gradient_order_.back();
        auto it = gradients_.find(old);
        if (it != gradients_.end()) {
            SDL_DestroyTexture(it->second);
            gradients_.erase(it);
        }
        gradient_order_.pop_back();
    }
    constexpr int N = 128;
    int w = horizontal ? N : 1, h = horizontal ? 1 : N;
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    for (int i = 0; i < N; i++) {
        float t = static_cast<float>(i) / (N - 1);
        auto mix = [&](uint8_t x, uint8_t y) { return static_cast<uint8_t>(std::lround(x + (y - x) * t)); };
        size_t o = static_cast<size_t>(i) * 4;
        px[o] = mix(a.r, b.r);
        px[o + 1] = mix(a.g, b.g);
        px[o + 2] = mix(a.b, b.b);
        px[o + 3] = mix(a.a, b.a);
    }
    SDL_Texture *t = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!t) return nullptr;
    if (SDL_UpdateTexture(t, nullptr, px.data(), w * 4) != 0) {
        SDL_DestroyTexture(t);
        return nullptr;
    }
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    gradients_[key] = t;
    gradient_order_.push_front(key);
    return t;
}

void Ui::gradient(int x, int y, int w, int h, Color a, Color b, bool horizontal) {
    if (w <= 0 || h <= 0) return;
    SDL_Texture *t = gradient_texture(a, b, horizontal);
    if (!t) return;
    SDL_FRect dst = snap(x, y, w, h);
    SDL_RenderCopyF(ren_, t, nullptr, &dst);
    ++draw_calls_;
}

namespace {
inline float sdf_circle(float u, float v, float cx, float cy, float r) {
    return std::hypot(u - cx, v - cy) - r;
}
inline float sdf_box(float u, float v, float cx, float cy, float hw, float hh, float r) {
    float qx = std::abs(u - cx) - (hw - r), qy = std::abs(v - cy) - (hh - r);
    return std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - r;
}
inline float sdf_seg(float u, float v, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay, wx = u - ax, wy = v - ay;
    float t = std::clamp((wx * vx + wy * vy) / (vx * vx + vy * vy), 0.0f, 1.0f);
    return std::hypot(wx - t * vx, wy - t * vy);
}
inline float sdf_tri(float u, float v, float ax, float ay, float bx, float by, float cx, float cy) {
    float gx = (ax + bx + cx) / 3.0f, gy = (ay + by + cy) / 3.0f;
    auto edge = [&](float x0, float y0, float x1, float y1) {
        float ex = x1 - x0, ey = y1 - y0;
        return ((u - x0) * ey - (v - y0) * ex) / std::hypot(ex, ey);
    };
    auto half = [&](float x0, float y0, float x1, float y1) {
        float e = edge(x0, y0, x1, y1);
        float ex = x1 - x0, ey = y1 - y0;
        float ge = ((gx - x0) * ey - (gy - y0) * ex) / std::hypot(ex, ey);
        return ge >= 0 ? -e : e;
    };
    return std::max({half(ax, ay, bx, by), half(bx, by, cx, cy), half(cx, cy, ax, ay)});
}
float icon_sdf(Icon ic, float u, float v) {
    switch (ic) {
        case Icon::Home: {
            float roof = sdf_tri(u, v, 0.0f, -0.66f, -0.72f, 0.02f, 0.72f, 0.02f);
            float body = sdf_box(u, v, 0.0f, 0.26f, 0.48f, 0.42f, 0.08f);
            float door = sdf_box(u, v, 0.0f, 0.48f, 0.14f, 0.24f, 0.04f);
            return std::max(std::min(roof, body), -door);
        }
        case Icon::Cloud: {
            float d = std::min({sdf_circle(u, v, -0.38f, 0.14f, 0.32f), sdf_circle(u, v, 0.04f, -0.12f, 0.44f),
                                sdf_circle(u, v, 0.42f, 0.14f, 0.30f), sdf_box(u, v, 0.0f, 0.30f, 0.66f, 0.26f, 0.25f)});
            return d;
        }
        case Icon::Console: {
            // Sleek upright console silhouette on the left with two wireless streaming arcs
            // radiating to the upper right (Remote Play).
            float body = sdf_box(u, v, -0.24f, 0.10f, 0.20f, 0.44f, 0.07f);
            float dot = sdf_circle(u, v, -0.24f, -0.10f, 0.04f);
            float console = std::max(body, -dot);
            float arc1 = std::abs(sdf_circle(u, v, -0.02f, 0.28f, 0.42f)) - 0.055f;
            arc1 = std::max({arc1, -0.02f - u, v - 0.28f});
            float arc2 = std::abs(sdf_circle(u, v, -0.02f, 0.28f, 0.66f)) - 0.055f;
            arc2 = std::max({arc2, -0.02f - u, v - 0.28f});
            return std::min({console, arc1, arc2});
        }
        case Icon::XboxSeriesX: {
            // Upright monolith tower with recessed top vent band, lower-left vertical disc
            // slot, upper-left power dot and a floating base accent.
            float body = sdf_box(u, v, 0.0f, 0.0f, 0.30f, 0.72f, 0.05f);
            float vent = sdf_box(u, v, 0.0f, -0.46f, 0.20f, 0.04f, 0.02f);
            float slot = sdf_box(u, v, -0.16f, 0.30f, 0.032f, 0.15f, 0.016f);
            float dot = sdf_circle(u, v, -0.16f, -0.20f, 0.042f);
            float base = sdf_box(u, v, 0.0f, 0.635f, 0.19f, 0.02f, 0.02f);
            return std::max(body, -std::min({vent, slot, dot, base}));
        }
        case Icon::XboxSeriesS: {
            // Iconic upright sleek vertical monolith with a solid dark circular upper
            // speaker grille cutout, lower-right power dot and tiny pairing button accent.
            float body = sdf_box(u, v, 0.0f, 0.0f, 0.36f, 0.68f, 0.06f);
            float grille = sdf_circle(u, v, 0.0f, -0.20f, 0.23f);
            float dot = sdf_circle(u, v, 0.20f, 0.42f, 0.042f);
            float pair = sdf_box(u, v, -0.18f, 0.42f, 0.055f, 0.022f, 0.011f);
            return std::max(body, -std::min({grille, dot, pair}));
        }
        case Icon::XboxOne: {
            // Crisp wide horizontal console chassis with a subtle front divide seam,
            // disc slot on the left and power dot on the right.
            float body = sdf_box(u, v, 0.0f, 0.0f, 0.74f, 0.24f, 0.05f);
            float seam = sdf_box(u, v, 0.05f, 0.02f, 0.34f, 0.016f, 0.012f);
            float slot = sdf_box(u, v, -0.48f, 0.02f, 0.14f, 0.035f, 0.017f);
            float dot = sdf_circle(u, v, 0.56f, 0.02f, 0.042f);
            return std::max(body, -std::min({seam, slot, dot}));
        }
        case Icon::Search:
            return std::min(std::abs(sdf_circle(u, v, -0.18f, -0.18f, 0.44f)) - 0.105f,
                            sdf_seg(u, v, 0.17f, 0.17f, 0.62f, 0.62f) - 0.105f);
        case Icon::Settings: {
            float d = 1e9f;
            d = std::min(d, sdf_box(u, v, 0.0f, -0.50f, 0.64f, 0.075f, 0.075f));
            d = std::min(d, sdf_box(u, v, 0.0f, 0.0f, 0.64f, 0.075f, 0.075f));
            d = std::min(d, sdf_box(u, v, 0.0f, 0.50f, 0.64f, 0.075f, 0.075f));
            d = std::min(d, sdf_circle(u, v, -0.28f, -0.50f, 0.19f));
            d = std::min(d, sdf_circle(u, v, 0.30f, 0.0f, 0.19f));
            d = std::min(d, sdf_circle(u, v, -0.06f, 0.50f, 0.19f));
            return d;
        }
        case Icon::Play:
            return sdf_tri(u, v, -0.40f, -0.58f, 0.62f, 0.0f, -0.40f, 0.58f);
        case Icon::Controller: {
            float d = std::min({sdf_box(u, v, 0.0f, -0.08f, 0.52f, 0.34f, 0.24f),
                                sdf_circle(u, v, -0.50f, 0.26f, 0.34f), sdf_circle(u, v, 0.50f, 0.26f, 0.34f)});
            float dpad_h = sdf_box(u, v, -0.34f, 0.08f, 0.16f, 0.045f, 0.04f);
            float dpad_v = sdf_box(u, v, -0.34f, 0.08f, 0.045f, 0.16f, 0.04f);
            float b1 = sdf_circle(u, v, 0.30f, -0.05f, 0.065f);
            float b2 = sdf_circle(u, v, 0.42f, 0.08f, 0.065f);
            return std::max(d, -std::min({dpad_h, dpad_v, b1, b2}));
        }
        case Icon::Audio: {
            float sp = std::min(sdf_box(u, v, -0.52f, 0.0f, 0.16f, 0.22f, 0.06f),
                                sdf_tri(u, v, -0.36f, -0.20f, 0.06f, -0.56f, -0.36f, 0.20f));
            sp = std::min(sp, sdf_tri(u, v, -0.36f, 0.20f, 0.06f, 0.56f, -0.36f, -0.20f));
            float wave1 = std::max(std::abs(sdf_circle(u, v, 0.02f, 0.0f, 0.38f)) - 0.075f, 0.08f - u);
            float wave2 = std::max(std::abs(sdf_circle(u, v, 0.02f, 0.0f, 0.62f)) - 0.075f, 0.08f - u);
            return std::min({sp, wave1, wave2});
        }
        case Icon::Display: {
            float frame = std::abs(sdf_box(u, v, 0.0f, -0.10f, 0.68f, 0.46f, 0.12f)) - 0.075f;
            float neck = sdf_seg(u, v, 0.0f, 0.36f, 0.0f, 0.62f) - 0.065f;
            float base = sdf_seg(u, v, -0.32f, 0.64f, 0.32f, 0.64f) - 0.065f;
            return std::min({frame, neck, base});
        }
        case Icon::Signal: {
            float d = 1e9f;
            const float xs[4] = {-0.54f, -0.18f, 0.18f, 0.54f};
            const float tops[4] = {0.32f, 0.04f, -0.22f, -0.52f};
            for (int i = 0; i < 4; i++) {
                float cy = (tops[i] + 0.56f) / 2.0f, hh = (0.56f - tops[i]) / 2.0f;
                d = std::min(d, sdf_box(u, v, xs[i], cy, 0.11f, hh, 0.07f));
            }
            return d;
        }
        case Icon::Gauge: {
            float ring = std::abs(sdf_circle(u, v, 0.0f, 0.22f, 0.60f)) - 0.085f;
            ring = std::max(ring, v - 0.22f);
            float needle = sdf_seg(u, v, 0.0f, 0.22f, 0.32f, -0.28f) - 0.065f;
            float hub = sdf_circle(u, v, 0.0f, 0.22f, 0.11f);
            return std::min({ring, needle, hub});
        }
        case Icon::Layout: {
            float d = sdf_box(u, v, -0.32f, -0.32f, 0.24f, 0.24f, 0.09f);
            d = std::min(d, sdf_box(u, v, 0.32f, -0.32f, 0.24f, 0.24f, 0.09f));
            d = std::min(d, sdf_box(u, v, -0.32f, 0.32f, 0.24f, 0.24f, 0.09f));
            d = std::min(d, sdf_circle(u, v, 0.32f, 0.32f, 0.24f));
            return d;
        }
        case Icon::Target: {
            float d = std::abs(sdf_circle(u, v, 0.0f, 0.0f, 0.48f)) - 0.075f;
            d = std::min(d, sdf_circle(u, v, 0.0f, 0.0f, 0.13f));
            d = std::min(d, sdf_seg(u, v, 0.60f, 0.0f, 0.84f, 0.0f) - 0.06f);
            d = std::min(d, sdf_seg(u, v, -0.60f, 0.0f, -0.84f, 0.0f) - 0.06f);
            d = std::min(d, sdf_seg(u, v, 0.0f, 0.60f, 0.0f, 0.84f) - 0.06f);
            d = std::min(d, sdf_seg(u, v, 0.0f, -0.60f, 0.0f, -0.84f) - 0.06f);
            return d;
        }
        case Icon::Reset: {
            float ring = std::abs(sdf_circle(u, v, 0.0f, 0.0f, 0.54f)) - 0.08f;
            // open the ring near the top-right with an arrowhead
            float gap = sdf_box(u, v, 0.42f, -0.42f, 0.22f, 0.22f, 0.10f);
            ring = std::max(ring, -gap);
            float head = sdf_tri(u, v, 0.30f, -0.62f, 0.66f, -0.44f, 0.28f, -0.22f);
            return std::min(ring, head);
        }
        case Icon::SignOut: {
            float door = std::abs(sdf_box(u, v, -0.24f, 0.0f, 0.34f, 0.62f, 0.12f)) - 0.075f;
            float arrow = sdf_seg(u, v, -0.05f, 0.0f, 0.52f, 0.0f) - 0.07f;
            float head = sdf_tri(u, v, 0.40f, -0.22f, 0.72f, 0.0f, 0.40f, 0.22f);
            return std::min({door, arrow, head});
        }
        case Icon::Warning: {
            float d = sdf_circle(u, v, 0.0f, 0.0f, 0.68f);
            float bar = sdf_box(u, v, 0.0f, -0.12f, 0.065f, 0.28f, 0.06f);
            float dot = sdf_circle(u, v, 0.0f, 0.36f, 0.085f);
            return std::max(d, -std::min(bar, dot));
        }
        case Icon::Info: {
            float d = sdf_circle(u, v, 0.0f, 0.0f, 0.68f);
            float dot = sdf_circle(u, v, 0.0f, -0.30f, 0.08f);
            float bar = sdf_box(u, v, 0.0f, 0.12f, 0.075f, 0.26f, 0.06f);
            return std::max(d, -std::min(dot, bar));
        }
        case Icon::Pause:
            return std::min(sdf_box(u, v, -0.28f, 0.0f, 0.16f, 0.55f, 0.09f),
                            sdf_box(u, v, 0.28f, 0.0f, 0.16f, 0.55f, 0.09f));
        case Icon::PictureInPicture: {
            float frame = std::abs(sdf_box(u, v, 0.0f, 0.0f, 0.72f, 0.50f, 0.12f)) - 0.07f;
            float box = sdf_box(u, v, 0.25f, 0.17f, 0.34f, 0.20f, 0.05f);
            return std::min(frame, box);
        }
        case Icon::Check: {
            float a = sdf_seg(u, v, -0.52f, 0.02f, -0.14f, 0.40f) - 0.105f;
            float b = sdf_seg(u, v, -0.14f, 0.40f, 0.58f, -0.44f) - 0.105f;
            return std::min(a, b);
        }
        case Icon::Power: {
            float ring = std::abs(sdf_circle(u, v, 0.0f, 0.08f, 0.54f)) - 0.08f;
            float gap = sdf_box(u, v, 0.0f, -0.58f, 0.18f, 0.24f, 0.10f);
            ring = std::max(ring, -gap);
            float bar = sdf_seg(u, v, 0.0f, -0.66f, 0.0f, -0.05f) - 0.075f;
            return std::min(ring, bar);
        }
        case Icon::Exit: {
            float bracket = std::max(sdf_box(u, v, -0.30f, 0.0f, 0.42f, 0.62f, 0.16f),
                                     sdf_box(u, v, -0.30f, 0.0f, 0.34f, 0.54f, 0.12f) * -1.0f);
            // Open the bracket on the right and draw an arrow leaving it.
            float open = sdf_box(u, v, 0.0f, 0.0f, 0.34f, 0.30f, 0.08f);
            bracket = std::max(bracket, -open);
            float arrow = sdf_seg(u, v, 0.06f, 0.0f, 0.62f, 0.0f) - 0.075f;
            float head = sdf_tri(u, v, 0.46f, -0.24f, 0.78f, 0.0f, 0.46f, 0.24f);
            return std::min({bracket, arrow, head});
        }
        case Icon::ChevronRight: {
            float a = sdf_seg(u, v, -0.18f, -0.46f, 0.30f, 0.0f) - 0.10f;
            float b = sdf_seg(u, v, 0.30f, 0.0f, -0.18f, 0.46f) - 0.10f;
            return std::min(a, b);
        }
        case Icon::ChevronLeft: {
            float a = sdf_seg(u, v, 0.18f, -0.46f, -0.30f, 0.0f) - 0.10f;
            float b = sdf_seg(u, v, -0.30f, 0.0f, 0.18f, 0.46f) - 0.10f;
            return std::min(a, b);
        }
        case Icon::User: {
            float head = sdf_circle(u, v, 0.0f, -0.30f, 0.32f);
            float body = std::max(sdf_box(u, v, 0.0f, 0.48f, 0.50f, 0.34f, 0.30f), v - 0.48f);
            return std::min(head, body);
        }
        case Icon::Globe: {
            float ring = std::abs(sdf_circle(u, v, 0.0f, 0.0f, 0.62f)) - 0.075f;
            float meridian = std::abs(std::hypot(u / 0.36f, v / 0.62f) - 1.0f) * 0.36f - 0.055f;
            float eq = sdf_seg(u, v, -0.58f, 0.0f, 0.58f, 0.0f) - 0.055f;
            float trop1 = sdf_seg(u, v, -0.50f, -0.28f, 0.50f, -0.28f) - 0.045f;
            float trop2 = sdf_seg(u, v, -0.50f, 0.28f, 0.50f, 0.28f) - 0.045f;
            return std::min({ring, meridian, eq, trop1, trop2});
        }
        case Icon::Brand: {
            // Cloud with a play triangle cut out: the OpenXCloud emblem.
            float cloud = std::min({sdf_circle(u, v, -0.40f, 0.12f, 0.30f),
                                    sdf_circle(u, v, 0.02f, -0.14f, 0.44f),
                                    sdf_circle(u, v, 0.42f, 0.14f, 0.29f),
                                    sdf_box(u, v, 0.0f, 0.30f, 0.68f, 0.24f, 0.23f)});
            float play = sdf_tri(u, v, -0.16f, -0.24f, 0.28f, 0.02f, -0.16f, 0.28f);
            return std::max(cloud, -play);
        }
        case Icon::ChevronUp: {
            float a = sdf_seg(u, v, -0.46f, 0.18f, 0.0f, -0.30f) - 0.10f;
            float b = sdf_seg(u, v, 0.0f, -0.30f, 0.46f, 0.18f) - 0.10f;
            return std::min(a, b);
        }
        case Icon::ChevronDown: {
            float a = sdf_seg(u, v, -0.46f, -0.18f, 0.0f, 0.30f) - 0.10f;
            float b = sdf_seg(u, v, 0.0f, 0.30f, 0.46f, -0.18f) - 0.10f;
            return std::min(a, b);
        }
        case Icon::Keyboard: {
            float frame = std::abs(sdf_box(u, v, 0.0f, 0.06f, 0.68f, 0.44f, 0.13f)) - 0.07f;
            float keys = 1e9f;
            for (int r = 0; r < 2; r++)
                for (int c = 0; c < 5; c++) {
                    float kx = -0.44f + c * 0.22f, ky = -0.12f + r * 0.20f;
                    if (r == 1 && c > 2) continue;
                    keys = std::min(keys, sdf_box(u, v, kx, ky, 0.065f, 0.055f, 0.025f));
                }
            keys = std::min(keys, sdf_box(u, v, 0.02f, 0.29f, 0.24f, 0.05f, 0.04f));
            return std::min(frame, keys);
        }
        case Icon::Bluetooth: {
            float stem = sdf_seg(u, v, 0.0f, -0.64f, 0.0f, 0.64f) - 0.065f;
            float up1 = sdf_seg(u, v, 0.0f, -0.64f, 0.42f, -0.28f) - 0.065f;
            float up2 = sdf_seg(u, v, 0.42f, -0.28f, -0.38f, 0.26f) - 0.065f;
            float dn1 = sdf_seg(u, v, 0.0f, 0.64f, 0.42f, 0.28f) - 0.065f;
            float dn2 = sdf_seg(u, v, 0.42f, 0.28f, -0.38f, -0.26f) - 0.065f;
            return std::min({stem, up1, up2, dn1, dn2});
        }
        case Icon::Library: {
            float d = sdf_box(u, v, -0.46f, 0.0f, 0.115f, 0.66f, 0.06f);
            d = std::min(d, sdf_box(u, v, -0.14f, 0.0f, 0.115f, 0.50f, 0.06f));
            d = std::min(d, sdf_box(u, v, 0.18f, 0.0f, 0.115f, 0.62f, 0.06f));
            d = std::min(d, sdf_box(u, v, 0.48f, 0.0f, 0.115f, 0.72f, 0.06f));
            return d;
        }
        case Icon::Clock: {
            float ring = std::abs(sdf_circle(u, v, 0.0f, 0.0f, 0.58f)) - 0.085f;
            float h1 = sdf_seg(u, v, 0.0f, 0.0f, 0.0f, -0.34f) - 0.075f;
            float h2 = sdf_seg(u, v, 0.0f, 0.0f, 0.28f, 0.12f) - 0.075f;
            return std::min({ring, h1, h2});
        }
        case Icon::Close: {
            float a = sdf_seg(u, v, -0.52f, -0.52f, 0.52f, 0.52f) - 0.105f;
            float b = sdf_seg(u, v, -0.52f, 0.52f, 0.52f, -0.52f) - 0.105f;
            return std::min(a, b);
        }
        case Icon::Trophy: {
            float cup = std::max(sdf_box(u, v, 0.0f, -0.22f, 0.36f, 0.40f, 0.16f), -0.58f - v);
            float stem = sdf_box(u, v, 0.0f, 0.32f, 0.08f, 0.22f, 0.02f);
            float base = sdf_box(u, v, 0.0f, 0.56f, 0.30f, 0.08f, 0.04f);
            float lh = std::abs(sdf_circle(u, v, -0.40f, -0.28f, 0.18f)) - 0.055f;
            float rh = std::abs(sdf_circle(u, v, 0.40f, -0.28f, 0.18f)) - 0.055f;
            float handles = std::max(std::min(lh, rh), std::abs(v + 0.28f) - 0.22f);
            return std::min({cup, stem, base, handles});
        }
        case Icon::Users: {
            float h1 = sdf_circle(u, v, -0.18f, -0.28f, 0.24f);
            float b1 = std::max(sdf_box(u, v, -0.18f, 0.40f, 0.38f, 0.30f, 0.24f), v - 0.46f);
            float h2 = sdf_circle(u, v, 0.34f, -0.18f, 0.18f);
            float b2 = std::max(sdf_box(u, v, 0.36f, 0.38f, 0.26f, 0.24f, 0.20f), v - 0.44f);
            return std::min({h1, b1, h2, b2});
        }
    }
    return 1.0f;
}
}  // namespace

SDL_Texture *Ui::icon_texture(Icon ic) {
    int key = static_cast<int>(ic);
    if (auto it = icons_.find(key); it != icons_.end()) return it->second;
    constexpr int N = 128;
    std::vector<uint8_t> px(static_cast<size_t>(N) * N * 4);
    for (int y = 0; y < N; y++) {
        for (int x = 0; x < N; x++) {
            float u = (x + 0.5f) / N * 2.0f - 1.0f, v = (y + 0.5f) / N * 2.0f - 1.0f;
            float d = icon_sdf(ic, u, v);
            float cov = std::clamp(0.5f - d * (N / 2.0f), 0.0f, 1.0f);
            size_t o = (static_cast<size_t>(y) * N + x) * 4;
            px[o] = px[o + 1] = px[o + 2] = 255;
            px[o + 3] = static_cast<uint8_t>(std::lround(cov * 255));
        }
    }
    SDL_Texture *t = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, N, N);
    if (!t) return nullptr;
    SDL_UpdateTexture(t, nullptr, px.data(), N * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    icons_[key] = t;
    return t;
}

void Ui::icon(Icon ic, int cx, int cy, int size, Color c) {
    SDL_Texture *t = icon_texture(ic);
    if (!t) return;
    SDL_FRect dst = snap(cx - size / 2.0f, cy - size / 2.0f, size, size);
    draw_shape(t, dst, c);
}


SDL_Texture *Ui::spinner_texture() {
    if (spinner_tex_) return spinner_tex_;
    // 192px anti-aliased arc with a tapered tail; rotated per frame with one RenderCopyEx call.
    constexpr int N = 192;
    constexpr double kOuter = 0.94, kThick = 0.19;
    std::vector<uint8_t> px(static_cast<size_t>(N) * N * 4);
    const double center = N / 2.0;
    const double r_out = kOuter * (N / 2.0), r_in = r_out - kThick * (N / 2.0);
    const double sweep = 4.6;  // radians (~264 degrees)
    for (int y = 0; y < N; y++) {
        for (int x = 0; x < N; x++) {
            double dx = x + 0.5 - center, dy = y + 0.5 - center;
            double rr = std::hypot(dx, dy);
            // Distance to the ring band in pixels.
            double d = std::max(r_in - rr, rr - r_out);
            double cov = std::clamp(0.5 - d, 0.0, 1.0);
            if (cov <= 0.0) continue;
            double ang = std::atan2(dy, dx);
            if (ang < 0) ang += 2 * M_PI;
            if (ang > sweep) cov = 0.0;
            else {
                double u = ang / sweep;
                double taper = std::pow(std::clamp(u, 0.0, 1.0), 1.5);
                cov *= taper;
            }
            size_t o = (static_cast<size_t>(y) * N + x) * 4;
            px[o] = px[o + 1] = px[o + 2] = 255;
            px[o + 3] = static_cast<uint8_t>(std::lround(cov * 255));
        }
    }
    SDL_Texture *t = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, N, N);
    if (!t) return nullptr;
    if (SDL_UpdateTexture(t, nullptr, px.data(), N * 4) != 0) {
        SDL_DestroyTexture(t);
        return nullptr;
    }
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    spinner_tex_ = t;
    return t;
}

void Ui::spinner(int cx, int cy, int radius, double t, Color c) {
    SDL_Texture *tex = spinner_texture();
    if (!tex || radius <= 0) return;
    float deg = static_cast<float>(std::fmod(t * 320.0, 360.0));
    SDL_SetTextureColorMod(tex, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(tex, c.a);
    SDL_FRect r = snap(cx - radius, cy - radius, radius * 2, radius * 2);
    SDL_Rect dst{static_cast<int>(std::lround(r.x)), static_cast<int>(std::lround(r.y)),
                 static_cast<int>(std::lround(r.w)), static_cast<int>(std::lround(r.h))};
    SDL_RenderCopyEx(ren_, tex, nullptr, &dst, deg, nullptr, SDL_FLIP_NONE);
    ++draw_calls_;
}

Ui::Cached &Ui::store_text(const std::string &s, int pixel_size, Weight w, int tracking_px,
                           const std::string &key) {
    Font::Bitmap bm = font(w).layout(s, pixel_size, false, tracking_px);
    // White glyphs with coverage as alpha; colour comes from the texture colour mod.
    std::vector<uint32_t> px(bm.alpha.size());
    for (size_t i = 0; i < px.size(); i++) px[i] = (uint32_t(bm.alpha[i]) << 24) | 0xFFFFFF;
    SDL_Texture *tex = bm.w > 0 && bm.h > 0
                           ? SDL_CreateTexture(ren_, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, bm.w, bm.h)
                           : nullptr;
    if (tex) {
        if (SDL_UpdateTexture(tex, nullptr, px.data(), bm.w * 4) != 0) {
            SDL_DestroyTexture(tex);
            tex = nullptr;
        } else {
            SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        }
    }
    const size_t bytes = (bm.w > 0 && bm.h > 0) ? static_cast<size_t>(bm.w) * static_cast<size_t>(bm.h) * 4u : 0u;
    std::vector<std::string> evicted;
    if (!text_lru_.put(key, bytes, evicted)) {
        if (tex) SDL_DestroyTexture(tex);
        static Cached empty{};
        return empty;
    }
    for (const std::string &old_key : evicted) {
        auto old = cache_.find(old_key);
        if (old != cache_.end()) {
            SDL_DestroyTexture(old->second.tex);
            cache_.erase(old);
        }
    }
    auto stored = cache_.emplace(key, Cached{tex, bm.w, bm.h});
    if (!stored.second && tex) SDL_DestroyTexture(tex);
    return stored.first->second;
}

Ui::Cached &Ui::render(const std::string &s, int logical_size, Weight w, int tracking_px) {
    int size = text_px(logical_size);
    std::string key = text_key(size, w, tracking_px, s);
    if (auto it = cache_.find(key); it != cache_.end()) {
        text_lru_.touch(key);
        return it->second;
    }
    Cached &slot = store_text(s, size, w, tracking_px, key);
    return slot;
}

int Ui::line_height(int size, Weight w) {
    int ps = text_px(size);
    float sc = k();
    return static_cast<int>(std::ceil(font(w).line_height(ps) / sc));
}

int Ui::measure(const std::string &s, int size, Weight w, int tracking) {
    const char *tr = i18n::tr(s.c_str());
    if (tr != s.c_str()) return measure_raw(std::string(tr), size, w, tracking);
    return measure_raw(s, size, w, tracking);
}

int Ui::measure_raw(const std::string &s, int size, Weight w, int tracking) {
    float sc = k();
    int ps = text_px(size);
    int tracking_px = static_cast<int>(std::lround(tracking * sc));
    std::string key = text_key(ps, w, tracking_px, s);
    if (auto it = measure_cache_.find(key); it != measure_cache_.end()) {
        measure_lru_.touch(key);
        return it->second;
    }
    const int width = measure_raw_uncached(s, size, w, tracking);
    std::vector<std::string> evicted;
    const size_t bytes = key.capacity() * 2 + sizeof(int);
    if (!measure_lru_.put(key, bytes, evicted)) return width;
    for (const auto &old_key : evicted) measure_cache_.erase(old_key);
    measure_cache_.emplace(std::move(key), width);
    return width;
}

int Ui::measure_raw_uncached(const std::string &s, int size, Weight w, int tracking) {
    const float sc = k();
    const int ps = text_px(size);
    const int tracking_px = static_cast<int>(std::lround(tracking * sc));
    return static_cast<int>(std::lround(font(w).layout(s, ps, true, tracking_px).w / sc));
}

int Ui::text(const std::string &s, int x, int y, int size, Color c, Weight w, Align align, int tracking) {
    if (s.empty()) return 0;
    const char *tr = i18n::tr(s.c_str());
    if (tr != s.c_str()) return text_raw(std::string(tr), x, y, size, c, w, align, tracking);
    return text_raw(s, x, y, size, c, w, align, tracking);
}

int Ui::text_raw(const std::string &s, int x, int y, int size, Color c, Weight w, Align align, int tracking) {
    if (s.empty()) return 0;
    float sc = k();
    Cached &t = render(s, size, w, static_cast<int>(std::lround(tracking * sc)));
    if (!t.tex || t.w <= 0 || t.h <= 0) return 0;
    float lw = t.w / sc;  // texture is in output pixels
    float lx = x;
    if (align == Align::Center) lx -= lw / 2;
    else if (align == Align::Right) lx -= lw;
    SDL_SetTextureColorMod(t.tex, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t.tex, c.a);
    SDL_FRect dst{std::round(lx * sc) / sc, std::round(y * sc) / sc, lw, t.h / sc};
    SDL_RenderCopyF(ren_, t.tex, nullptr, &dst);
    ++draw_calls_;
    return static_cast<int>(std::lround(lw));
}

bool Ui::qr(const std::string &data, int x, int y, int size) {
    std::vector<uint8_t> code(qrcodegen_BUFFER_LEN_MAX), tmp(qrcodegen_BUFFER_LEN_MAX);
    if (!qrcodegen_encodeText(data.c_str(), tmp.data(), code.data(), qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                              qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true))
        return false;
    int n = qrcodegen_getSize(code.data());
    int quiet = 3;
    rounded(x, y, size, size, 16, Color{255, 255, 255});
    // Whole output pixels per module keeps it crisp at any scale.
    float sc = k();
    int psize = static_cast<int>(size * sc);
    int module = psize / (n + 2 * quiet);
    int side = module * (n + 2 * quiet);
    int ox = static_cast<int>(std::lround(x * sc)) + (psize - side) / 2;
    int oy = static_cast<int>(std::lround(y * sc)) + (psize - side) / 2;
    for (int r = 0; r < n; r++)
        for (int c = 0; c < n; c++)
            if (qrcodegen_getModule(code.data(), c, r))
                fill_px(ox + (quiet + c) * module, oy + (quiet + r) * module, module, module, Color{0, 0, 0});
    return true;
}

}  // namespace xs::ui
