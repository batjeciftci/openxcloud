#include "adapters/storage/file/settings_store.hpp"

#include <algorithm>
#include <string>

#include <nlohmann/json.hpp>


namespace xs::storage {
namespace {

using json = nlohmann::json;

}  // namespace

void load_settings_text(const std::string &text, SettingsState &state) {
    json j = json::parse(text, nullptr, false);
    if (!j.is_object()) return;
    unsigned kbps = j.value("max_kbps", 0u);
    int ms = j.value("audio_buffer_ms", 40);
    std::string res = j.value("resolution", "auto");
    for (int i = 0; i < SettingsState::kBitrateCount; i++)
        if (SettingsState::kBitrates[i] == kbps) state.bitrate = i;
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
    state.hud = j.value("hud", false) ? 1 : 0;
    state.layout = std::clamp(j.value("controller_layout", 0), 0, 3);
    state.deadzone = std::clamp(j.value("controller_deadzone", 0), 0, 3);
    state.rumble = j.value("controller_rumble", true) ? 1 : 0;
    state.logs = j.value("logs", false) ? 1 : 0;
    std::string codec = j.value("video_codec", "auto");
    state.codec_profile = 0;
    for (int i = 0; i < 3; i++)
        if (codec == SettingsState::kCodecCodes[i]) state.codec_profile = i;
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
    state.high_contrast = read_toggle_or_int("high_contrast");
    state.text_scale = read_toggle_or_int("text_scale");
    state.prefer_ipv6 = j.value("prefer_ipv6", false) ? 1 : 0;
    state.local_coop = j.value("local_coop", false) ? 1 : 0;
    state.region = j.value("cloud_region", "");
}

std::string save_settings_text(const SettingsState &state) {
    return json{{"max_kbps", SettingsState::kBitrates[std::clamp(state.bitrate, 0, SettingsState::kBitrateCount - 1)]},
                {"audio_buffer_ms", SettingsState::kAudio[std::clamp(state.audio, 0, SettingsState::kAudioCount - 1)]},
                {"resolution", SettingsState::kResolutionCodes[std::clamp(state.resolution, 0, SettingsState::kResolutionCount - 1)]},
                {"fps", state.fps_mode == 1 ? "60" : state.fps_mode == 2 ? "30" : "auto"},
                {"locale", SettingsState::kLocaleCodes[std::clamp(state.locale, 0, SettingsState::kLocaleCount - 1)]},
                {"hud", state.hud != 0},
                {"controller_layout", state.layout},
                {"controller_deadzone", state.deadzone},
                {"controller_rumble", state.rumble != 0},
                {"logs", state.logs != 0},
                {"video_codec", SettingsState::kCodecCodes[std::clamp(state.codec_profile, 0, 2)]},
                {"ui_animations", SettingsState::kUiAnimationCodes[std::clamp(state.ui_animations, 0, SettingsState::kUiAnimationCount - 1)]},
                {"startup_sound", state.startup_sound != 0},
                {"high_contrast", std::clamp(state.high_contrast, 0, 1)},
                {"text_scale", std::clamp(state.text_scale, 0, 1)},
                {"prefer_ipv6", state.prefer_ipv6 != 0},
                {"local_coop", state.local_coop != 0},
                {"cloud_region", state.region}}
        .dump(2);
}

}  // namespace xs
