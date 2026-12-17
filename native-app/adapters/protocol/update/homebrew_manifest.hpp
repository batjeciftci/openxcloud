// Pure parser for the published Homebrew repository apps.json update manifest.
#pragma once

#include <string>

#include "core/domain/errors.hpp"
#include "core/ports/update_port.hpp"

namespace xs::update {

constexpr const char *kReleasePackageId = "io.github.batjeciftci.openxcloud";
constexpr const char *kPreviewPackageId = "io.github.batjeciftci.openxcloud.preview";

// Selects exactly the release package id and reads manifest.version. The preview package id
// and unknown packages are ignored; malformed JSON/shape returns update.parse; a missing release
// package returns update.not_found.
Result<ports::LatestRelease> parse_homebrew_apps_json(const std::string &body);

}  // namespace xs::update
