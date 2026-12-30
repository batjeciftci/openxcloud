#include "homebrew_manifest.hpp"

#include <string>

#include <nlohmann/json.hpp>

namespace xs::update {
namespace {

using nlohmann::json;

DomainError error(const char *code) { return DomainError{code, code}; }

Result<ports::LatestRelease> parse_error() {
    return Result<ports::LatestRelease>::failure(error("update.parse"));
}

Result<ports::LatestRelease> not_found_error() {
    return Result<ports::LatestRelease>::failure(error("update.not_found"));
}

}  // namespace

Result<ports::LatestRelease> parse_homebrew_apps_json(const std::string &body, ports::UpdateChannel channel) {
    const json root = json::parse(body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) return parse_error();
    const auto packages = root.find("packages");
    if (packages == root.end() || !packages->is_array()) return parse_error();
    const std::string target =
        channel == ports::UpdateChannel::Preview ? kPreviewPackageId : kReleasePackageId;
    const std::string ignored =
        channel == ports::UpdateChannel::Preview ? kReleasePackageId : kPreviewPackageId;
    for (const auto &package : *packages) {
        if (!package.is_object()) return parse_error();
        const auto id = package.find("id");
        if (id == package.end() || !id->is_string()) return parse_error();
        const std::string package_id = id->get<std::string>();
        if (package_id == ignored) continue;
        if (package_id != target) continue;
        const auto manifest = package.find("manifest");
        if (manifest == package.end() || !manifest->is_object()) return parse_error();
        const auto version = manifest->find("version");
        if (version == manifest->end() || !version->is_string()) return parse_error();
        const std::string text = version->get<std::string>();
        if (text.empty()) return parse_error();
        std::string release_notes;
        const auto notes = manifest->find("releaseNotes");
        if (notes != manifest->end() && notes->is_string()) {
            release_notes = notes->get<std::string>();
        }
        return ports::LatestRelease{text, std::move(release_notes)};
    }
    return not_found_error();
}

}  // namespace xs::update
