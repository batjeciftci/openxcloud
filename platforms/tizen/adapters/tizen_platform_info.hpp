// Tizen OS version parsing and capability thresholds for the shared TV shell.
// Pure C++17: no webapis or Emscripten headers.
#pragma once

#include <string_view>

#include "ports/platform_port.hpp"

namespace xs::tizen {

struct TizenVersion {
    int major = 0;
    int minor = 0;
};

// Parses the first major.minor pair from a Tizen version string ("5.5", "Tizen 6.5", "8.0.0").
// Returns false when no plausible major.minor version is present.
bool parse_tizen_version(std::string_view text, TizenVersion &version);
bool tizen_version_at_least(const TizenVersion &version, int major, int minor);
// Tizen 5.5 is the minimum supported TV platform (matches config.xml required_version).
bool tizen_version_supported(const TizenVersion &version);
// Tizen 5.5 (Chromium 69 / legacy EMSS 1.0) rejects H.264 High L5.1 (avc1.640033) with
// OperationResult::kConfigInvalidCodec (23); cap legacy Tizen < 6.0 to 1080p L4.2.
bool tizen_supports_1440p_emss(const TizenVersion &version);

ports::PlatformCapabilities tizen_capabilities(const TizenVersion &version);
// Unknown version text falls back to the minimum supported baseline (5.5).
ports::PlatformCapabilities parse_tizen_capabilities(std::string_view version_text);

}  // namespace xs::tizen
