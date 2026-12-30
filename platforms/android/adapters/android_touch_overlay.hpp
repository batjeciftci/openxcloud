// SDL2 translucent virtual touch gamepad overlay renderer.
// Draws purely via SDL_RenderGeometry (zero per-frame texture allocations, safe across
// SDL_RENDER_DEVICE_RESET) using AndroidTouchGamepad geometry as the single source of truth.
#pragma once

#include <SDL2/SDL.h>

#include <vector>

#include "adapters/android_touch_gamepad.hpp"

namespace xs::android {

class AndroidTouchOverlay {
public:
    AndroidTouchOverlay() = default;

    // Renders the active overlay (full gamepad in Visible mode, subtle top-center pull handle in
    // Collapsed mode, nothing in Hidden mode) across the full physical output surface while
    // preserving the caller's logical size, draw color and blend mode.
    void render(SDL_Renderer *renderer, const AndroidTouchGamepad &gamepad) const;

    // Clears the entire physical output surface to transparent alpha=0.
    void clear_transparent(SDL_Renderer *renderer) const;

private:
    mutable std::vector<SDL_Vertex> verts_;
    mutable std::vector<int> indices_;
};

}  // namespace xs::android
