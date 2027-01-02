#include "settings_store.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>

#include <nlohmann/json.hpp>


namespace xs::storage {
namespace {

using json = nlohmann::json;

std::string lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

int read_hud_mode(const json &j) {
    auto it = j.find("hud");
    if (it == j.end()) return 0;
    if (it->is_boolean()) return it->get<bool>() ? 1 : 0;
    if (it->is_number_integer()) {
        if (it->is_number_unsigned()) {
            const uint64_t v = it->get<uint64_t>();
            return static_cast<int>(std::min<uint64_t>(v, SettingsState::kHudModeCount - 1));
        }
        const int64_t v = it->get<int64_t>();
        return static_cast<int>(std::clamp<int64_t>(v, 0, SettingsState::kHudModeCount - 1));
    }
    if (it->is_string()) {
        const std::string v = lower_ascii(it->get<std::string>());
        if (v == "detailed" || v == "2") return 2;
        if (v == "compact" || v == "1" || v == "on" || v == "true") return 1;
        return 0;
    }
    return 0;
}

int read_library_sort(const json &j) {
    auto it = j.find("library_sort");
    if (it == j.end()) return 0;
    if (it->is_number_integer()) {
        if (it->is_number_unsigned()) {
            const uint64_t v = it->get<uint64_t>();
            return static_cast<int>(std::min<uint64_t>(v, SettingsState::kLibrarySortCount - 1));
        }
        const int64_t v = it->get<int64_t>();
        return static_cast<int>(std::clamp<int64_t>(v, 0, SettingsState::kLibrarySortCount - 1));
    }
    if (it->is_string()) {
        const std::string v = lower_ascii(it->get<std::string>());
        for (int i = 0; i < SettingsState::kLibrarySortCount; ++i) {
            if (v == SettingsState::kLibrarySortCodes[i]) return i;
        }
    }
    return 0;
}

int read_text_scale(const json &j) {
    auto it = j.find("text_scale");
    if (it == j.end()) return 0;
    if (it->is_boolean()) return it->get<bool>() ? 1 : 0;
    if (it->is_number_integer()) {
        if (it->is_number_unsigned()) {
            const uint64_t v = it->get<uint64_t>();
            return static_cast<int>(std::min<uint64_t>(v, SettingsState::kTextScaleCount - 1));
        }
        const int64_t v = it->get<int64_t>();
        return static_cast<int>(std::clamp<int64_t>(v, 0, SettingsState::kTextScaleCount - 1));
    }
    if (it->is_string()) {
        const std::string v = lower_ascii(it->get<std::string>());
        if (v == "extra_large" || v == "extra large" || v == "2") return 2;
        if (v == "large" || v == "1" || v == "on" || v == "true") return 1;
        return 0;
    }
    return 0;
}

int read_ui_scale(const json &j) {
    auto it = j.find("ui_scale");
    if (it == j.end()) return 0;
    if (it->is_string()) {
        std::string v = lower_ascii(it->get<std::string>());
        if (!v.empty() && v.back() == '%') v.pop_back();
        if (v == "0") return 0;
        for (int i = 0; i < SettingsState::kUiScaleCount; ++i) {
            if (v == SettingsState::kUiScaleCodes[i]) return i;
        }
        return 0;
    }
    if (it->is_number_integer()) {
        if (it->is_number_unsigned()) {
            const uint64_t v = it->get<uint64_t>();
            if (v == 0) return 0;
            for (int i = 1; i < SettingsState::kUiScaleCount; ++i) {
                if (v == static_cast<uint64_t>(SettingsState::kUiScalePct[i])) return i;
            }
            return 0;
        }
        const int64_t v = it->get<int64_t>();
        if (v <= 0) return 0;
        for (int i = 1; i < SettingsState::kUiScaleCount; ++i) {
            if (v == SettingsState::kUiScalePct[i]) return i;
        }
        return 0;
    }
    return 0;
}

std::string normalize_region_bypass(const std::string &code) {
    for (int i = 0; i < SettingsState::kRegionBypassCount; i++)
        if (code == SettingsState::kRegionBypassCodes[i]) return code;
    return "off";
}

int read_aspect_ratio(const json &j) {
    auto it = j.find("aspect_ratio");
    if (it == j.end()) return 0;
    if (it->is_number_integer()) {
        if (it->is_number_unsigned()) {
            const uint64_t v = it->get<uint64_t>();
            return static_cast<int>(std::min<uint64_t>(v, SettingsState::kAspectRatioCount - 1));
        }
        const int64_t v = it->get<int64_t>();
        return static_cast<int>(std::clamp<int64_t>(v, 0, SettingsState::kAspectRatioCount - 1));
    }
    if (it->is_string()) {
        const std::string v = lower_ascii(it->get<std::string>());
        if (v == "stretch" || v == "1") return 1;
        if (v == "fit" || v == "0") return 0;
    }
    return 0;
}

int read_adaptive_bitrate(const json &j) {
    auto it = j.find("adaptive_bitrate");
    if (it == j.end()) return 0;
    if (it->is_number_integer()) {
        if (it->is_number_unsigned()) {
            const uint64_t v = it->get<uint64_t>();
            return static_cast<int>(std::min<uint64_t>(v, SettingsState::kAdaptiveBitrateCount - 1));
        }
        const int64_t v = it->get<int64_t>();
        return static_cast<int>(std::clamp<int64_t>(v, 0, SettingsState::kAdaptiveBitrateCount - 1));
    }
    if (it->is_string()) {
        const std::string v = lower_ascii(it->get<std::string>());
        if (v == "performance" || v == "low_latency" || v == "low latency" || v == "1") return 1;
        if (v == "quality" || v == "fixed" || v == "2") return 2;
        if (v == "balanced" || v == "auto" || v == "0") return 0;
    }
    return 0;
}

int read_display_mode(const json &j) {
    auto it = j.find("display_mode");
    if (it == j.end()) return 0;
    if (it->is_boolean()) return it->get<bool>() ? 1 : 0;
    if (it->is_number_integer()) {
        if (it->is_number_unsigned()) {
            const uint64_t v = it->get<uint64_t>();
            return static_cast<int>(std::min<uint64_t>(v, SettingsState::kDisplayModeCount - 1));
        }
        const int64_t v = it->get<int64_t>();
        return static_cast<int>(std::clamp<int64_t>(v, 0, SettingsState::kDisplayModeCount - 1));
    }
    if (it->is_string()) {
        const std::string v = lower_ascii(it->get<std::string>());
        if (v == "fullscreen" || v == "1" || v == "true") return 1;
        if (v == "windowed" || v == "0" || v == "false") return 0;
    }
    return 0;
}

int read_video_upscaling(const json &j) {
    auto it = j.find("video_upscaling");
    if (it == j.end()) return 0;
    if (it->is_number_integer()) {
        if (it->is_number_unsigned()) {
            const uint64_t v = it->get<uint64_t>();
            return v < static_cast<uint64_t>(SettingsState::kVideoUpscalingCount)
                       ? static_cast<int>(v)
                       : 0;
        }
        const int64_t v = it->get<int64_t>();
        return (v >= 0 && v < SettingsState::kVideoUpscalingCount) ? static_cast<int>(v) : 0;
    }
    if (it->is_string()) {
        const std::string v = lower_ascii(it->get<std::string>());
        for (int i = 0; i < SettingsState::kVideoUpscalingCount; ++i) {
            if (v == SettingsState::kVideoUpscalingCodes[i]) return i;
        }
        if (v == "0") return 0;
        if (v == "1" || v == "sharpen") return 1;
        if (v == "2" || v == "fsr") return 2;
    }
    return 0;
}

int read_video_sharpness(const json &j) {
    constexpr int kDefaultIdx = 2;  // 50%
    auto it = j.find("video_sharpness");
    if (it == j.end()) return kDefaultIdx;
    if (it->is_string()) {
        std::string v = lower_ascii(it->get<std::string>());
        if (!v.empty() && v.back() == '%') v.pop_back();
        for (int i = 0; i < SettingsState::kVideoSharpnessCount; ++i) {
            if (v == SettingsState::kVideoSharpnessCodes[i]) return i;
        }
        return kDefaultIdx;
    }
    if (it->is_number_integer()) {
        if (it->is_number_unsigned()) {
            const uint64_t v = it->get<uint64_t>();
            for (int i = 0; i < SettingsState::kVideoSharpnessCount; ++i) {
                if (v == static_cast<uint64_t>(SettingsState::kVideoSharpnessPct[i])) return i;
            }
            return kDefaultIdx;
        }
        const int64_t v = it->get<int64_t>();
        for (int i = 0; i < SettingsState::kVideoSharpnessCount; ++i) {
            if (v == SettingsState::kVideoSharpnessPct[i]) return i;
        }
        return kDefaultIdx;
    }
    return kDefaultIdx;
}

int read_rumble_intensity(const json &j) {
    auto it = j.find("rumble_intensity");
    if (it == j.end()) it = j.find("rumble");
    if (it == j.end()) it = j.find("controller_rumble");
    if (it == j.end()) return SettingsState::kRumbleCount - 1;  // default Full (3)
    if (it->is_boolean()) return it->get<bool>() ? (SettingsState::kRumbleCount - 1) : 0;
    if (it->is_number_integer()) {
        if (it->is_number_unsigned()) {
            const uint64_t v = it->get<uint64_t>();
            return static_cast<int>(std::min<uint64_t>(v, SettingsState::kRumbleCount - 1));
        }
        const int64_t v = it->get<int64_t>();
        return static_cast<int>(std::clamp<int64_t>(v, 0, SettingsState::kRumbleCount - 1));
    }
    if (it->is_string()) {
        std::string v = lower_ascii(it->get<std::string>());
        if (!v.empty() && v.back() == '%') v.pop_back();
        if (v == "off" || v == "false" || v == "0") return 0;
        if (v == "low" || v == "1" || v == "40") return 1;
        if (v == "medium" || v == "med" || v == "2" || v == "70") return 2;
        if (v == "full" || v == "high" || v == "on" || v == "true" || v == "3" || v == "100") return 3;
    }
    return SettingsState::kRumbleCount - 1;
}

int read_trigger_sensitivity(const json &j) {
    auto it = j.find("trigger_sensitivity");
    if (it == j.end()) return 0;
    if (it->is_boolean()) return it->get<bool>() ? 1 : 0;
    if (it->is_number_integer()) {
        if (it->is_number_unsigned()) {
            const uint64_t v = it->get<uint64_t>();
            return static_cast<int>(std::min<uint64_t>(v, SettingsState::kTriggerSensitivityCount - 1));
        }
        const int64_t v = it->get<int64_t>();
        return static_cast<int>(std::clamp<int64_t>(v, 0, SettingsState::kTriggerSensitivityCount - 1));
    }
    if (it->is_string()) {
        const std::string v = lower_ascii(it->get<std::string>());
        if (v == "hair" || v == "hair_trigger" || v == "hair trigger" || v == "1" || v == "true") return 1;
        if (v == "standard" || v == "0" || v == "false") return 0;
    }
    return 0;
}

}  // namespace

void load_settings_text(const std::string &text, SettingsState &state) {
    json j = json::parse(text, nullptr, false);
    if (!j.is_object()) return;
    unsigned kbps = j.value("max_kbps", 0u);
    int ms = j.value("audio_buffer_ms", 40);
    std::string res = j.value("resolution", "auto");
    state.bitrate = 0;
    for (int i = 0; i < SettingsState::kBitrateCount; i++)
        if (SettingsState::kBitrates[i] == kbps) state.bitrate = i;
    state.adaptive_bitrate = read_adaptive_bitrate(j);
    for (int i = 0; i < SettingsState::kAudioCount; i++)
        if (SettingsState::kAudio[i] == ms) state.audio = i;
    state.resolution = 0;
    for (int i = 0; i < SettingsState::kResolutionCount; i++)
        if (res == SettingsState::kResolutionCodes[i]) state.resolution = i;
    std::string fps = j.value("fps", "auto");
    state.fps_mode = fps == "60" ? 1 : fps == "30" ? 2 : 0;
    std::string loc = j.value("locale", "system");
    state.locale = 0;
    for (int i = 0; i < SettingsState::kLocaleCount; i++)
        if (loc == SettingsState::kLocaleCodes[i]) state.locale = i;
    if (auto it = j.find("ui_locale"); it != j.end() && it->is_string()) {
        const std::string ui_loc = it->get<std::string>();
        state.ui_locale = 0;
        for (int i = 0; i < SettingsState::kUiLocaleCount; i++)
            if (ui_loc == SettingsState::kUiLocaleCodes[i]) state.ui_locale = i;
    } else {
        // Legacy migration: settings.json without ui_locale inherits the previous locale.
        state.ui_locale = 0;
        if (state.locale != 0) {
            const std::string legacy_code = SettingsState::kLocaleCodes[state.locale];
            for (int i = 1; i < SettingsState::kUiLocaleCount; i++)
                if (legacy_code == SettingsState::kUiLocaleCodes[i]) state.ui_locale = i;
        }
    }
    state.hud = read_hud_mode(j);
    state.layout = std::clamp(j.value("controller_layout", 0), 0, 3);
    state.deadzone = std::clamp(j.value("controller_deadzone", 0), 0, 3);
    state.set_rumble_level(read_rumble_intensity(j));
    state.trigger_sensitivity = read_trigger_sensitivity(j);
    state.logs = j.value("logs", false) ? 1 : 0;
    std::string codec = j.value("video_codec", "auto");
    state.codec_profile = 0;
    for (int i = 0; i < 3; i++)
        if (codec == SettingsState::kCodecCodes[i]) state.codec_profile = i;
    state.aspect_ratio = read_aspect_ratio(j);
    state.display_mode = read_display_mode(j);
    state.video_upscaling = read_video_upscaling(j);
    state.video_sharpness = read_video_sharpness(j);
    std::string anim = j.value("ui_animations", "auto");
    state.ui_animations = 0;
    for (int i = 0; i < SettingsState::kUiAnimationCount; i++)
        if (anim == SettingsState::kUiAnimationCodes[i]) state.ui_animations = i;
    state.startup_sound = j.value("startup_sound", true) ? 1 : 0;
    auto read_toggle_or_int = [&](const char *key) -> int {
        auto it = j.find(key);
        if (it == j.end()) return 0;
        if (it->is_boolean()) return it->get<bool>() ? 1 : 0;
        if (it->is_number_integer()) return std::clamp(it->get<int>(), 0, 1);
        return 0;
    };
    auto read_companion_receiver = [&]() -> int {
        auto it = j.find("companion_receiver");
        if (it == j.end()) return -1;  // unset: auto-On on receiver-capable TVs, Off elsewhere
        if (it->is_boolean()) return it->get<bool>() ? 1 : 0;
        if (it->is_number_integer()) return std::clamp(it->get<int>(), 0, 1);
        return -1;
    };
    state.high_contrast = read_toggle_or_int("high_contrast");
    state.text_scale = read_text_scale(j);
    state.ui_scale = read_ui_scale(j);
    state.prefer_ipv6 = j.value("prefer_ipv6", false) ? 1 : 0;
    state.local_coop = j.value("local_coop", false) ? 1 : 0;
    state.companion_receiver = read_companion_receiver();
    state.library_sort = read_library_sort(j);
    state.region = j.value("cloud_region", "");
    std::string bypass = "off";
    if (auto it = j.find("region_bypass"); it != j.end() && it->is_string())
        bypass = it->get<std::string>();
    state.region_bypass = normalize_region_bypass(bypass);
    state.cast_app_id.clear();
    if (auto it = j.find("cast_app_id"); it != j.end() && it->is_string()) {
        const std::string candidate = it->get<std::string>();
        if (cast::is_valid_cast_app_id(candidate)) {
            state.cast_app_id = candidate;
        }
    }
    state.experimental_google_cast = (read_toggle_or_int("experimental_google_cast") != 0);
}

std::string save_settings_text(const SettingsState &state) {
    json out{{"max_kbps", SettingsState::kBitrates[std::clamp(state.bitrate, 0, SettingsState::kBitrateCount - 1)]},
             {"adaptive_bitrate",
              SettingsState::kAdaptiveBitrateCodes[std::clamp(state.adaptive_bitrate, 0,
                                                              SettingsState::kAdaptiveBitrateCount - 1)]},
             {"audio_buffer_ms", SettingsState::kAudio[std::clamp(state.audio, 0, SettingsState::kAudioCount - 1)]},
             {"resolution", SettingsState::kResolutionCodes[std::clamp(state.resolution, 0, SettingsState::kResolutionCount - 1)]},
             {"fps", state.fps_mode == 1 ? "60" : state.fps_mode == 2 ? "30" : "auto"},
             {"locale", SettingsState::kLocaleCodes[std::clamp(state.locale, 0, SettingsState::kLocaleCount - 1)]},
             {"ui_locale", SettingsState::kUiLocaleCodes[std::clamp(state.ui_locale, 0, SettingsState::kUiLocaleCount - 1)]},
             {"hud", SettingsState::kHudModeCodes[std::clamp(state.hud, 0, SettingsState::kHudModeCount - 1)]},
             {"controller_layout", state.layout},
             {"controller_deadzone", state.deadzone},
             {"controller_rumble", state.effective_rumble_level() != 0},
             {"rumble_intensity", SettingsState::kRumbleCodes[state.effective_rumble_level()]},
             {"trigger_sensitivity",
              SettingsState::kTriggerSensitivityCodes[std::clamp(state.trigger_sensitivity, 0,
                                                                 SettingsState::kTriggerSensitivityCount - 1)]},
             {"logs", state.logs != 0},
             {"video_codec", SettingsState::kCodecCodes[std::clamp(state.codec_profile, 0, 2)]},
             {"aspect_ratio", SettingsState::kAspectRatioCodes[std::clamp(state.aspect_ratio, 0, SettingsState::kAspectRatioCount - 1)]},
             {"display_mode", SettingsState::kDisplayModeCodes[std::clamp(state.display_mode, 0, SettingsState::kDisplayModeCount - 1)]},
             {"video_upscaling", SettingsState::kVideoUpscalingCodes[state.effective_video_upscaling()]},
             {"video_sharpness", SettingsState::kVideoSharpnessCodes[state.effective_video_sharpness_index()]},
             {"ui_animations", SettingsState::kUiAnimationCodes[std::clamp(state.ui_animations, 0, SettingsState::kUiAnimationCount - 1)]},
             {"startup_sound", state.startup_sound != 0},
             {"high_contrast", std::clamp(state.high_contrast, 0, 1)},
             {"text_scale", std::clamp(state.text_scale, 0, SettingsState::kTextScaleCount - 1)},
             {"ui_scale", SettingsState::kUiScaleCodes[std::clamp(state.ui_scale, 0, SettingsState::kUiScaleCount - 1)]},
             {"prefer_ipv6", state.prefer_ipv6 != 0},
             {"local_coop", state.local_coop != 0},
             {"library_sort", SettingsState::kLibrarySortCodes[std::clamp(state.library_sort, 0, SettingsState::kLibrarySortCount - 1)]},
             {"cloud_region", state.region},
             {"region_bypass", normalize_region_bypass(state.region_bypass)}};
    if (state.companion_receiver >= 0) {
        out["companion_receiver"] = (state.companion_receiver != 0);
    }
    if (cast::is_valid_cast_app_id(state.cast_app_id)) {
        out["cast_app_id"] = state.cast_app_id;
    }
    if (state.experimental_google_cast) {
        out["experimental_google_cast"] = true;
    }
    return out.dump(2);
}

}  // namespace xs
