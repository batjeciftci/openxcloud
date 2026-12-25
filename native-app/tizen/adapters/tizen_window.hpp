// Tizen SDL2 Emscripten window adapter: owns the canvas SDL window/renderer and Tizen keys.
#pragma once

#if defined(__EMSCRIPTEN__)

#include <SDL2/SDL.h>

#include "core/ports/window_port.hpp"

namespace xs::tizen {

class TizenWindow : public ports::WindowPort {
public:
    explicit TizenWindow(bool exclusive_gamepad_hint) : exclusive_gamepad_hint_(exclusive_gamepad_hint) {}
    ~TizenWindow() override { close(); }

    Result<void> open(const ports::WindowConfig &config) override;
    void close() override;
    void set_gamepad_exclusive(bool enabled) override;
    void pump_events() override;

    SDL_Window *window() const { return window_; }
    SDL_Renderer *renderer() const { return renderer_; }

private:
    bool exclusive_gamepad_hint_ = false;
    SDL_Window *window_ = nullptr;
    SDL_Renderer *renderer_ = nullptr;
};

}  // namespace xs::tizen

#endif  // defined(__EMSCRIPTEN__)
