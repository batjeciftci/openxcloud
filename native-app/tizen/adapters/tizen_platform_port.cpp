#if defined(__EMSCRIPTEN__)

#include "tizen/adapters/tizen_platform_port.hpp"

#include <emscripten.h>

#include <SDL2/SDL.h>

#include "tizen/adapters/tizen_input_map.hpp"
#include "tizen/adapters/tizen_platform_info.hpp"

namespace xs::tizen {

TizenPlatformPort::TizenPlatformPort() {
    char version[64] = {0};
    EM_ASM({
        var value = (typeof window.xcGetTizenVersion === "function" && window.xcGetTizenVersion()) || "5.5";
        stringToUTF8(String(value), $0, $1);
    }, version, static_cast<int>(sizeof version));
    release_ = version;
    caps_ = parse_tizen_capabilities(release_);
}

bool TizenPlatformPort::open_url(const std::string &url) {
    if (url.empty()) return false;
    return EM_ASM_INT({
        if (!window.xcOpenUrl) return 0;
        return window.xcOpenUrl(UTF8ToString($0)) ? 1 : 0;
    }, url.c_str()) != 0;
}

UiAction TizenPlatformPort::map_key(int scancode, int keycode) const {
    const UiAction mapped = tizen::map_key(keycode);
    if (mapped != UiAction::None) return mapped;
    switch (scancode) {
        case SDL_SCANCODE_UP:
            return UiAction::Up;
        case SDL_SCANCODE_DOWN:
            return UiAction::Down;
        case SDL_SCANCODE_LEFT:
            return UiAction::Left;
        case SDL_SCANCODE_RIGHT:
            return UiAction::Right;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
            return UiAction::Confirm;
        case SDL_SCANCODE_BACKSPACE:
        case SDL_SCANCODE_ESCAPE:
        case SDL_SCANCODE_AC_BACK:
            return UiAction::Back;
        case SDL_SCANCODE_MENU:
        case SDL_SCANCODE_APPLICATION:
            return UiAction::Menu;
        default:
            return UiAction::None;
    }
}

uint16_t TizenPlatformPort::map_stream_pad_key(int scancode, int keycode) const {
    const uint16_t mapped = tizen::map_stream_pad_key(keycode);
    if (mapped != 0) return mapped;
    switch (scancode) {
        case SDL_SCANCODE_UP:
            return GamepadButton::kUp;
        case SDL_SCANCODE_DOWN:
            return GamepadButton::kDown;
        case SDL_SCANCODE_LEFT:
            return GamepadButton::kLeft;
        case SDL_SCANCODE_RIGHT:
            return GamepadButton::kRight;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
            return GamepadButton::kA;
        case SDL_SCANCODE_BACKSPACE:
        case SDL_SCANCODE_ESCAPE:
        case SDL_SCANCODE_AC_BACK:
            return GamepadButton::kB;
        case SDL_SCANCODE_MENU:
        case SDL_SCANCODE_APPLICATION:
            return GamepadButton::kMenu;
        default:
            return 0;
    }
}

bool TizenPlatformPort::is_stream_menu_key(int scancode, int keycode) const {
    (void)scancode;
    return tizen::is_stream_menu_key(keycode);
}

std::string TizenPlatformPort::system_locale() const {
    char locale[64] = {0};
    EM_ASM({
        var value = (typeof navigator !== "undefined" && navigator.language) ? navigator.language : "en-US";
        stringToUTF8(String(value), $0, $1);
    }, locale, static_cast<int>(sizeof locale));
    return locale[0] ? std::string(locale) : std::string("en-US");
}

int TizenPlatformPort::tz_offset_minutes() const {
    return EM_ASM_INT({
        return -new Date().getTimezoneOffset();
    });
}

LinkHint TizenPlatformPort::link_hint() const {
    const int hint = EM_ASM_INT({
        return (typeof window.xcLinkHint === "number") ? window.xcLinkHint : 0;
    });
    if (hint == 1) return LinkHint::Ethernet;
    if (hint == 2) return LinkHint::Wifi;
    return LinkHint::Unknown;
}

}  // namespace xs::tizen

#endif  // defined(__EMSCRIPTEN__)
