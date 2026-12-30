#include "adapters/android_input_map.hpp"

#include <cctype>
#include <string>

namespace xs::android {

UiAction map_key(int scancode, int keycode) {
    switch (scancode) {
        case kSdlScancodeUp:
            return UiAction::Up;
        case kSdlScancodeDown:
            return UiAction::Down;
        case kSdlScancodeLeft:
            return UiAction::Left;
        case kSdlScancodeRight:
            return UiAction::Right;
        case kSdlScancodeReturn:
        case kSdlScancodeKpEnter:
        case kSdlScancodeSelect:
            return UiAction::Confirm;
        case kSdlScancodeEscape:
        case kSdlScancodeBackspace:
        case kSdlScancodeAcBack:
            return UiAction::Back;
        case kSdlScancodeMenu:
        case kSdlScancodeApplication:
            return UiAction::Menu;
        case kSdlScancodePageUp:
            return UiAction::PageUp;
        case kSdlScancodePageDown:
            return UiAction::PageDown;
        default:
            break;
    }

    switch (keycode) {
        case kSdlKeyReturn:
        case kSdlKeySelect:
            return UiAction::Confirm;
        case kSdlKeyEscape:
        case kSdlKeyBackspace:
        case kSdlKeyAcBack:
            return UiAction::Back;
        case kSdlKeyMenu:
            return UiAction::Menu;
        default:
            return UiAction::None;
    }
}

uint16_t map_stream_pad_key(int scancode, int keycode) {
    switch (scancode) {
        case kSdlScancodeUp:
            return GamepadButton::kUp;
        case kSdlScancodeDown:
            return GamepadButton::kDown;
        case kSdlScancodeLeft:
            return GamepadButton::kLeft;
        case kSdlScancodeRight:
            return GamepadButton::kRight;
        case kSdlScancodeReturn:
        case kSdlScancodeKpEnter:
        case kSdlScancodeSelect:
            return GamepadButton::kA;
        case kSdlScancodeEscape:
        case kSdlScancodeBackspace:
        case kSdlScancodeAcBack:
            return GamepadButton::kB;
        case kSdlScancodeAudioPlay:
            return GamepadButton::kMenu;
        case kSdlScancodePageUp:
            return GamepadButton::kLB;
        case kSdlScancodePageDown:
            return GamepadButton::kRB;
        default:
            break;
    }

    switch (keycode) {
        case kSdlKeyReturn:
        case kSdlKeySelect:
            return GamepadButton::kA;
        case kSdlKeyEscape:
        case kSdlKeyBackspace:
        case kSdlKeyAcBack:
            return GamepadButton::kB;
        case kSdlKeyAudioPlay:
            return GamepadButton::kMenu;
        default:
            return 0;
    }
}

bool is_stream_menu_key(int scancode, int keycode) {
    if (scancode == kSdlScancodeMenu || scancode == kSdlScancodeApplication || scancode == kSdlScancodeAcHome) {
        return true;
    }
    return keycode == kSdlKeyMenu;
}

UiAction map_android_keycode(int android_keycode) {
    switch (android_keycode) {
        case kAndroidKeyDpadUp:
            return UiAction::Up;
        case kAndroidKeyDpadDown:
            return UiAction::Down;
        case kAndroidKeyDpadLeft:
            return UiAction::Left;
        case kAndroidKeyDpadRight:
            return UiAction::Right;
        case kAndroidKeyDpadCenter:
        case kAndroidKeyEnter:
        case kAndroidKeyNumpadEnter:
        case kAndroidKeyButtonA:
            return UiAction::Confirm;
        case kAndroidKeyBack:
        case kAndroidKeyEscape:
        case kAndroidKeyDel:
        case kAndroidKeyButtonB:
            return UiAction::Back;
        case kAndroidKeyMenu:
        case kAndroidKeyGuide:
        case kAndroidKeyInfo:
        case kAndroidKeyButtonMode:
            return UiAction::Menu;
        case kAndroidKeyPageUp:
        case kAndroidKeyChannelUp:
            return UiAction::PageUp;
        case kAndroidKeyPageDown:
        case kAndroidKeyChannelDown:
            return UiAction::PageDown;
        default:
            return UiAction::None;
    }
}

uint16_t map_android_stream_pad_keycode(int android_keycode) {
    switch (android_keycode) {
        case kAndroidKeyDpadUp:
            return GamepadButton::kUp;
        case kAndroidKeyDpadDown:
            return GamepadButton::kDown;
        case kAndroidKeyDpadLeft:
            return GamepadButton::kLeft;
        case kAndroidKeyDpadRight:
            return GamepadButton::kRight;
        case kAndroidKeyDpadCenter:
        case kAndroidKeyEnter:
        case kAndroidKeyNumpadEnter:
        case kAndroidKeyButtonA:
            return GamepadButton::kA;
        case kAndroidKeyBack:
        case kAndroidKeyEscape:
        case kAndroidKeyDel:
        case kAndroidKeyButtonB:
            return GamepadButton::kB;
        case kAndroidKeyButtonX:
            return GamepadButton::kX;
        case kAndroidKeyButtonY:
            return GamepadButton::kY;
        case kAndroidKeyMediaPlayPause:
        case kAndroidKeyButtonStart:
            return GamepadButton::kMenu;
        case kAndroidKeyButtonSelect:
            return GamepadButton::kView;
        case kAndroidKeyChannelUp:
        case kAndroidKeyPageUp:
            return GamepadButton::kLB;
        case kAndroidKeyChannelDown:
        case kAndroidKeyPageDown:
            return GamepadButton::kRB;
        default:
            return 0;
    }
}

bool is_android_stream_menu_keycode(int android_keycode) {
    return android_keycode == kAndroidKeyMenu || android_keycode == kAndroidKeyGuide ||
           android_keycode == kAndroidKeyInfo || android_keycode == kAndroidKeyButtonMode;
}

bool looks_playstation(std::string_view name) {
    std::string lower;
    lower.reserve(name.size());
    for (const unsigned char c : name) {
        lower.push_back(static_cast<char>(std::tolower(c)));
    }
    static const char *const kNonPlayStation[] = {"xbox", "x360", "8bitdo", "nintendo", "switch"};
    for (const char *hint : kNonPlayStation) {
        if (lower.find(hint) != std::string::npos) return false;
    }
    static const char *const kHints[] = {"dualshock", "dualsense", "playstation", "sony", "054c", "ps4", "ps5",
                                         "wireless controller"};
    for (const char *hint : kHints) {
        if (lower.find(hint) != std::string::npos) return true;
    }
    return false;
}

std::vector<const char *> android_controller_mapping_overrides() {
    // SDL2 2.30.12 SDL_gamecontrollerdb.h maps DualSense Android <= 11 Generic.kl (fffe3f80) with
    // scrambled face buttons (a:b0,b:b1,x:b2,y:b17) instead of Sony HID order (a:b1,b:b17,x:b0,y:b2),
    // and omits DualSense Edge (0x0df2) legacy Generic.kl layout. Keep Android 12+ ffff3f00 untouched.
    return {
        "050000004c050000e60c0000fffe3f80,PS5 Controller,a:b1,b:b17,back:b15,dpdown:b12,dpleft:b13,dpright:b14,"
        "dpup:b11,guide:b5,leftshoulder:b3,leftstick:b4,lefttrigger:a2,leftx:a0,lefty:a1,rightshoulder:b18,"
        "rightstick:b6,righttrigger:a3,rightx:a4,righty:a5,start:b16,x:b0,y:b2,",
        "050000004c050000f20d0000fffe3f80,DualSense Edge Wireless Controller,a:b1,b:b17,back:b15,dpdown:b12,"
        "dpleft:b13,dpright:b14,dpup:b11,guide:b5,leftshoulder:b3,leftstick:b4,lefttrigger:a2,leftx:a0,lefty:a1,"
        "rightshoulder:b18,rightstick:b6,righttrigger:a3,rightx:a4,righty:a5,start:b16,x:b0,y:b2,",
    };
}

}  // namespace xs::android
