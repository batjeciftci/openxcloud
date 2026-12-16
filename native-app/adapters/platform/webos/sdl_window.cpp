#include "adapters/platform/webos/sdl_window.hpp"

#include <string>

#include "adapters/platform/webos/webos_platform.hpp"
#include "core/ports/log_port.hpp"

namespace xs {

Result<void> SdlWindow::open(const ports::WindowConfig &config) {
    if (window_) return Result<void>{};
    window_ = SDL_CreateWindow("Xbox Cloud", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, config.width,
                               config.height, config.fullscreen ? SDL_WINDOW_FULLSCREEN : 0);
    if (!window_) {
        std::string error = std::string("SDL_CreateWindow: ") + SDL_GetError();
        LOGE("main", "%s", error.c_str());
        return Result<void>::failure({"window.open", error});
    }
    renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer_) {
        std::string error = std::string("SDL_CreateRenderer: ") + SDL_GetError();
        LOGE("main", "%s", error.c_str());
        close();
        return Result<void>::failure({"window.open", error});
    }
    SDL_RenderSetLogicalSize(renderer_, 1920, 1080);
    SDL_RendererInfo info{};
    SDL_GetRendererInfo(renderer_, &info);
    int output_w = 0, output_h = 0, window_w = 0, window_h = 0;
    SDL_GetRendererOutputSize(renderer_, &output_w, &output_h);
    SDL_GetWindowSize(window_, &window_w, &window_h);
    LOGI("main", "Renderer %s, output %dx%d, window %dx%d", info.name ? info.name : "?", output_w, output_h,
         window_w, window_h);
    return Result<void>{};
}

void SdlWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    renderer_ = nullptr;
    if (window_) SDL_DestroyWindow(window_);
    window_ = nullptr;
}

void SdlWindow::set_gamepad_exclusive(bool enabled) {
    if (!g_cloudgame_capable) return;
    set_cloudgame_active(enabled);
}

}  // namespace xs
