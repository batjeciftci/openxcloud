// webOS capability probe, app paths, output-module selection and window hint.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace xs {

// webOS 5+ / modern TVs support 60 fps decoding; webOS 4 NDL API1 is capped at 30 fps.
extern bool g_modern_tv;
// webOS 8.3+: cloudgame_active tells the system a cloud game owns controller input.
extern bool g_cloudgame_capable;

void app_setup();
std::string webos_release();
std::vector<int> version_parts(const std::string &version);
std::pair<std::string, std::string> pick_output_modules();
int tz_offset_minutes();
std::string system_locale();
void set_cloudgame_active(bool enabled);

// The TV remote Guide key reaches the app when it requests the Guide access policy on
// releases whose key filters honor it: webOS 4.5 (starfish 4.10) and later. webOS 4.0
// (starfish 4.4) keeps the TV's own Guide action.
inline bool webos_remote_guide_key_supported(const std::vector<int> &release) {
    const int major = release.size() > 0 ? release[0] : 0;
    const int minor = release.size() > 1 ? release[1] : 0;
    return major >= 5 || (major == 4 && minor >= 10);
}

}  // namespace xs
