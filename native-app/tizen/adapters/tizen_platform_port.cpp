#if defined(__EMSCRIPTEN__)

#include "tizen/adapters/tizen_platform_port.hpp"

#include <emscripten.h>

#include <SDL2/SDL.h>

#include "tizen/adapters/tizen_input_map.hpp"
#include "tizen/adapters/tizen_platform_info.hpp"

namespace xs::tizen {

static_assert(tizen::kSdlScancodeUnknown == SDL_SCANCODE_UNKNOWN);
static_assert(tizen::kSdlScancodeA == SDL_SCANCODE_A);
static_assert(tizen::kSdlScancode5 == SDL_SCANCODE_5);
static_assert(tizen::kSdlScancodeReturn == SDL_SCANCODE_RETURN);
static_assert(tizen::kSdlScancodeEscape == SDL_SCANCODE_ESCAPE);
static_assert(tizen::kSdlScancodeBackspace == SDL_SCANCODE_BACKSPACE);
static_assert(tizen::kSdlScancodeRight == SDL_SCANCODE_RIGHT);
static_assert(tizen::kSdlScancodeLeft == SDL_SCANCODE_LEFT);
static_assert(tizen::kSdlScancodeDown == SDL_SCANCODE_DOWN);
static_assert(tizen::kSdlScancodeUp == SDL_SCANCODE_UP);
static_assert(tizen::kSdlScancodeKPEnter == SDL_SCANCODE_KP_ENTER);
static_assert(tizen::kSdlScancodeApplication == SDL_SCANCODE_APPLICATION);
static_assert(tizen::kSdlScancodeMenu == SDL_SCANCODE_MENU);
static_assert(tizen::kSdlScancodeACBack == SDL_SCANCODE_AC_BACK);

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
    return tizen::map_key_with_scancode(scancode, keycode);
}

uint16_t TizenPlatformPort::map_stream_pad_key(int scancode, int keycode) const {
    return tizen::map_stream_pad_key_with_scancode(scancode, keycode);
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
