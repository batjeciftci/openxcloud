// Pure user settings state and policy (no file I/O, JSON or UI labels).
#pragma once

#include <string>

namespace xs {

struct SettingsState {
    static constexpr unsigned kBitrates[] = {0, 20000, 15000, 10000, 8000, 5000};  // kbit/s; 0 = Auto
    static constexpr int kAudio[] = {20, 40, 60, 80, 100};                         // ms
    static constexpr const char *kResolutions[] = {"Auto", "720p", "1080p", "1080p HQ"};
    static constexpr const char *kResolutionCodes[] = {"auto", "720p", "1080p", "1080p-hq"};
    static constexpr const char *kFps[] = {"Auto", "60 fps", "30 fps"};
    static constexpr const char *kLocales[] = {"System", "en-US", "nl-NL", "de-DE", "fr-FR", "es-ES",
                                               "it-IT", "tr-TR", "pt-PT", "pl-PL", "ru-RU"};
    static constexpr const char *kLocaleCodes[] = {"system", "en-US", "nl-NL", "de-DE", "fr-FR", "es-ES",
                                                   "it-IT", "tr-TR", "pt-PT", "pl-PL", "ru-RU"};
    static constexpr int kLocaleCount = static_cast<int>(sizeof(kLocales) / sizeof(kLocales[0]));
    static constexpr const char *kLayouts[] = {"Xbox standard", "Swap A/B", "Swap X/Y", "Swap A/B + X/Y"};
    static constexpr const char *kDeadzones[] = {"Off", "4%", "8%", "15%"};
    static constexpr int kDeadzonePct[] = {0, 4, 8, 15};
    static constexpr const char *kCodecLabels[] = {"Auto", "Compatibility", "Higher quality"};
    static constexpr const char *kCodecCodes[] = {"auto", "compat", "high"};
    static constexpr int kResolutionCount = 4;
    static constexpr int kBitrateCount = 6;
    static constexpr int kAudioCount = 5;

    int bitrate = 0;     // index into kBitrates
    int audio = 1;       // index into kAudio
    int resolution = 0;  // 0 Auto, 1 720p, 2 1080p, 3 1080p HQ (Tizen device profile)
    int fps_mode = 0;    // 0 Auto, 1 60 fps, 2 30 fps
    int locale = 0;      // index into kLocales
    int hud = 0;         // 0 off, 1 on (in-stream performance overlay)
    int layout = 0;      // index into kLayouts
    int deadzone = 1;    // index into kDeadzones
    int logs = 0;        // on-stream session log overlay
    int codec_profile = 0;  // 0 Auto, 1 Compatibility (baseline), 2 Higher quality (Main profile first)
    int prefer_ipv6 = 0;    // 0 off, 1 prefer IPv6 server candidates
    int auto_update_check = 0;  // 0 off, 1 opt-in once-per-session update check
    std::string region;     // preferred xCloud region name, empty = Auto

    void defaults() { *this = SettingsState{}; }

    int effective_fps(bool modern) const {
        if (!modern) return 30;
        return fps_mode == 2 ? 30 : 60;
    }
    bool effective_hd(bool console, bool modern) const {
        if (console && !modern) return false;
        if (resolution >= 2) return true;
        if (resolution == 1) return false;
        return modern;
    }
    bool effective_hq(bool console, bool modern) const {
        if (console && !modern) return false;
        return resolution == 3;
    }
};

}  // namespace xs
