// OLED Screen::BootIntro renderer: seamless Frame-0 handoff from splash.png into Final C chime
// choreography (Release: white -> Signal Lime; Preview Option 3: Preview Blue crest -> Lime + pill).
#include "adapters/ui/sdl/boot_intro.hpp"
#include "adapters/ui/sdl/screens_internal.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace xs::screens {

using namespace ui;
using namespace ui::tok;

namespace {
constexpr Color kBootBlack{0, 0, 0, 255};
constexpr Color kBootWhite{244, 247, 251, 255};      // #F4F7FB
constexpr Color kPreviewBlue{22, 104, 240, 255};     // #1668F0
constexpr Color kBootLime{124, 242, 90, 255};        // #7CF25A
constexpr int kFrame0MarkSize = 384;
constexpr int kFrame0MarkY = 356;                    // exact brand/openxcloud-splash.svg Frame 0
constexpr int kWordmarkY = 714;                      // exact brand/openxcloud-splash.svg wordmark top

Color with_alpha(Color c, float a01) {
    c.a = static_cast<uint8_t>(std::lround(boot_clamp01(a01) * 255.0f));
    return c;
}

void draw_wave_crest(Ui &ui, SDL_Texture *tex, int x, int y, int size, float crest_frac,
                     double phase, Color tint) {
    if (!tex || crest_frac <= 0.0f) return;
    int tw = 0, th = 0;
    if (SDL_QueryTexture(tex, nullptr, nullptr, &tw, &th) != 0 || tw <= 0 || th <= 0) return;

    constexpr int kSlices = 24;
    const float amp_frac = kBootPreviewWaveAmpFrac;
    // Solid fill up to the wave trough guarantees zero seams across the body of the crest.
    const float min_crest = std::max(0.0f, crest_frac - amp_frac);
    ui.image_vertical_fill(tex, x, y, size, size, min_crest, Color{0, 0, 0, 0}, tint);

    SDL_SetTextureColorMod(tex, tint.r, tint.g, tint.b);
    SDL_SetTextureAlphaMod(tex, tint.a);

    for (int i = 0; i < kSlices; ++i) {
        const int sx0 = tw * i / kSlices;
        const int sx_next = tw * (i + 1) / kSlices;
        if (sx_next <= sx0) continue;
        // Extend interior slices by 1 texel so SDL software rounding leaves no hairline seams.
        const int sx1 = (i + 1 < kSlices) ? std::min(tw, sx_next + 1) : tw;
        const float u = (static_cast<float>(i) + 0.5f) / static_cast<float>(kSlices);
        const float wave = std::sin(static_cast<float>(phase) + u * 6.2831853f) * amp_frac;
        const float local_frac = std::clamp(crest_frac + wave, 0.0f, kBootMarkTopFrac);
        const int src_h = std::clamp(static_cast<int>(std::lround(static_cast<float>(th) * local_frac)), 0, th);
        const int min_h = std::clamp(static_cast<int>(std::lround(static_cast<float>(th) * min_crest)), 0, th);
        const int band_h = src_h - min_h;
        if (band_h <= 0) continue;
        const int src_y = th - src_h;
        const float dst_x = static_cast<float>(x) + static_cast<float>(size) * static_cast<float>(sx0) / static_cast<float>(tw);
        const float dst_w = static_cast<float>(size) * static_cast<float>(sx1 - sx0) / static_cast<float>(tw);
        const float dst_y = static_cast<float>(y + size) - static_cast<float>(size) * static_cast<float>(src_h) / static_cast<float>(th);
        const float dst_h = static_cast<float>(size) * static_cast<float>(band_h) / static_cast<float>(th) + 1.0f;
        SDL_Rect src{sx0, src_y, sx1 - sx0, band_h};
        SDL_FRect dst{dst_x, dst_y, dst_w, dst_h};
        SDL_RenderCopyF(ui.renderer(), tex, &src, &dst);
    }
    SDL_SetTextureColorMod(tex, 255, 255, 255);
    SDL_SetTextureAlphaMod(tex, 255);
}

}  // namespace

void boot_intro(Ui &ui, double elapsed_s, bool preview) {
    const int W = ui.width(), H = ui.height();
    const BootIntroFrame f = evaluate_boot_intro(elapsed_s, preview, true);

    ui.clear(kBootBlack);

    // Exact logical 1920x1080 Frame-0 geometry (never 1.15x UI-scaled) so splash.png hands off seamlessly.
    const int mark_x = (W - kFrame0MarkSize) / 2;
    const int mark_y = kFrame0MarkY + static_cast<int>(std::lround(f.mark_offset_y));
    SDL_Texture *mask = g_logo_mask ? g_logo_mask : g_logo;
    if (mask) {
        if (preview && f.crest_fill_frac > f.lime_fill_frac + 0.001f) {
            ui.image_vertical_fill(mask, mark_x, mark_y, kFrame0MarkSize, kFrame0MarkSize, 0.0f,
                                   kBootWhite, kPreviewBlue);
            draw_wave_crest(ui, mask, mark_x, mark_y, kFrame0MarkSize, f.crest_fill_frac,
                            f.wave_phase, kPreviewBlue);
            if (f.lime_fill_frac > 0.0f) {
                ui.image_vertical_fill(mask, mark_x, mark_y, kFrame0MarkSize, kFrame0MarkSize,
                                       f.lime_fill_frac, Color{0, 0, 0, 0}, kBootLime);
            }
        } else {
            ui.image_vertical_fill(mask, mark_x, mark_y, kFrame0MarkSize, kFrame0MarkSize,
                                   f.lime_fill_frac, kBootWhite, kBootLime);
        }
    } else {
        const Color fallback_c = f.fill_progress > 0.5f ? kBootLime : kBootWhite;
        ui.icon(Icon::Brand, mark_x + kFrame0MarkSize / 2, mark_y + kFrame0MarkSize / 2,
                kFrame0MarkSize * 78 / 100, fallback_c);
    }

    if (f.wordmark_alpha > 0.002f) {
        const std::string word = "OPENXCLOUD";
        constexpr int kWordSize = 86;
        constexpr int kWordTracking = 9;
        const int word_w = ui.measure_raw(word, kWordSize, Weight::Bold, kWordTracking);
        const int word_h = ui.line_height(kWordSize, Weight::Bold);
        const int wy = kWordmarkY + static_cast<int>(std::lround(f.wordmark_offset_y));

        const std::string pill_text = "PREVIEW";
        constexpr int kPillSize = 24;
        constexpr int kPillTrack = 2;
        constexpr int kPillPadX = 18;
        constexpr int kPillH = 44;
        constexpr int kPillGap = 24;
        const int pill_tw = preview ? ui.measure_raw(pill_text, kPillSize, Weight::Bold, kPillTrack) : 0;
        const int pill_w = preview ? (pill_tw + kPillPadX * 2) : 0;
        const int lockup_w = preview ? (word_w + kPillGap + pill_w) : word_w;
        const int wx = (W - lockup_w) / 2;

        ui.text_raw(word, wx, wy, kWordSize, with_alpha(kBootWhite, f.wordmark_alpha),
                    Weight::Bold, Align::Left, kWordTracking);

        if (preview && f.preview_pill_alpha > 0.002f) {
            const int px = wx + word_w + kPillGap + static_cast<int>(std::lround(f.preview_pill_offset_x));
            const int py = wy + (word_h - kPillH) / 2;
            ui.rounded(px, py, pill_w, kPillH, kPillH / 2, with_alpha(kPreviewBlue, f.preview_pill_alpha));
            ui.text_raw(pill_text, px + pill_w / 2, vcenter(ui, py, kPillH, kPillSize, Weight::Bold),
                        kPillSize, with_alpha(kBootWhite, f.preview_pill_alpha), Weight::Bold, Align::Center,
                        kPillTrack);
        }
    }

    if (f.fade_out > 0.002f) {
        ui.fill(0, 0, W, H, with_alpha(kBootBlack, f.fade_out));
    }
}

}  // namespace xs::screens
