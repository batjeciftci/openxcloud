#include "ui.hpp"
#include "launch_guards.hpp"

#include "brand_logo_data.hpp"
#include "fluent_icons_data.hpp"
#include "i18n.hpp"
#include "rounded_rect_mask.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"
#include "font_loader.hpp"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

extern "C" {
#include "qrcodegen.h"
}

#include "ports/log_port.hpp"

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
        std::string err;
        if (!load_truetype_file(path, data_, info_, &err)) {
            throw std::runtime_error(err.empty() ? ("bad font " + path) : err);
        }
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
    // LG's UI font where available (the TV), with fallbacks. Skip unreadable OEM fonts cleanly.
    auto load = [&](std::initializer_list<const char *> names) -> std::unique_ptr<Font> {
        for (const auto &dir : font_dirs)
            for (const char *n : names) {
                std::string path = dir + "/" + n;
                if (FILE *f = fopen(path.c_str(), "rb")) {
                    fclose(f);
                    try {
                        auto font = std::make_unique<Font>(path);
                        LOGI("ui", "Font %s", path.c_str());
                        return font;
                    } catch (const std::exception &e) {
                        LOGW("ui", "Skipping unreadable font %s: %s", path.c_str(), e.what());
                    }
                }
            }
        return nullptr;
    };
    regular_ = load({"LG_Display-Regular.ttf", "NotoSans-Regular.ttf", "AdwaitaSans-Regular.ttf",
                     "LiberationSans-Regular.ttf", "DroidSans.ttf", "DejaVuSans.ttf"});
    if (!regular_) throw std::runtime_error("no usable font found");
    light_ = load({"LG_Display-Light.ttf", "NotoSans-Light.ttf"});
    bold_ = load({"MuseoSans-Bold.ttf", "NotoSans-Bold.ttf", "NotoSans-Medium.ttf",
                  "LiberationSans-Bold.ttf", "DroidSans-Bold.ttf", "DejaVuSans-Bold.ttf"});
}

Ui::~Ui() { clear_caches(); }

void Ui::clear_text_caches() {
    for (auto &[key, c] : cache_) SDL_DestroyTexture(c.tex);
    cache_.clear();
    text_lru_.clear();
    measure_cache_.clear();
    measure_lru_.clear();
    release_cached_layer();
}

void Ui::clear_caches() {
    clear_text_caches();
    for (auto &[key, m] : rounded_masks_) SDL_DestroyTexture(m.tex);
    rounded_masks_.clear();
    mask_lru_.clear();
    for (auto &[key, m] : focus_halos_) SDL_DestroyTexture(m.tex);
    focus_halos_.clear();
    focus_halo_lru_.clear();
    for (auto &[key, t] : radial_washes_) SDL_DestroyTexture(t);
    radial_washes_.clear();
    radial_wash_order_.clear();
    for (auto &[key, t] : fades_1d_) SDL_DestroyTexture(t);
    fades_1d_.clear();
    fade_1d_order_.clear();
    for (auto &[key, t] : vgrad_boxes_) SDL_DestroyTexture(t);
    vgrad_boxes_.clear();
    vgrad_order_.clear();
    for (auto &[key, e] : corners_)
        for (SDL_Texture *t : e.tex) SDL_DestroyTexture(t);
    corners_.clear();
    corner_lru_.clear();
    for (auto &[key, e] : corner_rings_)
        for (SDL_Texture *t : e.tex) SDL_DestroyTexture(t);
    corner_rings_.clear();
    corner_ring_lru_.clear();
    for (auto &[key, t] : glyphs_) SDL_DestroyTexture(t);
    glyphs_.clear();
    for (auto &[key, t] : icons_) SDL_DestroyTexture(t);
    icons_.clear();
    for (auto &[key, t] : gradients_) SDL_DestroyTexture(t);
    gradients_.clear();
    gradient_order_.clear();
    for (auto *&t : corner_masks_) {
        if (t) {
            SDL_DestroyTexture(t);
            t = nullptr;
        }
    }
    if (glow_tex_) {
        SDL_DestroyTexture(glow_tex_);
        glow_tex_ = nullptr;
    }
    if (spinner_tex_) {
        SDL_DestroyTexture(spinner_tex_);
        spinner_tex_ = nullptr;
    }
    if (layer_tex_) {
        SDL_DestroyTexture(layer_tex_);
        layer_tex_ = nullptr;
    }
    layer_w_ = layer_h_ = 0;
    layer_state_.release();
    if (ren_) SDL_SetRenderDrawBlendMode(ren_, SDL_BLENDMODE_BLEND);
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
    text_scale_ = std::clamp(text_scale, 0, 2);
}

void Ui::set_safe_insets_logical(SafeInsets insets) {
    base_safe_insets_ = insets;
    if (form_factor_ == ports::FormFactor::Tv) {
        safe_insets_ = {};
        return;
    }
    if (safe_base_w_ > 0 && safe_base_h_ > 0 && (safe_base_w_ != logical_w_ || safe_base_h_ != logical_h_)) {
        safe_insets_ = rescale_safe_insets(base_safe_insets_, safe_base_w_, safe_base_h_, logical_w_, logical_h_);
    } else {
        safe_insets_ = insets;
    }
}

bool Ui::set_logical_viewport(int logical_w, int logical_h, int base_w, int base_h) {
    if (logical_w <= 0 || logical_h <= 0) return false;
    const bool size_changed = (logical_w_ != logical_w || logical_h_ != logical_h);
    if (size_changed) {
        if (ren_) {
            SDL_RenderSetLogicalSize(ren_, logical_w, logical_h);
            refresh_render_state();
            clear_text_caches();
        } else {
            logical_w_ = logical_w;
            logical_h_ = logical_h;
        }
    }
    safe_base_w_ = base_w;
    safe_base_h_ = base_h;
    const SafeInsets next_insets =
        (form_factor_ == ports::FormFactor::Tv)
            ? SafeInsets{}
            : ((base_w > 0 && base_h > 0)
                   ? rescale_safe_insets(base_safe_insets_, base_w, base_h, logical_w_, logical_h_)
                   : base_safe_insets_);
    const bool insets_changed = (next_insets != safe_insets_);
    safe_insets_ = next_insets;
    return size_changed || insets_changed;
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
    mix(static_cast<uint64_t>(safe_insets_.top));
    mix(static_cast<uint64_t>(safe_insets_.right));
    mix(static_cast<uint64_t>(safe_insets_.bottom));
    mix(static_cast<uint64_t>(safe_insets_.left));
    mix(static_cast<uint64_t>(form_factor_));
    mix(touch_mode() ? 1u : 0u);
    return h;
}

bool Ui::cached_layer_supported() const {
    if (!ren_ || !SDL_RenderTargetSupported(ren_)) return false;
    if (out_w_ <= 0 || out_h_ <= 0 || logical_w_ <= 0 || logical_h_ <= 0) return false;
    if (std::abs(static_cast<double>(out_w_) -
                 static_cast<double>(logical_w_) * static_cast<double>(out_h_) / static_cast<double>(logical_h_)) > 2.5) {
        return false;
    }
    if (std::abs(scale_ - scale_y_) > 1e-4f) return false;
    if (std::abs(scale_ * static_cast<float>(logical_w_) - static_cast<float>(out_w_)) > 2.5f) return false;
    if (std::abs(scale_ * static_cast<float>(logical_h_) - static_cast<float>(out_h_)) > 2.5f) return false;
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
    if (text_scale_ == 1) d *= 1.14f;
    else if (text_scale_ == 2) d *= 1.28f;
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
    const bool clear_full_physical = (c.a == 0 && SDL_GetRenderTarget(ren_) == nullptr);
    const bool use_underlay = (clear_full_physical && static_cast<bool>(video_underlay_hook_));
    int saved_lw = 0, saved_lh = 0;
    if (clear_full_physical) {
        SDL_RenderGetLogicalSize(ren_, &saved_lw, &saved_lh);
        if (saved_lw != 0 || saved_lh != 0) SDL_RenderSetLogicalSize(ren_, 0, 0);
    }
    if (use_underlay) {
        SDL_SetRenderDrawColor(ren_, 0, 0, 0, 255);
    } else {
        SDL_SetRenderDrawColor(ren_, c.r, c.g, c.b, c.a);
    }
    SDL_RenderClear(ren_);
    ++draw_calls_;
    if (clear_full_physical && (saved_lw != 0 || saved_lh != 0)) {
        SDL_RenderSetLogicalSize(ren_, saved_lw, saved_lh);
    }
    if (use_underlay) {
        SDL_BlendMode prev_blend = SDL_BLENDMODE_BLEND;
        SDL_GetRenderDrawBlendMode(ren_, &prev_blend);
        video_underlay_hook_(ren_, nullptr);
        SDL_SetRenderDrawBlendMode(ren_, prev_blend);
    }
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
    if (video_underlay_hook_) {
        SDL_SetRenderDrawColor(ren_, 0, 0, 0, 255);
        SDL_RenderFillRectF(ren_, &dst);
        ++draw_calls_;
        const bool was_clipped = SDL_RenderIsClipEnabled(ren_) == SDL_TRUE;
        SDL_Rect prev_clip{};
        if (was_clipped) SDL_RenderGetClipRect(ren_, &prev_clip);
        SDL_SetRenderDrawBlendMode(ren_, SDL_BLENDMODE_BLEND);
        const SDL_Rect logical_dst{x, y, w, h};
        video_underlay_hook_(ren_, &logical_dst);
        if (was_clipped) {
            SDL_RenderSetClipRect(ren_, &prev_clip);
        } else {
            SDL_RenderSetClipRect(ren_, nullptr);
        }
        SDL_SetRenderDrawBlendMode(ren_, SDL_BLENDMODE_BLEND);
        return;
    }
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

namespace {
inline float xds_clamp01(float v) noexcept { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

inline float xds_smoothstep(float e0, float e1, float x) noexcept {
    const float t = xds_clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

inline float xds_sd_rounded_box(float px, float py, float hw, float hh, float r) noexcept {
    const float rr = std::min(r, std::min(hw, hh));
    const float qx = std::fabs(px) - (hw - rr);
    const float qy = std::fabs(py) - (hh - rr);
    const float ox = std::max(qx, 0.0f);
    const float oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - rr;
}

inline float xds_sample_alpha_bilinear(const uint8_t *alpha_map, int map_size, float u, float v) noexcept {
    const float fx = xds_clamp01(u) * static_cast<float>(map_size - 1);
    const float fy = xds_clamp01(v) * static_cast<float>(map_size - 1);
    const int x0 = static_cast<int>(fx);
    const int y0 = static_cast<int>(fy);
    const int x1 = std::min(x0 + 1, map_size - 1);
    const int y1 = std::min(y0 + 1, map_size - 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const float a00 = static_cast<float>(alpha_map[y0 * map_size + x0]);
    const float a10 = static_cast<float>(alpha_map[y0 * map_size + x1]);
    const float a01 = static_cast<float>(alpha_map[y1 * map_size + x0]);
    const float a11 = static_cast<float>(alpha_map[y1 * map_size + x1]);
    const float top = a00 + (a10 - a00) * tx;
    const float bot = a01 + (a11 - a01) * tx;
    return (top + (bot - top) * ty) / 255.0f;
}
}  // namespace

SDL_Texture *Ui::focus_halo_texture(int pw, int ph, double radius_px, bool is_pill, int &pad_px) {
    const float sc = k();
    pad_px = std::max(10, static_cast<int>(std::lround(22.0f * sc)));
    const int tw = pw + pad_px * 2;
    const int th = ph + pad_px * 2;
    const int r_key = is_pill ? 0xFFFF : static_cast<int>(std::lround(radius_px * 2.0));
    const uint64_t key = (static_cast<uint64_t>(pw & 0xFFFF) << 40) |
                         (static_cast<uint64_t>(ph & 0xFFFF) << 24) |
                         (static_cast<uint64_t>(r_key & 0xFFFF) << 8) |
                         static_cast<uint64_t>(high_contrast_ ? 1u : 0u);
    if (auto it = focus_halos_.find(key); it != focus_halos_.end()) {
        focus_halo_lru_.touch(key);
        return it->second.tex;
    }

    const size_t count = static_cast<size_t>(tw) * static_cast<size_t>(th);
    const size_t bytes = count * 4u;
    std::vector<uint8_t> px(bytes, 0);
    const float cx = static_cast<float>(tw) * 0.5f;
    const float cy = static_cast<float>(th) * 0.5f;
    const float gap = (is_pill ? 2.5f : 4.0f) * sc;
    const float border = (high_contrast_ ? 5.0f : 4.0f) * sc;
    const float ring_hw = static_cast<float>(pw) * 0.5f + gap + border * 0.5f;
    const float ring_hh = static_cast<float>(ph) * 0.5f + gap + border * 0.5f;
    const float ring_r = is_pill ? std::min(ring_hw, ring_hh)
                                 : (static_cast<float>(radius_px) + gap + border * 0.5f);
    const float half_stroke = border * 0.5f;
    const float sigma = 4.5f * sc;
    const float max_outer = 13.5f * sc;
    const float max_inner = 5.0f * sc;
    const float inv_2sigma2 = 1.0f / std::max(0.01f, 2.0f * sigma * sigma);

    for (int y = 0; y < th; ++y) {
        uint8_t *row = px.data() + static_cast<size_t>(y) * static_cast<size_t>(tw) * 4u;
        const float py = (static_cast<float>(y) + 0.5f) - cy;
        for (int x = 0; x < tw; ++x) {
            const float pxf = (static_cast<float>(x) + 0.5f) - cx;
            const float d = xds_sd_rounded_box(pxf, py, ring_hw, ring_hh, ring_r);
            const float abs_d = std::fabs(d);
            const float stroke_alpha = 1.0f - xds_smoothstep(half_stroke - 0.7f, half_stroke + 0.7f, abs_d);
            float outer_glow = 0.0f;
            if (d > half_stroke) {
                const float gdist = d - half_stroke;
                if (gdist <= max_outer) {
                    outer_glow = 0.56f * std::exp(-(gdist * gdist) * inv_2sigma2);
                }
            }
            float inner_glow = 0.0f;
            if (d < -half_stroke) {
                const float idist = -d - half_stroke;
                if (idist < max_inner) {
                    const float t = 1.0f - (idist / max_inner);
                    inner_glow = 0.34f * t * t;
                }
            }
            const float alpha = xds_clamp01(std::max(stroke_alpha, std::max(outer_glow, inner_glow)));
            row[x * 4 + 0] = 255;
            row[x * 4 + 1] = 255;
            row[x * 4 + 2] = 255;
            row[x * 4 + 3] = static_cast<uint8_t>(alpha * 255.0f + 0.5f);
        }
    }

    SDL_Texture *tex = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, tw, th);
    if (!tex || SDL_UpdateTexture(tex, nullptr, px.data(), tw * 4) != 0) {
        if (tex) SDL_DestroyTexture(tex);
        return nullptr;
    }
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);

    std::vector<uint64_t> evicted;
    if (!focus_halo_lru_.put(key, bytes, evicted)) {
        SDL_DestroyTexture(tex);
        return nullptr;
    }
    for (uint64_t old_key : evicted) {
        auto old = focus_halos_.find(old_key);
        if (old != focus_halos_.end()) {
            SDL_DestroyTexture(old->second.tex);
            focus_halos_.erase(old);
        }
    }
    focus_halos_.emplace(key, MaskEntry{tex, bytes});
    return tex;
}

void Ui::focus_ring_halo(int x, int y, int w, int h, int radius, float alpha_factor, Color c) {
    if (w <= 1 || h <= 1 || alpha_factor <= 0.01f || c.a == 0) return;
    const SDL_FRect d = snap(static_cast<float>(x), static_cast<float>(y),
                             static_cast<float>(w), static_cast<float>(h));
    const float sc = k();
    const int pw = std::max(1, static_cast<int>(std::lround(d.w * sc)));
    const int ph = std::max(1, static_cast<int>(std::lround(d.h * sc)));
    const bool is_pill = radius >= 500 || radius >= (std::min(w, h) / 2);
    const double rad_px = is_pill ? (std::min(pw, ph) * 0.5)
                                  : std::min<double>(radius * sc, std::min(pw, ph) * 0.5);
    int pad_px = 0;
    SDL_Texture *tex = focus_halo_texture(pw, ph, rad_px, is_pill, pad_px);
    if (!tex) {
        const int ring = high_contrast_ ? 5 : 4;
        const int gap = is_pill ? 2 : 4;
        const int off = ring + gap;
        rounded_outline(x - off, y - off, w + 2 * off, h + 2 * off,
                        is_pill ? 9999 : (radius + off), ring,
                        Color{c.r, c.g, c.b,
                              static_cast<uint8_t>(std::lround(xds_clamp01(alpha_factor) * c.a))});
        return;
    }
    const float pad_l = static_cast<float>(pad_px) / sc;
    const SDL_FRect dst{d.x - pad_l, d.y - pad_l, d.w + pad_l * 2.0f, d.h + pad_l * 2.0f};
    const uint8_t a = static_cast<uint8_t>(std::lround(xds_clamp01(alpha_factor) * static_cast<float>(c.a)));
    draw_shape(tex, dst, Color{c.r, c.g, c.b, a});
}

SDL_Texture *Ui::radial_wash_texture(float cx_norm, float cy_norm, float rx_norm, float ry_norm) {
    const uint64_t key =
        (static_cast<uint64_t>(static_cast<int>(std::lround(cx_norm * 1000.0f)) & 0xFFFF) << 48) |
        (static_cast<uint64_t>(static_cast<int>(std::lround(cy_norm * 1000.0f)) & 0xFFFF) << 32) |
        (static_cast<uint64_t>(static_cast<int>(std::lround(rx_norm * 1000.0f)) & 0xFFFF) << 16) |
        static_cast<uint64_t>(static_cast<int>(std::lround(ry_norm * 1000.0f)) & 0xFFFF);
    if (auto it = radial_washes_.find(key); it != radial_washes_.end()) return it->second;
    if (radial_washes_.size() >= 16 && !radial_wash_order_.empty()) {
        auto old = radial_washes_.find(radial_wash_order_.back());
        if (old != radial_washes_.end()) {
            SDL_DestroyTexture(old->second);
            radial_washes_.erase(old);
        }
        radial_wash_order_.pop_back();
    }
    constexpr int kW = 480;
    constexpr int kH = 270;
    std::vector<uint8_t> px(static_cast<size_t>(kW) * kH * 4u);
    constexpr float kBayer4[4][4] = {
        {-0.46875f,  0.03125f, -0.34375f,  0.15625f},
        { 0.28125f, -0.21875f,  0.40625f, -0.09375f},
        {-0.28125f,  0.21875f, -0.40625f,  0.09375f},
        { 0.46875f, -0.03125f,  0.34375f, -0.15625f},
    };
    const float inv_rx = 1.0f / std::max(0.01f, rx_norm);
    const float inv_ry = 1.0f / std::max(0.01f, ry_norm);
    for (int y = 0; y < kH; ++y) {
        uint8_t *row = px.data() + static_cast<size_t>(y) * kW * 4u;
        const float ny = (static_cast<float>(y) + 0.5f) / static_cast<float>(kH);
        const float dy = (ny - cy_norm) * inv_ry;
        for (int x = 0; x < kW; ++x) {
            const float nx = (static_cast<float>(x) + 0.5f) / static_cast<float>(kW);
            const float dx = (nx - cx_norm) * inv_rx;
            const float dist = std::sqrt(dx * dx + dy * dy);
            const float t = xds_clamp01(1.0f - dist);
            const float falloff = t * t * (1.85f - 0.85f * t);
            const float dither = kBayer4[y & 3][x & 3];
            const float af = xds_clamp01((255.0f * falloff + dither) / 255.0f);
            row[x * 4 + 0] = 255;
            row[x * 4 + 1] = 255;
            row[x * 4 + 2] = 255;
            row[x * 4 + 3] = static_cast<uint8_t>(af * 255.0f + 0.5f);
        }
    }
    SDL_Texture *tex = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, kW, kH);
    if (!tex || SDL_UpdateTexture(tex, nullptr, px.data(), kW * 4) != 0) {
        if (tex) SDL_DestroyTexture(tex);
        return nullptr;
    }
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
    radial_washes_[key] = tex;
    radial_wash_order_.push_front(key);
    return tex;
}

void Ui::radial_wash(int x, int y, int w, int h, float cx_norm, float cy_norm, float rx_norm, float ry_norm,
                     Color peak_color) {
    if (w <= 1 || h <= 1 || peak_color.a == 0) return;
    SDL_Texture *tex = radial_wash_texture(cx_norm, cy_norm, rx_norm, ry_norm);
    if (!tex) return;
    const SDL_FRect dst = snap(static_cast<float>(x), static_cast<float>(y),
                               static_cast<float>(w), static_cast<float>(h));
    draw_shape(tex, dst, peak_color);
}

SDL_Texture *Ui::fade_1d_texture(bool horizontal, Color base_color, float s0, float s1, float s2,
                                 uint8_t a0, uint8_t a1, uint8_t a2) {
    std::ostringstream oss;
    oss << (horizontal ? 'h' : 'v') << '_' << static_cast<int>(base_color.r) << '_'
        << static_cast<int>(base_color.g) << '_' << static_cast<int>(base_color.b) << '_'
        << static_cast<int>(std::lround(s0 * 1000.0f)) << '_'
        << static_cast<int>(std::lround(s1 * 1000.0f)) << '_'
        << static_cast<int>(std::lround(s2 * 1000.0f)) << '_'
        << static_cast<int>(a0) << '_' << static_cast<int>(a1) << '_' << static_cast<int>(a2);
    const std::string key = oss.str();
    if (auto it = fades_1d_.find(key); it != fades_1d_.end()) return it->second;
    if (fades_1d_.size() >= 48 && !fade_1d_order_.empty()) {
        auto old = fades_1d_.find(fade_1d_order_.back());
        if (old != fades_1d_.end()) {
            SDL_DestroyTexture(old->second);
            fades_1d_.erase(old);
        }
        fade_1d_order_.pop_back();
    }
    constexpr int kN = 256;
    const int w = horizontal ? kN : 1;
    const int h = horizontal ? 1 : kN;
    std::vector<uint8_t> px(static_cast<size_t>(kN) * 4u);
    for (int i = 0; i < kN; ++i) {
        const float v = (static_cast<float>(i) + 0.5f) / static_cast<float>(kN);
        float a = 0.0f;
        if (v <= s0) {
            a = static_cast<float>(a0);
        } else if (v <= s1) {
            const float t = (s1 > s0) ? (v - s0) / (s1 - s0) : 1.0f;
            const float s = t * t * (3.0f - 2.0f * t);
            a = static_cast<float>(a0) + (static_cast<float>(a1) - static_cast<float>(a0)) * s;
        } else if (v <= s2) {
            const float t = (s2 > s1) ? (v - s1) / (s2 - s1) : 1.0f;
            const float s = t * t * (3.0f - 2.0f * t);
            a = static_cast<float>(a1) + (static_cast<float>(a2) - static_cast<float>(a1)) * s;
        } else {
            a = static_cast<float>(a2);
        }
        px[static_cast<size_t>(i) * 4u + 0] = base_color.r;
        px[static_cast<size_t>(i) * 4u + 1] = base_color.g;
        px[static_cast<size_t>(i) * 4u + 2] = base_color.b;
        px[static_cast<size_t>(i) * 4u + 3] = static_cast<uint8_t>(std::min(255.0f, a + 0.5f));
    }
    SDL_Texture *tex = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!tex || SDL_UpdateTexture(tex, nullptr, px.data(), w * 4) != 0) {
        if (tex) SDL_DestroyTexture(tex);
        return nullptr;
    }
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
    fades_1d_[key] = tex;
    fade_1d_order_.push_front(key);
    return tex;
}

void Ui::vertical_fade(int x, int y, int w, int h, Color base_color, float s0, float s1, float s2,
                       uint8_t a0, uint8_t a1, uint8_t a2) {
    if (w <= 0 || h <= 0) return;
    SDL_Texture *tex = fade_1d_texture(false, base_color, s0, s1, s2, a0, a1, a2);
    if (!tex) return;
    const SDL_FRect dst = snap(static_cast<float>(x), static_cast<float>(y),
                               static_cast<float>(w), static_cast<float>(h));
    SDL_RenderCopyF(ren_, tex, nullptr, &dst);
    ++draw_calls_;
}

void Ui::vertical_scrim(int x, int y, int w, int h, float s0, float s1, float s2,
                        uint8_t a0, uint8_t a1, uint8_t a2) {
    vertical_fade(x, y, w, h, Color{0, 0, 0, 255}, s0, s1, s2, a0, a1, a2);
}

void Ui::horizontal_scrim(int x, int y, int w, int h, Color base_color, float s0, float s1, float s2,
                          uint8_t a0, uint8_t a1, uint8_t a2) {
    if (w <= 0 || h <= 0) return;
    SDL_Texture *tex = fade_1d_texture(true, base_color, s0, s1, s2, a0, a1, a2);
    if (!tex) return;
    const SDL_FRect dst = snap(static_cast<float>(x), static_cast<float>(y),
                               static_cast<float>(w), static_cast<float>(h));
    SDL_RenderCopyF(ren_, tex, nullptr, &dst);
    ++draw_calls_;
}

void Ui::vertical_gradient_rounded(int x, int y, int w, int h, int radius, Color top, Color bottom) {
    if (w <= 1 || h <= 1) return;
    const SDL_FRect d = snap(static_cast<float>(x), static_cast<float>(y),
                             static_cast<float>(w), static_cast<float>(h));
    const float sc = k();
    const int pw = std::max(1, static_cast<int>(std::lround(d.w * sc)));
    const int ph = std::max(1, static_cast<int>(std::lround(d.h * sc)));
    const float eff_r = std::min(static_cast<float>(radius) * sc, std::min(pw, ph) * 0.5f);
    std::ostringstream oss;
    oss << pw << '_' << ph << '_' << static_cast<int>(std::lround(eff_r * 2.0f)) << '_'
        << rgba32(top) << '_' << rgba32(bottom);
    const std::string key = oss.str();
    SDL_Texture *tex = nullptr;
    if (auto it = vgrad_boxes_.find(key); it != vgrad_boxes_.end()) {
        tex = it->second;
    } else {
        if (vgrad_boxes_.size() >= 16 && !vgrad_order_.empty()) {
            auto old = vgrad_boxes_.find(vgrad_order_.back());
            if (old != vgrad_boxes_.end()) {
                SDL_DestroyTexture(old->second);
                vgrad_boxes_.erase(old);
            }
            vgrad_order_.pop_back();
        }
        std::vector<uint8_t> px(static_cast<size_t>(pw) * ph * 4u);
        const float hw = static_cast<float>(pw) * 0.5f;
        const float hh = static_cast<float>(ph) * 0.5f;
        for (int yy = 0; yy < ph; ++yy) {
            const float t = (ph > 1) ? static_cast<float>(yy) / static_cast<float>(ph - 1) : 0.0f;
            const float py = (static_cast<float>(yy) + 0.5f) - hh;
            const uint8_t cr = static_cast<uint8_t>(top.r + (bottom.r - top.r) * t + 0.5f);
            const uint8_t cg = static_cast<uint8_t>(top.g + (bottom.g - top.g) * t + 0.5f);
            const uint8_t cb = static_cast<uint8_t>(top.b + (bottom.b - top.b) * t + 0.5f);
            const float ca = top.a + (bottom.a - top.a) * t;
            uint8_t *row = px.data() + static_cast<size_t>(yy) * pw * 4u;
            for (int xx = 0; xx < pw; ++xx) {
                const float pxf = (static_cast<float>(xx) + 0.5f) - hw;
                const float dist = xds_sd_rounded_box(pxf, py, hw, hh, eff_r);
                const float cov = 1.0f - xds_smoothstep(-0.75f, 0.75f, dist);
                row[xx * 4 + 0] = cr;
                row[xx * 4 + 1] = cg;
                row[xx * 4 + 2] = cb;
                row[xx * 4 + 3] = static_cast<uint8_t>(std::min(255.0f, ca * cov + 0.5f));
            }
        }
        tex = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, pw, ph);
        if (!tex || SDL_UpdateTexture(tex, nullptr, px.data(), pw * 4) != 0) {
            if (tex) SDL_DestroyTexture(tex);
            return;
        }
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
        vgrad_boxes_[key] = tex;
        vgrad_order_.push_front(key);
    }
    SDL_RenderCopyF(ren_, tex, nullptr, &d);
    ++draw_calls_;
}

void Ui::shimmer_rect(int x, int y, int w, int h, int radius, float phase, Color mask_bg) {
    if (w <= 1 || h <= 1) return;
    // Base #FFFFFF1A fill + moving highlight band #FFFFFF3A, rounded via mask_corners (zero per-frame alloc).
    rounded(x, y, w, h, radius, Color{255, 255, 255, 26});
    const int band_w = std::max(48, w * 42 / 100);
    const int cx = x + static_cast<int>(std::lround(phase * static_cast<float>(w)));
    const int lx0 = std::max(x, cx - band_w / 2);
    const int mid = std::clamp(cx, x, x + w);
    const int rx1 = std::min(x + w, cx + band_w / 2);
    if (mid > lx0) gradient(lx0, y, mid - lx0, h, Color{255, 255, 255, 0}, Color{255, 255, 255, 34}, true);
    if (rx1 > mid) gradient(mid, y, rx1 - mid, h, Color{255, 255, 255, 34}, Color{255, 255, 255, 0}, true);
    if (radius > 0) mask_corners(x, y, w, h, radius, mask_bg);
}

void Ui::progress_bar(int x, int y, int w, int h, float progress01, Color track, Color fill) {
    if (w <= 0 || h <= 0) return;
    const int r = h / 2;
    rounded(x, y, w, h, r, track);
    const float p = xds_clamp01(progress01);
    const int fw = static_cast<int>(std::lround(static_cast<float>(w) * p));
    if (fw > 1) rounded(x, y, std::max(h, fw), h, r, fill);
}

void Ui::comet_progress_bar(int x, int y, int w, int h, float progress01, double t,
                            MotionTier tier) {
    if (w <= 0 || h <= 0) return;
    const int r = h / 2;
    rounded(x, y, w, h, r, Color{255, 255, 255, 51});
    const float p = xds_clamp01(progress01);
    const int fill_w = std::min(w, std::max(24, static_cast<int>(std::lround(static_cast<float>(w) * p))));
    rounded(x, y, fill_w, h, r, Color{255, 255, 255, 255});
    const LaunchBarMotion bm = evaluate_launch_bar_motion(t, tier);
    if (bm.shimmer_phase >= -0.25f && fill_w > h) {
        // Subtle travelling highlight across the filled bar using cached 1D gradients (zero per-frame alloc).
        const int band_w = std::max(36, fill_w * 32 / 100);
        const int cx = x + static_cast<int>(std::lround(bm.shimmer_phase * static_cast<float>(fill_w)));
        const int lx0 = std::max(x + r, cx - band_w / 2);
        const int mid = std::clamp(cx, x + r, x + fill_w - r);
        const int rx1 = std::min(x + fill_w - r, cx + band_w / 2);
        const Color sheen_edge{111, 220, 148, 0};
        const Color sheen_peak{111, 220, 148, 86};
        if (mid > lx0) gradient(lx0, y, mid - lx0, h, sheen_edge, sheen_peak, true);
        if (rx1 > mid) gradient(mid, y, rx1 - mid, h, sheen_peak, sheen_edge, true);
    }
    const int lead_x = x + fill_w;
    const int cy = y + h / 2;
    radial_wash(lead_x - 64, cy - 22, 128, 44, 0.50f, 0.50f, 0.48f, 0.48f,
                Color{255, 255, 255, bm.outer_glow_alpha});
    radial_wash(lead_x - 36, cy - 11, 56, 22, 0.58f, 0.50f, 0.46f, 0.46f,
                Color{255, 255, 255, bm.inner_glow_alpha});
}

void Ui::indeterminate_comet_bar(int x, int y, int w, int h, float start01, float end01) {
    if (w <= 0 || h <= 0) return;
    const int r = h / 2;
    rounded(x, y, w, h, r, Color{255, 255, 255, 51});
    const float s = xds_clamp01(start01);
    const float e = std::max(s, xds_clamp01(end01));
    const int sx = x + static_cast<int>(std::lround(static_cast<float>(w) * s));
    const int ex = x + static_cast<int>(std::lround(static_cast<float>(w) * e));
    const int seg_w = std::min(x + w - sx, ex - sx);
    if (seg_w >= h) {
        rounded(sx, y, seg_w, h, r, Color{255, 255, 255, 255});
        const int cy = y + h / 2;
        const uint8_t glow_a = static_cast<uint8_t>(std::min(195, seg_w * 3));
        radial_wash(ex - 56, cy - 20, 112, 40, 0.50f, 0.50f, 0.48f, 0.48f,
                    Color{255, 255, 255, glow_a});
    }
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
inline float sdf_star5(float u, float v, float r, float rf) {
    float px = std::abs(u);
    float py = -v;
    const float k1x = 0.809016994375f, k1y = -0.587785252292f;
    const float k2x = -k1x, k2y = k1y;
    const float d1 = 2.0f * std::max(k1x * px + k1y * py, 0.0f);
    px -= d1 * k1x;
    py -= d1 * k1y;
    const float d2 = 2.0f * std::max(k2x * px + k2y * py, 0.0f);
    px -= d2 * k2x;
    py -= d2 * k2y;
    px = std::abs(px);
    py -= r;
    const float bax = rf * (-k1y);
    const float bay = rf * k1x - 1.0f;
    const float h = std::clamp((px * bax + py * bay) / (bax * bax + bay * bay), 0.0f, r);
    const float dist = std::hypot(px - bax * h, py - bay * h);
    return (py * bax - px * bay < 0.0f) ? -dist : dist;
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
            // Exact play.xbox.com Remote Play icon: vertical Series X monolith on left + 2 signal arcs on right.
            const float x = (u + 1.0f) * 16.0f;
            const float y = (v + 1.0f) * 16.0f;
            const float outer_box = sdf_box(x, y, 10.0f, 16.0f, 8.2f, 13.5f, 2.0f);
            const float inner_box = sdf_box(x, y, 10.0f, 16.0f, 6.2f, 11.5f, 0.8f);
            const float frame = std::max(outer_box, -inner_box);
            const float power_dot = sdf_circle(x, y, 5.8f, 6.2f, 1.15f);
            const float slot = sdf_seg(x, y, 5.6f, 17.5f, 5.6f, 27.5f) - 0.95f;
            const float dx = x - 19.8f;
            const float dy = y - 16.0f;
            const float r = std::sqrt(dx * dx + dy * dy);
            const float ang = std::atan2(dy, dx);
            const bool in_wedge = (dx > 0.0f) && (std::fabs(ang) <= 0.86f);
            const float arc1 = in_wedge ? (std::fabs(r - 5.2f) - 1.05f) : 10.0f;
            const float arc2 = in_wedge ? (std::fabs(r - 9.8f) - 1.05f) : 10.0f;
            return std::min(std::min(frame, std::min(power_dot, slot)), std::min(arc1, arc2)) / 16.0f;
        }
        case Icon::XboxSeriesX: {
            // Sleek clean-room vertical Series X monolith outline (64x64 grid).
            const float x = (u + 1.0f) * 32.0f;
            const float y = (v + 1.0f) * 32.0f;
            const float body_o = sdf_box(x, y, 32.0f, 32.0f, 14.0f, 25.0f, 2.6f);
            const float body_i = sdf_box(x, y, 32.0f, 32.0f, 11.6f, 22.6f, 1.2f);
            const float frame = std::max(body_o, -body_i);
            const float power = sdf_circle(x, y, 24.5f, 14.5f, 2.1f);
            const float disc_slot = sdf_seg(x, y, 24.0f, 34.0f, 24.0f, 50.0f) - 1.35f;
            const float eject = sdf_circle(x, y, 24.0f, 30.5f, 1.0f);
            return std::min(std::min(frame, power), std::min(disc_slot, eject)) / 32.0f;
        }
        case Icon::XboxSeriesS: {
            // Sleek clean-room horizontal Series S chassis outline with circular vent (64x64 grid).
            const float x = (u + 1.0f) * 32.0f;
            const float y = (v + 1.0f) * 32.0f;
            const float body_o = sdf_box(x, y, 32.0f, 34.0f, 24.0f, 14.5f, 2.6f);
            const float body_i = sdf_box(x, y, 32.0f, 34.0f, 21.6f, 12.1f, 1.2f);
            const float frame = std::max(body_o, -body_i);
            const float vent_o = sdf_circle(x, y, 22.5f, 34.0f, 8.2f);
            const float vent_i = sdf_circle(x, y, 22.5f, 34.0f, 6.2f);
            const float vent = std::max(vent_o, -vent_i);
            const float vent_dot = sdf_circle(x, y, 22.5f, 34.0f, 2.2f);
            const float power = sdf_circle(x, y, 47.0f, 27.5f, 2.0f);
            return std::min(std::min(frame, vent), std::min(vent_dot, power)) / 32.0f;
        }
        case Icon::XboxOne: {
            // Crisp clean-room horizontal Xbox One chassis outline (64x64 grid).
            const float x = (u + 1.0f) * 32.0f;
            const float y = (v + 1.0f) * 32.0f;
            const float body_o = sdf_box(x, y, 32.0f, 34.0f, 26.0f, 11.0f, 2.2f);
            const float body_i = sdf_box(x, y, 32.0f, 34.0f, 23.6f, 8.6f, 1.0f);
            const float frame = std::max(body_o, -body_i);
            const float slot = sdf_seg(x, y, 12.0f, 34.0f, 26.0f, 34.0f) - 1.3f;
            const float power = sdf_circle(x, y, 50.0f, 34.0f, 2.0f);
            return std::min(frame, std::min(slot, power)) / 32.0f;
        }
        case Icon::BadgeEAPlay: {
            // Monochrome EA Play emblem (84x32 aspect): solid circle with EA slash cutout + "Play".
            const float x = (u + 1.0f) * 42.0f;
            const float y = (v + 1.0f) * 16.0f;
            const float circle = sdf_circle(x, y, 16.0f, 16.0f, 15.0f);
            if (circle <= 0.0f) {
                const float e1 = sdf_seg(x, y, 9.0f, 11.2f, 17.0f, 11.2f) - 1.3f;
                const float e2 = sdf_seg(x, y, 7.6f, 15.5f, 14.5f, 15.5f) - 1.3f;
                const float e3 = sdf_seg(x, y, 6.2f, 19.8f, 15.2f, 19.8f) - 1.3f;
                const float a1 = sdf_seg(x, y, 15.5f, 20.0f, 20.5f, 11.2f) - 1.35f;
                const float a2 = sdf_seg(x, y, 20.5f, 11.2f, 25.0f, 20.0f) - 1.35f;
                const float ea = std::min(std::min(e1, std::min(e2, e3)), std::min(a1, a2));
                return std::max(circle, -ea) / 16.0f;
            }
            const float p1 = sdf_seg(x, y, 39.0f, 9.5f, 39.0f, 23.0f) - 1.6f;
            const float p2 = sdf_box(x, y, 42.6f, 13.0f, 4.4f, 4.2f, 2.8f);
            const float p2i = sdf_box(x, y, 42.4f, 13.0f, 1.8f, 1.8f, 1.0f);
            const float ch_p = std::min(p1, std::max(p2, -p2i));
            const float ch_l = sdf_seg(x, y, 51.5f, 9.0f, 51.5f, 23.0f) - 1.55f;
            const float a_o = sdf_circle(x, y, 60.5f, 18.0f, 5.2f);
            const float a_i = sdf_circle(x, y, 60.5f, 18.0f, 2.4f);
            const float a_stem = sdf_seg(x, y, 64.8f, 13.5f, 64.8f, 23.0f) - 1.5f;
            const float ch_a = std::min(std::max(a_o, -a_i), a_stem);
            const float y1 = sdf_seg(x, y, 71.0f, 13.5f, 75.5f, 21.5f) - 1.5f;
            const float y2 = sdf_seg(x, y, 80.2f, 13.5f, 73.5f, 27.5f) - 1.5f;
            const float ch_y = std::min(y1, y2);
            return std::min(std::min(ch_p, ch_l), std::min(ch_a, ch_y)) / 16.0f;
        }
        case Icon::BadgeUbisoftPlus: {
            // Monochrome Ubisoft+ ribbon (59x32): notched white ribbon with "U+" cutout.
            const float x = (u + 1.0f) * 29.5f;
            const float y = (v + 1.0f) * 16.0f;
            const float max_x = 58.0f - 16.5f * std::pow(std::max(0.0f, y) / 32.0f, 1.35f);
            const float ribbon = std::max(std::max(0.5f - x, x - max_x), std::max(0.5f - y, y - 31.5f));
            if (ribbon > 2.0f) return 1.0f;
            const float u_left = sdf_seg(x, y, 9.2f, 8.2f, 9.2f, 18.0f) - 2.1f;
            const float u_right = sdf_seg(x, y, 19.6f, 8.2f, 19.6f, 18.0f) - 2.1f;
            const float u_arc_d = std::fabs(sdf_circle(x, y, 14.4f, 18.0f, 5.2f)) - 2.1f;
            const float u_arc = (y >= 18.0f) ? u_arc_d : 10.0f;
            const float ch_u = std::min(std::min(u_left, u_right), u_arc);
            const float p_v = sdf_box(x, y, 35.2f, 16.0f, 2.3f, 8.6f, 0.4f);
            const float p_h = sdf_box(x, y, 35.2f, 16.0f, 8.6f, 2.3f, 0.4f);
            const float ch_plus = std::min(p_v, p_h);
            return std::max(ribbon, -std::min(ch_u, ch_plus)) / 16.0f;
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
        case Icon::Star:
            return sdf_star5(u, v, 0.78f, 0.44f);
        case Icon::StarOutline:
            return std::abs(sdf_star5(u, v, 0.74f, 0.46f)) - 0.075f;
        case Icon::Sort: {
            float b1 = sdf_box(u, v, 0.0f, -0.38f, 0.58f, 0.08f, 0.04f);
            float b2 = sdf_box(u, v, -0.14f, 0.0f, 0.44f, 0.08f, 0.04f);
            float b3 = sdf_box(u, v, -0.28f, 0.38f, 0.30f, 0.08f, 0.04f);
            return std::min({b1, b2, b3});
        }
        case Icon::Cast: {
            // Platform-neutral TV outline with lower-left wireless arcs (compact SDF geometry).
            float frame = std::abs(sdf_box(u, v, 0.0f, -0.02f, 0.68f, 0.50f, 0.11f)) - 0.075f;
            float cut = sdf_box(u, v, -0.46f, 0.24f, 0.40f, 0.38f, 0.02f);
            frame = std::max(frame, -cut);
            const float ox = -0.68f, oy = 0.48f;
            const float quad_clip = std::max(ox - u, v - oy);
            float dot = sdf_circle(u, v, -0.60f, 0.40f, 0.11f);
            float arc1 = std::max(std::abs(sdf_circle(u, v, ox, oy, 0.34f)) - 0.068f, quad_clip);
            float arc2 = std::max(std::abs(sdf_circle(u, v, ox, oy, 0.56f)) - 0.068f, quad_clip);
            return std::min({frame, dot, arc1, arc2});
        }
        default:
            return 1.0f;
    }
    return 1.0f;
}
}  // namespace

SDL_Texture *Ui::icon_texture(Icon ic) {
    int key = static_cast<int>(ic);
    if (auto it = icons_.find(key); it != icons_.end()) return it->second;

    // 1. Compiled 256x256 OpenXCloud Arched Cloud X mark (pre-rasterized AA alpha mask)
    if (ic == Icon::Brand) {
        constexpr int N = 128;
        std::vector<uint8_t> px(static_cast<size_t>(N) * N * 4u);
        const uint8_t *mask = brand_logo_alpha_mask();
        for (int y = 0; y < N; ++y) {
            for (int x = 0; x < N; ++x) {
                float cov = 0.0f;
                for (int sy = 0; sy < 2; ++sy) {
                    const float v = (static_cast<float>(y) + (static_cast<float>(sy) + 0.5f) * 0.5f) / N;
                    for (int sx = 0; sx < 2; ++sx) {
                        const float u = (static_cast<float>(x) + (static_cast<float>(sx) + 0.5f) * 0.5f) / N;
                        cov += xds_sample_alpha_bilinear(mask, kBrandLogoMaskSize, u, v);
                    }
                }
                cov *= 0.25f;
                const size_t o = (static_cast<size_t>(y) * N + x) * 4u;
                px[o] = px[o + 1] = px[o + 2] = 255;
                px[o + 3] = static_cast<uint8_t>(xds_clamp01(cov) * 255.0f + 0.5f);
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

    // 2. Compiled MIT-licensed Microsoft Fluent UI System Icons (96x96 AA alpha masks)
    const bool is_disc_pad = (ic == Icon::ControllerDisconnected);
    const uint8_t *fluent_alpha = find_fluent_icon_alpha(is_disc_pad ? Icon::Controller : ic);
    if (fluent_alpha != nullptr) {
        constexpr int N = 96;
        std::vector<uint8_t> px(static_cast<size_t>(N) * N * 4u);
        for (int y = 0; y < N; ++y) {
            for (int x = 0; x < N; ++x) {
                float cov = 0.0f;
                if (!is_disc_pad) {
                    cov = static_cast<float>(fluent_alpha[y * N + x]) / 255.0f;
                } else {
                    for (int sy = 0; sy < 2; ++sy) {
                        const float v = (static_cast<float>(y) + (static_cast<float>(sy) + 0.5f) * 0.5f) / N;
                        for (int sx = 0; sx < 2; ++sx) {
                            const float u = (static_cast<float>(x) + (static_cast<float>(sx) + 0.5f) * 0.5f) / N;
                            float a = xds_sample_alpha_bilinear(fluent_alpha, kFluentIconSize, u, v);
                            const float px32 = u * 32.0f;
                            const float py32 = v * 32.0f;
                            const float gap_slash = sdf_seg(px32, py32, 4.8f, 27.0f, 27.2f, 5.0f) - 2.5f;
                            const float slash = sdf_seg(px32, py32, 5.4f, 26.4f, 26.6f, 5.6f) - 1.25f;
                            if (gap_slash <= 0.0f) a = 0.0f;
                            if (slash <= 0.0f) a = 1.0f;
                            cov += a;
                        }
                    }
                    cov *= 0.25f;
                }
                const size_t o = (static_cast<size_t>(y) * N + x) * 4u;
                px[o] = px[o + 1] = px[o + 2] = 255;
                px[o + 3] = static_cast<uint8_t>(xds_clamp01(cov) * 255.0f + 0.5f);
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

    // 3. Clean-room SDF icons & aspect-preserved monochrome badges
    const int W = (ic == Icon::BadgeEAPlay) ? 168 : ((ic == Icon::BadgeUbisoftPlus) ? 118 : 128);
    const int H = (ic == Icon::BadgeEAPlay || ic == Icon::BadgeUbisoftPlus) ? 64 : 128;
    std::vector<uint8_t> px(static_cast<size_t>(W) * H * 4u);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / W * 2.0f - 1.0f;
            const float v = (static_cast<float>(y) + 0.5f) / H * 2.0f - 1.0f;
            const float d = icon_sdf(ic, u, v);
            const float cov = std::clamp(0.5f - d * (H / 2.0f), 0.0f, 1.0f);
            const size_t o = (static_cast<size_t>(y) * W + x) * 4u;
            px[o] = px[o + 1] = px[o + 2] = 255;
            px[o + 3] = static_cast<uint8_t>(std::lround(cov * 255));
        }
    }
    SDL_Texture *t = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, W, H);
    if (!t) return nullptr;
    SDL_UpdateTexture(t, nullptr, px.data(), W * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
    icons_[key] = t;
    return t;
}

void Ui::icon(Icon ic, int cx, int cy, int size, Color c) {
    SDL_Texture *t = icon_texture(ic);
    if (!t) return;
    SDL_FRect dst = snap(cx - size / 2.0f, cy - size / 2.0f, static_cast<float>(size), static_cast<float>(size));
    draw_shape(t, dst, c);
}

void Ui::icon_rect(Icon ic, int x, int y, int w, int h, Color c) {
    if (w <= 0 || h <= 0) return;
    SDL_Texture *t = icon_texture(ic);
    if (!t) return;
    SDL_FRect dst = snap(static_cast<float>(x), static_cast<float>(y), static_cast<float>(w), static_cast<float>(h));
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
