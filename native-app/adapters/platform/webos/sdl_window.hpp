// webOS SDL window adapter: owns the fullscreen window/renderer and the cloudgame_active hint.
#pragma once

#include <SDL2/SDL.h>

#include "core/ports/window_port.hpp"

namespace xs {

class SdlWindow : public ports::WindowPort {
public:
    ~SdlWindow() override { close(); }

    Result<void> open(const ports::WindowConfig &config) override;
    void close() override;
    void set_gamepad_exclusive(bool enabled) override;
    void pump_events() override {}

    SDL_Window *window() const { return window_; }
    SDL_Renderer *renderer() const { return renderer_; }

private:
    SDL_Window *window_ = nullptr;
    SDL_Renderer *renderer_ = nullptr;
};

}  // namespace xs
