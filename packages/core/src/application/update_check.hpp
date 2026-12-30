// Pure version parsing, update decisions and the always-on automatic-check gate.
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ports/update_port.hpp"

namespace xs::application {

struct ParsedVersion {
    std::vector<unsigned int> parts;
};

// Strict numeric dotted version: optional surrounding ASCII spaces and one optional leading
// 'v'/'V', then digits separated by dots. Prerelease/build suffixes, empty or leading-zero
// components and other malformed inputs are rejected.
std::optional<ParsedVersion> parse_version(std::string_view text);
int compare_versions(const ParsedVersion &a, const ParsedVersion &b);
std::string canonical_version(const ParsedVersion &version);
bool is_valid_version(std::string_view text);
bool is_newer_version(std::string_view current_version, std::string_view candidate_version);

// Fixed channel page URL: release tag from a validated version, or the preview channel page.
std::string release_page_url(std::string_view version,
                             ports::UpdateChannel channel = ports::UpdateChannel::Release);
// True only for an exact validated release page URL or the fixed preview channel page URL.
bool is_release_page_url(std::string_view url);

// Fixed repository releases listing URL for notify-only rollback guidance.
inline constexpr const char *kReleasesListUrl =
    "https://github.com/batjeciftci/openxcloud/releases";
inline bool is_releases_list_url(std::string_view url) { return url == kReleasesListUrl; }

constexpr size_t kMaxReleaseNotesChars = 220;

// Sanitizes optional manifest release notes to compact plain text: strips HTML tags, control
// characters, URLs and U+2014 em dashes, collapses whitespace/blank lines, and truncates safely
// on a UTF-8 codepoint boundary.
std::string compact_release_notes(std::string_view raw, size_t max_chars = kMaxReleaseNotesChars);

enum class UpdateCheckStatus { UpToDate, Available, Invalid, Error };

struct UpdateInfo {
    std::string current_version;
    std::string latest_version;
    std::string release_url;
    std::string release_notes;
};

struct UpdateCheckResult {
    UpdateCheckStatus status = UpdateCheckStatus::Error;
    UpdateInfo info;
    std::string error_code;
    bool ok() const {
        return status == UpdateCheckStatus::UpToDate || status == UpdateCheckStatus::Available;
    }
    bool available() const { return status == UpdateCheckStatus::Available; }
};

// Latest equal/lower/invalid versions are never reported as available.
UpdateCheckResult evaluate_update(const std::string &current_version, const std::string &latest_version,
                                  ports::UpdateChannel channel = ports::UpdateChannel::Release,
                                  std::string_view release_notes = {});

// Fetches through the narrow port and maps failures to clean error results.
UpdateCheckResult check_for_update(ports::UpdatePort &port, const std::string &current_version,
                                   ports::UpdateChannel channel = ports::UpdateChannel::Release);

struct UpdateAutoCheckGate {
    bool already_attempted = false;
    bool check_in_flight = false;
    bool home_screen = false;
    bool home_idle = false;
    bool signin_screen = false;
    bool modal_or_overlay = false;
    bool streaming_or_busy = false;
    bool active_session = false;  // stream, session worker, background stream or PiP is active
};

// Automatic check is always enabled in both channels, runs at most once per app session when
// either Home is idle or SignIn is shown with no active streaming/PiP session, and never while
// a modal, overlay, fullscreen stream, BootIntro or busy screen is active.
bool should_start_auto_update_check(const UpdateAutoCheckGate &gate);

}  // namespace xs::application
