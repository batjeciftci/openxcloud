#include "adapters/desktop_window.hpp"

#include <algorithm>
#include <string>
#include <string_view>

#include "adapters/desktop_platform_info.hpp"
#include "ports/log_port.hpp"

namespace xs::desktop {

namespace {

#if defined(__linux__)
#ifdef SDL_HINT_VIDEO_X11_FORCE_EGL
constexpr const char *kSdlHintVideoX11ForceEgl = SDL_HINT_VIDEO_X11_FORCE_EGL;
#else
constexpr const char *kSdlHintVideoX11ForceEgl = "SDL_VIDEO_X11_FORCE_EGL";
#endif
#endif

}  // namespace

Result<void> DesktopWindow::open(const ports::WindowConfig &config) {
    if (window_) return Result<void>{};

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");
#if defined(_WIN32)
    // Match the Per-Monitor-V2 DPI manifest so SDL2 reports true physical backing pixels
    // at 150-200% Windows display scaling without bitmap blurring.
    SDL_SetHint("SDL_WINDOWS_DPI_AWARENESS", "permonitorv2");
#endif

    const int w = config.width > 0 ? config.width : kDefaultWindowWidth;
    const int h = config.height > 0 ? config.height : kDefaultWindowHeight;
    Uint32 flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (config.fullscreen) {
        flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    }

    window_ = SDL_CreateWindow("OpenXCloud", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h, flags);
    if (!window_) {
        const std::string err = std::string("SDL_CreateWindow: ") + SDL_GetError();
        LOGE("main", "%s", err.c_str());
        return Result<void>::failure({"window.open", err});
    }
    SDL_SetWindowMinimumSize(window_, 640, 360);

    auto try_create_accelerated = [&]() {
        renderer_ = SDL_CreateRenderer(window_, -1,
                                       SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!renderer_) {
            renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED);
        }
    };

    bool software_renderer = false;
    if (prefer_opengl_renderer_) {
        const char *existing_hint = SDL_GetHint(SDL_HINT_RENDER_DRIVER);
        const bool had_user_hint = (existing_hint && existing_hint[0] != '\0');
        const std::string saved_hint = had_user_hint ? std::string(existing_hint) : std::string();
        if (!had_user_hint) {
            SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
            try_create_accelerated();
            if (!renderer_) {
                LOGW("main",
                     "OpenGL SDL renderer unavailable for GPU upscaling (%s); retrying default renderer",
                     SDL_GetError());
                SDL_SetHint(SDL_HINT_RENDER_DRIVER, saved_hint.c_str());
            }
        }
    }
    if (!renderer_) {
        try_create_accelerated();
    }
#if defined(__linux__)
    if (!renderer_ && x11_egl_auto_hinted_) {
        const char *drv = SDL_GetCurrentVideoDriver();
        if (drv && std::string_view(drv) == "x11") {
            LOGW("main",
                 "Accelerated SDL renderer failed with auto X11 EGL hint (%s); "
                 "retrying without EGL hint",
                 SDL_GetError());
            SDL_DestroyWindow(window_);
            window_ = nullptr;
            SDL_QuitSubSystem(SDL_INIT_VIDEO);
            SDL_SetHint(kSdlHintVideoX11ForceEgl, "0");
            if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
                const std::string err =
                    std::string("SDL_InitSubSystem(VIDEO) GLX fallback: ") + SDL_GetError();
                LOGE("main", "%s", err.c_str());
                return Result<void>::failure({"window.open", err});
            }
            window_ = SDL_CreateWindow("OpenXCloud", SDL_WINDOWPOS_CENTERED,
                                       SDL_WINDOWPOS_CENTERED, w, h, flags);
            if (!window_) {
                const std::string err =
                    std::string("SDL_CreateWindow (GLX fallback): ") + SDL_GetError();
                LOGE("main", "%s", err.c_str());
                return Result<void>::failure({"window.open", err});
            }
            SDL_SetWindowMinimumSize(window_, 640, 360);
            try_create_accelerated();
        }
    }
#endif
    if (!renderer_) {
        renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
        software_renderer = (renderer_ != nullptr);
    }
    if (!renderer_) {
        const std::string err = std::string("SDL_CreateRenderer: ") + SDL_GetError();
        LOGE("main", "%s", err.c_str());
        close();
        return Result<void>::failure({"window.open", err});
    }
    if (software_renderer) {
        LOGW("main", "Hardware SDL renderer unavailable; falling back to software renderer");
    }

    const bool live_fullscreen = is_fullscreen();
    SDL_DisableScreenSaver();
    SDL_RenderSetLogicalSize(renderer_, 1920, 1080);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);

    SDL_RendererInfo info{};
    SDL_GetRendererInfo(renderer_, &info);
    renderer_name_ = info.name ? info.name : "";
    const char *video_driver = SDL_GetCurrentVideoDriver();
    int out_w = 0, out_h = 0, win_w = 0, win_h = 0;
    SDL_GetRendererOutputSize(renderer_, &out_w, &out_h);
    SDL_GetWindowSize(window_, &win_w, &win_h);
    const double scale_x = win_w > 0 ? static_cast<double>(out_w) / static_cast<double>(win_w) : 1.0;
    LOGI("main", "Desktop renderer %s (video=%s), output %dx%d, window %dx%d (scale=%.2fx, fullscreen=%s)",
         info.name ? info.name : "?", video_driver ? video_driver : "?", out_w, out_h, win_w, win_h,
         scale_x, live_fullscreen ? "yes" : "no");
    return Result<void>{};
}

void DesktopWindow::close() {
    if (renderer_) SDL_DestroyRenderer(renderer_);
    renderer_ = nullptr;
    renderer_name_.clear();
    if (window_) SDL_DestroyWindow(window_);
    window_ = nullptr;
}

void DesktopWindow::set_gamepad_exclusive(bool enabled) { (void)enabled; }

void DesktopWindow::pump_events() { SDL_PumpEvents(); }

bool DesktopWindow::is_fullscreen() const {
    return window_ != nullptr && (SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
}

bool DesktopWindow::set_fullscreen(bool fullscreen) {
    if (!window_) return false;
    if (startup_fullscreen_locked_) {
        LOGI("main", "Ignoring persisted fullscreen request due to --windowed CLI override");
        return false;
    }
    const Uint32 flag = fullscreen ? static_cast<Uint32>(SDL_WINDOW_FULLSCREEN_DESKTOP) : 0u;
    if (SDL_SetWindowFullscreen(window_, flag) != 0) {
        LOGW("main", "SDL_SetWindowFullscreen(%d) failed: %s", fullscreen ? 1 : 0, SDL_GetError());
        return false;
    }
    LOGI("main", "Desktop window fullscreen=%s", is_fullscreen() ? "yes" : "no");
    return true;
}

bool DesktopWindow::toggle_fullscreen() { return set_fullscreen(!is_fullscreen()); }

void DesktopWindow::set_icon_from_rgba(const uint8_t *rgba, int width, int height) {
    if (!window_ || !rgba || width <= 0 || height <= 0) return;
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormatFrom(
        const_cast<uint8_t *>(rgba), width, height, 32, width * 4, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return;
    SDL_SetWindowIcon(window_, surf);
    SDL_FreeSurface(surf);
}

}  // namespace xs::desktop
