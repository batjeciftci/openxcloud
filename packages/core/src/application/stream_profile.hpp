// Pure requested stream profile selection. Existing Auto/720p/1080p/1080p HQ profiles keep
// their original osName/dimensions; the appended 1440p option uses the validated modern
// Microsoft web identity on modern webOS and falls back to 1080p/720p on legacy webOS or
// when the local video capability probe rejects 2560x1440.
#pragma once

#include "application/settings.hpp"

namespace xs::application {

struct StreamProfile {
    const char *os_name = "android";
    int width = 1280;
    int height = 720;
    bool modern_web = false;
    const char *resolution_alias = "";
};

inline StreamProfile stream_profile_for(bool modern_tv, bool console, int resolution,
                                        bool supports_1440p = true) {
    if (resolution == 4 && modern_tv && supports_1440p)
        return {"macOS", 2560, 1440, true, "1440"};
    SettingsState state;
    state.resolution = resolution == 4 ? 2 : resolution;
    bool hd = state.effective_hd(console, modern_tv);
    bool hq = state.effective_hq(console, modern_tv);
    if (console && !modern_tv && hd) {
        hd = false;
        hq = false;
    }
    StreamProfile profile;
    profile.os_name = hq ? "tizen" : (hd ? "windows" : "android");
    profile.width = hd ? 1920 : 1280;
    profile.height = hd ? 1080 : 720;
    if (!console && !supports_1440p) {
        profile.resolution_alias = hq ? "1080HQ" : (hd ? "1080" : "720");
    }
    return profile;
}

}  // namespace xs::application
