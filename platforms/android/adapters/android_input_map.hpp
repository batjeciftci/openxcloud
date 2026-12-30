// Android TV remote, keyboard and gamepad button/glyph mapping.
// Pure C++17: host-testable without SDL, JNI or Android SDK headers.
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "domain/input.hpp"

namespace xs::android {

// SDL2 physical scan codes (matching SDL_scancode.h) emitted by SDL2 Android keyboard backend.
inline constexpr int kSdlScancodeUnknown = 0;
inline constexpr int kSdlScancodeReturn = 40;
inline constexpr int kSdlScancodeEscape = 41;
inline constexpr int kSdlScancodeBackspace = 42;
inline constexpr int kSdlScancodePageUp = 75;
inline constexpr int kSdlScancodePageDown = 78;
inline constexpr int kSdlScancodeRight = 79;
inline constexpr int kSdlScancodeLeft = 80;
inline constexpr int kSdlScancodeDown = 81;
inline constexpr int kSdlScancodeUp = 82;
inline constexpr int kSdlScancodeKpEnter = 88;
inline constexpr int kSdlScancodeApplication = 101;
inline constexpr int kSdlScancodeMenu = 118;
inline constexpr int kSdlScancodeSelect = 119;  // Android KEYCODE_DPAD_CENTER
inline constexpr int kSdlScancodeAudioPlay = 261;
inline constexpr int kSdlScancodeAcHome = 269;
inline constexpr int kSdlScancodeAcBack = 270;

// SDL2 keycodes for Android navigation/media keys (matching SDL_keycode.h).
inline constexpr int kSdlKeyReturn = 13;
inline constexpr int kSdlKeyEscape = 27;
inline constexpr int kSdlKeyBackspace = 8;
inline constexpr int kSdlKeySelect = 1073741943;     // SDLK_SELECT
inline constexpr int kSdlKeyMenu = 1073741942;       // SDLK_MENU
inline constexpr int kSdlKeyAudioPlay = 1073742085;  // SDLK_AUDIOPLAY
inline constexpr int kSdlKeyAcBack = 1073742094;     // SDLK_AC_BACK

// Android KeyEvent.KEYCODE_* values for direct Java/JNI key event mapping.
inline constexpr int kAndroidKeyBack = 4;
inline constexpr int kAndroidKeyDpadUp = 19;
inline constexpr int kAndroidKeyDpadDown = 20;
inline constexpr int kAndroidKeyDpadLeft = 21;
inline constexpr int kAndroidKeyDpadRight = 22;
inline constexpr int kAndroidKeyDpadCenter = 23;
inline constexpr int kAndroidKeyEnter = 66;
inline constexpr int kAndroidKeyDel = 67;
inline constexpr int kAndroidKeyMenu = 82;
inline constexpr int kAndroidKeyMediaPlayPause = 85;
inline constexpr int kAndroidKeyPageUp = 92;
inline constexpr int kAndroidKeyPageDown = 93;
inline constexpr int kAndroidKeyButtonA = 96;
inline constexpr int kAndroidKeyButtonB = 97;
inline constexpr int kAndroidKeyButtonX = 99;
inline constexpr int kAndroidKeyButtonY = 100;
inline constexpr int kAndroidKeyButtonStart = 108;
inline constexpr int kAndroidKeyButtonSelect = 109;
inline constexpr int kAndroidKeyButtonMode = 110;
inline constexpr int kAndroidKeyEscape = 111;
inline constexpr int kAndroidKeyNumpadEnter = 160;
inline constexpr int kAndroidKeyInfo = 165;
inline constexpr int kAndroidKeyChannelUp = 166;
inline constexpr int kAndroidKeyChannelDown = 167;
inline constexpr int kAndroidKeyGuide = 172;

// Shell navigation action from SDL scancode/keycode.
UiAction map_key(int scancode, int keycode);
// Remote/keyboard button -> virtual gamepad button bit while streaming (0 = unmapped).
uint16_t map_stream_pad_key(int scancode, int keycode);
// True for remote keys that open the in-stream menu overlay.
bool is_stream_menu_key(int scancode, int keycode);

// Direct Android KeyEvent.KEYCODE_* mapping helpers.
UiAction map_android_keycode(int android_keycode);
uint16_t map_android_stream_pad_keycode(int android_keycode);
bool is_android_stream_menu_keycode(int android_keycode);

// PlayStation controller prompt glyph heuristic from controller name.
bool looks_playstation(std::string_view name);

// SDL2 GameController mapping overrides registered at AndroidGamepadPort::start().
// Fixes SDL2 2.30.12 Android <= 11 Generic.kl DualSense (and DualSense Edge) face-button
// scrambling without altering Android 12+ ffff3f00 mappings.
std::vector<const char *> android_controller_mapping_overrides();

}  // namespace xs::android
