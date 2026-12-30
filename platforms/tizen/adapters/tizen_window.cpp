#if defined(__EMSCRIPTEN__)

#include "adapters/tizen_window.hpp"

#include <emscripten.h>

#include <string>

#include "ports/log_port.hpp"

namespace xs::tizen {

Result<void> TizenWindow::open(const ports::WindowConfig &config) {
    if (window_) return Result<void>{};
    // Emscripten EGL creates the WebGL context with alpha:false unless EGL_ALPHA_SIZE > 0 is requested.
    // An opaque backbuffer hides the hardware EMSS video plane behind #canvas (black video, live audio).
    if (SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8) != 0) {
        LOGW("main", "SDL_GL_SetAttribute(ALPHA_SIZE): %s", SDL_GetError());
    }
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");
    // The Tizen app is already fullscreen; keep SDL on the page canvas instead of requesting
    // browser fullscreen (which requires a user gesture and is not needed inside a TV app).
    window_ = SDL_CreateWindow("OpenXCloud", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, config.width,
                               config.height, 0);
    if (!window_) {
        const std::string error = std::string("SDL_CreateWindow: ") + SDL_GetError();
        LOGE("main", "%s", error.c_str());
        return Result<void>::failure({"window.open", error});
    }
    SDL_DisableScreenSaver();
    renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer_) {
        renderer_ = SDL_CreateRenderer(window_, -1, 0);
    }
    if (!renderer_) {
        const std::string error = std::string("SDL_CreateRenderer: ") + SDL_GetError();
        LOGE("main", "%s", error.c_str());
        close();
        return Result<void>::failure({"window.open", error});
    }
    SDL_RenderSetLogicalSize(renderer_, 1920, 1080);
    SDL_RendererInfo info{};
    SDL_GetRendererInfo(renderer_, &info);
    LOGI("main", "Renderer %s", info.name ? info.name : "?");
    EM_ASM({
        if (window.xcRegisterTizenKeys) window.xcRegisterTizenKeys();
    });
    return Result<void>{};
}

void TizenWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    renderer_ = nullptr;
    if (window_) SDL_DestroyWindow(window_);
    window_ = nullptr;
}

void TizenWindow::set_gamepad_exclusive(bool enabled) {
    if (!exclusive_gamepad_hint_) return;
    EM_ASM({
        if (window.xcSetGamepadExclusive) window.xcSetGamepadExclusive($0 != 0);
    }, enabled ? 1 : 0);
}

void TizenWindow::pump_events() { SDL_PumpEvents(); }

}  // namespace xs::tizen

extern "C" EMSCRIPTEN_KEEPALIVE void xc_tizen_key_event(int keycode, int down) {
    SDL_Event event{};
    event.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    event.key.type = event.type;
    event.key.timestamp = SDL_GetTicks();
    event.key.windowID = 0;
    event.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    event.key.repeat = 0;
    event.key.keysym.sym = static_cast<SDL_Keycode>(keycode);
    event.key.keysym.scancode = SDL_SCANCODE_UNKNOWN;
    SDL_PushEvent(&event);
}

#endif  // defined(__EMSCRIPTEN__)
