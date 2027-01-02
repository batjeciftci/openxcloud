// Pure user settings state and policy (no file I/O, JSON or UI labels).
#pragma once

#include <string>

#include "domain/feature_flags.hpp"
#include "domain/google_cast.hpp"

namespace xs {

struct SettingsState {
    static constexpr unsigned kBitrates[] = {0, 30000, 25000, 20000, 15000, 10000, 8000, 5000, 3000, 2000, 1000};  // kbit/s; 0 = Auto
    static constexpr int kAudio[] = {20, 40, 60, 80, 100};                         // ms
    static constexpr const char *kResolutions[] = {"Auto", "720p", "1080p", "1080p HQ", "1440p"};
    static constexpr const char *kResolutionCodes[] = {"auto", "720p", "1080p", "1080p-hq", "1440p"};
    static constexpr const char *kFps[] = {"Auto", "60 fps", "30 fps"};
    static constexpr const char *kLocales[] = {"System", "en-US", "nl-NL", "de-DE", "fr-FR", "es-ES",
                                               "it-IT", "tr-TR", "pt-PT", "pl-PL", "ru-RU"};
    static constexpr const char *kLocaleCodes[] = {"system", "en-US", "nl-NL", "de-DE", "fr-FR", "es-ES",
                                                   "it-IT", "tr-TR", "pt-PT", "pl-PL", "ru-RU"};
    static constexpr int kLocaleCount = static_cast<int>(sizeof(kLocales) / sizeof(kLocales[0]));
    static constexpr const char *kUiLocales[] = {
        "Auto", "English", "Nederlands", "Deutsch", "Français", "Español",
        "Italiano", "Türkçe", "Português", "Polski", "Русский"};
    static constexpr const char *kUiLocaleCodes[] = {
        "auto", "en-US", "nl-NL", "de-DE", "fr-FR", "es-ES",
        "it-IT", "tr-TR", "pt-PT", "pl-PL", "ru-RU"};
    static constexpr int kUiLocaleCount = static_cast<int>(sizeof(kUiLocales) / sizeof(kUiLocales[0]));
    static constexpr const char *kLayouts[] = {"Xbox standard", "Swap A/B", "Swap X/Y", "Swap A/B + X/Y"};
    static constexpr const char *kDeadzones[] = {"Off", "4%", "8%", "15%"};
    static constexpr int kDeadzonePct[] = {0, 4, 8, 15};
    static constexpr const char *kRumbleLabels[] = {"Off", "Low", "Medium", "Full"};
    static constexpr const char *kRumbleCodes[] = {"off", "low", "medium", "full"};
    static constexpr int kRumblePct[] = {0, 40, 70, 100};
    static constexpr int kRumbleCount = 4;
    static constexpr const char *kTriggerSensitivities[] = {"Standard", "Hair trigger"};
    static constexpr const char *kTriggerSensitivityCodes[] = {"standard", "hair"};
    static constexpr int kTriggerSensitivityCount = 2;
    static constexpr const char *kCodecLabels[] = {"Auto", "Compatibility", "Higher quality"};
    static constexpr const char *kCodecCodes[] = {"auto", "compat", "high"};
    static constexpr const char *kAspectRatios[] = {"Fit (16:9)", "Stretch"};
    static constexpr const char *kAspectRatioCodes[] = {"fit", "stretch"};
    static constexpr int kAspectRatioCount = 2;
    static constexpr const char *kDisplayModes[] = {"Windowed", "Fullscreen"};
    static constexpr const char *kDisplayModeCodes[] = {"windowed", "fullscreen"};
    static constexpr int kDisplayModeCount = 2;
    static constexpr const char *kVideoUpscalingLabels[] = {"Off", "Sharpen (RCAS)", "FSR 1.0"};
    static constexpr const char *kVideoUpscalingCodes[] = {"off", "rcas", "fsr1"};
    static constexpr int kVideoUpscalingCount = 3;
    static constexpr const char *kVideoSharpnessLabels[] = {"0%", "25%", "50%", "75%", "100%"};
    static constexpr const char *kVideoSharpnessCodes[] = {"0", "25", "50", "75", "100"};
    static constexpr int kVideoSharpnessPct[] = {0, 25, 50, 75, 100};
    static constexpr int kVideoSharpnessCount = 5;
    static constexpr const char *kUiAnimationCodes[] = {"auto", "smooth", "reduced", "minimal"};
    static constexpr const char *kTextScales[] = {"Normal", "Large", "Extra large"};
    static constexpr const char *kUiScaleLabels[] = {"Auto", "85%", "100%", "115%", "130%"};
    static constexpr const char *kUiScaleCodes[] = {"auto", "85", "100", "115", "130"};
    static constexpr int kUiScalePct[] = {0, 85, 100, 115, 130};
    static constexpr int kUiScaleCount = 5;
    static constexpr const char *kHudModes[] = {"Off", "Compact", "Detailed"};
    static constexpr const char *kHudModeCodes[] = {"off", "compact", "detailed"};
    static constexpr int kHudModeCount = 3;
    static constexpr const char *kLibrarySortCodes[] = {"default", "alphabetical", "recently_added",
                                                        "favorites_first", "owned_first"};
    static constexpr int kLibrarySortCount = 5;
    static constexpr const char *kRegionBypassLabels[] = {"Off", "Brazil", "Japan", "Korea", "Poland", "United States"};
    static constexpr const char *kRegionBypassCodes[] = {"off", "br", "jp", "kr", "pl", "us"};
    static constexpr const char *kAdaptiveBitrateLabels[] = {"Balanced (Auto)", "Performance", "Quality (Fixed)"};
    static constexpr const char *kAdaptiveBitrateCodes[] = {"balanced", "performance", "quality"};
    static constexpr int kAdaptiveBitrateCount = 3;
    static constexpr int kResolutionCount = 5;
    static constexpr int kBitrateCount = static_cast<int>(sizeof(kBitrates) / sizeof(kBitrates[0]));
    static constexpr int kAudioCount = 5;
    static constexpr int kUiAnimationCount = 4;
    static constexpr int kTextScaleCount = 3;
    static constexpr int kRegionBypassCount = 6;

    int bitrate = 0;     // index into kBitrates
    int adaptive_bitrate = 0;  // 0 Balanced (Auto), 1 Performance, 2 Quality (Fixed)
    int audio = 1;       // index into kAudio
    int resolution = 0;  // 0 Auto, 1 720p, 2 1080p, 3 1080p HQ (Tizen), 4 1440p (modern TV only)
    int fps_mode = 0;    // 0 Auto, 1 60 fps, 2 30 fps
    int locale = 0;      // index into kLocales (stream language hint)
    int ui_locale = 0;   // index into kUiLocales (app UI language; 0 = Auto/system)
    int hud = 0;         // 0 off, 1 compact, 2 detailed (in-stream performance overlay)
    int layout = 0;      // index into kLayouts
    int deadzone = 0;    // index into kDeadzones (Off matches official raw axes)
    int rumble = 1;      // 0 off, 1 on (backwards-compatible boolean mirror of rumble_intensity)
    int rumble_intensity = 3;  // 0 Off, 1 Low (40%), 2 Medium (70%), 3 Full (100%)
    int trigger_sensitivity = 0;  // 0 Standard, 1 Hair trigger
    int logs = 0;        // on-stream session log overlay
    int codec_profile = 0;  // 0 Auto, 1 Compatibility (baseline), 2 Higher quality (High/Main first)
    int aspect_ratio = 0;   // 0 Fit (16:9), 1 Stretch
    int display_mode = 0;   // 0 Windowed, 1 Fullscreen (desktop only)
    int video_upscaling = 0;  // 0 Off, 1 Sharpen (RCAS), 2 FSR 1.0
    int video_sharpness = 2;  // index 0..4 into kVideoSharpnessPct (default 50%)
    int ui_animations = 0;  // 0 Auto, 1 Full (smooth), 2 Reduced, 3 Minimal
    int startup_sound = 1;  // 0 off, 1 on (procedural boot chime during BootIntro)
    int high_contrast = 0;  // 0 off, 1 stronger borders, muted text and focus rings
    int text_scale = 0;     // 0 normal, 1 large (1.14x), 2 extra large (1.28x) UI text scale
    int ui_scale = 0;       // 0 Auto (100%), 1 85%, 2 100%, 3 115%, 4 130% logical UI scale
    int prefer_ipv6 = 0;    // 0 off, 1 prefer IPv6 server candidates
    int local_coop = 0;     // 0 off: V2 aggregates all pads on slot 0; 1 on: legacy per-controller slots
    int companion_receiver = -1;  // -1 unset (default On on receiver-capable TVs), 0 explicit off, 1 explicit on
    int library_sort = 0;   // 0 Default, 1 A-Z, 2 Recently added, 3 Favorites first, 4 Owned first
    std::string region;     // preferred xCloud region name, empty = Auto
    std::string region_bypass = "off";  // stable code into kRegionBypassCodes
    std::string cast_app_id;            // optional Google Cast Custom Receiver App ID (8 uppercase hex chars)
    bool experimental_google_cast = default_feature_flags().google_cast;

    void defaults() { *this = SettingsState{}; }

    FeatureFlags feature_flags() const {
        FeatureFlags flags = default_feature_flags();
        flags.google_cast = experimental_google_cast;
        return flags;
    }

    bool effective_companion_receiver(bool supports_receiver) const {
        return supports_receiver && (companion_receiver != 0);
    }

    bool resolve_motion_fluid(bool modern_decoder) const {
        if (ui_animations == 1) return true;
        if (ui_animations == 2 || ui_animations == 3) return false;
        return modern_decoder;
    }

    int effective_ui_scale_pct() const {
        const int idx = (ui_scale < 0 || ui_scale >= kUiScaleCount) ? 0 : ui_scale;
        return kUiScalePct[idx];
    }

    int effective_audio_target_ms() const {
        const int idx = (audio < 0 || audio >= kAudioCount) ? 1 : audio;
        return kAudio[idx];
    }

    int effective_video_upscaling() const {
        return (video_upscaling < 0 || video_upscaling >= kVideoUpscalingCount) ? 0 : video_upscaling;
    }

    int effective_video_sharpness_index() const {
        return (video_sharpness < 0 || video_sharpness >= kVideoSharpnessCount) ? 2 : video_sharpness;
    }

    int effective_video_sharpness_pct() const {
        return kVideoSharpnessPct[effective_video_sharpness_index()];
    }

    int effective_rumble_level() const {
        if (rumble == 0) return 0;
        return (rumble_intensity < 0 || rumble_intensity >= kRumbleCount) ? (kRumbleCount - 1)
                                                                          : rumble_intensity;
    }

    int effective_rumble_pct() const {
        return kRumblePct[effective_rumble_level()];
    }

    void set_rumble_level(int level) {
        const int clamped = (level < 0) ? 0 : (level >= kRumbleCount ? (kRumbleCount - 1) : level);
        rumble_intensity = clamped;
        rumble = clamped > 0 ? 1 : 0;
    }

    int effective_fps(bool modern) const {
        if (!modern) return 30;
        return fps_mode == 2 ? 30 : 60;
    }
    int effective_resolution(bool modern, bool supports_1440p = true) const {
        if (resolution == 4) return (modern && supports_1440p) ? 4 : 2;
        return resolution < 0 || resolution >= kResolutionCount ? 0 : resolution;
    }
    bool effective_hd(bool console, bool modern) const {
        if (console && !modern) return false;
        const int r = effective_resolution(modern);
        if (r >= 2) return true;
        if (r == 1) return false;
        return modern;
    }
    bool effective_hq(bool console, bool modern) const {
        if (console && !modern) return false;
        return resolution == 3;
    }
    bool effective_1440p(bool modern, bool supports_1440p = true) const {
        return resolution == 4 && modern && supports_1440p;
    }
    const char *resolution_alias() const {
        switch (resolution) {
            case 4: return "1440";
            case 3: return "1080HQ";
            case 2: return "1080";
            case 1: return "720";
            default: return "Auto";
        }
    }
    int cycle_resolution(int dir, bool modern, bool supports_1440p = true) const {
        const bool allow_1440p = modern && supports_1440p;
        const int count = allow_1440p ? kResolutionCount : kResolutionCount - 1;
        int cur = (!allow_1440p && resolution >= 4) ? 2 : resolution;
        if (cur < 0 || cur >= count) cur = 0;
        return (cur + dir + count) % count;
    }
};

}  // namespace xs
