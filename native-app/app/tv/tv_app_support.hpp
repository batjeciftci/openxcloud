// App-specific helpers and persisted settings shared by the TV shell TUs.
#pragma once

#include <string>
#include <thread>
#include <vector>

#include "adapters/storage/file/settings_store.hpp"
#include "core/ports/log_port.hpp"
#include "core/ports/platform_port.hpp"
#include "adapters/ui/sdl/i18n.hpp"
#include "adapters/ui/sdl/screens.hpp"
#include "core/application/settings.hpp"
#include "core/domain/catalog.hpp"
#include "core/ports/media_ports.hpp"
#include "core/ports/storage_port.hpp"
#include "core/ports/transport_port.hpp"
#include "core/ports/update_port.hpp"

namespace xs::tv::app_detail {

// Joins a joinable std::thread on scope exit so early returns cannot destroy a joinable thread.
class JoinGuard {
public:
    explicit JoinGuard(std::thread &thread) : thread_(thread) {}
    ~JoinGuard() {
        if (thread_.joinable()) thread_.join();
    }
    JoinGuard(const JoinGuard &) = delete;
    JoinGuard &operator=(const JoinGuard &) = delete;

private:
    std::thread &thread_;
};

constexpr bool kPreviewBuild =
#if defined(XC_PREVIEW_BUILD) && XC_PREVIEW_BUILD
    true;
#else
    false;
#endif

constexpr ports::UpdateChannel update_channel() {
    return kPreviewBuild ? ports::UpdateChannel::Preview : ports::UpdateChannel::Release;
}

unsigned library_facet_bit(int facet);
const char *library_facet_slug(int facet);
const char *library_facet_name(int facet);
bool library_facet_selected(CatalogFilterMask filters, int facet);
std::string setting_slug(const std::string &label);
void log_stats(ports::TransportPort &transport, ports::MediaSinkPort &sink);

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
    std::string resolution_label(bool modern) const {
        if (resolution == 0) return std::string(i18n::tr("Auto")) + (modern ? " (1080p)" : " (720p)");
        if (resolution == 3) return i18n::tr("1080p HQ");
        if (resolution == 4) return modern ? i18n::tr("1440p") : i18n::tr("1080p");
        return kResolutions[std::clamp(resolution, 1, 2)];
    }
    std::string ui_animations_label(bool fluid_motion) const {
        if (ui_animations == 1) return i18n::tr("Smooth");
        if (ui_animations == 2) return i18n::tr("Reduced");
        return std::string(i18n::tr("Auto")) + " (" +
               std::string(i18n::tr(fluid_motion ? "Smooth" : "Reduced")) + ")";
    }
    std::vector<screens::SettingRow> rows(bool modern, bool bluetooth_pairing,
                                          const std::string &current_region = "",
                                          const std::vector<std::string> &regions = {},
                                          const std::string &current_version = {},
                                          bool supports_fluid_motion = true) const {
        std::string b = kBitrates[bitrate] ? std::to_string(kBitrates[bitrate] / 1000) + " Mbit/s"
                                           : std::string(i18n::tr("Auto"));
        std::string region_value = i18n::tr("Auto");
        if (!region.empty()) region_value = region;
        else if (!current_region.empty()) region_value += " (" + current_region + ")";
        std::vector<screens::SettingRow> out = {
            {"Video quality", resolution_label(modern),
             "Auto picks 1080p on modern TVs and 720p on legacy TVs. 1080p HQ requests the high-quality 1080p profile; 1440p uses the modern web profile on modern TVs. Some titles may deliver lower.", false, ui::Icon::Display, screens::kGroupAudioVideo, effective_resolution(modern), modern ? kResolutionCount : kResolutionCount - 1},
            {"Frame rate", fps_label(modern),
             "Auto uses this TV's maximum decoder rate: 60 fps on modern TVs, 30 fps on legacy TVs.", false, ui::Icon::Gauge, screens::kGroupAudioVideo, fps_mode, 3},
            {"Maximum bitrate", b,
             "Auto uses the Xbox profile ceilings: up to 21 Mbit/s for 1080p60 (Wi-Fi starts at 12), 30 Mbit/s for 1440p (Wi-Fi starts at 15), and 15 Mbit/s Ethernet / 12 Mbit/s Wi-Fi on legacy 720p30. It gently lowers on sustained loss or delivery gaps and slowly recovers after three clean windows. Manual caps are a hard maximum: feedback may lower below them but never above, and low manual caps are never raised by the floor. Ethernet is recommended if Wi-Fi stutters.", false, ui::Icon::Signal, screens::kGroupAudioVideo, bitrate, kBitrateCount},
            {"Video codec", kCodecLabels[std::clamp(codec_profile, 0, 2)],
             "Auto offers H.264 Main for 60 fps with Baseline fallback. Compatibility forces Baseline.", false, ui::Icon::Display, screens::kGroupAudioVideo, codec_profile, 3},
            {"Audio buffer", std::to_string(kAudio[audio]) + " ms",
             "Raise it if you hear crackles; lower means less audio delay.", false, ui::Icon::Audio, screens::kGroupAudioVideo, audio, kAudioCount},
            {"Stream language", kLocales[std::clamp(locale, 0, kLocaleCount - 1)], "Language hint sent to the game stream.", false, ui::Icon::Globe, screens::kGroupStreaming, locale, kLocaleCount},
            {"Cloud region", region_value,
             regions.empty() ? "Auto uses the closest Xbox region. Available regions load after sign-in."
                             : "Choose a cloud server region; Auto uses the closest region. Applies after refresh or next launch.",
             false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0},
            {"Prefer IPv6", prefer_ipv6 ? "On" : "Off",
             "Try IPv6 server candidates first; IPv4 candidates stay available as fallback.", false, ui::Icon::Globe, screens::kGroupStreaming, -1, 0, true},
            {"Performance HUD", hud ? "On" : "Off",
             "Shows live fps, bitrate, cap, ping, codec, backend, region, delivery gap, jitter and loss while streaming.", false, ui::Icon::PictureInPicture, screens::kGroupStreaming, -1, 0, true},
            {"UI animations", ui_animations_label(supports_fluid_motion),
             "Auto uses smooth transitions on modern TVs and reduced motion on legacy TVs.", false, ui::Icon::Display, screens::kGroupStreaming, std::clamp(ui_animations, 0, kUiAnimationCount - 1), kUiAnimationCount},
            {"Startup sound", startup_sound ? "On" : "Off",
             "Plays a short startup sound during the opening animation.", false, ui::Icon::Audio, screens::kGroupStreaming, -1, 0, true},
            {"Controllers", "Manage",
             bluetooth_pairing
                 ? "Scan and pair Bluetooth controllers directly from this app."
                 : "View connected controllers; pair new ones in the TV's Bluetooth settings.",
             true, ui::Icon::Controller, screens::kGroupInput, -1, 0},
            {"Controller rumble", rumble ? "On" : "Off",
             "Enable haptic vibration feedback on supported controllers while streaming.",
             false, ui::Icon::Controller, screens::kGroupInput, -1, 0, true},
            {"Local co-op", local_coop ? "On" : "Off",
             "Off shares Player 1 across controllers over low-latency V2 input. On gives each controller its own slot on ordered legacy input. Applies on the next session.",
             false, ui::Icon::Controller, screens::kGroupInput, -1, 0, true},
            {"Controller layout", kLayouts[layout],
             "Remap A/B or X/Y for streaming; PS4/PS5 controllers show PlayStation prompts automatically.", false, ui::Icon::Layout, screens::kGroupInput, layout, 4},
            {"Controller deadzone", kDeadzones[deadzone], "Off sends the official client's raw axes; higher values ignore small stick movement near the center.", false, ui::Icon::Target, screens::kGroupInput, deadzone, 4}};
        out.push_back({"High contrast", high_contrast ? "On" : "Off",
                       "Increases border, muted text and focus ring contrast.",
                       false, ui::Icon::Display, screens::kGroupAccount, -1, 0, true});
        out.push_back({"Text size", kTextScales[std::clamp(text_scale, 0, kTextScaleCount - 1)],
                       "Increases UI text size for easier reading from the couch.",
                       false, ui::Icon::Display, screens::kGroupAccount, std::clamp(text_scale, 0, kTextScaleCount - 1), kTextScaleCount});
        out.push_back({"Check for updates", current_version.empty() ? std::string("dev") : current_version,
                       "Checks the latest Homebrew release. OpenXCloud only notifies you and never downloads or installs updates.",
                       true, ui::Icon::Info, screens::kGroupAccount, -1, 0});
        out.push_back({"Restore defaults", "Reset", "Reset all settings to their recommended values.", true, ui::Icon::Reset, screens::kGroupAccount, -1, 0});
        out.push_back({"Sign out", "Sign out", "Remove your Microsoft account from this TV.", true, ui::Icon::SignOut, screens::kGroupAccount, -1, 0});
        return out;
    }
};

std::vector<screens::PairDevice> to_pair_devices(const std::vector<ports::BluetoothDevice> &in);

}  // namespace xs::tv::app_detail
