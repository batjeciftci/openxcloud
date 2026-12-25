// Tizen Emscripten SDK 1.39.4.7 ships SDL2 2.0.9, which predates SDL_FRect and the
// float render helpers (SDL 2.0.10). The shared UI snaps rectangles to whole output
// pixels, so integer SDL_Rect forwarding preserves its layout on this toolchain.
#pragma once

#include <SDL2/SDL.h>

#if !SDL_VERSION_ATLEAST(2, 0, 10)
typedef struct SDL_FRect {
    float x;
    float y;
    float w;
    float h;
} SDL_FRect;

static inline int xc_sdl2_compat_round(float value) {
    return (int)(value >= 0.0f ? value + 0.5f : value - 0.5f);
}

static inline SDL_Rect xc_sdl2_compat_rect(const SDL_FRect *rect) {
    SDL_Rect out;
    out.x = xc_sdl2_compat_round(rect->x);
    out.y = xc_sdl2_compat_round(rect->y);
    out.w = xc_sdl2_compat_round(rect->w);
    out.h = xc_sdl2_compat_round(rect->h);
    return out;
}

static inline int SDL_RenderCopyF(SDL_Renderer *renderer, SDL_Texture *texture, const SDL_Rect *srcrect,
                                  const SDL_FRect *dstrect) {
    if (!dstrect) return SDL_RenderCopy(renderer, texture, srcrect, NULL);
    SDL_Rect dst = xc_sdl2_compat_rect(dstrect);
    return SDL_RenderCopy(renderer, texture, srcrect, &dst);
}

static inline int SDL_RenderFillRectF(SDL_Renderer *renderer, const SDL_FRect *rect) {
    if (!rect) return -1;
    SDL_Rect dst = xc_sdl2_compat_rect(rect);
    return SDL_RenderFillRect(renderer, &dst);
}
#endif

#if !SDL_VERSION_ATLEAST(2, 0, 12)
typedef enum SDL_ScaleMode {
    SDL_ScaleModeNearest,
    SDL_ScaleModeLinear,
    SDL_ScaleModeBest
} SDL_ScaleMode;

// Per-texture scale mode is not available before SDL 2.0.12; apply the equivalent global hint.
static inline int SDL_SetTextureScaleMode(SDL_Texture *texture, SDL_ScaleMode scale_mode) {
    (void)texture;
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, scale_mode == SDL_ScaleModeNearest ? "0" : "1");
    return 0;
}
#endif
