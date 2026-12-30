#include "adapters/android_window.hpp"

#include <string>

#include "adapters/android_platform_info.hpp"
#include "ports/log_port.hpp"

namespace xs::android {

Result<void> AndroidWindow::open(const ports::WindowConfig &config) {
    if (window_) return Result<void>{};

    // Keep alpha channel intact on the GLES2 overlay surface so alpha=0 clears reveal the
    // dedicated MediaCodec SurfaceView behind SDL (fullscreen video and PiP hole).
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengles2");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    // Android touch input is handled explicitly via SDL_FINGER* events for both gameplay
    // virtual controls and shell tap/swipe navigation.
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");

    const Uint32 flags = (config.fullscreen ? SDL_WINDOW_FULLSCREEN : 0) | SDL_WINDOW_OPENGL;
    const auto attempts = android_egl_attempts();
    std::string last_err = "no Android EGL attempts configured";
    const char *selected_tier = "unknown";
    const AndroidEglAttempt *selected_attempt = nullptr;

    for (const auto &attempt : attempts) {
        if (attempt.reset_attributes) {
            SDL_GL_ResetAttributes();
            if (attempt.alpha_size > 0) {
                SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, attempt.alpha_size);
            }
        } else {
            SDL_GL_SetAttribute(SDL_GL_RED_SIZE, attempt.red_size);
            SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, attempt.green_size);
            SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, attempt.blue_size);
            SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, attempt.alpha_size);
        }
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, attempt.gles_major);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, attempt.gles_minor);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, attempt.depth_size);
        SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, attempt.stencil_size);
        SDL_SetHint(SDL_HINT_VIDEO_EGL_ALLOW_TRANSPARENCY, attempt.allow_transparency ? "1" : "0");

        window_ = SDL_CreateWindow("OpenXCloud", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, config.width,
                                   config.height, flags);
        if (!window_) {
            last_err = std::string("SDL_CreateWindow [") + attempt.label + "]: " + SDL_GetError();
            LOGW("main", "%s", last_err.c_str());
            continue;
        }
        renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!renderer_) {
            renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED);
        }
        if (!renderer_) {
            renderer_ = SDL_CreateRenderer(window_, -1, 0);
        }
        if (!renderer_) {
            last_err = std::string("SDL_CreateRenderer [") + attempt.label + "]: " + SDL_GetError();
            LOGW("main", "%s", last_err.c_str());
            close();
            continue;
        }
        selected_tier = attempt.label;
        selected_attempt = &attempt;
        break;
    }

    if (!window_ || !renderer_) {
        LOGE("main", "All Android EGL tiers failed: %s", last_err.c_str());
        close();
        return Result<void>::failure({"window.open", last_err});
    }
    SDL_DisableScreenSaver();
    logical_w_ = 1920;
    logical_h_ = 1080;
    SDL_RenderSetLogicalSize(renderer_, logical_w_, logical_h_);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);

    SDL_RendererInfo info{};
    SDL_GetRendererInfo(renderer_, &info);
    int out_w = 0, out_h = 0, win_w = 0, win_h = 0;
    SDL_GetRendererOutputSize(renderer_, &out_w, &out_h);
    SDL_GetWindowSize(window_, &win_w, &win_h);
    LOGI("main", "Android renderer %s (tier=%s), output %dx%d, window %dx%d",
         info.name ? info.name : "?", selected_tier, out_w, out_h, win_w, win_h);
    if (selected_attempt && android_egl_attempt_is_opaque(*selected_attempt)) {
        LOGW("main",
             "Android EGL fell back to opaque tier=%s (alpha=%d, allow_transparency=%d); "
             "hardware video surface behind SDL may be hidden",
             selected_attempt->label, selected_attempt->alpha_size,
             selected_attempt->allow_transparency ? 1 : 0);
    }
    return Result<void>{};
}

void AndroidWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    renderer_ = nullptr;
    if (window_) SDL_DestroyWindow(window_);
    window_ = nullptr;
    logical_w_ = 1920;
    logical_h_ = 1080;
}

bool AndroidWindow::sync_logical_size(int logical_w, int logical_h) {
    if (!renderer_ || logical_w <= 0 || logical_h <= 0) return false;
    if (logical_w == logical_w_ && logical_h == logical_h_) return false;
    logical_w_ = logical_w;
    logical_h_ = logical_h;
    SDL_RenderSetLogicalSize(renderer_, logical_w_, logical_h_);
    return true;
}

void AndroidWindow::set_gamepad_exclusive(bool enabled) {
    if (streaming_cb_) streaming_cb_(enabled);
}

void AndroidWindow::set_streaming_change_callback(std::function<void(bool)> cb) {
    streaming_cb_ = std::move(cb);
}

void AndroidWindow::pump_events() { SDL_PumpEvents(); }

}  // namespace xs::android
