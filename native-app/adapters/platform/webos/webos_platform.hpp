// webOS capability probe, app paths, output-module selection and window hint.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace xs {

// webOS 5+ / modern TVs support 60 fps decoding; legacy webOS 3.5-4 NDL API1 is capped at 30 fps.
extern bool g_modern_tv;
// webOS 4.x: in-app Bluetooth2 pairing; webOS 3.x and 5+ manage pairing in TV settings.
extern bool g_bluetooth2_pairing;
// webOS 8.3+: cloudgame_active tells the system a cloud game owns controller input.
extern bool g_cloudgame_capable;

void app_setup();
std::string webos_release();
std::vector<int> version_parts(const std::string &version);
std::pair<std::string, std::string> pick_output_modules();
int tz_offset_minutes();
std::string system_locale();
void set_cloudgame_active(bool enabled);

}  // namespace xs
