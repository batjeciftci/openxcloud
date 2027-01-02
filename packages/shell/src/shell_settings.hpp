// Persisted user settings and Settings screen row projection (zero SDL dependencies).
#pragma once

#include <algorithm>
#include <string>
#include <vector>

#include "application/settings.hpp"
#include "i18n.hpp"
#include "ports/log_port.hpp"
#include "ports/storage_port.hpp"
#include "setting_row.hpp"
#include "settings_store.hpp"

namespace xs::tv::app_detail {

// User settings, saved as conf/settings.json.
struct Settings : SettingsState {
    void load(ports::StoragePort &store) {
        auto loaded = store.load("settings.json");
        if (loaded && loaded->has_value()) storage::load_settings_text(**loaded, *this);
    }
    void save(ports::StoragePort &store) const {
        auto saved = store.save("settings.json", storage::save_settings_text(*this));
        if (!saved) LOGW("main", "Settings save failed: %s", saved.error().message_key.c_str());
    }
    std::string fps_label(bool modern) const {
        if (fps_mode == 1) return "60 fps";
        if (fps_mode == 2) return "30 fps";
        return std::string(i18n::tr("Auto")) + (modern ? " (60 fps)" : " (30 fps)");
    }
    std::string resolution_label(bool modern, bool supports_1440p = true) const {
        if (resolution == 0) return std::string(i18n::tr("Auto")) + (modern ? " (1080p)" : " (720p)");
        if (resolution == 3) return i18n::tr("1080p HQ");
        if (resolution == 4) return (modern && supports_1440p) ? i18n::tr("1440p") : i18n::tr("1080p");
        return kResolutions[std::clamp(resolution, 1, 2)];
    }
    std::string ui_animations_label(bool fluid_motion) const {
        if (ui_animations == 1) return i18n::tr("Full");
        if (ui_animations == 2) return i18n::tr("Reduced");
        if (ui_animations == 3) return i18n::tr("Minimal");
        return std::string(i18n::tr("Auto")) + " (" +
               std::string(i18n::tr(fluid_motion ? "Full" : "Reduced")) + ")";
    }
    std::vector<screens::SettingRow> rows(bool modern, bool bluetooth_pairing,
                                          const std::string &current_region = "",
                                          const std::vector<std::string> &regions = {},
                                          const std::string &current_version = {},
                                          bool supports_fluid_motion = true,
                                          bool supports_companion_receiver = false,
                                          bool supports_companion_sender = false,
                                          int companion_paired_count = 0,
                                          bool supports_external_display_settings = false,
                                          bool supports_google_cast = false,
                                          bool supports_1440p = true,
                                          bool supports_display_mode = false,
                                          bool supports_video_upscaling = false) const {
        std::string b = kBitrates[bitrate] ? std::to_string(kBitrates[bitrate] / 1000) + " Mbit/s"
                                           : std::string(i18n::tr("Auto"));
        std::string region_value = i18n::tr("Auto");
        if (!region.empty()) region_value = region;
        else if (!current_region.empty()) region_value += " (" + current_region + ")";
        const int clamped_hud = std::clamp(hud, 0, kHudModeCount - 1);
        const int clamped_abr = std::clamp(adaptive_bitrate, 0, kAdaptiveBitrateCount - 1);
        std::string bypass_value = i18n::tr("Off");
        for (int i = 0; i < kRegionBypassCount; i++)
            if (region_bypass == kRegionBypassCodes[i]) bypass_value = i18n::tr(kRegionBypassLabels[i]);
        const bool allow_1440p = modern && supports_1440p;
        std::vector<screens::SettingRow> out = {
            {"Video quality", resolution_label(modern, supports_1440p),
             "Auto picks 1080p on modern TVs and 720p on legacy TVs. 1080p HQ requests the high-quality 1080p profile; 1440p uses the modern web profile on modern TVs. Some titles may deliver lower.", false, ui::Icon::Display, screens::kGroupAudioVideo, effective_resolution(modern, supports_1440p), allow_1440p ? kResolutionCount : kResolutionCount - 1},
            {"Frame rate", fps_label(modern),
             "Auto uses this TV's maximum decoder rate: 60 fps on modern TVs, 30 fps on legacy TVs.", false, ui::Icon::Gauge, screens::kGroupAudioVideo, fps_mode, 3},
            {"Maximum bitrate", b,
             "Auto uses resolution ceilings (10 Mbit/s for 720p, 15 Mbit/s for 1080p, 20 Mbit/s for 1080p HQ, 30 Mbit/s for 1440p) with Adaptive bitrate, or leaves bitrate uncapped in Quality (Fixed). Manual caps set a hard maximum that adaptive control may lower during Wi-Fi bursts but never exceed.", false, ui::Icon::Signal, screens::kGroupAudioVideo, bitrate, kBitrateCount},
            {"Adaptive bitrate", kAdaptiveBitrateLabels[clamped_abr],
             "Balanced (Auto) lowers bitrate during Wi-Fi bursts and recovers when stable. Performance reacts faster for lower latency. Quality (Fixed) keeps the configured maximum.", false, ui::Icon::Signal, screens::kGroupAudioVideo, clamped_abr, kAdaptiveBitrateCount},
            {"Video codec", kCodecLabels[std::clamp(codec_profile, 0, 2)],
             "Auto and Higher quality negotiate H.264 High or Main on modern hardware with Baseline fallback. Compatibility forces Baseline.", false, ui::Icon::Display, screens::kGroupAudioVideo, codec_profile, 3},
            {"Aspect ratio", kAspectRatios[std::clamp(aspect_ratio, 0, kAspectRatioCount - 1)],
             "Fit (16:9) preserves the original aspect ratio with black bars on ultrawide phones and tablets. Stretch fills the entire display.", false, ui::Icon::Display, screens::kGroupAudioVideo, -1, 0},
            {"Audio buffer", std::to_string(kAudio[audio]) + " ms",
             "Raise it if you hear crackles; lower means less audio delay.", false, ui::Icon::Audio, screens::kGroupAudioVideo, audio, kAudioCount},
            {"Stream language", kLocales[std::clamp(locale, 0, kLocaleCount - 1)], "Language hint sent to the game stream.", false, ui::Icon::Globe, screens::kGroupStreaming, locale, kLocaleCount},
            {"Performance overlay", kHudModes[clamped_hud],
             "Shows live frame rate, ping, bitrate and packet loss during gameplay. Compact shows a single strip; Detailed adds decode latency, jitter, codec and region.",
             false, ui::Icon::Gauge, screens::kGroupStreaming, clamped_hud, kHudModeCount},
            {"Cloud region", region_value,
             regions.empty() ? "Auto uses the closest Xbox region. Available regions load after sign-in."
                             : "Choose a cloud server region; Auto uses the closest region. Applies after refresh or next launch.",
             false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0},
            {"Bypass region lock", bypass_value,
             "Spoofs the Xbox Cloud Gaming login location with a supported country's IP address. Use at your own risk, like a VPN. Applies after refresh or next launch.",
             false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0},
            {"Prefer IPv6", prefer_ipv6 ? "On" : "Off",
             "Try IPv6 server candidates first; IPv4 candidates stay available as fallback.", false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0, true},
            {"UI animations", ui_animations_label(supports_fluid_motion),
             "Auto uses Full XDS spring curves on modern TVs and Reduced motion on legacy TVs.", false, ui::Icon::Display, screens::kGroupStreaming, std::clamp(ui_animations, 0, kUiAnimationCount - 1), kUiAnimationCount},
            {"Startup sound", startup_sound ? "On" : "Off",
             "Plays a short startup sound during the opening animation.", false, ui::Icon::Audio, screens::kGroupStreaming, -1, 0, true}};
        size_t audio_video_insert_idx = 6;
        if (supports_display_mode) {
            const int clamped_dm = std::clamp(display_mode, 0, kDisplayModeCount - 1);
            // Insert right after Aspect ratio inside Audio & video.
            out.insert(out.begin() + static_cast<std::ptrdiff_t>(audio_video_insert_idx++),
                       {"Display mode", kDisplayModes[clamped_dm],
                        "Switch between Windowed and Fullscreen display modes on desktop.",
                        false, ui::Icon::Display, screens::kGroupAudioVideo, clamped_dm, kDisplayModeCount});
        }
        if (supports_video_upscaling) {
            const int clamped_upscale = effective_video_upscaling();
            const int clamped_sharp = effective_video_sharpness_index();
            out.insert(out.begin() + static_cast<std::ptrdiff_t>(audio_video_insert_idx++),
                       {"Video upscaling", kVideoUpscalingLabels[clamped_upscale],
                        "GPU upscaling and sharpening for the video stream. Sharpen (RCAS) enhances detail; FSR 1.0 upscales lower-resolution streams.",
                        false, ui::Icon::Display, screens::kGroupAudioVideo, clamped_upscale,
                        kVideoUpscalingCount});
            out.insert(out.begin() + static_cast<std::ptrdiff_t>(audio_video_insert_idx++),
                       {"Sharpness", kVideoSharpnessLabels[clamped_sharp],
                        "Controls RCAS sharpening strength when Video upscaling is set to Sharpen (RCAS) or FSR 1.0.",
                        false, ui::Icon::Display, screens::kGroupAudioVideo, clamped_sharp,
                        kVideoSharpnessCount});
        }
        if (supports_external_display_settings) {
            out.push_back({"External display / Cast screen", "Open",
                           "Open Android system cast or display settings to mirror or extend to an external TV or monitor.",
                           true, ui::Icon::Display, screens::kGroupStreaming, -1, 0});
        }
#if defined(XC_ENABLE_GOOGLE_CAST) && XC_ENABLE_GOOGLE_CAST
        if (supports_google_cast) {
            out.push_back({"Google Cast (Experimental)",
                           experimental_google_cast ? "On" : "Off",
                           "Experimental: stream Xbox games to nearby Google Cast displays using this device as a controller. Hidden by default.",
                           false, ui::Icon::Display, screens::kGroupStreaming, -1, 0, true});
        }
#else
        (void)supports_google_cast;
#endif
        out.push_back({"Controllers", "Manage",
                       bluetooth_pairing
                           ? "Scan and pair Bluetooth controllers directly from this app."
                           : "View connected controllers; pair new ones in the TV's Bluetooth settings.",
                       true, ui::Icon::Controller, screens::kGroupInput, -1, 0});
        if (supports_companion_receiver) {
            const std::string paired_val = companion_paired_count > 0
                                               ? i18n::tr_count("{n} paired", companion_paired_count)
                                               : std::string("Open");
            out.push_back({"Allow phone controllers",
                           effective_companion_receiver(supports_companion_receiver) ? "On" : "Off",
                           "Allow paired phones and tablets on your local network to connect as wireless controllers.",
                           false, ui::Icon::Controller, screens::kGroupInput, -1, 0, true});
            out.push_back({"Pair phone controller", paired_val,
                           "Show a pairing PIN and QR code to link a phone or tablet as a wireless controller.",
                           true, ui::Icon::Controller, screens::kGroupInput, -1, 0});
        } else if (supports_companion_sender) {
            const std::string paired_val = companion_paired_count > 0
                                               ? i18n::tr_count("{n} paired", companion_paired_count)
                                               : std::string("Open");
            out.push_back({"Phone controller for TV", paired_val,
                           "Use this device as a wireless controller for OpenXCloud on your TV.",
                           true, ui::Icon::Controller, screens::kGroupInput, -1, 0});
        }
        const int clamped_rumble = effective_rumble_level();
        out.push_back({"Controller rumble", kRumbleLabels[clamped_rumble],
                       "Adjust controller haptic vibration intensity while streaming (Off, Low, Medium, Full).",
                       false, ui::Icon::Controller, screens::kGroupInput, clamped_rumble, kRumbleCount});
        out.push_back({"Local co-op", local_coop ? "On" : "Off",
                       "Off shares Player 1 across controllers over low-latency V2 input. On gives each controller its own slot on ordered legacy input. Applies on the next session.",
                       false, ui::Icon::Controller, screens::kGroupInput, -1, 0, true});
        out.push_back({"Controller layout", kLayouts[layout],
                       "Remap A/B or X/Y for streaming; PS4/PS5 controllers show PlayStation prompts automatically.", false, ui::Icon::Layout, screens::kGroupInput, layout, 4});
        out.push_back({"Controller deadzone", kDeadzones[deadzone], "Off sends the official client's raw axes; higher values ignore small stick movement near the center.", false, ui::Icon::Target, screens::kGroupInput, deadzone, 4});
        const int clamped_trigger = std::clamp(trigger_sensitivity, 0, kTriggerSensitivityCount - 1);
        out.push_back({"Trigger sensitivity", kTriggerSensitivities[clamped_trigger],
                       "Standard uses the full trigger travel. Hair trigger reaches full output after a short pull.",
                       false, ui::Icon::Target, screens::kGroupInput, clamped_trigger, kTriggerSensitivityCount});
        out.push_back({"Check for updates", current_version.empty() ? std::string("dev") : current_version,
                       "Checks the latest Homebrew release. OpenXCloud only notifies you and never downloads or installs updates.",
                       true, ui::Icon::Info, screens::kGroupAccount, -1, 0});
        out.push_back({"Previous versions", "Open",
                       "Browse older releases if a newer version has issues on your device. OpenXCloud never downloads or installs packages automatically.",
                       true, ui::Icon::Reset, screens::kGroupAccount, -1, 0});
        const int clamped_ui_locale = std::clamp(ui_locale, 0, kUiLocaleCount - 1);
        std::string ui_locale_value = clamped_ui_locale == 0
                                          ? std::string(i18n::tr("Auto"))
                                          : std::string(kUiLocales[clamped_ui_locale]);
        out.push_back({"Language", ui_locale_value,
                       "Language used for the app interface. Auto follows your TV system language.",
                       false, ui::Icon::Globe, screens::kGroupAccount, clamped_ui_locale, kUiLocaleCount});
        out.push_back({"High contrast", high_contrast ? "On" : "Off",
                       "Increases border, muted text and focus ring contrast.",
                       false, ui::Icon::Display, screens::kGroupAccount, -1, 0, true});
        out.push_back({"Text size", kTextScales[std::clamp(text_scale, 0, kTextScaleCount - 1)],
                       "Increases UI text size for easier reading from the couch.",
                       false, ui::Icon::Display, screens::kGroupAccount, std::clamp(text_scale, 0, kTextScaleCount - 1), kTextScaleCount});
        const int clamped_ui_scale = std::clamp(ui_scale, 0, kUiScaleCount - 1);
        out.push_back({"UI scale", kUiScaleLabels[clamped_ui_scale],
                       "Scales the interface size for handhelds, phones, tablets and TVs. Auto uses the default layout.",
                       false, ui::Icon::Display, screens::kGroupAccount, clamped_ui_scale, kUiScaleCount});
        out.push_back({"Diagnostics", "Open",
                       "Show sanitized device, version and last error details for troubleshooting. No personal or account data is included.",
                       true, ui::Icon::Info, screens::kGroupAccount, -1, 0});
        out.push_back({"Restore defaults", "Reset",
                       "Resets video, audio, controller, and UI settings to defaults. Your Xbox sign-in stays intact.",
                       true, ui::Icon::Reset, screens::kGroupAccount, -1, 0});
        out.push_back({"Sign out", "Sign out", "Remove your Microsoft account from this TV.", true, ui::Icon::SignOut, screens::kGroupAccount, -1, 0});
        return out;
    }
};

}  // namespace xs::tv::app_detail
