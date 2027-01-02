// Linux Desktop WindowPort: resizable 1280x720 HiDPI window with borderless fullscreen toggle
// (auto-fullscreen on Steam Gaming Mode / --fullscreen, F11 and Alt+Enter at any time).
#pragma once

#include <SDL2/SDL.h>

#include <cstdint>
#include <string>

#include "ports/window_port.hpp"

namespace xs::desktop {

class DesktopWindow : public ports::WindowPort {
public:
    DesktopWindow() = default;
    ~DesktopWindow() override { close(); }

    DesktopWindow(const DesktopWindow &) = delete;
    DesktopWindow &operator=(const DesktopWindow &) = delete;

    Result<void> open(const ports::WindowConfig &config) override;
    void close() override;
    void set_gamepad_exclusive(bool enabled) override;
    void pump_events() override;

    bool toggle_fullscreen();
    bool set_fullscreen(bool fullscreen) override;
    bool is_fullscreen() const override;
    // Locks out set_fullscreen() during App startup when --windowed was explicitly passed on CLI.
    void set_startup_fullscreen_lock(bool locked) { startup_fullscreen_locked_ = locked; }
    // When true (Windows/macOS with persisted GPU upscaling enabled), hints OpenGL SDL renderer
    // before SDL_CreateRenderer and automatically retries the default renderer on failure.
    void set_prefer_opengl_renderer(bool prefer) { prefer_opengl_renderer_ = prefer; }
    // When true (Linux where SDL_HINT_VIDEO_X11_FORCE_EGL was auto-enabled), retries X11
    // renderer creation without the EGL hint if accelerated EGL creation fails (legacy GLX-only).
    void set_x11_egl_auto_hinted(bool auto_hinted) { x11_egl_auto_hinted_ = auto_hinted; }
    void set_icon_from_rgba(const uint8_t *rgba, int width, int height);

    SDL_Window *window() const { return window_; }
    SDL_Renderer *renderer() const { return renderer_; }
    const std::string &renderer_name() const { return renderer_name_; }

private:
    SDL_Window *window_ = nullptr;
    SDL_Renderer *renderer_ = nullptr;
    std::string renderer_name_;
    bool startup_fullscreen_locked_ = false;
    bool prefer_opengl_renderer_ = false;
    bool x11_egl_auto_hinted_ = false;
};

}  // namespace xs::desktop
