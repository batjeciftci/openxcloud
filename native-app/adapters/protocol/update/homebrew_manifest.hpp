// Pure parser for the published Homebrew repository apps.json update manifest.
#pragma once

#include <string>

#include "core/domain/errors.hpp"
#include "core/ports/update_port.hpp"

namespace xs::update {

constexpr const char *kReleasePackageId = "io.github.batjeciftci.openxcloud";
constexpr const char *kPreviewPackageId = "io.github.batjeciftci.openxcloud.preview";

// selects exactly the channel package id selected by `channel` and reads manifest.version.
// The other channel package and unknown packages are ignored; malformed JSON/shape returns
// update.parse; a missing requested package returns update.not_found.
Result<ports::LatestRelease> parse_homebrew_apps_json(
    const std::string &body, ports::UpdateChannel channel = ports::UpdateChannel::Release);

}  // namespace xs::update
