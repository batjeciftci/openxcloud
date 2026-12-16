// JSON serialization for user settings persisted through StoragePort (settings.json).
#pragma once

#include <string>

#include "core/application/settings.hpp"

namespace xs::storage {

void load_settings_text(const std::string &text, SettingsState &state);
std::string save_settings_text(const SettingsState &state);

}  // namespace xs::storage
