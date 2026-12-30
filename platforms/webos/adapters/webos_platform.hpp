// webOS capability probe, app paths, output-module selection and window hint.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace xs {

void app_setup();
std::string webos_release();
std::vector<int> version_parts(const std::string &version);
std::pair<std::string, std::string> pick_output_modules();
int tz_offset_minutes();
std::string system_locale();
void set_cloudgame_active(bool enabled);

}  // namespace xs
