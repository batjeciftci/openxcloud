// Android WindowPort: translucent GLES2 fullscreen SDL2 window layered over the video SurfaceView.
#pragma once

#include <SDL2/SDL.h>

#include <functional>

#include "ports/window_port.hpp"

namespace xs::android {

class AndroidWindow : public ports::WindowPort {
public:
    AndroidWindow() = default;
    ~AndroidWindow() override { close(); }

    AndroidWindow(const AndroidWindow &) = delete;
    AndroidWindow &operator=(const AndroidWindow &) = delete;

    Result<void> open(const ports::WindowConfig &config) override;
    void close() override;
    void set_gamepad_exclusive(bool enabled) override;
    void pump_events() override;

    // Notified by the shared TV shell whenever the app enters or leaves Screen::Streaming.
    void set_streaming_change_callback(std::function<void(bool)> cb);
    // Updates the SDL logical canvas size when dimensions change; returns true if updated.
    bool sync_logical_size(int logical_w, int logical_h);

    SDL_Window *window() const { return window_; }
    SDL_Renderer *renderer() const { return renderer_; }

private:
    SDL_Window *window_ = nullptr;
    SDL_Renderer *renderer_ = nullptr;
    int logical_w_ = 1920;
    int logical_h_ = 1080;
    std::function<void(bool)> streaming_cb_;
};

}  // namespace xs::android
